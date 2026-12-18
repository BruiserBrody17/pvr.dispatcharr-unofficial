#include "JsonResponse.h"

#include "small_stack.h"

#include <nlohmann/json.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

using namespace dispatcharr;

TEST_CASE("ParseJsonResponseBody parses an ordinary document", "[JsonResponse]")
{
  nlohmann::json out;
  std::string error;
  REQUIRE(ParseJsonResponseBody(R"({"results":[{"id":3,"name":"x"}],"next":null})", out, error));
  CHECK(out["results"][0]["id"] == 3);
  CHECK(error.empty());
}

TEST_CASE("ParseJsonResponseBody fails instead of throwing on malformed JSON", "[JsonResponse]")
{
  nlohmann::json out;
  std::string error;
  CHECK_FALSE(ParseJsonResponseBody("{\"a\":", out, error));
  CHECK(error.find("Failed to parse JSON response") == 0);
}

TEST_CASE("ParseJsonResponseBody fails instead of throwing on an integer beyond double range", "[JsonResponse]")
{
  // json::parse() throws out_of_range (406), not parse_error, for these; Request() used to catch only
  // parse_error, so a stored 10**400 in a JSON field reached std::terminate on a worker thread.
  const std::string huge(400, '9');
  const std::vector<std::string> bodies = {R"({"results":[{"custom_properties":{"x":)" + huge + R"(}}]})",
                                           "[-" + huge + "]", R"({"x":1e400})", R"({"x":-1e400})", huge};
  for (const std::string& body : bodies)
  {
    nlohmann::json out;
    std::string error;
    CHECK_NOTHROW(ParseJsonResponseBody(body, out, error));
    CHECK_FALSE(ParseJsonResponseBody(body, out, error));
    CHECK_FALSE(error.empty());
  }
}

TEST_CASE("ParseJsonResponseBody accepts the largest values a double can hold", "[JsonResponse]")
{
  nlohmann::json out;
  std::string error;
  CHECK(ParseJsonResponseBody(R"({"x":1e308,"y":18446744073709551615})", out, error));
}

TEST_CASE("SanitizeServerErrorBody keeps a short plain body as it is", "[JsonResponse]")
{
  CHECK(SanitizeServerErrorBody("{\"detail\":\"Not found.\"}") == "{\"detail\":\"Not found.\"}");
  CHECK(SanitizeServerErrorBody("") == "");
}

TEST_CASE("SanitizeServerErrorBody turns control characters into spaces", "[JsonResponse]")
{
  CHECK(SanitizeServerErrorBody("line1\nline2\r\n\ttab\x1b[31mred\x01\x7f") == "line1 line2   tab [31mred  ");
  std::string withNul = "a";
  withNul.push_back('\0');
  withNul += "b";
  CHECK(SanitizeServerErrorBody(withNul) == "a b");
}

TEST_CASE("SanitizeServerErrorBody turns C1 control characters into spaces", "[JsonResponse]")
{
  // U+009B (C2 9B) is CSI, a terminal escape on its own; U+0085 is NEL.
  CHECK(SanitizeServerErrorBody("a\xC2\x9B"
                                "31mb\xC2\x85"
                                "c") == "a 31mb c");
  // A stray 0x80-0x9F byte with no lead byte is the 8-bit form of the same controls.
  CHECK(SanitizeServerErrorBody("a\x9B"
                                "31m\x80"
                                "b") == "a 31m b");
}

TEST_CASE("SanitizeServerErrorBody keeps characters whose UTF-8 has 0x80-0x9F continuation bytes", "[JsonResponse]")
{
  // U+00A0 (C2 A0) is not a control; U+0100 is C4 80, U+2014 is E2 80 94, U+1F600 is F0 9F 98 80.
  const std::string text = "\xC2\xA0\xC4\x80\xE2\x80\x94\xF0\x9F\x98\x80";
  CHECK(SanitizeServerErrorBody(text) == text);
}

TEST_CASE("SanitizeServerErrorBody cuts a long body at the limit and says how much was dropped", "[JsonResponse]")
{
  const std::string big(10000, 'x');
  const std::string out = SanitizeServerErrorBody(big);
  CHECK(out.substr(0, 512) == std::string(512, 'x'));
  CHECK(out.find("9488 more bytes not shown") != std::string::npos);
  CHECK(out.size() < 600);
  // Exactly at the limit: nothing is dropped, no note.
  CHECK(SanitizeServerErrorBody(std::string(512, 'y')) == std::string(512, 'y'));
  CHECK(SanitizeServerErrorBody(std::string(513, 'y')).find("1 more bytes") != std::string::npos);
}

