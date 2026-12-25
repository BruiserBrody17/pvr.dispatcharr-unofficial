// Stream-path glue harness: drives DispatcharrClient's live-timeshift, completed-recording and
// in-progress-recording paths against fake_dispatcharr.py, from several threads, verifying every byte.
#include "CatchUpUtil.h"
#include "DispatcharrClient.h"
#include "RequestTimeout.h"
#include "driver_common.h"
#include "kodi_stub.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <curl/curl.h>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <thread>
#include <vector>
using namespace dispatcharr;
// Every scenario that closes its recorded streams ends with none registered: a leak here is a handle and a cached
// segment kept for the life of the client.
static void expect_all_closed(DispatcharrClient& cl)
{
  if (cl.OpenRecordedStreamCount() != 0)
    FAIL("%zu recorded stream(s) still registered after every Close", cl.OpenRecordedStreamCount());
}

static int64_t seg_size(int64_t seq)
{
  return 8 * (1500 + (seq * 37) % 700);
}
static uint32_t be32(const uint8_t* p)
{
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

// Live verifier: each record is (0x5E00|seq16, k). base[seq] must stay consistent within a session,
// and consecutive seqs must be exactly seg_size apart.
struct LiveVerifier
{
  std::map<int64_t, int64_t> base;
  long records = 0;
  void reset()
  {
    base.clear();
  }
  // dry: returns false instead of failing when the very first record disagrees (a forward clamp inside Read)
  bool firstRecordConsistent(const uint8_t* b, int n, int64_t pos)
  {
    if (n < 8)
      return true;
    uint32_t tag = be32(b), k = be32(b + 4);
    int64_t seq = tag & 0xFFFF;
    int64_t bs = pos - (int64_t)k * 8;
    auto it = base.find(seq);
    if (it != base.end())
      return it->second == bs;
    auto prev = base.find(seq - 1);
    if (prev != base.end())
      return prev->second + seg_size(seq - 1) == bs;
    return true;
  }
  void check(const uint8_t* b, int n, int64_t pos, const char* who)
  {
    if (pos % 8 || n % 8)
    {
      FAIL("%s: unaligned read pos=%lld n=%d", who, (long long)pos, n);
      return;
    }
    for (int i = 0; i < n; i += 8)
    {
      uint32_t tag = be32(b + i), k = be32(b + i + 4);
      if ((tag & 0xFFFF0000u) != 0x5E000000u)
      {
        FAIL("%s: bad tag %08x at pos %lld", who, tag, (long long)(pos + i));
        return;
      }
      int64_t seq = tag & 0xFFFF;
      if ((int64_t)k * 8 >= seg_size(seq))
      {
        FAIL("%s: k %u beyond seg %lld size", who, k, (long long)seq);
        return;
      }
      int64_t bs = pos + i - (int64_t)k * 8;
      auto it = base.find(seq);
      if (it == base.end())
      {
        base[seq] = bs;
        auto prev = base.find(seq - 1);
        if (prev != base.end() && prev->second + seg_size(seq - 1) != bs)
        {
          FAIL("%s: seq %lld base %lld != prev %lld + %lld", who, (long long)seq, (long long)bs,
               (long long)prev->second, (long long)seg_size(seq - 1));
          return;
        }
        auto nx = base.find(seq + 1);
        if (nx != base.end() && bs + seg_size(seq) != nx->second)
        {
          FAIL("%s: seq %lld base mismatch with next", who, (long long)seq);
          return;
        }
      }
      else if (it->second != bs)
      {
        FAIL("%s: seq %lld base %lld != earlier %lld (pos %lld)", who, (long long)seq, (long long)bs,
             (long long)it->second, (long long)(pos + i));
        return;
      }
      records++;
    }
  }
};

// Completed recording: byte o is pack('>II', tag, o/8)[o%8]. Each fake recording has its own tag (REC_TAGS in
// fake_dispatcharr.py), so a stream served another recording's bytes shows up as a mismatch.
static const int64_t REC_SIZE = 3 * 1024 * 1024 + 5;
static uint32_t rec_tag(int id)
{
  return id == 6 ? 0xDEADBE00u : 0xC0FFEE00u;
}
static uint8_t rec_byte(int64_t o, uint32_t a = 0xC0FFEE00u)
{
  uint8_t r[8];
  uint32_t k = (uint32_t)(o / 8);
  r[0] = a >> 24;
  r[1] = a >> 16;
  r[2] = a >> 8;
  r[3] = a;
  r[4] = k >> 24;
  r[5] = k >> 16;
  r[6] = k >> 8;
  r[7] = k;
  return r[o % 8];
}
// In-progress: concatenation of seg_bytes(tag, s, seg_size(s)) from s=0 (IP_TAGS in fake_dispatcharr.py)
// Built once, on first use: several reader threads call ip_byte() at the same time.
static const std::vector<int64_t>& ip_prefix()
{
  static const std::vector<int64_t> prefix = []
  {
    std::vector<int64_t> p{0};
    for (int s = 0; s < 20000; s++)
      p.push_back(p.back() + seg_size(s));
    return p;
  }();
  return prefix;
}
static uint32_t ip_tag(int id)
{
  return id == 8 ? 0x2C000000u : 0x1B000000u;
}
static uint8_t ip_byte(int64_t o, uint32_t tag = 0x1B000000u)
{
  const std::vector<int64_t>& ipPrefix = ip_prefix();
  int64_t s = std::upper_bound(ipPrefix.begin(), ipPrefix.end(), o) - ipPrefix.begin() - 1;
  int64_t off = o - ipPrefix[s];
  uint32_t a = tag | (uint32_t)(s & 0xFFFF), k = (uint32_t)(off / 8);
  uint8_t r[8] = {uint8_t(a >> 24), uint8_t(a >> 16), uint8_t(a >> 8), uint8_t(a),
                  uint8_t(k >> 24), uint8_t(k >> 16), uint8_t(k >> 8), uint8_t(k)};
  return r[off % 8];
}

// The client's request timeout in seconds (the TMO environment variable, as run.sh passes it).
static int configuredTimeout()
{
  return getenv("TMO") ? atoi(getenv("TMO")) : 5;
}

static Config cfg()
{
  Config c;
  c.host = "127.0.0.1";
  c.port = g_port;
  c.username = "u";
  c.password = "p";
  c.timeoutSeconds = configuredTimeout();
  c.apiKey = "K1";
  return c;
}

// ---------------------------------------------------------------- live
// What Kodi's GetStreamTimes() poll reaches in the client (the times, with their throttled manifest refresh).
static bool poll_times(DispatcharrClient& cl)
{
  DispatcharrClient::LiveTimeshiftStreamTimes t;
  return cl.GetLiveTimeshiftStreamTimes(t);
}

static void live_play(DispatcharrClient& cl, int durMs, bool chaosSeekThread, const char* faultAtMs = nullptr)
{
  std::string err;
  long t = ms();
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  INFO("live open took %ld ms", ms() - t);
  std::atomic<bool> stop{false};
  LiveVerifier v;
  std::mutex vm;
  std::atomic<long> bytes{0}, reads{0}, neg{0}, zeros{0}, maxReadMs{0}, resyncs{0};
  std::thread reader(
      [&]
      {
        std::vector<uint8_t> buf(65536);
        std::mt19937 rng(1);
        int64_t pos = -1; // unknown until first seek
        pos = getenv("NOSEEK") ? 0 : cl.SeekLiveTimeshiftStream(0, SEEK_CUR);
        long lastSeek = ms();
        long pauseAt = getenv("PAUSE_AT") ? atol(getenv("PAUSE_AT")) : -1;
        long pauseMs = getenv("PAUSE_MS") ? atol(getenv("PAUSE_MS")) : 0;
        long startT = ms();
        bool noSeek = getenv("NOSEEK") != nullptr;
        while (!stop)
        {
          if (pauseAt >= 0 && ms() - startT >= pauseAt)
          {
            INFO("reader pausing %ld ms", pauseMs);
            sleep_ms(pauseMs);
            pauseAt = -1;
            INFO("reader resumes");
          }
          if (!chaosSeekThread && !noSeek && ms() - lastSeek > 1300)
          {
            lastSeek = ms();
            int kind = rng() % 4;
            int64_t np = -1;
            int64_t first = cl.LockedFirstAvailableLiveByteOffset();
            int64_t len = cl.GetLiveTimeshiftStreamLength();
            if (kind == 0)
              np = cl.SeekLiveTimeshiftStream(0, SEEK_END);
            else if (kind == 1)
              np = cl.SeekLiveTimeshiftStream(first, SEEK_SET);
            else if (kind == 2)
              np = cl.SeekLiveTimeshiftStream(-8 * (int64_t)(rng() % 20000), SEEK_CUR);
            else
              np = cl.SeekLiveTimeshiftStream(first + ((len - first) / 16) * 8, SEEK_SET);
            if (np >= 0)
              pos = np;
            if (np >= 0 && np % 8)
              FAIL("seek kind %d landed unaligned %lld", kind, (long long)np);
          }
          long r0 = ms();
          int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
          long dt = ms() - r0;
          if (dt > maxReadMs)
            maxReadMs = dt;
          reads++;
          if (n < 0)
          {
            neg++;
            if (!cl.IsLiveTimeshiftStreamOpen())
              break;
            sleep_ms(5);
            continue;
          }
          if (n == 0)
          {
            zeros++;
            if (getenv("STOP_ON_EOF"))
            {
              INFO("reader EOF");
              break;
            }
            sleep_ms(20);
            continue;
          }
          if (chaosSeekThread)
          {
            std::lock_guard<std::mutex> g(vm); /* position unknown under chaos: check alignment only */
            if (n % 8)
              FAIL("chaos unaligned n");
          }
          else
          {
            // the stream may have skipped forward inside Read (position behind the oldest segment)
            if (!v.firstRecordConsistent(buf.data(), n, pos) && be32(buf.data() + 4) == 0)
            {
              int64_t after = cl.SeekLiveTimeshiftStream(0, SEEK_CUR);
              INFO("resync: tracked %lld, stream at %lld after a %d-byte read", (long long)pos, (long long)after, n);
              pos = after - n;
              resyncs++;
            }
            v.check(buf.data(), n, pos, "live");
            pos += n;
          }
          bytes += n;
        }
      });
  std::thread poller(
      [&]
      {
        while (!stop)
        {
          cl.GetLiveTimeshiftStreamLength();
          DispatcharrClient::LiveTimeshiftStreamTimes t;
          if (cl.GetLiveTimeshiftStreamTimes(t) && (t.startTime == 0 || t.beginMs < 0 || t.beginMs > t.endMs))
            FAIL("stream times out of shape: start %lld, begin %lld ms, end %lld ms", (long long)t.startTime,
                 (long long)t.beginMs, (long long)t.endMs);
          sleep_ms(getenv("POLL_MS") ? atoi(getenv("POLL_MS")) : 30);
        }
      });
  std::thread chaos;
  if (chaosSeekThread)
    chaos = std::thread(
        [&]
        {
          std::mt19937 r(2);
          while (!stop)
          {
            cl.SeekLiveTimeshiftStream(8 * (int64_t)(r() % 4000) - 16000, SEEK_CUR);
            if (r() % 5 == 0)
              cl.SeekLiveTimeshiftStream(0, SEEK_END);
            sleep_ms(r() % 40);
          }
        });
  if (faultAtMs)
  {
    // "delay:k=v;delay:k=v"
    std::string spec = faultAtMs;
    long base = ms();
    size_t p = 0;
    while (p < spec.size())
    {
      size_t semi = spec.find(';', p);
      std::string item = spec.substr(p, semi == std::string::npos ? std::string::npos : semi - p);
      size_t colon = item.find(':');
      long at = atol(item.substr(0, colon).c_str());
      while (ms() - base < at)
        sleep_ms(10);
      INFO("fault %s", item.substr(colon + 1).c_str());
      ctl(item.substr(colon + 1));
      if (semi == std::string::npos)
        break;
      p = semi + 1;
    }
  }
  long until = ms() + durMs;
  while (ms() < until)
    sleep_ms(20);
  // Close racing the reader (Kodi closes from its own thread while the demuxer may be inside Read)
  long c0 = ms();
  stop = true;
  cl.CloseLiveTimeshiftStream();
  INFO("close took %ld ms", ms() - c0);
  reader.join();
  poller.join();
  if (chaos.joinable())
    chaos.join();
  INFO("live: resyncs=%ld reads=%ld bytes=%ld neg=%ld zeros=%ld records=%ld segs_seen=%zu maxRead=%ldms "
       "open_after_close=%d",
       (long)resyncs, (long)reads, (long)bytes, (long)neg, (long)zeros, v.records, v.base.size(), (long)maxReadMs,
       cl.IsLiveTimeshiftStreamOpen());
  if ((long)bytes == 0)
    FAIL("the live stream delivered no bytes");
}

static void live_tail_close(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  ctl("live_freeze=1");
  std::vector<uint8_t> buf(1 << 20);
  std::atomic<long> lastRet{-99}, retAt{0};
  std::thread reader(
      [&]
      {
        for (int i = 0; i < 200; i++)
        {
          int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
          if (n <= 0)
          {
            lastRet = n;
            retAt = ms();
            if (n < 0 || !cl.IsLiveTimeshiftStreamOpen())
              break;
          }
        }
      });
  sleep_ms(1500);
  long c0 = ms();
  cl.CloseLiveTimeshiftStream();
  long c1 = ms();
  reader.join();
  INFO("tail close: Close took %ld ms; reader's last ret=%ld at +%ld ms after close start", c1 - c0, (long)lastRet,
       (long)retAt - c0);
  ctl("live_freeze=0");
  // Close must not wait for a reader that is blocked at the tail (the stop request is bounded, the read ends with it).
  if (c1 - c0 > 8000)
    FAIL("Close took %ld ms with a reader blocked at the live tail", c1 - c0);
  if (cl.IsLiveTimeshiftStreamOpen())
    FAIL("the stream was still open after Close");
}

// A reader parked at the live tail has to hand control back to Kodi often: Kodi acts on a close request only between
// reads, so one read that blocks for the whole catch-up budget (4 to 6 s measured on three devices) delays every
// close and channel change by that long. The wait is therefore taken in slices; a slice that finds nothing returns -1,
// which Kodi's demuxer retries (a 0 would end playback), and 0 comes only once the whole budget has been used. The
// budget on a plugin that keeps answering is about 70 s (kLiveStallWaitBudgetMs: Dispatcharr switches a stalled channel
// to its next stream at about 58 s), so this freezes the live buffer for 20 s, times each read at the tail and requires
// no 0, then lets it grow again and requires the stream to resume. The end of the budget is live_tail_giveup (by
// hand, it runs 70 s) and the unit tests; an ffmpeg that exits ends the wait at once, live_tail_ended.
static void live_tail_bound(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  ctl("live_freeze=1");
  std::vector<uint8_t> buf(1 << 20);
  long maxTailReadMs = 0, tailWaitMs = 0, waitBeforeFirstZero = -1, minusOnes = 0, bytes = 0;
  bool sawZero = false;
  const long phaseStart = ms();
  // Phase 1: the buffer is frozen, so after the segments already there are consumed every read waits at the tail.
  while (ms() - phaseStart < 20000 && !sawZero)
  {
    const long t0 = ms();
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    const long took = ms() - t0;
    if (n > 0)
    {
      bytes += n;
      continue;
    }
    maxTailReadMs = std::max(maxTailReadMs, took);
    tailWaitMs += took;
    if (n < 0)
      minusOnes++;
    else
    {
      sawZero = true;
      waitBeforeFirstZero = tailWaitMs;
    }
  }
  INFO("tail bound: max read at the tail %ld ms, %ld retries (-1) before the first 0, waited %ld ms in all, "
       "bytes before the tail %ld",
       maxTailReadMs, minusOnes, waitBeforeFirstZero, bytes);
  if (sawZero)
    FAIL(
        "the stream gave up (0) after %ld ms at the tail; a quiet buffer on an answering plugin is waited on for about "
        "a minute (a silent stall that Dispatcharr heals by switching streams)",
        waitBeforeFirstZero);
  // A read hands the wait back after one slice (kLiveTailWaitSliceMs) plus at most one manifest refresh; before the
  // slicing it waited out the whole stall budget, many seconds. 2.5 slices, not 1.8: the old bound failed once by 22 ms
  // under ASan with sixteen scenarios sharing a CI runner (docs/CLOSED_ITEMS.md, "`live_tail_bound`'s 1,800 ms per-read
  // bound missed by 22 ms on a busy CI runner"). The count of -1 returns below checks the slicing on its own.
  const long kMaxTailReadMs = static_cast<long>(dispatcharr::kLiveTailWaitSliceMs * 5 / 2);
  if (maxTailReadMs > kMaxTailReadMs)
    FAIL("one read at the live tail blocked for %ld ms (bound %ld); Kodi cannot act on a close for that long",
         maxTailReadMs, kMaxTailReadMs);
  if (minusOnes < 10)
    FAIL("only %ld -1 returns in 20 s at the tail, so the wait was not handed back in slices", minusOnes);
  if (!cl.IsLiveTimeshiftStreamOpen())
    FAIL("the stream closed itself while waiting at the tail");

  // Phase 2: the buffer grows again; the same stream must deliver bytes again (a slice's -1 must never have ended it).
  ctl("live_freeze=0");
  long resumed = 0;
  const long phase2 = ms();
  while (ms() - phase2 < 20000 && resumed == 0)
  {
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n > 0)
      resumed += n;
  }
  INFO("tail bound: after the buffer grew again %ld bytes arrived within %ld ms", resumed, ms() - phase2);
  if (resumed == 0)
    FAIL("the stream did not resume once new segments arrived");
}

// The ffmpeg behind a stalled buffer exits (Dispatcharr gave up on the channel, or the buffer died): the plugin's
// manifest then says `ended`, and the wait must stop at once instead of running on to the stall budget (about 70 s).
// The buffer is frozen so the reader parks at the tail, `live_ended` is set after a few seconds, and the next read at
// the tail must return 0 within a couple of slices.
static void live_tail_ended(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  ctl("live_freeze=1");
  std::vector<uint8_t> buf(1 << 20);
  long tailStart = -1, endedSetAt = -1, zeroAt = -1;
  const long phaseStart = ms();
  while (ms() - phaseStart < 30000 && zeroAt < 0)
  {
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n > 0)
      continue;
    if (tailStart < 0)
      tailStart = ms();
    if (n == 0)
      zeroAt = ms();
    else if (endedSetAt < 0 && ms() - tailStart >= 3000)
    {
      ctl("live_ended=1");
      endedSetAt = ms();
    }
  }
  ctl("live_ended=0");
  ctl("live_freeze=0");
  INFO("tail ended: tail reached at +%ld ms, ended set at +%ld ms, first 0 at +%ld ms", tailStart - phaseStart,
       endedSetAt - phaseStart, zeroAt - phaseStart);
  if (tailStart < 0)
    FAIL("the reader never reached the live tail");
  else if (zeroAt < 0)
    FAIL("the wait did not end within 30 s of an ended buffer");
  else if (endedSetAt < 0)
    FAIL("the stream returned 0 (after %ld ms at the tail) before the buffer was marked ended", zeroAt - tailStart);
  else if (zeroAt - endedSetAt > 4000)
    FAIL("the wait ran %ld ms past the buffer being marked ended; it must stop at once", zeroAt - endedSetAt);
}

