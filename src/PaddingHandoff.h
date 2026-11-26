#pragma once

#include "JsonResponse.h"

#include <nlohmann/json.hpp>

#include <string>

namespace dispatcharr
{

// A DVR padding edit left for the next instance to push, saved as padding_handoff.json in the addon's user directory.
//
// One dialog save that changes the server and the padding is delivered setting by setting to the instance still
// connected to the server being left (the connection settings first, in settings.xml order), and Kodi restarts the
// instance only after the last one. Pushing the padding there changed the old server and not the new one, whose value
// the next instance then synced over Kodi's (docs/CLOSED_ITEMS.md, "Changing the server and the DVR padding in one save
// writes the padding to the server being left"). So the old instance records which sides were edited and for which
// server, and the next one pushes Kodi's value for them before it syncs from the server. A file, not a hidden setting:
// OnAddonSettingChanged() must never write a setting (see its connection branch's comment).
//
// Only the sides are kept, not the values: Kodi's own setting holds the user's latest value when the next instance
// reads it.
struct PaddingHandoff
{
  std::string host;
  int port = 0;
  bool useHttps = false;
  std::string username;
  bool pre = false;
  bool post = false;

  bool Any() const
  {
    return pre || post;
  }
};

inline std::string SerializePaddingHandoff(const PaddingHandoff& handoff)
{
  nlohmann::json j = {{"host", handoff.host},         {"port", handoff.port}, {"use_https", handoff.useHttps},
                      {"username", handoff.username}, {"pre", handoff.pre},   {"post", handoff.post}};
  return DumpJson(j);
}

// False for anything that is not a whole, well-typed record: a half-written or foreign file is dropped, not guessed at.
inline bool ParsePaddingHandoff(const std::string& text, PaddingHandoff& out)
{
  const nlohmann::json j = ParseJsonOrDiscarded(text);
  if (!j.is_object())
    return false;
  const auto host = j.find("host");
  const auto port = j.find("port");
  const auto useHttps = j.find("use_https");
  const auto username = j.find("username");
  const auto pre = j.find("pre");
  const auto post = j.find("post");
  if (host == j.end() || !host->is_string() || port == j.end() || !port->is_number_integer() || useHttps == j.end() ||
      !useHttps->is_boolean() || username == j.end() || !username->is_string() || pre == j.end() ||
      !pre->is_boolean() || post == j.end() || !post->is_boolean())
    return false;
  PaddingHandoff parsed;
  parsed.host = host->get<std::string>();
  parsed.port = port->get<int>();
  parsed.useHttps = useHttps->get<bool>();
  parsed.username = username->get<std::string>();
  parsed.pre = pre->get<bool>();
  parsed.post = post->get<bool>();
  out = parsed;
  return true;
}

// Whether the instance now configured is the one the edit was made for. Not, if the settings moved on again before a
// new instance started (a later save, or a file left behind by a crash): the padding then belongs to a server the user
// did not set it for.
inline bool PaddingHandoffAppliesTo(const PaddingHandoff& handoff, const std::string& host, int port, bool useHttps,
                                    const std::string& username)
{
  return handoff.host == host && handoff.port == port && handoff.useHttps == useHttps && handoff.username == username;
}

} // namespace dispatcharr
