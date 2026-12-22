#include "HostSetting.h"

#include <catch2/catch_test_macros.hpp>

using namespace dispatcharr;

namespace
{
void CheckHost(const std::string& typed, const std::string& host, int port = 0, bool https = false)
{
  INFO("typed: '" << typed << "'");
  const HostSetting got = NormalizeHostSetting(typed);
  CHECK(got.host == host);
  CHECK(got.port == port);
  CHECK(got.https == https);
}
} // namespace

TEST_CASE("NormalizeHostSetting leaves a plain host as typed", "[HostSetting]")
{
  CheckHost("dispatcharr.example", "dispatcharr.example");
  CheckHost("192.0.2.10", "192.0.2.10");
  CheckHost("Server", "Server");
  CheckHost("", "");
}

TEST_CASE("NormalizeHostSetting takes off blanks, a scheme and a path", "[HostSetting]")
{
  CheckHost("  name\t", "name");
  CheckHost("http://name", "name");
  CheckHost("HTTP://name/", "name");
  CheckHost("name/", "name");
  CheckHost("name/web/index.html?x=1#y", "name");
  CheckHost("name?x", "name");
}

TEST_CASE("NormalizeHostSetting reports a typed port", "[HostSetting]")
{
  CheckHost("name:9191", "name", 9191);
  CheckHost(" http://192.0.2.10:8080/ ", "192.0.2.10", 8080);
  CheckHost("name:", "name");
  CheckHost("name:65535", "name", 65535);
}

TEST_CASE("NormalizeHostSetting reports https, so the password is not sent in clear text", "[HostSetting]")
{
  CheckHost("https://name", "name", 0, true);
  CheckHost("HTTPS://name:8443/x", "name", 8443, true);
}

TEST_CASE("NormalizeHostSetting never reads an IPv6 literal's groups as a port", "[HostSetting]")
{
  CheckHost("::1", "::1");
  CheckHost("2001:db8::9191", "2001:db8::9191");
  CheckHost("[::1]", "[::1]");
  CheckHost("[2001:db8::1]:9191", "[2001:db8::1]", 9191);
  CheckHost("http://[::1]:9191/", "[::1]", 9191);
}

TEST_CASE("NormalizeHostSetting returns what it does not understand as typed", "[HostSetting]")
{
  for (const char* typed : {"name:abc", "name:0", "name:65536", "name:99999999999999999999", ":9191", "user@name",
                            "https://user@name", "[::1", "[::1]x", "http://", "/"})
    CheckHost(typed, typed);
}
