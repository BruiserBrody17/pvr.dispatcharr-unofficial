#pragma once

#include "StringUtil.h"

#include <cstddef>
#include <string>

namespace dispatcharr
{

// What the Host setting really names, see NormalizeHostSetting().
struct HostSetting
{
  std::string host;
  int port = 0;       // the port typed into the Host field, 0 when there was none
  bool https = false; // the Host field said https://
};

// The Host setting is free text, and an address pasted from a browser is the likely mistake: "http://name:9191/" was
// bracketed as an IPv6 literal by FormatHostForUrl() and "name/" sent the login, password included, to port 80 of that
// host. So surrounding blanks, an http(s) scheme, everything from the first '/', '?' or '#', and a ":port" are taken
// off. The port and an https scheme are reported rather than dropped: ignoring a typed https:// would send the password
// in clear text.
//
// Only a single colon is a port separator outside brackets, since an IPv6 literal has at least two. Anything not
// understood (a port that is no number, an account name before an '@') is returned as typed, to fail as it always has
// rather than be guessed at.
inline HostSetting NormalizeHostSetting(const std::string& typed)
{
  const auto isBlank = [](char c) { return static_cast<unsigned char>(c) <= 0x20; };
  std::size_t begin = 0, end = typed.size();
  while (begin < end && isBlank(typed[begin]))
    ++begin;
  while (end > begin && isBlank(typed[end - 1]))
    --end;
  const std::string trimmed = typed.substr(begin, end - begin);

  HostSetting result;
  std::string rest = trimmed;
  const std::string lower = ToLower(trimmed);
  if (lower.rfind("https://", 0) == 0)
  {
    result.https = true;
    rest = trimmed.substr(8);
  }
  else if (lower.rfind("http://", 0) == 0)
  {
    rest = trimmed.substr(7);
  }
  rest = rest.substr(0, rest.find_first_of("/?#"));

  const HostSetting asTyped{trimmed, 0, false};
  if (rest.empty() || rest.find('@') != std::string::npos)
    return asTyped;

  std::size_t colon = std::string::npos;
  if (rest.front() == '[')
  {
    const std::size_t close = rest.find(']');
    if (close == std::string::npos)
      return asTyped;
    if (close + 1 < rest.size())
    {
      if (rest[close + 1] != ':')
        return asTyped;
      colon = close + 1;
    }
  }
  else if (rest.find(':') == rest.rfind(':'))
  {
    colon = rest.find(':');
  }

  if (colon != std::string::npos)
  {
    const std::string portText = rest.substr(colon + 1);
    int port = 0;
    for (const char c : portText)
    {
      if (c < '0' || c > '9')
        return asTyped;
      port = port * 10 + (c - '0');
      if (port > 65535)
        return asTyped;
    }
    if (colon == 0 || (!portText.empty() && port == 0))
      return asTyped;
    result.port = port;
    rest.resize(colon);
  }
  result.host = rest;
  return result;
}

} // namespace dispatcharr