TEST_CASE("SanitizeServerErrorBody never cuts a UTF-8 sequence in half", "[JsonResponse]")
{
  // 511 ASCII bytes then a two-byte character straddling the 512 limit: the whole character is dropped.
  std::string body(511, 'a');
  body += "\xC3\xA9"; // bytes 511 and 512
  body += "tail";
  const std::string out = SanitizeServerErrorBody(body);
  CHECK(out.substr(0, 511) == std::string(511, 'a'));
  CHECK(static_cast<unsigned char>(out[511]) != 0xC3); // no dangling lead byte
  // A four-byte character cut after its first byte, the same way.
  std::string wide(510, 'a');
  wide += "\xF0\x9F\x93\xBA";
  wide += "tail";
  const std::string wideOut = SanitizeServerErrorBody(wide);
  CHECK(wideOut.substr(0, 510) == std::string(510, 'a'));
  CHECK(wideOut.find('\xF0') == std::string::npos);
}

TEST_CASE("SanitizeServerErrorBody turns every control character, including 0x1E and 0x1F, into a space",
          "[JsonResponse]")
{
  CHECK(SanitizeServerErrorBody(std::string("a\x1f"
                                            "b\x1e"
                                            "c\x01"
                                            "d\x7f"
                                            "e")) == "a b c d e");
}

TEST_CASE("ParseJsonOrDiscarded parses a document and discards a malformed one without throwing", "[JsonResponse]")
{
  const nlohmann::json doc = ParseJsonOrDiscarded(R"({"a": [1, 2]})");
  REQUIRE(doc.is_object());
  CHECK(doc["a"].size() == 2);
  CHECK(ParseJsonOrDiscarded("{not json").is_discarded());
  CHECK(ParseJsonOrDiscarded("").is_discarded());
  // json::parse() with exceptions on throws out_of_range for this; the non-throwing parse discards it instead.
  CHECK(ParseJsonOrDiscarded("[1" + std::string(400, '0') + "]").is_discarded());
}

TEST_CASE("DumpJson writes what json::dump() writes", "[JsonResponse]")
{
  const nlohmann::json doc = {{"version", 1}, {"done", true}, {"pending", {3, 4}}};
  CHECK(DumpJson(doc) == doc.dump());
  CHECK(ParseJsonOrDiscarded(DumpJson(doc)) == doc);
}

namespace
{

// `levels` arrays deep around a 0, as text.
std::string NestedArrayText(std::size_t levels)
{
  return std::string(levels, '[') + "0" + std::string(levels, ']');
}

// How many containers deep `doc` goes, walked without recursing.
std::size_t MaxDepth(const nlohmann::json& doc)
{
  std::size_t deepest = 0;
  std::vector<std::pair<const nlohmann::json*, std::size_t>> pending{{&doc, 0}};
  while (!pending.empty())
  {
    const auto [node, depth] = pending.back();
    pending.pop_back();
    if (!node->is_structured())
      continue;
    deepest = std::max(deepest, depth + 1);
    for (const auto& child : *node)
      pending.emplace_back(&child, depth + 1);
  }
  return deepest;
}

} // namespace

// The 2026-11-28 security sweep: the reusable answer deep-copied a parsed core-settings or users/me answer, and
// nlohmann's copy recurses once per level, so `[[[...]]]` crashed Kodi on every connect (docs/CLOSED_ITEMS.md).
TEST_CASE("ParseJsonResponseBody cuts a deep value off at the bound and keeps the rest of the document",
          "[JsonResponse]")
{
  nlohmann::json out;
  std::string error;
  bool dropped = false;
  const std::string deep = NestedArrayText(static_cast<std::size_t>(dispatcharr_test::kDeepNestingLevels));
  REQUIRE(ParseJsonResponseBody(R"([{"id":1},{"id":2,"extra":)" + deep + R"(,"title":"Show B"},{"id":3}])", out, error,
                                &dropped));
  CHECK(dropped);
  CHECK(MaxDepth(out) == kMaxJsonNestingDepth);
  REQUIRE(out.size() == 3);
  CHECK(out[1]["id"] == 2);
  CHECK(out[1]["title"] == "Show B");
  CHECK(out[2]["id"] == 3);
  REQUIRE(ParseJsonResponseBody("[1," + deep + ",2]", out, error, &dropped));
  CHECK(dropped);
  CHECK(MaxDepth(out) == kMaxJsonNestingDepth);
  REQUIRE(out.size() == 3);
  CHECK(out[0] == 1);
  CHECK(out[2] == 2);
  // The first container past the bound goes whole: an object member with its key, an array element from its array.
  REQUIRE(ParseJsonResponseBody(R"({"a":{"b":{"c":1}},"d":2})", out, error, &dropped, 2));
  CHECK(dropped);
  CHECK(out == nlohmann::json({{"a", nlohmann::json::object()}, {"d", 2}}));
  REQUIRE(ParseJsonResponseBody("[1,[2],3]", out, error, &dropped, 1));
  CHECK(out == nlohmann::json({1, 3}));
}