// Kodi probes a live stream by seeking to its end and reading at once (twice when it opens an HEVC channel on Kodi 21).
// The probe gets one try instead of the tail wait, and when it finds nothing it must answer -1: a 0 sets Kodi's end of
// file until the next seek, so the channel's first later stall ended playback (docs/CLOSED_ITEMS.md, "Server-side mode:
// an HEVC channel's opening seek probe leaves Kodi at end of file, so its first stall ends playback"). The unit test
// covers LiveTailGiveUpResult() alone; this drives the real read. The buffer is frozen, the reader parks at the tail,
// seeks to the end and reads at once (the probe), reads again at the same position (no longer a probe: the ordinary
// tail wait, -1 per slice), then the buffer grows again and the stream must deliver.
static void live_seek_probe(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  ctl("live_freeze=1");
  std::vector<uint8_t> buf(1 << 20);
  bool atTail = false;
  const long phaseStart = ms();
  while (ms() - phaseStart < 20000 && !atTail)
  {
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n == 0)
    {
      FAIL("the stream ended (0) on the way to a frozen tail");
      ctl("live_freeze=0");
      return;
    }
    atTail = n < 0;
  }
  if (!atTail)
  {
    FAIL("the reader never reached the live tail");
    ctl("live_freeze=0");
    return;
  }

  const int64_t end = cl.SeekLiveTimeshiftStream(0, SEEK_END);
  long t0 = ms();
  const int probe = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
  const long probeMs = ms() - t0;
  t0 = ms();
  const int again = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
  const long againMs = ms() - t0;
  INFO("seek probe: SEEK_END -> %lld, probe read %d in %ld ms, read again %d in %ld ms", (long long)end, probe, probeMs,
       again, againMs);
  if (end < 0)
    FAIL("SeekLiveTimeshiftStream(0, SEEK_END) failed (%lld)", (long long)end);
  if (probe == 0)
    FAIL("a seek probe that found nothing answered 0, which leaves Kodi at end of file until the next seek");
  else if (probe > 0)
    FAIL("the probe read %d bytes from a frozen buffer", probe);
  if (again == 0)
    FAIL("the read after the probe answered 0; at the same position it is the ordinary tail wait (-1 per slice)");
  if (!cl.IsLiveTimeshiftStreamOpen())
    FAIL("the stream closed itself after the probe");

  ctl("live_freeze=0");
  long resumed = 0;
  const long phase2 = ms();
  while (ms() - phase2 < 20000 && resumed == 0)
  {
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n == 0)
      break;
    if (n > 0)
      resumed += n;
  }
  INFO("seek probe: after the buffer grew again %ld bytes arrived within %ld ms", resumed, ms() - phase2);
  if (resumed == 0)
    FAIL("the stream did not resume once new segments arrived");
}

// Close sends the buffer's own access token with stop_buffer, so the plugin can leave alone a buffer that replaced this
// viewer's (docs/CLOSED_ITEMS.md, "a teardown that outlasts its grace period"). `token`: the fake's start_buffer token.
static void live_stop_token(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(1 << 16);
  cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
  cl.CloseLiveTimeshiftStream();
  const auto stop = nlohmann::json::parse(http("/__laststop"), nullptr, false);
  if (!stop.is_object())
    FAIL("no stop_buffer request seen: %s", stop.dump().c_str());
  else if (stop.value("access_token", "") != "tok1")
    FAIL("stop_buffer carried access_token %s, not the start_buffer token", stop.dump().c_str());
  else if (stop.value("viewer_id", "").empty())
    FAIL("stop_buffer carried no viewer_id: %s", stop.dump().c_str());
  else
    INFO("stop_buffer params %s", stop.dump().c_str());
  // start_buffer names the Kodi it runs in, so the plugin holds the picture after a stream switch only for a Kodi that
  // can use it (timeshift_buffer 0.8.18; docs/TIMESHIFT.md, "A stream switch that changes the video format (0.8.18)").
  const auto start = nlohmann::json::parse(http("/__laststart"), nullptr, false);
  if (!start.is_object() || !start.contains("kodi_version") || start["kodi_version"] != 22)
    FAIL("start_buffer did not carry the stub's Kodi version 22: %s", start.dump().c_str());
  // The segment reads name the same viewer, so the plugin's file server keeps that viewer listed while its heartbeat
  // calls fail (timeshift_buffer 0.8.17; docs/CLOSED_ITEMS.md, "a stop from the last listed viewer ends a buffer
  // another viewer is still reading").
  const auto seg = nlohmann::json::parse(http("/__lastsegviewer"), nullptr, false);
  const std::string segViewer =
      seg.is_object() && seg["viewer_id"].is_string() ? seg["viewer_id"].get<std::string>() : "";
  if (stop.is_object() && segViewer != stop.value("viewer_id", ""))
    FAIL("the segment read carried viewer_id '%s', not the stop_buffer one", segViewer.c_str());
}

static long action_count(const char* action)
{
  const auto stats = nlohmann::json::parse(http("/__stats"), nullptr, false);
  const std::string key = std::string("action ") + action;
  return stats.is_object() && stats.contains(key) ? stats[key].get<long>() : 0;
}

// A paused viewer whose buffer was reaped and replaced by another viewer's start (docs/CLOSED_ITEMS.md, "The live
// heartbeat carries no access token"): the heartbeat must carry the buffer's start token, and once the polls a pause
// still sends (GetStreamTimes()) are answered fatal, the resume must end the stream at once, with one notice, without
// sending the overdue heartbeat that registered the viewer on the replacement. The fake stops answering fatal before
// the resume, so only the addon's own fatal mark can end it. With the manifest route no heartbeat action is sent at all
// (the route's polls refresh the viewer). The route itself answers 403 to a replaced buffer's token, as the real file
// server does, so the fatal answer comes from the get_live_manifest action the addon falls back to.
static void live_paused_replaced(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(1 << 16);
  if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read delivered nothing");
  // With the manifest route (manifest_route=1, named by start_buffer's answer) the polls refresh the viewer on the file
  // server from the cold start on, so no heartbeat action is owed; without it the first read sends one.
  const auto stats = nlohmann::json::parse(http("/__stats"), nullptr, false);
  const bool viaRoute = stats.is_object() && stats.contains("GET /tsbuf/manifest");
  const auto heartbeat = nlohmann::json::parse(http("/__lastheartbeat"), nullptr, false);
  if (viaRoute)
  {
    if (action_count("heartbeat") != 0)
      FAIL("%ld heartbeat action(s) were sent while the route refreshed the viewer", action_count("heartbeat"));
  }
  else if (!heartbeat.is_object())
    FAIL("no heartbeat seen after the first read: %s", heartbeat.dump().c_str());
  else if (heartbeat.value("access_token", "") != "tok1")
    FAIL("the heartbeat carried access_token %s, not the start_buffer token", heartbeat.dump().c_str());

  // Paused: no reads, only the polls, past the 10 s heartbeat interval so the resume's first read would send one.
  ctl("live_gone=1");
  const long start = ms();
  while (ms() - start < 10500)
  {
    cl.GetLiveTimeshiftStreamLength();
    poll_times(cl);
    sleep_ms(250);
  }
  ctl("live_gone=0");
  const long heartbeatsBefore = action_count("heartbeat");
  const long notifiesBefore = g_notifyCount;
  const long t0 = ms();
  const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
  const long took = ms() - t0;
  const long heartbeatsSent = action_count("heartbeat") - heartbeatsBefore;
  const long notified = g_notifyCount - notifiesBefore;
  INFO("paused_replaced: resume read answered %d in %ld ms, %ld heartbeat(s), %ld notice(s)", n, took, heartbeatsSent,
       notified);
  if (n != 0)
    FAIL("the resume read answered %d, not 0: the fatal answers to the polls were ignored", n);
  if (heartbeatsSent != 0)
    FAIL("the resume sent %ld heartbeat(s) after the buffer was reported replaced", heartbeatsSent);
  if (notified != 1)
    FAIL("the viewer was told %ld time(s), not once", notified);
  if (took > 1000)
    FAIL("the resume read took %ld ms to end the stream", took);
  cl.CloseLiveTimeshiftStream();
}

static long stat_count(const char* key)
{
  const auto stats = nlohmann::json::parse(http("/__stats"), nullptr, false);
  return stats.is_object() && stats.contains(key) ? stats[key].get<long>() : 0;
}

// A paused viewer while Dispatcharr's task pool is busy (Dispatcharr 0.34 runs plugin actions as Celery tasks beside
// its own guide work; docs/CLOSED_ITEMS.md, "A paused viewer's timeshift buffer can be ended while Dispatcharr's task
// pool is busy"). The fake holds every API answer for 18 s, as a full queue does, while its file server answers at
// once, and ends the buffer after 14 s with no sign of interest, as the plugin's reaper does after its idle timeout.
// The pause's polls and heartbeats only land late, so the buffer survives only if the addon's keep-alive reaches the
// file server, naming this viewer (or, with the manifest route, its polls do); the resume then plays on.
static void live_paused_queue_stall(DispatcharrClient& cl)
{
  ctl("window=400"); // the paused position must still be on disk after the pause
  ctl("idle_reap_ms=14000");
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(1 << 16);
  if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read delivered nothing");

  ctl("api_delay_ms=18000");
  const long start = ms();
  while (ms() - start < 22000)
  {
    cl.GetLiveTimeshiftStreamLength();
    poll_times(cl);
    sleep_ms(250);
  }
  ctl("api_delay_ms=0");
  // With a plugin that names its manifest route (CTL="manifest_route=1") the pause's polls go to the file server and
  // are its sign of interest, so no HEAD is due; either kind of request must name the viewer.
  const long keepAlives = stat_count("HEAD /tsbuf/playlist") + stat_count("GET /tsbuf/manifest");
  const auto viewerOf = [](const char* path)
  {
    const auto j = nlohmann::json::parse(http(path), nullptr, false);
    return j.is_object() && j["viewer_id"].is_string() ? j["viewer_id"].get<std::string>() : std::string();
  };
  std::string viewer = viewerOf("/__lastkeepaliveviewer");
  if (viewer.empty())
    viewer = viewerOf("/__lastrouteviewer");
  const long t0 = ms();
  int n = -1;
  while (n < 0 && ms() - t0 < 10000)
    n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
  const long reaped = stat_count("tsbuf reaped");
  INFO("paused_queue_stall: %ld keep-alive(s), viewer '%s', reaped %ld, resume read answered %d in %ld ms", keepAlives,
       viewer.c_str(), reaped, n, ms() - t0);
  if (keepAlives < 1)
    FAIL("no keep-alive reached the file server in a 22 s pause");
  if (viewer.empty())
    FAIL("the keep-alive did not name the viewer");
  if (reaped != 0)
    FAIL("the buffer was reaped during the pause");
  if (n <= 0)
    FAIL("the resume read answered %d, not data", n);
  cl.CloseLiveTimeshiftStream();
}

// The same busy task pool under a viewer waiting at the live edge: every forced refresh of the tail wait times out,
// which used to read as an outage and end the wait on its short budget with a 0 (Kodi then ends playback at the next
// stall) while the buffer was alive (docs/CLOSED_ITEMS.md, "A paused viewer's timeshift buffer can be ended while
// Dispatcharr's task pool is busy"). The file server's answer must make it a stall: no 0 in 25 s of held API answers,
// nothing reaped, and the stream reads on once the answers flow again.
static void live_edge_queue_stall(DispatcharrClient& cl)
{
  ctl("window=400");
  ctl("idle_reap_ms=14000");
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(1 << 16);
  // Read up to the live edge: the fake adds a segment every 300 ms, so a reader there gets each one as it comes.
  int n = 0;
  const long s0 = ms();
  while (ms() - s0 < 5000)
    n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());

  ctl("api_delay_ms=18000");
  int zeros = 0;
  long firstZero = -1;
  const long t0 = ms();
  while (ms() - t0 < 25000)
  {
    n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n == 0)
    {
      if (zeros++ == 0)
        firstZero = ms() - t0;
      sleep_ms(200);
    }
  }
  ctl("api_delay_ms=0");
  long data = 0;
  const long r0 = ms();
  while (data == 0 && ms() - r0 < 15000)
  {
    n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n > 0)
      data += n;
  }
  const long reaped = stat_count("tsbuf reaped");
  INFO("edge_queue_stall: %d zero(s) (first at %ld ms), %ld keep-alive(s), reaped %ld, %ld bytes after the stall",
       zeros, firstZero, stat_count("HEAD /tsbuf/playlist"), reaped, data);
  if (zeros != 0)
    FAIL("the tail wait answered 0 %d time(s), the first %ld ms into the stall: Kodi would end playback", zeros,
         firstZero);
  if (reaped != 0)
    FAIL("the buffer was reaped during the stall");
  if (data == 0)
    FAIL("no data was read once the API answered again");
  cl.CloseLiveTimeshiftStream();
}

// A buffer the server has given up on (the plugin answers `fatal`) must end the stream: Kodi ends a PVR channel only
// on a 0, and treats -1 as a read to try again, so a fatal stream that answered -1 left the player buffering with no
// message until someone stopped it (seen live on Kodi 22.0 RC1, docs/CLOSED_ITEMS.md). `tail`: the reader is waiting
// at the live edge when the manifest turns fatal. `behind`: the reader is behind the edge, its next segment answers
// 403 and the manifest says the buffer is gone, as when the server reaps a buffer during a long pause (live_gone: the
// manifest route answers 403 too and only the action says fatal; at the tail ffmpeg died, and the route says so
// itself). Either way the read must answer 0 within a few seconds, every later read must answer 0 at once, and the
// viewer is told once.
static void live_fatal_ends(DispatcharrClient& cl, const std::string& where)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  const long notifiesBefore = g_notifyCount;
  std::vector<uint8_t> buf(1 << 20);
  long fatalAt = -1;
  if (where == "tail")
  {
    ctl("live_freeze=1");
    const long start = ms();
    while (ms() - start < 30000)
    {
      if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) < 0)
        break; // parked at the tail
    }
    ctl("live_fatal=1");
  }
  else
    ctl("live_gone=1");
  fatalAt = ms();
  int n = 1;
  long zeroAt = -1;
  while (ms() - fatalAt < 30000)
  {
    n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n == 0)
    {
      zeroAt = ms();
      break;
    }
  }
  int later = 0;
  long laterMs = 0;
  for (int i = 0; i < 5 && zeroAt >= 0; ++i)
  {
    const long t0 = ms();
    later = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    laterMs = std::max(laterMs, ms() - t0);
    if (later != 0)
      break;
  }
  ctl("live_fatal=0");
  ctl("live_gone=0");
  ctl("live_freeze=0");
  const long notified = g_notifyCount - notifiesBefore;
  std::string message;
  {
    std::lock_guard<std::mutex> lock(g_notifyMutex);
    message = g_lastNotify;
  }
  INFO("fatal (%s): first 0 after %ld ms, later reads %d (slowest %ld ms), %ld notification(s): %s", where.c_str(),
       zeroAt < 0 ? -1 : zeroAt - fatalAt, later, laterMs, notified, message.c_str());
  if (zeroAt < 0)
    FAIL("a fatal stream was not ended within 30 s (last read answered %d)", n);
  else if (zeroAt - fatalAt > 5000)
    FAIL("a fatal stream took %ld ms to end", zeroAt - fatalAt);
  if (zeroAt >= 0 && later != 0)
    FAIL("a read after the stream ended answered %d, not 0", later);
  if (laterMs > 200)
    FAIL("a read after the stream ended took %ld ms", laterMs);
  if (notified != 1)
    FAIL("the viewer was told %ld times, expected once", notified);
  else if (message.find("timeshift buffer") == std::string::npos)
    FAIL("the notification did not say the timeshift buffer is gone: %s", message.c_str());
  cl.CloseLiveTimeshiftStream();
}

static long fake_stat(const char* key)
{
  const auto stats = nlohmann::json::parse(http("/__stats"), nullptr, false);
  return stats.is_object() && stats.contains(key) ? stats[key].get<long>() : 0;
}

// A server that rotates refresh tokens and blacklists the old one (SimpleJWT's ROTATE_REFRESH_TOKENS with
// BLACKLIST_AFTER_ROTATION; Dispatcharr 0.33.0 ships rotation off): every refresh must send the token the last one
// handed out. Keeping only the access token made every second refresh a 401 and a full password login, feeding the
// login rate limit.
static void auth_refresh_rotated(DispatcharrClient& cl)
{
  ctl("rotate_refresh=1");
  std::string err;
  if (!cl.EnsureAuthenticated(err))
  {
    FAIL("first authentication: %s", err.c_str());
    return;
  }
  const long loginsBefore = fake_stat("POST /api/accounts/token/");
  const long refreshesBefore = fake_stat("POST /api/accounts/token/refresh/");
  for (int i = 0; i < 4; i++)
  {
    cl.InvalidateAccessToken();
    if (!cl.EnsureAuthenticated(err))
      FAIL("authentication %d after the token lapsed: %s", i + 1, err.c_str());
  }
  const long logins = fake_stat("POST /api/accounts/token/") - loginsBefore;
  const long refreshes = fake_stat("POST /api/accounts/token/refresh/") - refreshesBefore;
  const long rejected = fake_stat("refresh rejected");
  INFO("four lapses: %ld refreshes, %ld rejected, %ld logins", refreshes, rejected, logins);
  if (rejected != 0 || logins != 0)
    FAIL("a rotated refresh token was not kept: %ld refreshes rejected, %ld password logins", rejected, logins);
  if (refreshes != 4)
    FAIL("expected four refreshes, saw %ld", refreshes);
}

// Two request-layer answers to a failure (docs/CLOSED_ITEMS.md, "GetChannelGroups() falls back to a route that does not
// exist" and "A 401 whose re-authentication fails is reported to the caller as a 401"). Phase 1: a failing groups
// request must not be retried on /api/channels/channel-groups/, which is the web app, not an API. Phase 2: a request
// answered 401 whose re-authentication then fails (refresh 503, login 503) was never retried, so it must report -1,
// not the first attempt's 401 that a caller could read as a lasting refusal.
static void auth_reauth_failed(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.EnsureAuthenticated(err))
  {
    FAIL("first authentication: %s", err.c_str());
    return;
  }
  ctl("groups_status=500");
  std::vector<ChannelGroup> groups;
  if (cl.GetChannelGroups(groups, err))
    FAIL("GetChannelGroups succeeded against a 500");
  const long fallbackRequests = fake_stat("GET /api/channels/channel-groups/");
  INFO("groups 500: %s; %ld requests to the old fallback route", err.c_str(), fallbackRequests);
  if (fallbackRequests != 0)
    FAIL("a failed groups request was retried on the route that is not an API (%ld requests)", fallbackRequests);
  if (err.find("parse") != std::string::npos)
    FAIL("the groups error carries a JSON parse failure: %s", err.c_str());

  // The token refused everywhere, as a revocation is (refuse_token): bearer_401 refuses it on one path only, so the
  // probe a 5xx refresh now makes (ClassifyRefreshTokenFailure()) would find it accepted elsewhere.
  ctl("refuse_token=A");
  ctl("refresh_status=503");
  ctl("login_status=503");
  Recording rec;
  long status = 0;
  if (cl.GetRecordingById(5, rec, err, &status))
  {
    FAIL("GetRecordingById succeeded against a 401 whose re-authentication failed");
    return;
  }
  INFO("401 then a failed re-authentication: status %ld (%s)", status, err.c_str());
  if (fake_stat("401 GET /api/channels/recordings/5/") != 1)
    FAIL("expected exactly one 401 on the lookup, saw %ld", fake_stat("401 GET /api/channels/recordings/5/"));
  if (status != -1)
    FAIL("the lookup reported HTTP %ld, expected -1 (never retried)", status);
}

