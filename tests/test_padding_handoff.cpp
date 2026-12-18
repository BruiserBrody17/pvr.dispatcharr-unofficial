#include "PaddingHandoff.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace dispatcharr;

namespace
{
PaddingHandoff Sample()
{
  PaddingHandoff h;
  h.host = "server-b.example";
  h.port = 9191;
  h.useHttps = true;
  h.username = "kodi";
  h.pre = true;
  return h;
}
} // namespace

TEST_CASE("a handoff survives the round trip through its file", "[PaddingHandoff]")
{
  PaddingHandoff parsed;
  REQUIRE(ParsePaddingHandoff(SerializePaddingHandoff(Sample()), parsed));
  CHECK(parsed.host == "server-b.example");
  CHECK(parsed.port == 9191);
  CHECK(parsed.useHttps);
  CHECK(parsed.username == "kodi");
  CHECK(parsed.pre);
  CHECK_FALSE(parsed.post);
  CHECK(parsed.Any());
  CHECK_FALSE(PaddingHandoff{}.Any());
}

TEST_CASE("a post-padding-only handoff survives the round trip", "[PaddingHandoff]")
{
  // The case above only carries pre; a post edit handed to the next instance must not come back as no edit (the
  // 2026-12-18 test-effectiveness sweep).
  PaddingHandoff h = Sample();
  h.pre = false;
  h.post = true;
  PaddingHandoff parsed;
  REQUIRE(ParsePaddingHandoff(SerializePaddingHandoff(h), parsed));
  CHECK_FALSE(parsed.pre);
  CHECK(parsed.post);
  CHECK(parsed.Any());
}

TEST_CASE("a damaged or foreign handoff file is dropped whole", "[PaddingHandoff]")
{
  PaddingHandoff out = Sample();
  out.host = "unchanged";
  const char* bad[] = {
      "",
      "{",
      "[]",
      "7",
      R"({"host":"h","port":1,"use_https":false,"username":"u","pre":true})",                // no post
      R"({"host":"h","port":"1","use_https":false,"username":"u","pre":true,"post":false})", // port as text
      R"({"host":"h","port":1.5,"use_https":false,"username":"u","pre":true,"post":false})", // port not whole
      R"({"host":1,"port":1,"use_https":false,"username":"u","pre":true,"post":false})",     // host not text
      R"({"host":"h","port":1,"use_https":0,"username":"u","pre":true,"post":false})",       // flag not boolean
      R"({"host":"h","port":1,"use_https":false,"username":"u","pre":1,"post":false})",
  };
  for (const char* text : bad)
  {
    INFO(text);
    CHECK_FALSE(ParsePaddingHandoff(text, out));
    CHECK(out.host == "unchanged"); // left as it was
  }
}

TEST_CASE("a handoff applies only to the server and account it was made for", "[PaddingHandoff]")
{
  const PaddingHandoff h = Sample();
  CHECK(PaddingHandoffAppliesTo(h, "server-b.example", 9191, true, "kodi"));
  CHECK_FALSE(PaddingHandoffAppliesTo(h, "server-a.example", 9191, true, "kodi"));
  CHECK_FALSE(PaddingHandoffAppliesTo(h, "server-b.example", 9192, true, "kodi"));
  CHECK_FALSE(PaddingHandoffAppliesTo(h, "server-b.example", 9191, false, "kodi"));
  CHECK_FALSE(PaddingHandoffAppliesTo(h, "server-b.example", 9191, true, "other"));
}