TEST_CASE("ParseJsonResponseBody keeps a document at the depth bound and reports nothing left out", "[JsonResponse]")
{
  nlohmann::json out;
  std::string error;
  bool dropped = true;
  REQUIRE(ParseJsonResponseBody(NestedArrayText(kMaxJsonNestingDepth), out, error, &dropped));
  CHECK_FALSE(dropped);
  std::size_t depth = 0;
  for (const nlohmann::json* level = &out; level->is_array(); level = &(*level)[0])
    ++depth;
  CHECK(depth == kMaxJsonNestingDepth);
  // One level more: the innermost array goes, so the one around it is left empty.
  REQUIRE(ParseJsonResponseBody(NestedArrayText(kMaxJsonNestingDepth + 1), out, error, &dropped));
  CHECK(dropped);
  // Inside a left-out subtree its own containers are skipped too, and the parse picks up again where it closes.
  REQUIRE(ParseJsonResponseBody(R"({"a":[[[[1]]],2],"b":{"c":3}})", out, error, &dropped, 2));
  CHECK(dropped);
  CHECK(out == nlohmann::json({{"a", {2}}, {"b", {{"c", 3}}}}));
}

TEST_CASE("ParseJsonResponseBody's answer to a deep document copies on a 1 MiB thread stack", "[JsonResponse]")
{
  nlohmann::json out;
  std::string error;
  REQUIRE(ParseJsonResponseBody(R"([{"key":"system_settings","value":{"time_zone":"UTC","x":)" +
                                    NestedArrayText(static_cast<std::size_t>(dispatcharr_test::kDeepNestingLevels)) +
                                    "}}]",
                                out, error));
  std::string zone;
  std::string dumped;
  REQUIRE(dispatcharr_test::RunOnSmallStack(
      [&]
      {
        const nlohmann::json copy = out;
        zone = copy[0]["value"]["time_zone"].get<std::string>();
        dumped = copy.dump();
      }));
  CHECK(zone == "UTC");
  CHECK(dumped.size() < 300);
}

// The 2026-11-28 security sweep: a 32 MiB body of empty arrays parsed to 548 MiB.
TEST_CASE("ParseJsonResponseBody fails a document with more values than the bound", "[JsonResponse]")
{
  nlohmann::json out = nlohmann::json::object();
  std::string error;
  // [1,2,3]: the array and its three numbers. {"a":1}: the object, its key and the number.
  CHECK(ParseJsonResponseBody("[1,2,3]", out, error, nullptr, kMaxJsonNestingDepth, 4));
  CHECK(ParseJsonResponseBody(R"({"a":1})", out, error, nullptr, kMaxJsonNestingDepth, 3));
  CHECK_FALSE(ParseJsonResponseBody("[1,2,3,4]", out, error, nullptr, kMaxJsonNestingDepth, 4));
  CHECK(error == "Failed to parse JSON response: it holds more than 4 values");
  CHECK_FALSE(ParseJsonResponseBody(R"({"a":1,"b":2})", out, error, nullptr, kMaxJsonNestingDepth, 4));
  CHECK(out == nlohmann::json({{"a", 1}}));
  // A left-out subtree builds nothing and does not count.
  CHECK(ParseJsonResponseBody("[1," + NestedArrayText(100) + "]", out, error, nullptr, 1, 2));
  // Nor do the keys of a left-out object (the 2026-12-18 test-effectiveness sweep: arrays have no keys, so the case
  // above could not see keys being counted before the depth check).
  bool dropped = false;
  CHECK(ParseJsonResponseBody(R"({"a":{"b":1,"c":2,"d":3}})", out, error, &dropped, 1, 2));
  CHECK(dropped);
  // The default bound follows the byte ceiling: at 3 bytes a value, a body at the ceiling would pass it.
  CHECK(kMaxJsonResponseValues == kMaxJsonResponseBytes / 10);
}

TEST_CASE("ParseJsonResponseBody builds what json::parse builds", "[JsonResponse]")
{
  const std::vector<std::string> documents = {
      R"({"results":[{"id":3,"name":"x","tags":[],"meta":{}}],"next":null,"count":1})",
      R"([true,false,null,-1,0,1.5,-2.25e10,18446744073709551615,-9223372036854775808,"\u00e9\n"])",
      R"({"a":1,"a":2,"b":{"a":3,"a":[4]}})", // a later duplicate key replaces an earlier one
      R"([[],{},[[]],[{}],{"":""}])",
      "\"just a string\"",
      "42",
      "  {\"padded\": [ 1 , 2 ] }  ",
  };
  for (const std::string& doc : documents)
  {
    INFO(doc);
    nlohmann::json out;
    std::string error;
    bool dropped = true;
    REQUIRE(ParseJsonResponseBody(doc, out, error, &dropped));
    CHECK_FALSE(dropped);
    CHECK(out == nlohmann::json::parse(doc));
  }
  nlohmann::json out = 7;
  std::string error;
  for (const char* bad : {"", "[1,", "{\"a\" 1}", "[1] 2", "nul", "{\"a\":1,}"})
  {
    INFO(bad);
    CHECK_FALSE(ParseJsonResponseBody(bad, out, error));
    CHECK(error.rfind("Failed to parse JSON response: ", 0) == 0);
  }
  CHECK(out == 7); // untouched by a failed parse
}