// Dispatcharr 0.34.1 refuses a deleted user's access token with 401 and answers its refresh with an HTML 500. The addon
// took the 500 for an outage and kept refreshing the dead token, so an account deleted and recreated under the same
// name never logged in again (docs/CLOSED_ITEMS.md, "A token refresh answered with 500 for a deleted account is retried
// as an outage, so a recreated account is never logged in again"). Right after a refused token, a 500 refresh now falls
// back to one login, whose new token the retried request carries.
static void auth_refresh_500(DispatcharrClient& cl, const char* mode)
{
  // mode: none, the token refused on the request itself (a 401, then the refresh); "lapsed", the token's expiry hint
  // gone before the request (Kodi idle a few minutes, or a wake: InvalidateAccessToken()), so the pre-flight check
  // refreshes first and no 401 is ever seen; "outage", the refresh 500 and a probe that gets 503 too, a server that
  // really fails; "works", the refresh 500 while the held token is still taken; "expired", the token refused and the
  // login 500 too (a database down behind an answering web app, the held token only expired): at most one login.
  const std::string m = mode ? mode : "";
  std::string err;
  if (!cl.EnsureAuthenticated(err))
  {
    FAIL("first authentication: %s", err.c_str());
    return;
  }
  const long logins = fake_stat("POST /api/accounts/token/");
  if (m == "outage")
    ctl("refresh_status=500&me_status=503&login_access=A2");
  else if (m == "works")
    ctl("refresh_status=500&login_access=A2");
  else if (m == "expired")
    ctl("refuse_token=A&refresh_status=500&login_status=500");
  else
    ctl("refuse_token=A&refresh_status=500&login_access=A2");
  if (m == "lapsed" || m == "outage" || m == "works" || m == "expired")
    cl.InvalidateAccessToken();
  Recording rec;
  long status = 0;
  const bool ok = cl.GetRecordingById(5, rec, err, &status);
  INFO("%s: ok=%d status %ld, %ld more login(s), %ld refresh(es), %ld probe(s) of users/me",
       m.empty() ? "refused" : m.c_str(), ok, status, fake_stat("POST /api/accounts/token/") - logins,
       fake_stat("POST /api/accounts/token/refresh/"), fake_stat("GET /api/accounts/users/me/"));
  if (m == "works")
  {
    if (!ok)
      FAIL("the request failed although the server still takes the held token: %s", err.c_str());
    if (fake_stat("POST /api/accounts/token/") != logins)
      FAIL("logged in although the held token works");
    return;
  }
  if (m == "expired")
  {
    // Two more cycles, each past the 30 s transient cooldown.
    for (int k = 0; k < 2; ++k)
    {
      sleep_ms(31000);
      cl.GetRecordingById(5, rec, err, &status);
    }
    const long more = fake_stat("POST /api/accounts/token/") - logins;
    INFO("expired, three cycles: %ld login(s), %ld refresh(es), %ld probe(s)", more,
         fake_stat("POST /api/accounts/token/refresh/"), fake_stat("GET /api/accounts/users/me/"));
    if (more != 1)
      FAIL("%ld logins in three cycles of a refused, expired token with logins failing: at most one per interval",
           more);
    return;
  }
  if (m == "outage")
  {
    if (ok)
      FAIL("the request succeeded through a failing server");
    if (fake_stat("POST /api/accounts/token/") != logins)
      FAIL("a refresh 500 with the server failing the probe too logged in (%ld logins)",
           fake_stat("POST /api/accounts/token/") - logins);
    return;
  }
  if (!ok)
    FAIL("the request failed after the refresh's 500 (%s): it should have logged in again", err.c_str());
  if (fake_stat("POST /api/accounts/token/") - logins != 1)
    FAIL("expected exactly one login after the refused token, saw %ld",
         fake_stat("POST /api/accounts/token/") - logins);
  // The next request carries the new token: no further refusal, refresh or login.
  const long refusals = fake_stat("401 GET /api/channels/recordings/5/");
  if (!cl.GetRecordingById(5, rec, err, &status))
    FAIL("the next request failed: %s", err.c_str());
  if (fake_stat("401 GET /api/channels/recordings/5/") != refusals ||
      fake_stat("POST /api/accounts/token/") - logins != 1)
    FAIL("the next request was refused again or logged in again");
}

// A segment the rolling buffer let go of after the manifest the read went by answers 404. That read used to answer 0,
// which sets Kodi's end of file while the buffer is alive (docs/CLOSED_ITEMS.md, "A recycled live segment answered 0,
// so playback ended at the next stall"). Phase 1 shrinks the fake's window under the reader, so its next segment is
// gone from disk and from the manifest: no read may answer 0, and the reader must move on to the oldest segment left.
// Phase 2 answers 404 for every segment while the manifest still lists them: the reads must not answer 0 at once (nor
// loop), and the stream must end through the bounded give-up, with the viewer told once.
static void live_segment_recycled(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(65536);
  if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read delivered nothing");

  // Nothing refreshes the manifest while the reader is idle here, so the fake moves on while the stream still lists the
  // segments it opened with; the shrink then takes the reader's next one off disk.
  sleep_ms(1500);
  const long recycledBefore = fake_stat("tsbuf recycled 404");
  ctl("window=1");
  long zeros = 0, bytes = 0;
  const long phase1 = ms();
  while (ms() - phase1 < 5000)
  {
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n == 0)
      zeros++;
    else if (n > 0)
      bytes += n;
  }
  const long recycled = fake_stat("tsbuf recycled 404") - recycledBefore;
  INFO("recycled: %ld segment 404(s), %ld bytes and %ld zero read(s) in 5 s", recycled, bytes, zeros);
  if (recycled == 0)
    FAIL("the reader never asked for a recycled segment: the scenario did not exercise the 404");
  if (zeros != 0)
    FAIL("%ld read(s) answered 0 after a recycled segment, which ends playback in Kodi", zeros);
  if (bytes == 0)
    FAIL("the stream delivered nothing after the recycled segment");

  ctl("window=12");
  const long notifiesBefore = g_notifyCount;
  const long segGetsBefore = fake_stat("GET /tsbuf/seg");
  ctl("seg_status=404");
  const long phase2 = ms();
  long firstZeroAt = -1, endedAt = -1;
  while (ms() - phase2 < 60000 && endedAt < 0)
  {
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n == 0 && firstZeroAt < 0)
      firstZeroAt = ms() - phase2;
    if (g_notifyCount != notifiesBefore)
      endedAt = ms() - phase2;
    if (n == 0)
      sleep_ms(5); // as Kodi calls again about 5 ms after a 0 (measured live)
  }
  ctl("seg_status=0");
  const long segGets = fake_stat("GET /tsbuf/seg") - segGetsBefore;
  std::string message;
  {
    std::lock_guard<std::mutex> lock(g_notifyMutex);
    message = g_lastNotify;
  }
  INFO("404 on listed segments: first 0 after %ld ms, notified after %ld ms, %ld segment GET(s): %s", firstZeroAt,
       endedAt, segGets, message.c_str());
  if (firstZeroAt >= 0 && firstZeroAt < 20000)
    FAIL("a read answered 0 after %ld ms of 404s, before the retry budget", firstZeroAt);
  if (endedAt < 0)
    FAIL("404s on every segment never ended the stream within 60 s");
  else if (message.find("timeshift buffer") == std::string::npos)
    FAIL("the notification did not say the timeshift buffer is gone: %s", message.c_str());
  if (segGets > 40)
    FAIL("%ld segment requests in the 404 phase: the retry is not bounded", segGets);
  if (g_notifyCount - notifiesBefore > 1)
    FAIL("the viewer was told %ld times, expected once", (long)(g_notifyCount - notifiesBefore));
  cl.CloseLiveTimeshiftStream();
}

// A read whose position falls in a gap no segment covers used to answer 0, which sets Kodi's end of file while the
// buffer is alive (docs/CLOSED_ITEMS.md, "A live read that lands in a gap answers 0 while the buffer is alive"). The
// way in is a manifest refresh on another thread, pruning the segment being read, while the read has its state lock
// released: here the fake holds the read's heartbeat for 1.8 s while a poller calls GetStreamTimes()'s path, the
// second-thread build that reproduced it live. After 10.5 s idle the reader's segment is far behind the fake's window,
// so that refresh prunes it. No read may answer 0, the gap must really have been hit, and the stream must move on.
static void live_read_gap(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(65536);
  if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read delivered nothing");
  {
    std::lock_guard<std::mutex> lock(g_logWatchMutex);
    g_logWatch = " is a gap ";
  }
  // Past the 10 s heartbeat interval, so the next read sends one; nothing refreshes the manifest meanwhile.
  sleep_ms(10500);
  ctl("heartbeat_delay_ms=1800");
  std::atomic<bool> stop{false};
  std::thread poller(
      [&]
      {
        while (!stop)
        {
          poll_times(cl);
          sleep_ms(100);
        }
      });
  long zeros = 0, bytes = 0, badTag = 0;
  const long start = ms();
  while (ms() - start < 6000)
  {
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n == 0)
    {
      zeros++;
      sleep_ms(5); // as Kodi calls again about 5 ms after a 0 (measured live)
    }
    else if (n > 0)
    {
      bytes += n;
      if (n >= 8 && (be32(buf.data()) >> 16) != 0x5E00)
        badTag++;
    }
  }
  stop = true;
  poller.join();
  ctl("heartbeat_delay_ms=0");
  const long gaps = g_logWatchCount;
  {
    std::lock_guard<std::mutex> lock(g_logWatchMutex);
    g_logWatch.clear();
  }
  INFO("gap: %ld gap read(s), %ld bytes and %ld zero read(s) in 6 s", gaps, bytes, zeros);
  if (gaps == 0)
    FAIL("no read landed in a gap: the scenario did not exercise it");
  if (zeros != 0)
    FAIL("%ld read(s) answered 0 after a gap, which ends playback in Kodi", zeros);
  if (bytes == 0)
    FAIL("the stream delivered nothing after the gap");
  if (badTag != 0)
    FAIL("%ld read(s) after the gap did not start on segment data", badTag);
  if (g_notifyCount != 0)
    FAIL("the viewer was told the stream ended (%ld notification(s))", (long)g_notifyCount);
  cl.CloseLiveTimeshiftStream();
}

// A run of failed segment fetches used to be retried inside one read for up to 25 s, and Kodi closes a player only
// between reads, on its main thread, so a Stop held Kodi's whole interface until that read returned (18.6 s, measured
// 2026-10-29; docs/CLOSED_ITEMS.md, "A Stop during a run of failed live segment fetches holds Kodi's interface for up
// to 25 s"). Every segment answers 503 for 12 s: no read may block for more than the longest retry delay and a slice,
// none may answer 0 (that sets Kodi's end of file), the reads must be handed back as -1, and once the segments answer
// again the same stream must deliver bytes. The give-up at the end of a longer run is live_segment_recycled's phase 2.
static void live_outage_handback(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(65536);
  if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read delivered nothing");

  const long segGetsBefore = fake_stat("GET /tsbuf/seg");
  ctl("seg_status=503");
  long maxReadMs = 0, minusOnes = 0, zeros = 0;
  const long phase1 = ms();
  while (ms() - phase1 < 12000)
  {
    const long t0 = ms();
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    maxReadMs = std::max(maxReadMs, ms() - t0);
    if (n < 0)
      minusOnes++;
    else if (n == 0)
      zeros++;
    if (n <= 0)
      sleep_ms(5);
  }
  ctl("seg_status=0");
  const long segGets = fake_stat("GET /tsbuf/seg") - segGetsBefore;
  INFO("outage hand-back: longest read %ld ms, %ld read(s) handed back (-1), %ld zero read(s), %ld segment GET(s) in "
       "12 s",
       maxReadMs, minusOnes, zeros, segGets);
  if (maxReadMs > 2600)
    FAIL("one read blocked for %ld ms during the failures; Kodi cannot act on a Stop for that long", maxReadMs);
  if (zeros != 0)
    FAIL("%ld read(s) answered 0 during a 12 s run of failures, which ends playback in Kodi", zeros);
  if (minusOnes < 4)
    FAIL("only %ld read(s) handed back in 12 s, so the retries were not cut into slices", minusOnes);
  if (segGets > 15)
    FAIL("%ld segment requests in 12 s: the retry delay is not taken before a read is handed back", segGets);

  long resumed = 0;
  const long phase2 = ms();
  while (ms() - phase2 < 10000 && resumed == 0)
  {
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n > 0)
      resumed += n;
    else
      sleep_ms(5);
  }
  INFO("outage hand-back: %ld bytes within %ld ms of the segments answering again", resumed, ms() - phase2);
  if (resumed == 0)
    FAIL("the stream did not resume once the segments answered again");
  if (!cl.IsLiveTimeshiftStreamOpen())
    FAIL("the stream closed itself during a 12 s run of failures");
  cl.CloseLiveTimeshiftStream();
}

// Which notice ends a live stream whose file server fails its probe at the give-up. The probe cannot tell an
// unpublished port from a server that is down, and in a whole-server outage the port wording sent the viewer to their
// configuration (docs/CLOSED_ITEMS.md, "A whole-server outage ends live playback with a notice that blames the file
// server's port"). Phase 1 takes the whole server away (all_down): the stream must end with one notice that says the
// server is out of reach and does not name the port, and again with the access token lapsing as it starts. Phase 2
// moves only the file server (the manifest names a port nothing listens on) while the API answers: the notice must
// still name the port.
static bool live_read_until_notice(DispatcharrClient& cl, long limitMs, long& endedAt, std::string& message)
{
  std::vector<uint8_t> buf(65536);
  const long notifiesBefore = g_notifyCount;
  const long t0 = ms();
  endedAt = -1;
  while (ms() - t0 < limitMs && endedAt < 0)
  {
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (g_notifyCount != notifiesBefore)
      endedAt = ms() - t0;
    if (n <= 0)
      sleep_ms(5);
  }
  {
    std::lock_guard<std::mutex> lock(g_notifyMutex);
    message = g_lastNotify;
  }
  if (g_notifyCount - notifiesBefore > 1)
    FAIL("the viewer was told %ld times, expected once", (long)(g_notifyCount - notifiesBefore));
  return endedAt >= 0;
}

static void live_lost_notice(DispatcharrClient& cl)
{
  std::string err, message;
  long endedAt = -1;
  std::vector<uint8_t> buf(65536);
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read delivered nothing");
  ctl("all_down=1");
  const bool ended = live_read_until_notice(cl, 60000, endedAt, message);
  ctl("all_down=0");
  INFO("whole server down: notified after %ld ms: %s", endedAt, message.c_str());
  if (!ended)
    FAIL("a whole-server outage never ended the stream within 60 s");
  else if (message.find("Dispatcharr server") == std::string::npos || message.find("port") != std::string::npos)
    FAIL("a whole-server outage was not reported as the server being out of reach: %s", message.c_str());
  cl.CloseLiveTimeshiftStream();

  // The same outage with the access token lapsing as it starts, as a long one does (the token lasts 4 minutes): the
  // give-up's refresh fails in its token refresh, or is turned away by the cooldown that failure armed, before any
  // manifest request goes out. Measured live on Kodi 21.3 with both ports hanging: the port wording.
  err.clear();
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("reopen: %s", err.c_str());
    return;
  }
  if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read after the reopen delivered nothing");
  ctl("all_down=1");
  cl.InvalidateAccessToken();
  const bool endedLapsed = live_read_until_notice(cl, 60000, endedAt, message);
  ctl("all_down=0");
  INFO("whole server down, token lapsed: notified after %ld ms: %s", endedAt, message.c_str());
  if (!endedLapsed)
    FAIL("a whole-server outage with the token lapsed never ended the stream within 60 s");
  else if (message.find("Dispatcharr server") == std::string::npos || message.find("port") != std::string::npos)
    FAIL("a whole-server outage with the token lapsed was not reported as the server being out of reach: %s",
         message.c_str());
  cl.CloseLiveTimeshiftStream();

  err.clear();
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("reopen: %s", err.c_str());
    return;
  }
  if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read after the reopen delivered nothing");
  ctl("fs_port=1"); // the next manifest names a port nothing listens on; the API keeps answering
  const bool ended2 = live_read_until_notice(cl, 60000, endedAt, message);
  ctl("fs_port=0");
  INFO("file server moved: notified after %ld ms: %s", endedAt, message.c_str());
  if (!ended2)
    FAIL("an unreachable file server never ended the stream within 60 s");
  else if (message.find("port 1") == std::string::npos)
    FAIL("an unreachable file server with the API answering did not name the port: %s", message.c_str());
  cl.CloseLiveTimeshiftStream();
}

// The end of the stall budget itself, by hand because it runs about 70 s: a quiet buffer on an answering plugin is
// waited on, returning -1 slices, until about kLiveStallWaitBudgetMs of waiting has gone by, then the read returns 0.
static void live_tail_giveup(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  ctl("live_freeze=1");
  std::vector<uint8_t> buf(1 << 20);
  long tailStart = -1, zeroAt = -1;
  const long phaseStart = ms();
  while (ms() - phaseStart < 120000 && zeroAt < 0)
  {
    const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
    if (n > 0)
      continue;
    if (tailStart < 0)
      tailStart = ms();
    if (n == 0)
      zeroAt = ms();
  }
  ctl("live_freeze=0");
  const long waited = zeroAt - tailStart;
  INFO("tail give-up: waited %ld ms at the tail before the first 0", waited);
  if (tailStart < 0 || zeroAt < 0)
    FAIL("no 0 within 120 s: the stall budget never ended");
  else if (waited < 60000 || waited > 90000)
    FAIL("gave up after %ld ms at the tail; the stall budget is about 70000 ms", waited);
}

// ---------------------------------------------------------------- completed recording
static void rec_play(DispatcharrClient& cl, const char* faults)
{
  std::string err;
  int64_t sid = 0;
  if (!cl.OpenRecordingStream(5, sid, err))
  {
    FAIL("rec open: %s", err.c_str());
    return;
  }
  int64_t len = cl.GetRecordedStreamLength(sid);
  if (len != REC_SIZE)
    FAIL("rec length %lld", (long long)len);
  std::atomic<bool> stop{false};
  std::thread poller(
      [&]
      {
        while (!stop)
        {
          cl.GetRecordedStreamLength(sid);
          sleep_ms(10);
        }
      });
  std::thread faulter;
  if (faults)
    faulter = std::thread(
        [&]
        {
          std::string s = faults;
          size_t c = s.find(':');
          size_t c2 = s.find('|');
          std::string first = s.substr(c + 1, c2 == std::string::npos ? std::string::npos : c2 - c - 1);
          sleep_ms(atoi(s.substr(0, c).c_str()));
          INFO("fault %s", first.c_str());
          ctl(first);
          if (c2 != std::string::npos)
          {
            sleep_ms(3000);
            ctl(s.substr(c2 + 1));
            INFO("fault %s", s.substr(c2 + 1).c_str());
          }
        });
  std::vector<uint8_t> buf(131072 + 3);
  std::mt19937 rng(3);
  int64_t pos = 0;
  long n_reads = 0, bad = 0, neg = 0;
  int64_t got = 0;
  for (int iter = 0; iter < 400; iter++)
  {
    if (iter % 25 == 24)
    {
      int64_t t = rng() % REC_SIZE;
      int64_t np = cl.SeekRecordedStream(sid, t, SEEK_SET);
      if (np != t)
        FAIL("seek to %lld got %lld", (long long)t, (long long)np);
      pos = np;
    }
    if (iter % 37 == 36)
    {
      int64_t np = cl.SeekRecordedStream(sid, -7, SEEK_END);
      pos = np;
    }
    unsigned want = 1 + rng() % buf.size();
    long r0 = ms();
    int n = cl.ReadRecordedStream(sid, buf.data(), want);
    long dt = ms() - r0;
    if (dt > 1500)
      INFO("rec read took %ld ms -> %d", dt, n);
    n_reads++;
    if (n < 0)
    {
      neg++;
      continue;
    }
    if (n == 0)
    {
      if (pos < REC_SIZE && !faults)
        FAIL("rec EOF at %lld", (long long)pos);
      pos = cl.SeekRecordedStream(sid, 0, SEEK_SET);
      continue;
    }
    for (int i = 0; i < n; i++)
      if (buf[i] != rec_byte(pos + i))
      {
        bad++;
        FAIL("rec byte mismatch at %lld", (long long)(pos + i));
        break;
      }
    pos += n;
    got += n;
  }
  stop = true;
  poller.join();
  if (faulter.joinable())
    faulter.join();
  cl.CloseRecordedStream(sid);
  expect_all_closed(cl);
  INFO("rec: reads=%ld bytes=%lld neg=%ld bad=%ld", n_reads, (long long)got, neg, bad);
  if (got == 0)
    FAIL("the recording delivered no bytes");
  if (neg > 0 && !faults)
    FAIL("%ld reads of a completed recording failed with no fault injected", neg);
}

