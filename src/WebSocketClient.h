#pragma once

// Minimal RFC 6455 WebSocket client, used only to receive Dispatcharr's
// real-time recording/timer event push (see PVRDispatcharr's realtime-update
// thread) so this addon doesn't have to wait out a polling interval to
// notice a change made outside its own local actions.
//
// Built directly on libcurl's CURLOPT_CONNECT_ONLY mode rather than curl's
// own native WebSocket API (CURLOPT_WS_OPTIONS / curl_ws_recv()), which
// needs curl >= 7.86 (added October 2022) -- the prebuilt Windows curl
// dependency this addon links against (see docs/BUILDING.md) is 7.67.0,
// well short of that, and Linux/macOS builds link whatever system libcurl
// happens to be installed, which isn't guaranteed to have WebSocket support
// compiled in either. CONNECT_ONLY mode is a much older, stable feature: it
// hands over a connected socket (with TLS already handled by curl if the
// URL is https) and lets the caller speak whatever protocol it wants over
// curl_easy_send()/curl_easy_recv(), so this works on any curl new enough
// to build this addon at all.
//
// Implements just enough of RFC 6455 to open a connection, receive text
// frames (including simple fragmented-message reassembly), and answer ping
// frames -- no permessage-deflate, no client-initiated fragmentation, since
// Dispatcharr's own server needs neither for the small JSON event payloads
// this is used for, and this client never needs to send anything but a
// pong reply.

#include "WebSocketFrame.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace dispatcharr
{

class WebSocketClient
{
public:
  WebSocketClient();
  ~WebSocketClient();

  WebSocketClient(const WebSocketClient&) = delete;
  WebSocketClient& operator=(const WebSocketClient&) = delete;

  // Connects and performs the RFC 6455 opening handshake against
  // ws(s)://host:port/pathAndQuery (pathAndQuery must start with '/', and
  // may include a query string, e.g. "/ws/?token=..."). Returns false
  // (with `error` set) if the TCP/TLS connect or the HTTP Upgrade
  // handshake fails.
  bool Connect(const std::string& host, int port, bool useTls, const std::string& pathAndQuery, bool verifySsl,
               int connectTimeoutSeconds, std::string& error);

  // A check this client makes while it waits (during the TCP/TLS connect, the handshake and every
  // read or write wait, all sliced to about half a second): when it returns true the wait ends at
  // once with an error, instead of running out its timeout. Without it a shutdown with an
  // unresponsive server waited for the realtime thread to give up on its own, up to a connect
  // timeout per phase (30 s measured live at the default; 90 s or more when the timeout is
  // raised). Optional; called from whichever thread uses the client, so it must be thread-safe.
  void SetStopCheck(std::function<bool()> shouldStop)
  {
    m_shouldStop = std::move(shouldStop);
  }

  // Blocks until a complete text message is received, the connection is
  // closed (by either side) or fails, or `timeoutSeconds` elapses with no
  // data at all. Ping frames are answered with a pong automatically and
  // don't count as a message. Returns:
  //    1  -- `message` contains a complete text frame's payload
  //    0  -- timed out waiting for data; connection is presumed still alive
  //   -1  -- connection closed or a transport/protocol error occurred;
  //          the caller should Close() and reconnect
  int ReceiveTextMessage(std::string& message, int timeoutSeconds, std::string& error);

  void Close();
  bool IsConnected() const
  {
    return m_curl != nullptr;
  }

private:
  bool Stopping() const
  {
    return m_shouldStop && m_shouldStop();
  }
  std::function<bool()> m_shouldStop;

  // Blocks until all `len` bytes are handed to the OS (not necessarily
  // acknowledged by the peer) or `timeoutSeconds` elapses with the socket
  // never becoming writable, in which case this fails with `error` set --
  // mirrors FillBuffer()'s own deadline-tracked design below, which this
  // originally lacked (see this project's own bug-hunt history for why
  // that mattered: an unbounded retry loop here, on a stalled/zombie
  // connection that accepts the TCP connect but never drains its receive
  // buffer, would hang whatever thread called Connect()/ReceiveTextMessage()
  // indefinitely, with nothing logged to explain why).
  bool SendAll(const uint8_t* data, size_t len, int timeoutSeconds, std::string& error);
  // Reads at least one more byte into m_recvBuffer (from m_recvPos
  // onward), waiting up to timeoutSeconds for the socket to become
  // readable if no data is immediately available. Returns 1 on success,
  // 0 on timeout, -1 on error/close.
  // `deadline` is an absolute point in time rather than a per-call number of seconds:
  // a per-call budget restarts on every chunk received, so a peer trickling bytes in
  // just under it could keep a loop calling this running far past what the caller meant
  // (docs/CLOSED_ITEMS.md, "Lower-severity WebSocketClient.cpp gaps").
  int FillBuffer(std::chrono::steady_clock::time_point deadline, std::string& error);
  // Consumes exactly `len` bytes from the buffered/received stream into
  // `out`, calling FillBuffer() as needed. Same return convention as
  // FillBuffer().
  int ReadExact(uint8_t* out, size_t len, std::chrono::steady_clock::time_point deadline, std::string& error);
  // ReadExact() for the rest of a frame whose header has been read: a timeout there is a hard error (-1), not the
  // benign 0 of a header read, since the read position is no longer at a frame boundary (see ReceiveTextMessage()).
  // True when all `len` bytes arrived; otherwise false, with `result` the -1 to return.
  bool ReadRestOfFrame(uint8_t* out, size_t len, std::chrono::steady_clock::time_point deadline, std::string& error,
                       int& result);
  bool SendPong(const std::vector<uint8_t>& payload, int timeoutSeconds, std::string& error);
  bool SendClose(int timeoutSeconds, std::string& error);

  void* m_curl = nullptr; // CURL*, kept as void* so this header doesn't need <curl/curl.h>

  std::vector<uint8_t> m_recvBuffer;
  size_t m_recvPos = 0;

  // Fragmented-message reassembly state, moved here from ReceiveTextMessage()'s
  // own locals -- a real, confirmed bug this fixes: a plain read timeout
  // (this method's own documented `0` return, "connection is presumed
  // still alive") used to discard whatever partial message had already
  // been accumulated across FIN=0/continuation frames, since those used
  // to be stack-local and were destroyed the moment the function
  // returned. A caller retrying after a `0` (exactly what this return
  // value is documented to invite) now resumes the same in-progress
  // message instead of silently losing it. Reset in Close() -- a fresh
  // connection can't meaningfully continue a fragment left over from a
  // prior one.
  std::vector<uint8_t> m_assembledMessage;
  WebSocketMessageKind m_messageKind = WebSocketMessageKind::kNone;
};

} // namespace dispatcharr