// ---------------------------------------------------------------- in-progress recording
static void ip_play(DispatcharrClient& cl, int recordMs, const char* faults, bool chaos)
{
  ctl(std::string("ip_reset=") + (getenv("IP_AGE") ? getenv("IP_AGE") : "1"));
  if (getenv("IP_AGE"))
  {
    int64_t skip = 0;
    for (int s2 = 0; s2 < atoi(getenv("IP_AGE")) * 1000 / 300 - 2; s2++)
      skip += seg_size(s2);
    (void)skip;
  }
  std::string err;
  int64_t sid = 0;
  long t = ms();
  std::thread faultT;
  if (faults)
    faultT = std::thread(
        [faults]
        {
          std::string spec = faults;
          long base = ms();
          size_t p = 0;
          while (p < spec.size())
          {
            size_t semi = spec.find(';', p);
            std::string item = spec.substr(p, semi == std::string::npos ? std::string::npos : semi - p);
            size_t colon = item.find(':');
            long at = atol(item.substr(0, colon).c_str());
            while (ms() - base < at)
              sleep_ms(10);
            INFO("fault %s", item.substr(colon + 1).c_str());
            ctl(item.substr(colon + 1));
            if (semi == std::string::npos)
              break;
            p = semi + 1;
          }
        });
  bool ok = cl.OpenInProgressRecordingStream(7, sid, err);
  INFO("ip open ok=%d in %ld ms err=%s", ok, ms() - t, err.c_str());
  if (!ok)
  {
    // Returning quietly here let "in-progress recording" report ok with its open hard-wired to fail.
    FAIL("the in-progress stream did not open: %s", err.c_str());
    if (faultT.joinable())
      faultT.join();
    return;
  }
  std::atomic<bool> stop{false}, finishedSet{false};
  std::atomic<long> reads{0}, neg{0}, zeros{0}, bytes{0}, bad{0}, maxRead{0};
  std::atomic<int64_t> highest{0};
  std::thread reader(
      [&]
      {
        std::vector<uint8_t> buf(262144);
        std::mt19937 rng(4);
        int64_t pos = 0;
        long lastSeek = ms();
        int consecutiveZero = 0;
        long pauseAt = getenv("PAUSE_AT") ? atol(getenv("PAUSE_AT")) : -1;
        long pauseMs = getenv("PAUSE_MS") ? atol(getenv("PAUSE_MS")) : 0;
        long startT = ms();
        bool noSeek = getenv("NOSEEK") != nullptr;
        while (!stop)
        {
          if (pauseAt >= 0 && ms() - startT >= pauseAt)
          {
            INFO("reader pausing %ld ms", pauseMs);
            sleep_ms(pauseMs);
            pauseAt = -1;
            INFO("reader resumes");
          }
          if (!chaos && !noSeek && ms() - lastSeek > 2000)
          {
            lastSeek = ms();
            int k = rng() % 3;
            int64_t np;
            if (k == 0)
              np = cl.SeekRecordedStream(sid, 0, SEEK_SET);
            else if (k == 1)
              np = cl.SeekRecordedStream(sid, -(int64_t)(rng() % 500000), SEEK_CUR);
            else
              np = cl.SeekRecordedStream(sid, 0, SEEK_END);
            if (np >= 0)
              pos = np;
          }
          long r0 = ms();
          int n = cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size());
          long dt = ms() - r0;
          if (dt > maxRead)
            maxRead = dt;
          reads++;
          if (n < 0)
          {
            neg++;
            pos = cl.SeekRecordedStream(sid, 0, SEEK_CUR);
            if (!(cl.OpenRecordedStreamCount() > 0))
              break;
            continue;
          }
          if (n == 0)
          {
            zeros++;
            if (finishedSet && ++consecutiveZero > 3)
              break;
            sleep_ms(10);
            continue;
          }
          consecutiveZero = 0;
          if (chaos)
          {
            pos = cl.SeekRecordedStream(sid, 0, SEEK_CUR) - n;
          }
          if (!getenv("IP_NOVERIFY"))
            for (int i = 0; i < n; i++)
              if (buf[i] != ip_byte(pos + i))
              {
                bad++;
                FAIL("ip byte mismatch at %lld (n=%d)", (long long)(pos + i), n);
                break;
              }
          pos += n;
          bytes += n;
          if (pos > highest)
            highest = pos;
        }
      });
  std::thread poller(
      [&]
      {
        while (!stop)
        {
          cl.GetRecordedStreamLength(sid);
          DispatcharrClient::RecordedStreamTimes times;
          cl.GetRecordedStreamTimes(sid, times);
          sleep_ms(getenv("POLL_MS") ? atoi(getenv("POLL_MS")) : 30);
        }
      });
  std::thread chaosT;
  if (chaos)
    chaosT = std::thread(
        [&]
        {
          std::mt19937 r(9);
          while (!stop)
          {
            cl.SeekRecordedStream(sid, -(int64_t)(r() % 300000), SEEK_CUR);
            sleep_ms(r() % 50);
          }
        });
  long until = t + recordMs;
  while (ms() < until)
    sleep_ms(20);
  if (getenv("IP_EXPECT_RESUME"))
  {
    // For a scenario whose fault has cleared by now: playback must have continued, not ended for good (a transient
    // 500 used to end a recording read permanently; the other drivers only check bytes and miss an early end).
    const long b1 = (long)bytes;
    sleep_ms(1500);
    if ((long)bytes == b1)
      FAIL("the in-progress stream did not resume after the fault cleared (%ld bytes)", b1);
  }
  if (!getenv("IP_NOFINISH"))
  {
    ctl("ip_freeze=1");
    ctl("ip_state=completed");
    ctl("ip_endlist=1");
    finishedSet = true;
    INFO("recording finished server-side");
    long end = ms() + 15000;
    while (ms() < end && reader.joinable())
    {
      if (!(cl.OpenRecordedStreamCount() > 0))
        break;
      sleep_ms(50);
      if (zeros > 0 && finishedSet)
      {
      }
    }
  }
  INFO("stats before close=%s", http("/__stats").c_str());
  long c0 = ms();
  stop = true;
  cl.CloseRecordedStream(sid);
  expect_all_closed(cl);
  INFO("ip close took %ld ms", ms() - c0);
  reader.join();
  poller.join();
  if (chaosT.joinable())
    chaosT.join();
  if (faultT.joinable())
    faultT.join();
  int64_t expectTotal = 0;
  std::string pl = http("/__stats");
  INFO("ip: reads=%ld bytes=%ld neg=%ld zeros=%ld bad=%ld highest=%lld maxRead=%ldms", (long)reads, (long)bytes,
       (long)neg, (long)zeros, (long)bad, (long long)highest, (long)maxRead);
  (void)expectTotal;
  if ((long)bytes == 0)
    FAIL("the in-progress stream delivered no bytes");
}

// A hung server with the cached token's freshness hint already lapsed: Close and a tail-wait read must still be
// bounded by the short per-request timeout, authentication step included (fifteenth hardening sweep: 30 s, not 5).
static void live_blackhole(DispatcharrClient& cl, bool tailRead)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(1 << 20);
  cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
  ctl("live_freeze=1");
  ctl("api_hang=1");
  cl.InvalidateAccessToken();
  const long shortMs = dispatcharr::ShortRequestTimeoutMs(configuredTimeout());
  const long limitMs = 4 * shortMs;
  if (tailRead)
  {
    long worst = 0;
    long t0 = ms();
    while (ms() - t0 < 40000)
    {
      long r0 = ms();
      int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
      worst = std::max(worst, ms() - r0);
      if (n < 0 || !cl.IsLiveTimeshiftStreamOpen())
        break;
    }
    INFO("blackhole tail read: worst single Read() %ld ms", worst);
    if (worst > limitMs)
      FAIL("a tail-wait read blocked %ld ms against a hung server", worst);
  }
  long c0 = ms();
  cl.CloseLiveTimeshiftStream();
  long took = ms() - c0;
  INFO("blackhole close took %ld ms", took);
  // The bound follows the connection timeout (RequestTimeout.h): about a sixth of it, so this is 5 s at the default of
  // 30 and 10 s at 60. A Close well under that means a fixed bound is back; well over means none applied.
  if (took > shortMs + 3000 || took < shortMs - 1500)
    FAIL("Close took %ld ms against a hung server with a lapsed token hint (the bound is %ld ms)", took, shortMs);
  ctl("api_hang=0");
  ctl("live_freeze=0");
}

// A cold open of a long in-progress backlog where one segment answers 500 to the open's probe and then recovers:
// the whole backlog must merge within a refresh or two, not one segment per refresh (fifteenth hardening sweep).
static void ip_cascade(DispatcharrClient& cl)
{
  ctl("ip_reset=120");
  ctl("ip_freeze=1");
  ctl("ip_head_seq=200");
  ctl("ip_head_status=500");
  std::string err;
  int64_t sid = 0;
  long t = ms();
  bool ok = cl.OpenInProgressRecordingStream(7, sid, err);
  INFO("cascade open ok=%d in %ld ms err=%s", ok, ms() - t, err.c_str());
  ctl("ip_head_status=0");
  ctl("ip_head_seq=");
  if (!ok)
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  int64_t expect = 0;
  for (int s2 = 0; s2 < 400; s2++)
    expect += seg_size(s2);
  long t1 = ms();
  int64_t len = 0;
  // 3 s, not more: the merge takes about a second, and a 5 s refresh interval for a reader at the start (the
  // unmerged-segments case of dispatcharr::ChooseInProgressRefreshInterval() gone) lands it at about 10 s.
  while (ms() - t1 < 3000)
  {
    len = cl.GetRecordedStreamLength(sid);
    if (len >= expect)
      break;
    sleep_ms(100);
  }
  INFO("cascade: %lld of %lld bytes after %ld ms", (long long)len, (long long)expect, ms() - t1);
  if (len < expect)
    FAIL("only %lld of %lld bytes merged after %ld ms", (long long)len, (long long)expect, ms() - t1);
  cl.CloseRecordedStream(sid);
  expect_all_closed(cl);
}

// A cold open of a 400-segment in-progress backlog where, once the lookup and the playlist have answered, the server
// goes silent (`hang`: segment HEADs and then the whole API), only the segment HEADs never answer (`heads`), or they
// answer after four fifths of the timeout (`slow`). The open's sizing probed every segment 16 at a time, each batch
// waiting out its HEADs, and the open's budget was checked only between refreshes, so one refresh took 25 batches of
// the timeout (2026-11-21 sweep: 65.4 s against a 50 s budget at 200 segments). Now no batch starts after one with a
// failed probe or past the open's budget, so every case ends within the budget plus one timeout: `hang` failing,
// `slow` opening with what it sized, and `heads` either way (five failed refreshes of the leading segment over 30 s
// give it up as an empty placeholder, UnprobeableSegment.h, which the budget now leaves room for).
static void ip_cold_probe_stall(DispatcharrClient& cl, const std::string& mode)
{
  const long timeoutMs = configuredTimeout() * 1000L;
  const long budgetMs = dispatcharr::ColdStartWallClockBudgetMs(90, 500, configuredTimeout());
  auto heads = []()
  {
    const auto stats = nlohmann::json::parse(http("/__stats"), nullptr, false);
    return stats.is_object() && stats.contains("HEAD /hls/seg") ? stats["HEAD /hls/seg"].get<long>() : 0L;
  };
  ctl("ip_reset=120");
  ctl("ip_freeze=1");
  ctl(mode == "slow" ? "ip_head_delay_ms=" + std::to_string(timeoutMs * 4 / 5)
                     : std::string("ip_head_delay_ms=600000"));
  const long heads0 = heads();
  std::atomic<bool> opened{false};
  std::thread silencer;
  if (mode == "hang")
    silencer = std::thread(
        [&]()
        {
          while (!opened && heads() == heads0)
            sleep_ms(20);
          ctl("api_hang=1");
        });
  std::string err;
  int64_t sid = 0;
  const long t0 = ms();
  const bool ok = cl.OpenInProgressRecordingStream(7, sid, err);
  const long took = ms() - t0;
  opened = true;
  if (silencer.joinable())
    silencer.join();
  ctl("api_hang=0");
  // `slow` keeps its HEADs slow after the open: the backlog the budget left unsized must come in over later refreshes,
  // none of which may hold a stream call for more than one short bound plus one batch (one refresh sized all of it
  // inside the first length call, 48 s, before a steady-state refresh had a deadline of its own).
  long worstCallMs = 0, fullAfterMs = -1;
  if (mode == "slow" && ok)
  {
    int64_t expect = 0;
    for (int s = 0; s < 400; s++)
      expect += seg_size(s);
    const long p0 = ms();
    while (ms() - p0 < 120000)
    {
      const long c0 = ms();
      const int64_t len = cl.GetRecordedStreamLength(sid);
      worstCallMs = std::max(worstCallMs, ms() - c0);
      if (len >= expect)
      {
        fullAfterMs = ms() - p0;
        break;
      }
      sleep_ms(200);
    }
  }
  ctl("ip_head_delay_ms=0");
  const long sent = heads() - heads0;
  INFO("cold probe %s: ok=%d in %ld ms (budget %ld ms, timeout %ld ms), %ld segment HEADs, err=%s", mode.c_str(), ok,
       took, budgetMs, timeoutMs, sent, err.c_str());
  if (mode == "hang" && ok)
    FAIL("the open succeeded against a server that went silent after the playlist");
  if (mode == "slow" && !ok)
    FAIL("the open failed against a slow but answering server: %s", err.c_str());
  if (took > budgetMs + timeoutMs + 3000)
    FAIL("the open took %ld ms (budget %ld ms, timeout %ld ms): one refresh's probes are not bounded by it", took,
         budgetMs, timeoutMs);
  if (mode == "slow" && ok)
  {
    const long shortMs = dispatcharr::ShortRequestTimeoutMs(configuredTimeout());
    INFO("cold probe slow: the rest merged %ld ms after the open, longest length call %ld ms", fullAfterMs,
         worstCallMs);
    if (worstCallMs > shortMs + timeoutMs * 4 / 5 + 3000)
      FAIL("a length call took %ld ms sizing the rest of the backlog (bound %ld ms)", worstCallMs,
           shortMs + timeoutMs * 4 / 5 + 3000);
    if (fullAfterMs < 0)
      FAIL("the rest of the backlog never merged within 120 s of the open");
  }
  if (mode != "slow" && sent > 100)
    FAIL("%ld segment HEADs against a server that answers none: batches went on after one failed", sent);
  if (ok)
  {
    if (mode == "slow" && cl.GetRecordedStreamLength(sid) <= 0)
      FAIL("the open succeeded with nothing merged");
    cl.CloseRecordedStream(sid);
  }
  expect_all_closed(cl);
}

static long live_manifest_requests()
{
  const auto stats = nlohmann::json::parse(http("/__stats"), nullptr, false);
  return stats.is_object() && stats.contains("action get_live_manifest") ? stats["action get_live_manifest"].get<long>()
                                                                         : 0;
}

// Kodi polls GetStreamTimes() (the length and the duration, back to back) for as long as it shows a stream, paused or
// not. A failed refresh must arm the 500 ms throttle as a successful one does: before, it did not, and a server
// answering 429 got about three times the healthy request rate (measured live on Kodi 22, docs/CLOSED_ITEMS.md). Polls
// every 20 ms for 3 s while healthy and then while the manifest answers 429; either phase may cost at most one request
// per 500 ms plus one.
static void live_refresh_throttle(DispatcharrClient& cl)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  constexpr long kPhaseMs = 3000;
  const long kMaxRequests = kPhaseMs / 500 + 1;
  auto poll = [&](const char* label)
  {
    const long before = live_manifest_requests();
    const long t0 = ms();
    while (ms() - t0 < kPhaseMs)
    {
      cl.GetLiveTimeshiftStreamLength();
      poll_times(cl);
      sleep_ms(20);
    }
    const long n = live_manifest_requests() - before;
    INFO("%s: %ld manifest requests in %ld ms of polling", label, n, kPhaseMs);
    if (n > kMaxRequests)
      FAIL("%s: %ld manifest requests in %ld ms, more than the throttle allows (%ld)", label, n, kPhaseMs,
           kMaxRequests);
  };
  poll("healthy");
  ctl("manifest_status=429");
  poll("answering 429");
  ctl("manifest_status=0");
  cl.CloseLiveTimeshiftStream();
}

// Kodi's GetStreamTimes() poll and a Close from another thread: the times are read after the manifest poll, under one
// lock, so a stream closed while the poll was held must answer "not open", not a real anchor with an empty range (as
// the four separately locked calls they replaced could, docs/CLOSED_ITEMS.md). The fake holds only the manifest action
// (manifest_delay_ms; Close's own stop_buffer, sent before it resets the state, must not wait behind it), the poll
// starts once the 500 ms throttle has run out, and the whole Close lands while it waits. `reopen`: a new Open starts
// right after the Close, still inside the held poll, and is in its cold start (open, no anchor yet: its own manifest
// waits behind the same knob) when the poll returns; that is another session's state, so still "not open".
static void live_times_close(DispatcharrClient& cl, bool reopen)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(1 << 16);
  if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read delivered nothing");
  DispatcharrClient::LiveTimeshiftStreamTimes t;
  if (!cl.GetLiveTimeshiftStreamTimes(t))
    FAIL("an open stream reported no times");
  else if (t.startTime == 0 || t.beginMs < 0 || t.beginMs > t.endMs || t.endMs <= 0)
    FAIL("open stream's times out of shape: start %lld, begin %lld ms, end %lld ms", (long long)t.startTime,
         (long long)t.beginMs, (long long)t.endMs);
  sleep_ms(700); // past the refresh throttle, so the next poll asks the server
  ctl("manifest_delay_ms=3000");
  std::atomic<long> returnedAt{0};
  std::atomic<bool> reported{true};
  DispatcharrClient::LiveTimeshiftStreamTimes late;
  std::thread poller(
      [&]
      {
        reported = cl.GetLiveTimeshiftStreamTimes(late);
        returnedAt = ms();
      });
  sleep_ms(500);
  const long closeAt = ms();
  cl.CloseLiveTimeshiftStream();
  const long closedAt = ms();
  std::atomic<bool> reopened{false};
  std::thread opener;
  if (reopen)
    opener = std::thread(
        [&]
        {
          std::string openErr;
          reopened = cl.OpenLiveTimeshiftStream("uuid", openErr);
          if (!reopened)
            FAIL("reopen: %s", openErr.c_str());
        });
  poller.join();
  ctl("manifest_delay_ms=0");
  INFO("times_close%s: close at +0, the poll returned at %+ld ms answering %s (start %lld, begin %lld, end %lld)",
       reopen ? " (reopen)" : "", returnedAt.load() - closeAt, reported ? "open" : "not open",
       (long long)late.startTime, (long long)late.beginMs, (long long)late.endMs);
  if (returnedAt.load() < closedAt)
    FAIL("the poll returned %ld ms before the Close had finished: it was not held", closedAt - returnedAt.load());
  if (reported)
    FAIL("a stream closed while its poll was held still reported times");
  if (!reopen)
  {
    if (cl.GetLiveTimeshiftStreamTimes(late))
      FAIL("a closed stream reported times");
    return;
  }
  opener.join();
  if (!reopened)
    return;
  if (!cl.GetLiveTimeshiftStreamTimes(late))
    FAIL("the reopened stream reported no times");
  else if (late.startTime == 0 || late.beginMs < 0 || late.beginMs > late.endMs)
    FAIL("the reopened stream's times out of shape: start %lld, begin %lld ms, end %lld ms", (long long)late.startTime,
         (long long)late.beginMs, (long long)late.endMs);
  cl.CloseLiveTimeshiftStream();
}

// timeshift_buffer 0.8.19 serves the manifest from its file server too (plugin.py's _MANIFEST_ROUTE_NAME), because each
// plugin action leaks two Redis connections in a Dispatcharr 0.34 worker and a viewer at the live edge polls two to
// three times a second (docs/OPEN_ITEMS.md, "Dispatcharr 0.34 leaks two Redis connections per plugin action"). Once a
// manifest names the route (manifest_route=1), the polls must go there and not to the action, name the viewer, and a
// paused viewer polled that way needs no keep-alive HEAD, nor a playing one the heartbeat action. While the route fails
// (route_status=503) the action answers, the route is tried again only after kManifestRouteRetryDelay, and reads go on;
// once it answers again the polls go back to it. The open does not probe the file server the route has just answered
// from (ShouldProbeTimeshiftFileServerOnOpen()), and a buffer that stops growing for a while, so that the route answers
// the same bytes poll after poll (which are not parsed again, IsUnchangedManifestRouteAnswer()), then grows again,
// plays on.
static void live_manifest_route(DispatcharrClient& cl)
{
  ctl("manifest_route=1");
  ctl("window=400");
  std::string err;
  const long openActions = live_manifest_requests();
  const long openProbes = stat_count("HEAD /tsbuf/seg");
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  // start_buffer's answer named the route, so the open's first poll went there.
  if (live_manifest_requests() != openActions)
    FAIL("the open polled the action %ld time(s) although start_buffer named the route",
         live_manifest_requests() - openActions);
  if (stat_count("HEAD /tsbuf/seg") != openProbes)
    FAIL("the open probed the file server %ld time(s) although its manifest route had just answered",
         stat_count("HEAD /tsbuf/seg") - openProbes);
  std::vector<uint8_t> buf(1 << 16);
  auto play = [&](long forMs)
  {
    long bytes = 0;
    const long t0 = ms();
    while (ms() - t0 < forMs)
    {
      const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
      if (n > 0)
        bytes += n;
      cl.GetLiveTimeshiftStreamLength();
    }
    return bytes;
  };
  auto pause = [&](long forMs)
  {
    const long t0 = ms();
    while (ms() - t0 < forMs)
    {
      cl.GetLiveTimeshiftStreamLength();
      poll_times(cl);
      sleep_ms(20);
    }
  };

  play(3000); // up to the live edge
  long actions = live_manifest_requests(), routes = stat_count("GET /tsbuf/manifest");
  const long heartbeats = stat_count("action heartbeat");
  long bytes = play(12000); // longer than the 10 s heartbeat interval
  long dActions = live_manifest_requests() - actions, dRoutes = stat_count("GET /tsbuf/manifest") - routes;
  const long dHeartbeats = stat_count("action heartbeat") - heartbeats;
  INFO("route, playing 12 s: %ld route poll(s), %ld action poll(s), %ld heartbeat action(s), %ld bytes", dRoutes,
       dActions, dHeartbeats, bytes);
  if (dRoutes < 12 || dActions != 0)
    FAIL("playing at the live edge polled the route %ld time(s) and the action %ld time(s) in 12 s", dRoutes, dActions);
  if (dHeartbeats != 0)
    FAIL("%ld heartbeat action(s) were sent while the route refreshed the viewer", dHeartbeats);
  if (bytes == 0)
    FAIL("nothing was read while the route answered");
  const auto routeViewer = nlohmann::json::parse(http("/__lastrouteviewer"), nullptr, false);
  const auto segViewer = nlohmann::json::parse(http("/__lastsegviewer"), nullptr, false);
  if (!routeViewer.is_object() || !routeViewer["viewer_id"].is_string() ||
      routeViewer["viewer_id"] != segViewer["viewer_id"])
    FAIL("the route poll did not name the viewer its segment reads name");

  const long keepAlives = stat_count("HEAD /tsbuf/playlist");
  actions = live_manifest_requests();
  routes = stat_count("GET /tsbuf/manifest");
  pause(12000);
  dActions = live_manifest_requests() - actions;
  dRoutes = stat_count("GET /tsbuf/manifest") - routes;
  const long dKeepAlives = stat_count("HEAD /tsbuf/playlist") - keepAlives;
  INFO("route, paused 12 s: %ld route poll(s), %ld action poll(s), %ld keep-alive(s)", dRoutes, dActions, dKeepAlives);
  if (dRoutes < 12 || dActions != 0)
    FAIL("a paused viewer polled the route %ld time(s) and the action %ld time(s) in 12 s", dRoutes, dActions);
  if (dKeepAlives != 0)
    FAIL("a paused viewer polled through the route still sent %ld keep-alive(s)", dKeepAlives);

  ctl("route_status=503");
  actions = live_manifest_requests();
  routes = stat_count("GET /tsbuf/manifest");
  bytes = play(5000);
  dActions = live_manifest_requests() - actions;
  dRoutes = stat_count("GET /tsbuf/manifest") - routes;
  INFO("route answering 503: %ld route poll(s), %ld action poll(s), %ld bytes", dRoutes, dActions, bytes);
  if (dRoutes > 1)
    FAIL("a failing route was tried %ld times in 5 s, inside its retry delay", dRoutes);
  if (dActions < 4)
    FAIL("only %ld action poll(s) answered while the route failed", dActions);
  if (bytes == 0)
    FAIL("nothing was read while the route failed");

  ctl("route_status=0");
  play(7000); // past the retry delay
  actions = live_manifest_requests();
  routes = stat_count("GET /tsbuf/manifest");
  bytes = play(3000);
  dActions = live_manifest_requests() - actions;
  dRoutes = stat_count("GET /tsbuf/manifest") - routes;
  INFO("route back: %ld route poll(s), %ld action poll(s), %ld bytes", dRoutes, dActions, bytes);
  if (dRoutes < 3 || dActions != 0)
    FAIL("once the route answered again it was polled %ld time(s) and the action %ld time(s) in 3 s", dRoutes,
         dActions);

  ctl("live_freeze=1");
  routes = stat_count("GET /tsbuf/manifest");
  const uint64_t skippedBefore = cl.UnchangedLiveManifestPolls();
  play(4000);
  dRoutes = stat_count("GET /tsbuf/manifest") - routes;
  const uint64_t dSkipped = cl.UnchangedLiveManifestPolls() - skippedBefore;
  const int64_t frozenLength = cl.GetLiveTimeshiftStreamLength();
  ctl("live_freeze=0");
  bytes = play(4000);
  const int64_t grownLength = cl.GetLiveTimeshiftStreamLength();
  INFO("route, buffer stalled 4 s: %ld route poll(s), %llu left unparsed; then %ld bytes read, length %lld -> %lld",
       dRoutes, (unsigned long long)dSkipped, bytes, (long long)frozenLength, (long long)grownLength);
  if (dRoutes < 4)
    FAIL("a stalled buffer's route was polled only %ld time(s) in 4 s", dRoutes);
  // Every poll while frozen answers the bytes of the one before it; the first may still carry the last growth.
  if ((long)dSkipped < dRoutes - 1)
    FAIL("only %llu of a stalled buffer's %ld unchanged route answers were left unparsed", (unsigned long long)dSkipped,
         dRoutes);
  if (bytes == 0 || grownLength <= frozenLength)
    FAIL("after the buffer grew again, %ld bytes were read and the length went from %lld to %lld", bytes,
         (long long)frozenLength, (long long)grownLength);
  // This plugin sends no ETag, so nothing may ask with one.
  if (stat_count("tsbuf manifest asked with an etag") != 0)
    FAIL("%ld route poll(s) sent If-None-Match to a route that never sent an ETag",
         stat_count("tsbuf manifest asked with an etag"));
  cl.CloseLiveTimeshiftStream();
}

// timeshift_buffer 0.8.21 tags its manifest route's answer with an ETag and answers a poll that names the current one
// with a 304 and no body (route_etag=1; docs/CLOSED_ITEMS.md, "An unchanged live manifest is still sent in full"). Once
// an answer is applied, every route poll must ask with its tag; while the buffer does not grow, the polls after the
// first must come back as 304s, counted as unchanged and not parsed; and once it grows the 200 that follows must be
// applied and play go on.
static void live_manifest_route_etag(DispatcharrClient& cl)
{
  ctl("manifest_route=1");
  ctl("route_etag=1");
  ctl("window=400");
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(1 << 16);
  auto play = [&](long forMs)
  {
    long bytes = 0;
    const long t0 = ms();
    while (ms() - t0 < forMs)
    {
      const int n = cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size());
      if (n > 0)
        bytes += n;
      cl.GetLiveTimeshiftStreamLength();
    }
    return bytes;
  };
  play(3000); // up to the live edge

  long routes = stat_count("GET /tsbuf/manifest");
  long asked = stat_count("tsbuf manifest asked with an etag");
  play(3000);
  long dRoutes = stat_count("GET /tsbuf/manifest") - routes;
  long dAsked = stat_count("tsbuf manifest asked with an etag") - asked;
  INFO("etag, playing 3 s: %ld route poll(s), %ld with If-None-Match", dRoutes, dAsked);
  if (dRoutes < 3 || dAsked != dRoutes)
    FAIL("playing at the live edge polled the route %ld time(s), only %ld of them with the applied answer's ETag",
         dRoutes, dAsked);

  ctl("live_freeze=1");
  play(1000); // the first poll after the freeze may still bring the last growth
  routes = stat_count("GET /tsbuf/manifest");
  const long notModified = stat_count("tsbuf manifest 304");
  const long bodyBytes = stat_count("tsbuf manifest body bytes");
  const uint64_t skippedBefore = cl.UnchangedLiveManifestPolls();
  play(4000);
  dRoutes = stat_count("GET /tsbuf/manifest") - routes;
  const long dNotModified = stat_count("tsbuf manifest 304") - notModified;
  const long dBodyBytes = stat_count("tsbuf manifest body bytes") - bodyBytes;
  const uint64_t dSkipped = cl.UnchangedLiveManifestPolls() - skippedBefore;
  const int64_t frozenLength = cl.GetLiveTimeshiftStreamLength();
  INFO("etag, buffer stalled 4 s: %ld route poll(s), %ld answered 304, %llu left unparsed, %ld body bytes sent",
       dRoutes, dNotModified, (unsigned long long)dSkipped, dBodyBytes);
  if (dRoutes < 4)
    FAIL("a stalled buffer's route was polled only %ld time(s) in 4 s", dRoutes);
  if (dNotModified != dRoutes || dBodyBytes != 0)
    FAIL("of a stalled buffer's %ld route polls only %ld were answered 304 (%ld body bytes sent)", dRoutes,
         dNotModified, dBodyBytes);
  if ((long)dSkipped != dRoutes)
    FAIL("%llu of a stalled buffer's %ld 304s were counted as unchanged", (unsigned long long)dSkipped, dRoutes);

  ctl("live_freeze=0");
  const long bytes = play(4000);
  const int64_t grownLength = cl.GetLiveTimeshiftStreamLength();
  INFO("etag, buffer growing again: %ld bytes read, length %lld -> %lld", bytes, (long long)frozenLength,
       (long long)grownLength);
  if (bytes == 0 || grownLength <= frozenLength)
    FAIL("after the buffer grew again, %ld bytes were read and the length went from %lld to %lld", bytes,
         (long long)frozenLength, (long long)grownLength);
  cl.CloseLiveTimeshiftStream();
}

// An API that answers every request slowly (above the 5 s bound steady-state refreshes get) must still be able to
// start a stream: Open's cold-start wait uses the configured timeout (found by the live check of the fifteenth
// hardening sweep: with 6 s of latency every cold-start refresh timed out and Open failed after about 165 s).
static void live_slow_open(DispatcharrClient& cl)
{
  ctl("api_delay_ms=6000");
  std::string err;
  const long t0 = ms();
  const bool ok = cl.OpenLiveTimeshiftStream("uuid", err);
  INFO("slow open ok=%d in %ld ms err=%s", ok, ms() - t0, err.c_str());
  if (!ok)
    FAIL("a stream could not be opened against an API with 6 s of latency: %s", err.c_str());
  ctl("api_delay_ms=0");
  if (ok)
    cl.CloseLiveTimeshiftStream();
}

// A server that answers the start request and then goes silent: the live cold-start loop used to try thirty times, each
// as long as the request timeout, which held an open for about fifteen minutes at the default 30 s. The loop now ends
// once its own healthy wait plus one short bound has passed (ColdStartWallClockBudgetMs()): with the harness's 5 s
// timeout, 20 s plus the try in flight; at the default 30 s timeout the first timed-out try is the last. The
// in-progress variant (by hand, about a minute) is a recording whose playlist does not exist yet, which retries ninety
// times, against an API that takes 3 s to say so: 315 s before, 50 s plus a try now. (A playlist request that never
// answers is not retried there: any failure but a 404 ends that open at once.)
static void silent_open(DispatcharrClient& cl, bool inProgress)
{
  const long timeoutMs = configuredTimeout() * 1000L;
  const long budgetMs = inProgress ? dispatcharr::ColdStartWallClockBudgetMs(90, 500, configuredTimeout())
                                   : dispatcharr::ColdStartWallClockBudgetMs(30, 500, configuredTimeout());
  std::string err;
  int64_t sid = 0;
  if (inProgress)
  {
    ctl("ip_reset=3");
    ctl("ip_nodir=1");
    ctl("api_delay_ms=3000");
  }
  else
    ctl("manifest_hang=1");
  const long t0 = ms();
  const bool ok = inProgress ? cl.OpenInProgressRecordingStream(7, sid, err) : cl.OpenLiveTimeshiftStream("uuid", err);
  const long took = ms() - t0;
  INFO("silent %s open: ok=%d in %ld ms (budget %ld ms, timeout %ld ms) err=%s", inProgress ? "in-progress" : "live",
       ok, took, budgetMs, timeoutMs, err.c_str());
  ctl("ip_nodir=0");
  ctl("api_delay_ms=0");
  ctl("manifest_hang=0");
  if (ok)
    FAIL("the open succeeded against a server that never answered the playlist");
  if (took < budgetMs)
    FAIL("the open gave up after %ld ms, before its %ld ms budget", took, budgetMs);
  if (took > budgetMs + 2 * timeoutMs)
    FAIL("the open took %ld ms against a silent server (budget %ld ms): the loop is not bounded by it", took, budgetMs);
  // At the default 30 s timeout a try that already used the whole timeout is the last one, so the open ends right after
  // it. Kodi holds its UI for the open's length when a viewer presses Stop, which is why a second timeout-long try is
  // not worth waiting for. Stated against a fixed 20 s, not the budget function's own value, so that a budget that grew
  // back cannot excuse itself.
  if (!inProgress && timeoutMs > 20000 && took > timeoutMs + 3000)
    FAIL("the open took %ld ms against a silent server: a second try started after the first used the whole %ld ms "
         "timeout (budget %ld ms)",
         took, timeoutMs, budgetMs);
}

// A channel whose provider is slow to deliver its first segment: the plugin keeps answering "live playlist not found"
// (ffmpeg alive, no `fatal`) for 25 s, longer than the 15 s the cold-start loop used to wait. The open must wait it out
// (ColdStartTryLimit()) instead of failing with a playback error and succeeding on the viewer's second try.
// The plugin answers start_buffer `retryable` (another start of the channel holds its lock, or its buffer is still
// stopping) for 2 s: the open must retry until it is let in, and send no stop_buffer for the refused starts.
static void live_start_retryable(DispatcharrClient& cl)
{
  ctl("start_retryable_ms=2000");
  std::string err;
  const long t0 = ms();
  const bool ok = cl.OpenLiveTimeshiftStream("uuid", err);
  const long took = ms() - t0;
  const long starts = action_count("start_buffer");
  const long stops = action_count("stop_buffer");
  INFO("retryable start ok=%d in %ld ms, %ld start_buffer, %ld stop_buffer, err=%s", ok, took, starts, stops,
       err.c_str());
  if (!ok)
    FAIL("an open whose first starts were answered retryable for 2 s failed: %s", err.c_str());
  else
  {
    if (starts < 3)
      FAIL("only %ld start_buffer call(s): the retryable answers were not retried", starts);
    if (stops != 0)
      FAIL("%ld stop_buffer call(s) during an open that only met retryable refusals", stops);
    cl.CloseLiveTimeshiftStream();
  }
}

static void live_late_start(DispatcharrClient& cl)
{
  ctl("manifest_not_ready_ms=25000");
  const long actions = live_manifest_requests(), routes = stat_count("GET /tsbuf/manifest");
  std::string err;
  const long t0 = ms();
  const bool ok = cl.OpenLiveTimeshiftStream("uuid", err);
  const long took = ms() - t0;
  ctl("manifest_not_ready_ms=0");
  const long dActions = live_manifest_requests() - actions, dRoutes = stat_count("GET /tsbuf/manifest") - routes;
  INFO("late start ok=%d in %ld ms, %ld route poll(s), %ld action poll(s) err=%s", ok, took, dRoutes, dActions,
       err.c_str());
  // The action is asked every half second at most, and the route ten times a second for the first ten seconds only
  // (LiveColdStartSleepMs()): 51 and about 131 at the very most in 25 s.
  if (dActions > 55)
    FAIL("the cold start polled the action %ld time(s) in 25 s", dActions);
  if (dRoutes > 140)
    FAIL("the cold start polled the route %ld time(s) in 25 s", dRoutes);
  if (!ok)
    FAIL("a channel that took 25 s to produce its first segment could not be opened: %s", err.c_str());
  else
  {
    if (took < 24000)
      FAIL("the open returned after %ld ms, before the fake's first segment could exist", took);
    cl.CloseLiveTimeshiftStream();
  }
}

// A cold start once start_buffer's answer names the manifest route (timeshift_buffer 0.8.19): the polls while the
// buffer has no segment yet ("not ready", without `fatal`) go to the file server, not to the get_live_manifest action,
// each of which fed Dispatcharr 0.34's per-action connection leak; the open still waits for the first segment and
// succeeds.
static void live_route_cold_start(DispatcharrClient& cl)
{
  ctl("manifest_route=1");
  ctl("manifest_not_ready_ms=6000");
  const long actions = live_manifest_requests(), routes = stat_count("GET /tsbuf/manifest");
  std::string err;
  const long t0 = ms();
  const bool ok = cl.OpenLiveTimeshiftStream("uuid", err);
  const long took = ms() - t0;
  ctl("manifest_not_ready_ms=0");
  const long dActions = live_manifest_requests() - actions, dRoutes = stat_count("GET /tsbuf/manifest") - routes;
  INFO("cold start through the route: ok=%d in %ld ms, %ld route poll(s), %ld action poll(s)", ok, took, dRoutes,
       dActions);
  if (!ok)
  {
    FAIL("the open failed: %s", err.c_str());
    return;
  }
  if (took < 5500)
    FAIL("the open returned after %ld ms, before the fake's first segment could exist", took);
  if (dActions != 0)
    FAIL("the cold start polled the action %ld time(s) although start_buffer named the route", dActions);
  // Ten polls a second (LiveColdStartSleepMs()); 13 in all at the ordinary half second.
  if (dRoutes < 25)
    FAIL("the cold start polled the route only %ld time(s) in about 6 s", dRoutes);
  std::vector<uint8_t> buf(1 << 16);
  if (cl.ReadLiveTimeshiftStream(buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("nothing could be read after the cold start");
  cl.CloseLiveTimeshiftStream();
}

// The manifest route fails 2 s into a cold start whose first segment comes after 8 s: the action answers from there on,
// and it must be asked at the ordinary half second, not at the route's ten times a second (LiveColdStartSleepMs()).
static void live_route_lost_cold_start(DispatcharrClient& cl)
{
  ctl("manifest_route=1");
  ctl("manifest_not_ready_ms=8000");
  const long actions = live_manifest_requests(), routes = stat_count("GET /tsbuf/manifest");
  std::thread fault(
      []
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));
        ctl("route_status=503");
      });
  std::string err;
  const long t0 = ms();
  const bool ok = cl.OpenLiveTimeshiftStream("uuid", err);
  const long took = ms() - t0;
  fault.join();
  const long dActions = live_manifest_requests() - actions, dRoutes = stat_count("GET /tsbuf/manifest") - routes;
  ctl("manifest_not_ready_ms=0");
  ctl("route_status=0");
  INFO("route lost during a cold start: ok=%d in %ld ms, %ld route poll(s), %ld action poll(s)", ok, took, dRoutes,
       dActions);
  if (!ok)
  {
    FAIL("the open failed: %s", err.c_str());
    return;
  }
  if (dRoutes < 8)
    FAIL("only %ld route poll(s) in the 2 s before the fault", dRoutes);
  if (dActions < 4)
    FAIL("only %ld action poll(s) after the route was lost: the scenario did not reach the fallback", dActions);
  if (dActions > 15)
    FAIL("the action was polled %ld times in about 6 s, not every half second", dActions);
  cl.CloseLiveTimeshiftStream();
}

// The buffer starts and its manifest comes back through the API port, but the plugin's file server (a different port
// the container has to publish) cannot be reached: the open used to succeed and every segment read then failed until
// Kodi gave the stream up, a spinner for about 30 s and a channel that exited with nothing saying why. The open now
// probes the file server and fails at once, naming the port (the stub prints the notification as a "[notify]" line).
static void live_fileserver_unreachable(DispatcharrClient& cl)
{
  ctl("fs_port=1"); // nothing listens there: the connection is refused
  std::string err;
  const long t0 = ms();
  const bool ok = cl.OpenLiveTimeshiftStream("uuid", err);
  const long took = ms() - t0;
  INFO("open with the file server's port unreachable: ok=%d in %ld ms err=%s", ok, took, err.c_str());
  if (ok)
    FAIL("the open succeeded although the file server cannot be reached");
  if (err.find("port 1") == std::string::npos)
    FAIL("the error does not name the port: %s", err.c_str());
  if (took > 15000)
    FAIL("the open took %ld ms to notice an unreachable file server", took);
  if (cl.IsLiveTimeshiftStreamOpen())
    FAIL("the stream was left open after the failed open");
  // And the same server, reachable again: the open must work (the probe is not sticky).
  ctl("fs_port=0");
  err.clear();
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
    FAIL("the open failed once the file server was reachable: %s", err.c_str());
  else
    cl.CloseLiveTimeshiftStream();
}

// A proxy that starts dropping Range mid-playback and sends the whole file slowly: the read at a non-zero offset
// must end the stream at once, not after downloading (and discarding) the file or waiting out the timeout (the
// fifteenth sweep's follow-up to the open-time Range probe fix).
static void rec_range_dropped(DispatcharrClient& cl)
{
  std::string err;
  int64_t sid = 0;
  if (!cl.OpenRecordingStream(5, sid, err))
  {
    FAIL("rec open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(65536);
  int n = cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size());
  if (n <= 0)
    FAIL("first read returned %d", n);
  ctl("rec_norange=1");
  ctl("rec_slow_ms=250");
  const long t0 = ms();
  n = cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size());
  const long took = ms() - t0;
  INFO("read at a non-zero offset against a Range-dropping server: ret=%d in %ld ms", n, took);
  if (n != 0)
    FAIL("expected the stream to end (0), got %d", n);
  if (took > 3000)
    FAIL("the read took %ld ms: it kept receiving a body it was going to throw away", took);
  ctl("rec_norange=0");
  cl.CloseRecordedStream(sid);
  expect_all_closed(cl);
}

// The fake's count of `name` in /__stats.
static int fake_count(const std::string& name)
{
  const std::string stats = http("/__stats");
  const std::string needle = "\"" + name + "\": ";
  const size_t at = stats.find(needle);
  return at == std::string::npos ? 0 : atoi(stats.c_str() + at + needle.size());
}

// A recording whose key Dispatcharr refuses, and which recovery cannot replace: the account still reports the refused
// key (a deactivated account; api_keys_answer). Kodi retries a failed read at once, and each read sent the key twice
// (the read, then its retry with the "recovered" same key), so ten refusals, Dispatcharr's failed-key limit for the
// whole address, came within a second (docs/CLOSED_ITEMS.md, "A 429 from Dispatcharr's failed-API-key limit ends a
// recording read, and a refused key can trip the limit"). The fake keeps the same limit (api_key_limit=1).
static void rec_refused_key(DispatcharrClient& cl)
{
  ctl("api_key_limit=1");
  std::string err;
  int64_t sid = 0;
  if (!cl.OpenRecordingStream(5, sid, err))
  {
    FAIL("rec open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(65536);
  if (cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read failed with the key still accepted");
  ctl("require_key=K2&api_keys_answer=K1");
  int reads = 0, failed = 0, ended = 0;
  const long t0 = ms();
  while (ms() - t0 < 4000)
  {
    const int n = cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size());
    ++reads;
    failed += n < 0;
    if (n == 0)
    {
      ended = 1;
      break;
    }
  }
  const int refused = fake_count("refused key");
  const int throttled = fake_count("api key 429");
  const int lookups = fake_count("GET /api/accounts/api-keys/");
  INFO("%d read(s) in %ld ms (%d failed, ended=%d): %d refused key(s) on record, %d answered 429, %d key lookup(s)",
       reads, ms() - t0, failed, ended, refused, throttled, lookups);
  if (refused > 2)
    FAIL("the refused key was sent %d times", refused);
  if (throttled > 0)
    FAIL("the address tripped the failed-key limit (%d requests answered 429)", throttled);
  // The key is withheld, so each read is a keyless request (403); the account's key is looked up every few seconds,
  // not on every read.
  if (lookups > 3)
    FAIL("the account's key was looked up %d times in %ld ms", lookups, ms() - t0);
  cl.CloseRecordedStream(sid);

  // The key regenerated in the web interface (or the account reactivated): the account now reports the key the server
  // takes. A recording must open again within seconds, not when the minute's cooldown ends; the keyless requests the
  // cooldown sends get 403, which by itself never asks for another key.
  ctl("api_keys_answer=K2");
  const long r0 = ms();
  bool opened = false;
  while (!opened && ms() - r0 < 15000)
  {
    opened = cl.OpenRecordingStream(5, sid, err);
    if (!opened)
      sleep_ms(250);
  }
  INFO("after the new key: opened=%d in %ld ms", opened, ms() - r0);
  if (!opened)
    FAIL("the recording did not open with the account's new key within 15 s: %s", err.c_str());
  else if (ms() - r0 > 8000)
    FAIL("the new key took %ld ms to be picked up", ms() - r0);
  if (opened)
  {
    if (cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size()) <= 0)
      FAIL("the read with the new key failed");
    cl.CloseRecordedStream(sid);
  }
  expect_all_closed(cl);
}

// A completed recording being played while the account's key is regenerated, with the first key lookup answered 503:
// the read must wait for the next lookup, since Kodi ends the recording at the first read that fails.
static void rec_new_key_lookup_fails(DispatcharrClient& cl)
{
  std::string err;
  int64_t sid = 0;
  if (!cl.OpenRecordingStream(5, sid, err))
  {
    FAIL("rec open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(65536);
  if (cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read failed with the key still accepted");
  ctl("require_key=K2&api_keys_answer=K2");
  ctl("f_apikeys=refuse503&f_apikeys_n=1");
  const long t0 = ms();
  const int n = cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size());
  INFO("read across the key change: %d after %ld ms, %d refused key(s), %d key lookup(s)", n, ms() - t0,
       fake_count("refused key"), fake_count("GET /api/accounts/api-keys/"));
  if (n <= 0)
    FAIL("the read failed (%d) although the next lookup had the new key", n);
  else if (ms() - t0 > 2500)
    FAIL("the new key was picked up only after %ld ms", ms() - t0);
  if (fake_count("refused key") > 1)
    FAIL("the refused key was sent %d times", fake_count("refused key"));
  cl.CloseRecordedStream(sid);
  expect_all_closed(cl);
}

// Dispatcharr's failed-key limit, tripped by another client at the same address, answers 429 to every request that
// carries a key, a valid one included, and lifts within a minute: a read must ride it out, not end the recording.
static void rec_key_throttled(DispatcharrClient& cl)
{
  std::string err;
  int64_t sid = 0;
  if (!cl.OpenRecordingStream(5, sid, err))
  {
    FAIL("rec open: %s", err.c_str());
    return;
  }
  std::vector<uint8_t> buf(65536);
  if (cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size()) <= 0)
    FAIL("the first read failed");
  ctl("key_throttle_left=4");
  const long t0 = ms();
  const int n = cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size());
  INFO("read through four 429s: ret=%d in %ld ms, %d answered 429", n, ms() - t0, fake_count("api key 429"));
  if (n <= 0)
    FAIL("the read did not ride out the limit (ret %d)", n);
  if (fake_count("api key 429") != 4)
    FAIL("the read did not go through the four 429s (%d)", fake_count("api key 429"));
  cl.CloseRecordedStream(sid);
  expect_all_closed(cl);
}

// Stop while a reader waits at the tail of an in-progress recording and the server stops answering altogether: Kodi
// closes a stream only once its read thread has left Read(), so the longest a single Read() can block after that is
// how long a Stop takes. Every request of the read's refresh used to take the full timeout (140 s at the 30 s
// default, found live; the fifteenth sweep's follow-up).
static void ip_blackhole_close(DispatcharrClient& cl, long limitMs)
{
  ctl("ip_reset=3");
  std::string err;
  int64_t sid = 0;
  if (!cl.OpenInProgressRecordingStream(7, sid, err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  ctl("ip_freeze=1"); // nothing new is ever listed: the reader ends up waiting at the tail
  std::atomic<bool> stop{false}, hung{false};
  std::atomic<long> worstAfterHang{0};
  std::thread reader(
      [&]
      {
        std::vector<uint8_t> buf(1 << 18);
        while (!stop)
        {
          const long r0 = ms();
          const bool during = hung;
          int n = cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size());
          const long took = ms() - r0;
          if ((during || hung) && took > worstAfterHang)
            worstAfterHang = took;
          if (n < 0)
            sleep_ms(20);
        }
      });
  sleep_ms(3000);
  ctl("api_hang=1");
  hung = true;
  sleep_ms(45000);
  stop = true;
  const long c0 = ms();
  cl.CloseRecordedStream(sid);
  expect_all_closed(cl);
  reader.join();
  INFO("ip blackhole: worst single Read() after the hang %ld ms; Close and the reader's exit took %ld ms",
       (long)worstAfterHang, ms() - c0);
  if (worstAfterHang > limitMs)
    FAIL("a Read() blocked %ld ms against a hung server (limit %ld): that is how long Stop waits", (long)worstAfterHang,
         limitMs);
  ctl("api_hang=0");
  ctl("ip_freeze=0");
}

// The in-progress recording's tail wait, unlike live_tail_bound's: one read that waits out the whole budget, never a
// -1, because Kodi reads a recording again after a -1 only while its players still hold data, so -1 slices ended
// playback a few seconds into a recorder stall (confirmed live, docs/CLOSED_ITEMS.md, "The in-progress tail wait hands
// back -1 every second"). 0 comes once the budget is used, and the same stream resumes when the recording grows again.
static void ip_tail_bound(DispatcharrClient& cl)
{
  ctl("ip_reset=3");
  std::string err;
  int64_t sid = 0;
  if (!cl.OpenInProgressRecordingStream(7, sid, err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  ctl("ip_freeze=1");
  std::vector<uint8_t> buf(1 << 18);
  long maxTailReadMs = 0, tailWaitMs = 0, waitBeforeFirstZero = -1, minusOnes = 0, bytes = 0;
  bool sawZero = false;
  const long phaseStart = ms();
  while (ms() - phaseStart < 30000 && !sawZero)
  {
    const long t0 = ms();
    const int n = cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size());
    const long took = ms() - t0;
    if (n > 0)
    {
      bytes += n;
      continue;
    }
    maxTailReadMs = std::max(maxTailReadMs, took);
    tailWaitMs += took;
    if (n < 0)
      minusOnes++;
    else
    {
      sawZero = true;
      waitBeforeFirstZero = tailWaitMs;
    }
  }
  INFO("ip tail bound: max read at the tail %ld ms, %ld -1 answers before the first 0, waited %ld ms in all, "
       "bytes before the tail %ld",
       maxTailReadMs, minusOnes, waitBeforeFirstZero, bytes);
  if (!sawZero)
    FAIL("no read ever returned 0 in 30 s: the budget never ended");
  if (minusOnes > 0)
    FAIL("%ld reads at the tail returned -1; Kodi ends a recording's playback once its queue drains after one",
         minusOnes);
  if (waitBeforeFirstZero >= 0 && waitBeforeFirstZero < 2000)
    FAIL("the stream gave up (0) after only %ld ms at the tail; the budget must not shrink", waitBeforeFirstZero);
  if (maxTailReadMs > 25000)
    FAIL("one read at the tail blocked for %ld ms, past the wait's own bound", maxTailReadMs);
  if (!(cl.OpenRecordedStreamCount() > 0))
    FAIL("the stream closed itself while waiting at the tail");

  ctl("ip_freeze=0");
  long resumed = 0;
  const long phase2 = ms();
  while (ms() - phase2 < 20000 && resumed == 0)
  {
    const int n = cl.ReadRecordedStream(sid, buf.data(), (unsigned)buf.size());
    if (n > 0)
      resumed += n;
  }
  INFO("ip tail bound: after the recording grew again %ld bytes arrived within %ld ms", resumed, ms() - phase2);
  if (resumed == 0)
    FAIL("the stream did not resume once new segments arrived");
}

// A recording row whose file does not exist: opening it must fail and tell the viewer why (the stub prints each
// notification as a "[notify]" line).
static void rec_open_missing(DispatcharrClient& cl)
{
  ctl("rec_status=404");
  std::string err;
  int64_t sid = 0;
  const bool ok = cl.OpenRecordingStream(5, sid, err);
  INFO("open of a recording with no file: ok=%d err=%s", ok, err.c_str());
  if (ok)
    FAIL("the open should have failed");
  ctl("rec_status=0");
}

// ---------------------------------------------------------------- several recorded streams at once
// Kodi 22 keeps the previous recorded stream open until it closes it itself, so a second open arrives while the first
// is playing and a Close for the old id can arrive after the next stream's open.
struct OpenStream
{
  int recId = 0;
  bool inProgress = false;
  int64_t sid = 0;
  int64_t pos = 0;
  uint8_t byteAt(int64_t o) const
  {
    return inProgress ? ip_byte(o, ip_tag(recId)) : rec_byte(o, rec_tag(recId));
  }
};

static bool open_stream(DispatcharrClient& cl, int recId, OpenStream& st)
{
  std::string err;
  st.recId = recId;
  st.inProgress = recId >= 7;
  st.pos = 0;
  const bool ok =
      st.inProgress ? cl.OpenInProgressRecordingStream(recId, st.sid, err) : cl.OpenRecordingStream(recId, st.sid, err);
  if (!ok)
    FAIL("open of recording %d: %s", recId, err.c_str());
  return ok;
}

// Reads `want` bytes from the stream's own position and checks each against its recording's pattern. A -1 is
// retried (a close or seek racing the read can still answer one), a 0 before `want` is a failure.
static int64_t read_verified(DispatcharrClient& cl, OpenStream& st, int64_t want)
{
  std::vector<uint8_t> buf(32768 + 3);
  int64_t got = 0;
  int retries = 0;
  while (got < want)
  {
    const unsigned ask = (unsigned)std::min<int64_t>((int64_t)buf.size(), want - got);
    const int n = cl.ReadRecordedStream(st.sid, buf.data(), ask);
    if (n < 0)
    {
      if (++retries > 400)
      {
        FAIL("recording %d (stream %lld): reads kept failing at %lld", st.recId, (long long)st.sid, (long long)st.pos);
        return got;
      }
      sleep_ms(20);
      continue;
    }
    if (n == 0)
    {
      FAIL("recording %d (stream %lld): unexpected end at %lld after %lld of %lld bytes", st.recId, (long long)st.sid,
           (long long)st.pos, (long long)got, (long long)want);
      return got;
    }
    for (int i = 0; i < n; i++)
      if (buf[i] != st.byteAt(st.pos + i))
      {
        FAIL("recording %d (stream %lld): byte mismatch at %lld (another stream's data, or a corrupted read)", st.recId,
             (long long)st.sid, (long long)(st.pos + i));
        return got;
      }
    st.pos += n;
    got += n;
  }
  return got;
}

// Opens the streams in order without closing any, reads them side by side, then closes them: `closeFirst` first.
static void multi_play(DispatcharrClient& cl, const std::vector<int>& recIds, size_t closeFirst)
{
  ctl("ip_reset=20");
  std::vector<OpenStream> streams(recIds.size());
  for (size_t i = 0; i < recIds.size(); i++)
    if (!open_stream(cl, recIds[i], streams[i]))
      return;
  for (size_t i = 0; i < streams.size(); i++)
    for (size_t j = i + 1; j < streams.size(); j++)
      if (streams[i].sid == streams[j].sid)
        FAIL("two open streams were given the same id %lld", (long long)streams[i].sid);
  if (cl.OpenRecordedStreamCount() != streams.size())
    FAIL("%zu streams open, the client counts %zu", streams.size(), cl.OpenRecordedStreamCount());

  for (auto& st : streams)
  {
    bool realTime = false;
    if (!cl.IsRecordedStreamRealTime(st.sid, realTime))
      FAIL("stream %lld is open but IsRecordedStreamRealTime does not know it", (long long)st.sid);
    else if (realTime != st.inProgress)
      FAIL("recording %d: real-time is %d, expected %d", st.recId, (int)realTime, (int)st.inProgress);
    DispatcharrClient::RecordedStreamTimes times;
    const auto lookup = cl.GetRecordedStreamTimes(st.sid, times);
    const auto want = st.inProgress ? DispatcharrClient::RecordedStreamLookup::kOk
                                    : DispatcharrClient::RecordedStreamLookup::kNoTimes;
    if (lookup != want)
      FAIL("recording %d: times lookup %d, expected %d", st.recId, (int)lookup, (int)want);
  }

  // Phase 1: all streams read at once, each from its own thread, with a poller on every stream's times and length as
  // Kodi does (it also keeps a paused stream's server-side key alive).
  std::atomic<bool> stop{false};
  std::thread poller(
      [&]
      {
        while (!stop)
        {
          for (auto& st : streams)
          {
            DispatcharrClient::RecordedStreamTimes times;
            cl.GetRecordedStreamTimes(st.sid, times);
            cl.GetRecordedStreamLength(st.sid);
          }
          sleep_ms(30);
        }
      });
  std::vector<std::thread> readers;
  for (auto& st : streams)
    readers.emplace_back([&cl, &st] { read_verified(cl, st, 200000); });
  for (auto& t : readers)
    t.join();

  // Phase 2: one stream moves while the other is left where it was, then it is the other's turn. Positions are per
  // stream: a seek or read on one must not move the other.
  OpenStream& a = streams[0];
  OpenStream& b = streams[streams.size() - 1];
  const int64_t bPosBefore = b.pos;
  const int64_t aSeek = cl.SeekRecordedStream(a.sid, 0, SEEK_SET);
  if (aSeek != 0)
    FAIL("seek on stream %lld returned %lld", (long long)a.sid, (long long)aSeek);
  a.pos = 0;
  read_verified(cl, a, 100000);
  if (&a != &b)
  {
    if (cl.SeekRecordedStream(b.sid, 0, SEEK_CUR) != bPosBefore)
      FAIL("a seek and reads on stream %lld moved stream %lld", (long long)a.sid, (long long)b.sid);
    read_verified(cl, b, 100000);
  }
  stop = true;
  poller.join();

  // Phase 3: Close in the chosen order. The other stream keeps working, and the closed id answers like an unknown one.
  OpenStream& first = streams[closeFirst % streams.size()];
  cl.CloseRecordedStream(first.sid);
  if (cl.OpenRecordedStreamCount() != streams.size() - 1)
    FAIL("%zu streams registered after one Close, expected %zu", cl.OpenRecordedStreamCount(), streams.size() - 1);
  std::vector<uint8_t> buf(1000);
  if (cl.ReadRecordedStream(first.sid, buf.data(), 1000) != 0)
    FAIL("a read on a closed id returned data or an error (Kodi retries -1 at once)");
  if (cl.SeekRecordedStream(first.sid, 0, SEEK_SET) != -1 || cl.GetRecordedStreamLength(first.sid) != -1)
    FAIL("seek or length on a closed id did not return -1");
  cl.CloseRecordedStream(first.sid); // a second Close of the same id is harmless
  bool unused = false;
  if (cl.IsRecordedStreamRealTime(first.sid, unused))
    FAIL("a closed id is still known");
  for (auto& st : streams)
  {
    if (&st == &first)
      continue;
    read_verified(cl, st, 50000);
    cl.CloseRecordedStream(st.sid);
  }
  expect_all_closed(cl);
  INFO("multi: %zu streams played and closed", streams.size());
}

// Playlist fetches plus recording lookups the fake has answered for one in-progress recording so far.
static long manifest_requests(int recId)
{
  const auto stats = nlohmann::json::parse(http("/__stats"), nullptr, false);
  const std::string base = "GET /api/channels/recordings/" + std::to_string(recId) + "/";
  long n = 0;
  for (const std::string& key : {base, base + "hls/index.m3u8"})
    if (stats.is_object() && stats.contains(key))
      n += stats[key].get<long>();
  return n;
}

// `durMs` of what Kodi does with open in-progress streams: a poller on every stream's times and length, and with
// `atTail` a reader per stream that reads on from where it is to the live edge and waits there (each wait forces
// refreshes). Not a SEEK_END: a read right after a seek that finds nothing is taken for Kodi's seek probe and ends
// with 0. Returns the manifest requests the recording cost meanwhile.
static long drive_streams(DispatcharrClient& cl, std::vector<OpenStream*> streams, int recId, long durMs, bool atTail)
{
  const long before = manifest_requests(recId);
  const long end = ms() + durMs;
  std::vector<std::thread> readers;
  if (atTail)
    for (auto* st : streams)
      readers.emplace_back(
          [&cl, st, end]
          {
            std::vector<uint8_t> buf(16384);
            while (ms() < end)
            {
              const int n = cl.ReadRecordedStream(st->sid, buf.data(), (unsigned)buf.size());
              if (n < 0)
              {
                sleep_ms(20);
                continue;
              }
              if (n == 0)
              {
                FAIL("recording %d (stream %lld): unexpected end at the tail", st->recId, (long long)st->sid);
                return;
              }
              for (int i = 0; i < n; i++)
                if (buf[i] != st->byteAt(st->pos + i))
                {
                  FAIL("recording %d (stream %lld): byte mismatch at %lld at the tail", st->recId, (long long)st->sid,
                       (long long)(st->pos + i));
                  return;
                }
              st->pos += n;
            }
          });
  while (ms() < end)
  {
    for (auto* st : streams)
    {
      DispatcharrClient::RecordedStreamTimes times;
      cl.GetRecordedStreamTimes(st->sid, times);
      cl.GetRecordedStreamLength(st->sid);
    }
    sleep_ms(30);
  }
  for (auto& t : readers)
    t.join();
  return manifest_requests(recId) - before;
}

// Two streams of one in-progress recording (Kodi 22 can hold both open) share its playlist fetch and lookup: the
// server sees about what one stream costs, not twice as much -- polled only, and with both reading at the tail.
// Before the sharing the two cost 2.0x (polled) and 2.1x (at the tail) what one did; with it 1.0x and 1.2x. Segments
// of 2 s, nearer Dispatcharr's 4 s than the fake's default: at the tail each stream re-checks once right after
// reading a new segment, and with the default's 300 ms that re-check, which nothing can share, is most of the traffic.
//
// At the tail "what one stream costs" is taken from the two streams' own refreshes, not from a run of one stream: a
// waiting stream asks every 250 ms plus the time the requests take, and the stream that reuses the other's answer skips
// that time, so on a busy machine a lone stream slows down and a pair does not. Measured against a lone run, the
// scenario failed once in a full ci.sh run, and every time with 30 to 45 ms added to each answer (1.6x), with the
// sharing intact.
static void ip_two_share(DispatcharrClient& cl)
{
  ctl("ip_seg_ms=2000&ip_reset=20");
  OpenStream a, b;
  if (!open_stream(cl, 7, a))
    return;
  const long durMs = getenv("SHARE_MS") ? atol(getenv("SHARE_MS")) : 8000;
  const long onePolled = drive_streams(cl, {&a}, 7, durMs, false);
  const long oneAtTail = drive_streams(cl, {&a}, 7, durMs, true);
  if (!open_stream(cl, 7, b))
    return;
  {
    std::lock_guard<std::mutex> lock(g_logWatchMutex);
    g_logWatch = "lookup and playlist from another stream";
    g_logWatchCount = 0;
  }
  const long twoAtTail = drive_streams(cl, {&a, &b}, 7, durMs, true);
  const long reused = g_logWatchCount;
  {
    std::lock_guard<std::mutex> lock(g_logWatchMutex);
    g_logWatch.clear();
  }
  // Polled after the tail, which leaves both near it: a stream well behind it refreshes only every 5 s
  // (dispatcharr::ChooseInProgressRefreshInterval()), so with the second one still at the start two streams cost about
  // what one does with or without the sharing.
  const long twoPolled = drive_streams(cl, {&a, &b}, 7, durMs, false);
  // A refresh of its own is two requests (the lookup and the playlist), so the two streams made twoAtTail / 2 + reused
  // refreshes, and one stream's half of them would have cost that many requests.
  const double oneStreamsCost = twoAtTail / 2.0 + reused;
  INFO("manifest requests in %ld ms: polled one=%ld two=%ld, at the tail one=%ld two=%ld (%ld refreshes reused, %.2fx)",
       durMs, onePolled, twoPolled, oneAtTail, twoAtTail, reused,
       oneStreamsCost > 0 ? twoAtTail / oneStreamsCost : 0.0);
  const double maxRatio = getenv("SHARE_MAX_RATIO") ? atof(getenv("SHARE_MAX_RATIO")) : 1.5;
  if (onePolled <= 0 || oneAtTail <= 0)
    FAIL("one stream made no manifest requests (polled %ld, at the tail %ld)", onePolled, oneAtTail);
  if (twoPolled > onePolled * maxRatio)
    FAIL("two polled streams made %ld manifest requests, one made %ld", twoPolled, onePolled);
  if (twoAtTail <= 0)
    FAIL("two streams at the tail made no manifest requests");
  // Without the sharing this is exactly 2.0x. With it 1.1x to 1.4x, up to 1.6x when every answer takes 150 ms longer:
  // two requests then take most of the 500 ms a fetch may be reused for.
  const double maxTailRatio = getenv("SHARE_MAX_TAIL_RATIO") ? atof(getenv("SHARE_MAX_TAIL_RATIO")) : 1.75;
  if (twoAtTail > oneStreamsCost * maxTailRatio)
    FAIL("two streams at the tail made %ld manifest requests and reused %ld refreshes, one stream's share is %.0f",
         twoAtTail, reused, oneStreamsCost);
  cl.CloseRecordedStream(a.sid);
  // The other stream refreshes on its own once its partner is gone.
  const long survivor = drive_streams(cl, {&b}, 7, 2000, true);
  if (survivor <= 0)
    FAIL("the remaining stream made no manifest requests after the other closed");
  cl.CloseRecordedStream(b.sid);
  expect_all_closed(cl);
}

// A reader well behind the tail of an in-progress recording, polled the way Kodi polls GetStreamTimes(): the refresh
// waits the longer interval there (dispatcharr::ChooseInProgressRefreshInterval()), yet the length still grows; after
// a seek to near the tail it is back to the short one, and a 404 far behind still gets its refresh in time. Before the
// interval depended on the distance, the polled phase cost 46 requests (23 refreshes of a lookup and a playlist); with
// it 4.
static void ip_far_poll(DispatcharrClient& cl)
{
  // 300 segments of 2 s: ten minutes of backlog, far more than the near-tail band.
  ctl("ip_seg_ms=2000&ip_reset=600");
  OpenStream a;
  if (!open_stream(cl, 7, a))
    return;
  const int64_t lengthBefore = cl.GetRecordedStreamLength(a.sid);
  const long farMs = 12000;
  const long far = drive_streams(cl, {&a}, 7, farMs, false);
  const int64_t lengthAfter = cl.GetRecordedStreamLength(a.sid);
  // Close to the tail: the seek is clamped one segment short of it.
  cl.SeekRecordedStream(a.sid, lengthAfter, SEEK_SET);
  const long nearMs = 6000;
  const long near = drive_streams(cl, {&a}, 7, nearMs, false);
  INFO("far-behind poll: %ld manifest requests in %ld ms (length %lld -> %lld), then %ld in %ld ms near the tail", far,
       farMs, (long long)lengthBefore, (long long)lengthAfter, near, nearMs);
  // Every 5 s: at most three refreshes of two requests in 12 s, with one of margin.
  if (far > 8)
    FAIL("a reader far behind the tail cost %ld manifest requests in %ld ms", far, farMs);
  if (lengthAfter <= lengthBefore)
    FAIL("the length did not grow while the reader was far behind (%lld -> %lld)", (long long)lengthBefore,
         (long long)lengthAfter);
  // Every 500 ms near the tail: about 24 requests in 6 s.
  if (near < 16)
    FAIL("near the tail the stream made only %ld manifest requests in %ld ms", near, nearMs);

  // Far behind again, past the seek's short window, and the recording is deleted: the read's 404 must still get its
  // refresh promptly, so the stream ends as gone (0, no message) before RecordPermanentReadFailure()'s 3 s run ends it
  // with "can't be read". The segment cache holds the one segment being read, so the read starts past it.
  cl.SeekRecordedStream(a.sid, 0, SEEK_SET);
  drive_streams(cl, {&a}, 7, 4000, false);
  cl.SeekRecordedStream(a.sid, lengthAfter / 2, SEEK_SET);
  drive_streams(cl, {&a}, 7, 3500, false);
  ctl("ip_state=deleted");
  const long notifiesBefore = g_notifyCount;
  std::vector<uint8_t> buf(16384);
  const long readStart = ms();
  int last = -1;
  while (ms() - readStart < 15000)
  {
    last = cl.ReadRecordedStream(a.sid, buf.data(), (unsigned)buf.size());
    if (last == 0)
      break;
    sleep_ms(last < 0 ? 100 : 0);
  }
  const long notified = g_notifyCount - notifiesBefore;
  INFO("deleted while far behind: read answered %d after %ld ms, %ld notification(s)", last, ms() - readStart,
       notified);
  if (last != 0)
    FAIL("a deleted recording's stream did not end (last read %d)", last);
  if (notified != 0)
    FAIL("a deleted recording ended with a notification (%s), not as gone", g_lastNotify.c_str());
  ctl("ip_state=");
  cl.CloseRecordedStream(a.sid);
  expect_all_closed(cl);
}

// An in-progress recording paused while the account's key is regenerated, where the keep-alive HEAD is the first
// request to be refused. That HEAD has no key recovery of its own, but its refusal was recorded as if one had just run,
// so the first lookup was held back 5 s; every request in between went out without a key and got 403, and a resume
// within that time ended the stream (docs/CLOSED_ITEMS.md, "A refused key on the
// keep-alive or probe HEAD counts as a recovery attempt").
// With `lookupFails` the first key lookup is answered 503 as well: the read must wait for the next one.
static void ip_paused_new_key(DispatcharrClient& cl, bool lookupFails)
{
  // Ten minutes of backlog, so the playlist is fetched every 5 s and the keep-alive (10 s after the last segment read)
  // falls due between two fetches; no new segments (a stalled source), whose size probes would put it off.
  ctl("ip_seg_ms=2000&ip_reset=600");
  ctl("ip_freeze=1");
  OpenStream a;
  if (!open_stream(cl, 7, a))
    return;
  auto poll = [&]
  {
    cl.GetRecordedStreamLength(a.sid);
    sleep_ms(50);
  };
  // Read on a little later than the open, so the two schedules are not in step: a fetch comes about 8 s after this
  // read.
  for (const long opened = ms(); ms() - opened < 2000;)
    poll();
  read_verified(cl, a, 65536);
  const long lastRead = ms();
  // The key changes right after a playlist fetch that leaves the keep-alive due before the next one.
  long fetches = manifest_requests(7);
  bool rotated = false;
  while (!rotated && ms() - lastRead < 9500)
  {
    poll();
    const long now = manifest_requests(7);
    if (now != fetches && ms() - lastRead > 5500)
    {
      sleep_ms(200); // the lookup's playlist fetch, if only the lookup was counted yet
      ctl("require_key=K2&api_keys_answer=K2");
      if (lookupFails)
        ctl("f_apikeys=refuse503&f_apikeys_n=1");
      rotated = true;
    }
    fetches = now;
  }
  if (!rotated)
    FAIL("the scenario's premise: no playlist fetch between 5.5 and 9.5 s after the last read");
  while (fake_count("refused key") == 0 && ms() - lastRead < 14000)
    poll();
  const int refusedHeads = fake_count("401 HEAD /hls/seg");
  INFO("key changed; first refusal %ld ms after the last read (%d on a HEAD)", ms() - lastRead, refusedHeads);
  if (refusedHeads == 0)
    FAIL("the scenario's premise: the first refused request was not the keep-alive HEAD");

  // The viewer resumes at once, on a segment the cache does not hold. Kodi ends a recording at the first read that
  // fails (seen live, Kodi 22.0 RC2), so one -1 here is a lost stream, however soon the next read would have succeeded.
  const long notifiesBefore = g_notifyCount;
  a.pos = cl.SeekRecordedStream(a.sid, cl.GetRecordedStreamLength(a.sid) / 2, SEEK_SET);
  std::vector<uint8_t> buf(16384);
  const long resumed = ms();
  long firstData = -1;
  int last = -1;
  while (ms() - resumed < 6000 && firstData < 0)
  {
    last = cl.ReadRecordedStream(a.sid, buf.data(), (unsigned)buf.size());
    if (last > 0)
      firstData = ms() - resumed;
    else
      break;
  }
  INFO("after the resume: first data in %ld ms, last read %d, %d key lookup(s)", firstData, last,
       fake_count("GET /api/accounts/api-keys/"));
  if (firstData < 0)
    FAIL("the resumed stream delivered nothing (last read %d)", last);
  else
  {
    for (int i = 0; i < last; i++)
      if (buf[i] != a.byteAt(a.pos + i))
      {
        FAIL("byte mismatch at %lld after the resume", (long long)(a.pos + i));
        break;
      }
    if (firstData > (lookupFails ? 2500 : 1500))
      FAIL("the account's new key was picked up only after %ld ms", firstData);
  }
  if (g_notifyCount != notifiesBefore)
    FAIL("a notification was shown (%s)", g_lastNotify.c_str());
  cl.CloseRecordedStream(a.sid);
  expect_all_closed(cl);
}

// The key refused with the login refused too (a deleted account, or its password and key changed together), so no
// lookup can ever answer: the first read may wait for one, but only briefly, the later ones must fail at once, a Close
// must not be held up, and the stream must end with its message. Waiting as for an outage held every read, and so Stop,
// 22 s.
static void rec_dead_account(DispatcharrClient& cl, int recId)
{
  // A finished recording is one ranged GET per read; an in-progress one needs a segment the cache does not hold.
  ctl("ip_seg_ms=2000&ip_reset=600");
  ctl("ip_freeze=1");
  OpenStream a, b;
  if (!open_stream(cl, recId, a) || !open_stream(cl, recId, b))
    return;
  read_verified(cl, a, 4096);
  ctl("require_key=K2&api_key_limit=1&refuse_token=A&refresh_status=401&login_status=401");
  for (auto* st : {&a, &b})
    cl.SeekRecordedStream(st->sid, cl.GetRecordedStreamLength(st->sid) / 2, SEEK_SET);
  const long notifiesBefore = g_notifyCount;
  std::vector<uint8_t> buf(16384);
  // Closed 300 ms into its read, as Stop does.
  long closeMs = -1;
  std::thread closer(
      [&]
      {
        sleep_ms(300);
        const long c0 = ms();
        cl.CloseRecordedStream(b.sid);
        closeMs = ms() - c0;
      });
  std::vector<uint8_t> otherBuf(16384);
  cl.ReadRecordedStream(b.sid, otherBuf.data(), (unsigned)otherBuf.size());
  closer.join();
  const long t0 = ms();
  long first = -1, slowestLater = 0;
  int last = -1;
  while (ms() - t0 < 12000 && last != 0)
  {
    const long r0 = ms();
    last = cl.ReadRecordedStream(a.sid, buf.data(), (unsigned)buf.size());
    const long took = ms() - r0;
    if (first < 0)
      first = took;
    else
      slowestLater = std::max(slowestLater, took);
    if (last > 0)
    {
      FAIL("a read returned %d bytes with the account refused", last);
      break;
    }
    if (last < 0)
      sleep_ms(100);
  }
  INFO("recording %d: close took %ld ms, first read %ld ms, slowest later read %ld ms, ended=%d after %ld ms, %d "
       "refused "
       "key(s)",
       recId, closeMs, first, slowestLater, last == 0, ms() - t0, fake_count("refused key"));
  if (closeMs > 4500)
    FAIL("a Close was held up %ld ms", closeMs);
  if (first > 4500 || slowestLater > 1000)
    FAIL("a read was held up (first %ld ms, later %ld ms)", first, slowestLater);
  if (last != 0 || g_notifyCount == notifiesBefore)
    FAIL("the stream did not end with its message (last read %d)", last);
  cl.CloseRecordedStream(a.sid);
  expect_all_closed(cl);
}

// Two streams of one finished recording as the key changes: one looks the new key up while the other's request, sent
// without a key, is still being refused (keyless_delay_ms). That refusal arrives with the new key already held, so it
// must be repeated with it, not reported.
static void rec_two_new_key(DispatcharrClient& cl)
{
  OpenStream a, b;
  if (!open_stream(cl, 5, a) || !open_stream(cl, 5, b))
    return;
  read_verified(cl, a, 4096);
  read_verified(cl, b, 4096);
  ctl("require_key=K2&api_keys_answer=K2&keyless_delay_ms=400");
  ctl("f_apikeys=refuse503&f_apikeys_n=1");
  std::atomic<int> bad{0};
  auto reader = [&](OpenStream& st, long delay)
  {
    sleep_ms(delay);
    std::vector<uint8_t> buf(16384);
    const int n = cl.ReadRecordedStream(st.sid, buf.data(), (unsigned)buf.size());
    if (n <= 0)
      ++bad;
  };
  std::thread ta(reader, std::ref(a), 0L), tb(reader, std::ref(b), 150L);
  ta.join();
  tb.join();
  INFO("two streams across a key change: %d failed read(s), %d key lookup(s)", bad.load(),
       fake_count("GET /api/accounts/api-keys/"));
  if (bad)
    FAIL("%d of 2 streams were lost although the new key was found", bad.load());
  cl.CloseRecordedStream(a.sid);
  cl.CloseRecordedStream(b.sid);
  expect_all_closed(cl);
}

// Two streams of one in-progress recording that disagree about one segment (the 2026-11-10 sweep): A gives up on
// segment K and merges it as a zero-byte placeholder after UnprobeableSegment.h's 30 s wait; B, opened while A waits,
// sizes K itself once it recovers, since it never takes another stream's placeholder (SegmentSizesKnownToCache()). From
// K on their byte offsets differ by K's size. Before the shared cache entry's append checked the join
// (dispatcharr::PlanInProgressSegmentCacheUpdateFor()), B's segments went onto the entry A had written, and a third
// open seeded from it found a hole: its read answered 0 at K, far short of the length it reported. About 45 s.
static void ip_cache_diverge(DispatcharrClient& cl)
{
  const int k = 9;
  ctl("ip_seg_ms=1000&ip_reset=5");
  ctl("ip_head_seq=" + std::to_string(k));
  ctl("ip_head_status=503");
  {
    std::lock_guard<std::mutex> lock(g_logWatchMutex);
    g_logWatch = "continuing past it as an empty segment";
    g_logWatchCount = 0;
  }
  OpenStream a, b, c;
  if (!open_stream(cl, 7, a))
    return;
  auto poll = [&cl](OpenStream& st)
  {
    DispatcharrClient::RecordedStreamTimes times;
    cl.GetRecordedStreamTimes(st.sid, times);
    return cl.GetRecordedStreamLength(st.sid);
  };
  // A reaches K and starts its wait; B opens while it is still waiting.
  const long openB = ms() + 20000;
  while (ms() < openB)
  {
    poll(a);
    sleep_ms(100);
  }
  if (!open_stream(cl, 7, b))
    return;
  const long giveUpDeadline = ms() + 40000;
  while (g_logWatchCount == 0 && ms() < giveUpDeadline)
  {
    poll(a);
    if (g_logWatchCount != 0)
      break; // A gave up: clear the fault before B's next probe
    poll(b);
    sleep_ms(100);
  }
  ctl("ip_head_status=0");
  ctl("ip_head_seq=");
  if (g_logWatchCount != 1)
    FAIL("expected one stream to give up on segment %d, %ld did", k, (long)g_logWatchCount);
  // B alone from here: it sizes K itself and appends to the entry A wrote.
  const long bAlone = ms() + 7000;
  while (ms() < bAlone)
  {
    poll(b);
    sleep_ms(100);
  }
  int64_t lenA = cl.GetRecordedStreamLength(a.sid);
  int64_t lenB = cl.GetRecordedStreamLength(b.sid);
  // B's lead is K's size less the one segment it usually trails A by (a few hundred bytes), so a B that refreshed a
  // moment before the newest segment trails by two and looks behind: once, on a loaded CI runner with the harness at
  // -O0 (2026-11-28). Then give it up to 20 s more to catch up; one that never does still fails below.
  for (const long deadline = ms() + 20000; lenB <= lenA && ms() < deadline;)
  {
    poll(b);
    sleep_ms(100);
    lenA = cl.GetRecordedStreamLength(a.sid);
    lenB = cl.GetRecordedStreamLength(b.sid);
  }
  INFO("A length %lld, B length %lld, seg_size(K)=%lld", (long long)lenA, (long long)lenB, (long long)seg_size(k));
  if (lenB <= lenA)
    FAIL("B (%lld) should have gone past A (%lld): the scenario no longer sets up the divergence", (long long)lenB,
         (long long)lenA);
  // A third open (Kodi 22's stream-details probe, or the next viewer) is seeded from the cache entry.
  if (!open_stream(cl, 7, c))
    return;
  const int64_t lenC = cl.GetRecordedStreamLength(c.sid);
  // Up to K every view holds the same bytes; past it the entry is one stream's view or the other's.
  read_verified(cl, c, ip_prefix()[k]);
  std::vector<uint8_t> buf(8192);
  int retries = 0;
  while (c.pos < lenC)
  {
    const int n = cl.ReadRecordedStream(c.sid, buf.data(), (unsigned)buf.size());
    if (n < 0 && ++retries <= 200)
    {
      sleep_ms(20);
      continue;
    }
    if (n <= 0)
    {
      FAIL("third open: read answered %d at %lld of the %lld bytes it reports (a hole in the shared segment cache)", n,
           (long long)c.pos, (long long)lenC);
      break;
    }
    c.pos += n;
  }
  INFO("third open read %lld of %lld", (long long)c.pos, (long long)lenC);
  cl.CloseRecordedStream(a.sid);
  cl.CloseRecordedStream(b.sid);
  cl.CloseRecordedStream(c.sid);
  {
    std::lock_guard<std::mutex> lock(g_logWatchMutex);
    g_logWatch.clear();
  }
  expect_all_closed(cl);
}

// Segment-size probes (HEADs on an in-progress recording's segments) the fake has answered so far.
static long segment_heads()
{
  const auto stats = nlohmann::json::parse(http("/__stats"), nullptr, false);
  return stats.is_object() && stats.contains("HEAD /hls/seg") ? stats["HEAD /hls/seg"].get<long>() : 0;
}

// Kodi 22's stream-details probe: a recording finishes while it is watched, and Kodi opens it again from two threads
// at once while its HLS folder is still there (so through the in-progress path). Those opens must take the segment
// sizes the watched stream already probed instead of sizing every segment again: before the finished recording's
// cache entry was kept, they cost 340 HEADs for an 11-minute recording on a real Kodi 22.
static void ip_finished_reopen(DispatcharrClient& cl)
{
  ctl("ip_reset=60"); // 200 segments already elapsed
  OpenStream a;
  const long headsBefore = segment_heads();
  if (!open_stream(cl, 7, a))
    return;
  read_verified(cl, a, 50000);
  ctl("ip_freeze=1");
  ctl("ip_state=completed");
  ctl("ip_endlist=1");
  // Read to the end, which the stream reaches only once it has seen the recording finished. The limit is on a stall
  // (no byte, and no end, for 20 s), not on the whole read: about 200 segments through the -O0 sanitizer build took
  // more than a flat 20 s on a loaded CI runner (2026-12-01), and locally under load every run was still advancing
  // when it ran out. The overall cap only keeps the failure inside run.sh's timeout.
  std::vector<uint8_t> buf(32768);
  const long hardDeadline = ms() + 90000;
  long lastProgress = ms();
  bool ended = false;
  while (!ended && ms() - lastProgress < 20000 && ms() < hardDeadline)
  {
    const int n = cl.ReadRecordedStream(a.sid, buf.data(), (unsigned)buf.size());
    if (n < 0)
    {
      sleep_ms(20);
      continue;
    }
    lastProgress = ms();
    if (n == 0)
    {
      ended = true;
      break;
    }
    for (int i = 0; i < n; i++)
      if (buf[i] != a.byteAt(a.pos + i))
      {
        FAIL("watched stream: byte mismatch at %lld", (long long)(a.pos + i));
        return;
      }
    a.pos += n;
  }
  if (!ended)
    FAIL("the watched stream never reached the end of the finished recording (at %lld)", (long long)a.pos);
  cl.CloseRecordedStream(a.sid);
  const long watchedHeads = segment_heads() - headsBefore;

  const long reopenBefore = segment_heads();
  OpenStream probes[2];
  std::vector<std::thread> openers;
  for (auto& p : probes)
    openers.emplace_back(
        [&cl, &p]
        {
          if (open_stream(cl, 7, p))
          {
            read_verified(cl, p, 50000);
            cl.CloseRecordedStream(p.sid);
          }
        });
  for (auto& t : openers)
    t.join();
  const long reopenHeads = segment_heads() - reopenBefore;
  INFO("segment HEADs: %ld while watched (%lld bytes to the end), %ld for two reopens after it finished", watchedHeads,
       (long long)a.pos, reopenHeads);
  if (watchedHeads < 150)
    FAIL("the watched stream sized only %ld segments; the reopen count below proves nothing", watchedHeads);
  if (reopenHeads > 10)
    FAIL("two reopens of the just-finished recording sized %ld segments again", reopenHeads);
  expect_all_closed(cl);
}

// A stream already playing must not wait for another stream's open: the second open's cold start (here a slow first
// playlist) holds no lock the first stream's reads need.
static void ip_open_while_playing(DispatcharrClient& cl)
{
  ctl("ip_reset=20");
  OpenStream a;
  if (!open_stream(cl, 7, a))
    return;
  std::atomic<bool> stop{false};
  std::atomic<long> longestReadMs{0};
  std::atomic<int64_t> bytes{0};
  std::thread reader(
      [&]
      {
        std::vector<uint8_t> buf(16384);
        while (!stop)
        {
          const long t0 = ms();
          const int n = cl.ReadRecordedStream(a.sid, buf.data(), (unsigned)buf.size());
          const long dt = ms() - t0;
          if (dt > longestReadMs)
            longestReadMs = dt;
          if (n > 0)
          {
            for (int i = 0; i < n; i++)
              if (buf[i] != a.byteAt(a.pos + i))
              {
                FAIL("playing stream: byte mismatch at %lld while another stream opened", (long long)(a.pos + i));
                return;
              }
            a.pos += n;
            bytes += n;
          }
          else
            sleep_ms(20);
        }
      });
  sleep_ms(300);
  ctl("ip_manifest_delay_ms_8=2500");
  OpenStream b;
  const long t0 = ms();
  const bool ok = open_stream(cl, 8, b);
  const long openMs = ms() - t0;
  ctl("ip_manifest_delay_ms_8=0");
  sleep_ms(300);
  stop = true;
  reader.join();
  INFO("second open took %ld ms; the playing stream's longest read was %ld ms, %lld bytes read", openMs,
       longestReadMs.load(), (long long)bytes.load());
  if (openMs < 2000)
    FAIL("the slow open finished in %ld ms; the delay on its playlist never applied, so this proves nothing", openMs);
  if (longestReadMs > 1500)
    FAIL("a read on the playing stream blocked for %ld ms while another stream opened", longestReadMs.load());
  if (bytes < 100000)
    FAIL("the playing stream read only %lld bytes while another stream opened", (long long)bytes.load());
  if (ok)
  {
    read_verified(cl, b, 50000);
    cl.CloseRecordedStream(b.sid);
  }
  cl.CloseRecordedStream(a.sid);
  expect_all_closed(cl);
}

// Close on streams that readers are in the middle of, from another thread, in an arbitrary order.
static void multi_close_race(DispatcharrClient& cl)
{
  ctl("ip_reset=20");
  for (int round = 0; round < 4; round++)
  {
    std::vector<OpenStream> streams(4);
    const int ids[4] = {5, 5, 7, 7};
    for (int i = 0; i < 4; i++)
      if (!open_stream(cl, ids[i], streams[i]))
        return;
    std::atomic<bool> stop{false};
    std::vector<std::thread> readers;
    for (auto& st : streams)
      readers.emplace_back(
          [&cl, &st, &stop]
          {
            std::vector<uint8_t> buf(8192);
            while (!stop)
            {
              const int n = cl.ReadRecordedStream(st.sid, buf.data(), (unsigned)buf.size());
              if (n < 0)
              {
                sleep_ms(10);
                continue;
              }
              if (n == 0)
              {
                // End of a completed recording, or the id was closed under this reader: a seek tells which.
                const int64_t np = cl.SeekRecordedStream(st.sid, 0, SEEK_SET);
                if (np < 0)
                  return;
                st.pos = np;
                continue;
              }
              for (int i = 0; i < n; i++)
                if (buf[i] != st.byteAt(st.pos + i))
                {
                  FAIL("recording %d: byte mismatch at %lld during the close race", st.recId, (long long)(st.pos + i));
                  return;
                }
              st.pos += n;
            }
          });
    sleep_ms(200 + 50 * round);
    const int order[4][4] = {{0, 1, 2, 3}, {3, 2, 1, 0}, {1, 3, 0, 2}, {2, 0, 3, 1}};
    for (int k = 0; k < 4; k++)
    {
      cl.CloseRecordedStream(streams[order[round][k]].sid);
      sleep_ms(30);
    }
    stop = true;
    for (auto& t : readers)
      t.join();
    expect_all_closed(cl);
  }
}

// Destroying the client with recorded streams still open: its destructor closes them all (no leaked handle, and the
// curl share is released afterwards). The leak check stays on for this one, unlike dtor_inflight.
static void multi_dtor(DispatcharrClient& cl)
{
  ctl("ip_reset=20");
  std::vector<OpenStream> streams(4);
  const int ids[4] = {5, 6, 7, 8};
  for (int i = 0; i < 4; i++)
    if (open_stream(cl, ids[i], streams[i]))
      read_verified(cl, streams[i], 20000);
  INFO("destroying the client with %zu recorded streams open", cl.OpenRecordedStreamCount());
}

// A short-bounded authentication behind another thread's login (docs/CLOSED_ITEMS.md, "A short-bounded call waits out
// another thread's full-timeout login or token refresh"). A background call allowed the full timeout (GetRecordings(),
// as the recordings thread makes) holds the auth flow lock across its token refresh; a call bounded to the short
// timeout then needs a token too. `close` and `catchup`: the refresh hangs for the whole timeout, and the stream's stop
// or the catch-up session must give up within its own bound (both once waited about 30 s on the lock). `handoff`: the
// refresh takes 2.5 s, and the short call must wait for it and then go on with the token it got, without a refresh of
// its own. `status`: after a short refresh of its own got no response, a give-up must report that (0), not "nothing
// known" (-1). `status_fresh`: the same give-up when the hung refresh is the first attempt since the open's successful
// login, so the last attempt's own status is -1; it must still report 0 (the branch's live check of the outage notice
// found it reporting -1, and the notice blamed the file server's port).
static void auth_flow_wait(DispatcharrClient& cl, const std::string& variant)
{
  std::string err;
  if (!cl.OpenLiveTimeshiftStream("uuid", err))
  {
    FAIL("open: %s", err.c_str());
    return;
  }
  const bool handoff = variant == "handoff";
  ctl(handoff ? "api_delay_ms=2500" : "api_hang=1");
  cl.InvalidateAccessToken();
  const long shortMs = dispatcharr::ShortRequestTimeoutMs(configuredTimeout());
  long armStatus = -1;
  if (variant == "status")
  {
    // A short refresh of its own times out first (the live reader's, in an outage), arming the cooldown that turns
    // only short callers away; the background call below then goes ahead and holds the lock.
    std::string armError;
    cl.EnsureAuthenticated(armError, shortMs, &armStatus);
    INFO("status: the arming short refresh reported %ld (%s)", armStatus, armError.c_str());
  }
  const long refreshesBefore = fake_stat("POST /api/accounts/token/refresh/");
  const long stopsBefore = fake_stat("action stop_buffer");
  std::thread background(
      [&cl]()
      {
        std::vector<dispatcharr::Recording> recordings;
        std::string e;
        const long t0 = ms();
        cl.GetRecordings(recordings, e);
        INFO("background GetRecordings returned after %ld ms: %s", ms() - t0, e.c_str());
      });
  sleep_ms(300);
  const long t0 = ms();
  std::string shortError;
  long shortStatus = -2;
  const bool status = variant == "status" || variant == "status_fresh";
  if (status)
  {
    cl.EnsureAuthenticated(shortError, shortMs, &shortStatus);
  }
  else if (variant == "catchup")
  {
    std::string url;
    if (cl.CreateCatchupSession("uuid", time(nullptr) - 3600, 30, url, shortError))
      FAIL("CreateCatchupSession succeeded while the API hung");
  }
  else
  {
    cl.CloseLiveTimeshiftStream();
  }
  const long took = ms() - t0;
  INFO("%s: the short-bounded call (bound %ld ms) took %ld ms: %s", variant.c_str(), shortMs, took, shortError.c_str());
  // the bound, plus slack for a loaded CI runner; before the fix this was the full 30 s
  if (took > shortMs + 1500)
    FAIL("the short-bounded call took %ld ms, its bound is %ld ms", took, shortMs);
  if ((variant == "catchup" || status) && shortError.find("another sign-in") == std::string::npos)
    FAIL("the error does not say it gave up on another sign-in: %s", shortError.c_str());
  // The give-up reports no response (0), which the live give-up reads as the whole server out of reach. -1 ("nothing
  // known") would have it blame the file server's port.
  if (variant == "status" && armStatus != 0)
    FAIL("expected status 0 from the arming refresh, saw %ld", armStatus);
  if (status && shortStatus != 0)
    FAIL("expected status 0 from the give-up, saw %ld", shortStatus);
  background.join();
  if (handoff)
  {
    const long refreshes = fake_stat("POST /api/accounts/token/refresh/") - refreshesBefore;
    const long stops = fake_stat("action stop_buffer") - stopsBefore;
    INFO("handoff: %ld refresh(es), %ld stop(s)", refreshes, stops);
    if (refreshes != 1)
      FAIL("expected the background refresh alone, saw %ld refreshes", refreshes);
    if (stops != 1)
      FAIL("the stop was not sent with the token the background refresh got (%ld stops)", stops);
  }
  ctl("api_hang=0");
  ctl("api_delay_ms=0");
}

int main(int argc, char** argv)
{
  InitKodiStub();
  curl_global_init(CURL_GLOBAL_ALL);
  g_port = atoi(argv[1]);
  std::string what = argv[2];
  const char* arg = argc > 3 ? argv[3] : nullptr;
  {
    auto* cl = new DispatcharrClient(cfg());
    if (what == "live")
      live_play(*cl, arg ? atoi(arg) : 8000, false);
    else if (what == "auth_flow_wait")
      auth_flow_wait(*cl, arg ? arg : "close");
    else if (what == "live_chaos")
      live_play(*cl, 8000, true);
    else if (what == "live_fault")
      live_play(*cl, atoi(argv[3]), false, argv[4]);
    else if (what == "live_tail_close")
      live_tail_close(*cl);
    else if (what == "live_tail_bound")
      live_tail_bound(*cl);
    else if (what == "live_stop_token")
      live_stop_token(*cl);
    else if (what == "live_paused_replaced")
      live_paused_replaced(*cl);
    else if (what == "live_paused_queue_stall")
      live_paused_queue_stall(*cl);
    else if (what == "live_edge_queue_stall")
      live_edge_queue_stall(*cl);
    else if (what == "live_fatal_ends")
      live_fatal_ends(*cl, arg ? arg : "tail");
    else if (what == "live_tail_ended")
      live_tail_ended(*cl);
    else if (what == "live_seek_probe")
      live_seek_probe(*cl);
    else if (what == "live_tail_giveup")
      live_tail_giveup(*cl);
    else if (what == "live_segment_recycled")
      live_segment_recycled(*cl);
    else if (what == "live_read_gap")
      live_read_gap(*cl);
    else if (what == "live_outage_handback")
      live_outage_handback(*cl);
    else if (what == "live_lost_notice")
      live_lost_notice(*cl);
    else if (what == "auth_refresh_rotated")
      auth_refresh_rotated(*cl);
    else if (what == "auth_refresh_500")
      auth_refresh_500(*cl, arg);
    else if (what == "auth_reauth_failed")
      auth_reauth_failed(*cl);
    else if (what == "live_blackhole_close")
      live_blackhole(*cl, false);
    else if (what == "live_blackhole_read")
      live_blackhole(*cl, true);
    else if (what == "rec_open_missing")
      rec_open_missing(*cl);
    else if (what == "rec_refused_key")
      rec_refused_key(*cl);
    else if (what == "ip_paused_new_key")
      ip_paused_new_key(*cl, arg && std::string(arg) == "lookup_fails");
    else if (what == "rec_dead_account")
      rec_dead_account(*cl, arg ? atoi(arg) : 5);
    else if (what == "rec_two_new_key")
      rec_two_new_key(*cl);
    else if (what == "rec_new_key_lookup_fails")
      rec_new_key_lookup_fails(*cl);
    else if (what == "rec_key_throttled")
      rec_key_throttled(*cl);
    else if (what == "rec_range_dropped")
      rec_range_dropped(*cl);
    else if (what == "ip_blackhole_close")
      ip_blackhole_close(*cl, arg ? atol(arg) : 4 * dispatcharr::ShortRequestTimeoutMs(configuredTimeout()));
    else if (what == "ip_tail_bound")
      ip_tail_bound(*cl);
    else if (what == "live_silent_open")
      silent_open(*cl, false);
    else if (what == "ip_silent_open")
      silent_open(*cl, true);
    else if (what == "live_fileserver_unreachable")
      live_fileserver_unreachable(*cl);
    else if (what == "live_refresh_throttle")
      live_refresh_throttle(*cl);
    else if (what == "live_times_close")
      live_times_close(*cl, arg && std::string(arg) == "reopen");
    else if (what == "live_manifest_route")
      live_manifest_route(*cl);
    else if (what == "live_manifest_route_etag")
      live_manifest_route_etag(*cl);
    else if (what == "live_route_cold_start")
      live_route_cold_start(*cl);
    else if (what == "live_route_lost_cold_start")
      live_route_lost_cold_start(*cl);
    else if (what == "live_slow_open")
      live_slow_open(*cl);
    else if (what == "live_late_start")
      live_late_start(*cl);
    else if (what == "live_start_retryable")
      live_start_retryable(*cl);
    else if (what == "ip_cascade")
      ip_cascade(*cl);
    else if (what == "ip_cold_probe_stall")
      ip_cold_probe_stall(*cl, arg ? arg : "hang");
    else if (what == "live_reopen")
    {
      for (int i = 0; i < 5; i++)
        live_play(*cl, 1500, false);
    }
    else if (what == "rec")
      rec_play(*cl, arg);
    else if (what == "ip")
      ip_play(*cl, arg ? atoi(arg) : 6000, argc > 4 ? argv[4] : nullptr, false);
    else if (what == "live_fault")
    {
    }
    else if (what == "ip_chaos")
      ip_play(*cl, 6000, nullptr, true);
    else if (what == "rec_two_same")
      multi_play(*cl, {5, 5}, 0);
    else if (what == "rec_two_distinct")
      multi_play(*cl, {5, 6}, 1);
    else if (what == "ip_two_same")
      multi_play(*cl, {7, 7}, 0);
    else if (what == "ip_two_distinct")
      multi_play(*cl, {7, 8}, 1);
    else if (what == "mixed")
    {
      // Both close orders: the completed stream first, then the in-progress one first.
      multi_play(*cl, {5, 7}, 0);
      multi_play(*cl, {5, 7}, 1);
      multi_play(*cl, {8, 6}, 0);
    }
    else if (what == "ip_open_while_playing")
      ip_open_while_playing(*cl);
    else if (what == "ip_two_share")
      ip_two_share(*cl);
    else if (what == "ip_far_poll")
      ip_far_poll(*cl);
    else if (what == "ip_finished_reopen")
      ip_finished_reopen(*cl);
    else if (what == "ip_cache_diverge")
      ip_cache_diverge(*cl);
    else if (what == "multi_close_race")
      multi_close_race(*cl);
    else if (what == "multi_dtor")
      multi_dtor(*cl);
    else if (what == "dtor_inflight")
    {
      // a stream left open at destruction: does anything leak or fault?
      std::string err;
      int64_t sid = 0;
      cl->OpenLiveTimeshiftStream("uuid", err);
      std::vector<uint8_t> b(65536);
      cl->ReadLiveTimeshiftStream(b.data(), 65536);
      cl->OpenRecordingStream(5, sid, err);
      cl->ReadRecordedStream(sid, b.data(), 1000);
      int64_t sid2 = 0;
      cl->OpenInProgressRecordingStream(7, sid2, err);
      cl->ReadRecordedStream(sid2, b.data(), 1000);
      cl->AbortInFlightRequests();
    }
    else
      FAIL("unknown scenario %s", what.c_str());
    long d0 = ms();
    delete cl;
    INFO("delete took %ld ms", ms() - d0);
  }
  printf("stats=%s\n", http("/__stats").c_str());
  printf("RESULT fails=%d\n", (int)g_fail);
  curl_global_cleanup();
  return g_fail ? 1 : 0;
}
