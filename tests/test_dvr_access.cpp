#include "DvrAccess.h"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

using namespace dispatcharr;
using nlohmann::json;

TEST_CASE("an admin always manages the DVR, whatever custom_properties says", "[DvrAccess]")
{
  CHECK(ComputeDvrAccess(10, "") == DvrAccess::kManage);
  CHECK(ComputeDvrAccess(10, "none") == DvrAccess::kManage);
  CHECK(ComputeDvrAccess(10, "view") == DvrAccess::kManage);
}

TEST_CASE("a streamer has no DVR access, even when custom_properties grants it", "[DvrAccess]")
{
  CHECK(ComputeDvrAccess(0, "") == DvrAccess::kNone);
  CHECK(ComputeDvrAccess(0, "manage") == DvrAccess::kNone);
}

TEST_CASE("a standard user takes custom_properties.dvr_access, and an unset one is view-only", "[DvrAccess]")
{
  CHECK(ComputeDvrAccess(1, "manage") == DvrAccess::kManage);
  CHECK(ComputeDvrAccess(1, "view") == DvrAccess::kView);
  CHECK(ComputeDvrAccess(1, "none") == DvrAccess::kNone);
  // The case this exists for: nobody configured it, so the server says "view".
  CHECK(ComputeDvrAccess(1, "") == DvrAccess::kView);
  CHECK(ComputeDvrAccess(1, "bogus") == DvrAccess::kView);
  CHECK(ComputeDvrAccess(5, "") == DvrAccess::kView);
}

TEST_CASE("only manage can manage the DVR", "[DvrAccess]")
{
  CHECK(CanManageDvr(DvrAccess::kManage));
  CHECK_FALSE(CanManageDvr(DvrAccess::kView));
  CHECK_FALSE(CanManageDvr(DvrAccess::kNone));
}

TEST_CASE("ParseDvrAccessFromUserJson reads user_level and custom_properties.dvr_access", "[DvrAccess]")
{
  DvrAccess out = DvrAccess::kManage;
  REQUIRE(ParseDvrAccessFromUserJson(json{{"user_level", 1}, {"custom_properties", {{"dvr_access", "manage"}}}}, out));
  CHECK(out == DvrAccess::kManage);

  REQUIRE(ParseDvrAccessFromUserJson(json{{"user_level", 1}, {"custom_properties", json::object()}}, out));
  CHECK(out == DvrAccess::kView);

  REQUIRE(ParseDvrAccessFromUserJson(json{{"user_level", 1}}, out));
  CHECK(out == DvrAccess::kView);

  REQUIRE(ParseDvrAccessFromUserJson(json{{"user_level", 10}, {"custom_properties", nullptr}}, out));
  CHECK(out == DvrAccess::kManage);
}

TEST_CASE("ParseDvrAccessFromUserJson refuses a response it cannot derive a level from, leaving the output alone",
          "[DvrAccess]")
{
  DvrAccess out = DvrAccess::kView;
  CHECK_FALSE(ParseDvrAccessFromUserJson(json::object(), out));
  CHECK_FALSE(ParseDvrAccessFromUserJson(json{{"user_level", "ten"}}, out));
  CHECK_FALSE(ParseDvrAccessFromUserJson(json::array(), out));
  CHECK_FALSE(ParseDvrAccessFromUserJson(json(), out));
  CHECK(out == DvrAccess::kView);
}

TEST_CASE("ParseAdminFromUserJson reads an admin from a numeric user_level only", "[DvrAccess]")
{
  bool isAdmin = false;
  REQUIRE(ParseAdminFromUserJson(json{{"user_level", 10}}, isAdmin));
  CHECK(isAdmin);
  REQUIRE(ParseAdminFromUserJson(json{{"user_level", 9}}, isAdmin));
  CHECK_FALSE(isAdmin);
  REQUIRE(ParseAdminFromUserJson(json{{"user_level", 10.0}}, isAdmin));
  CHECK(isAdmin);

  // A null or a string is an unknown level, not level 0: reading it as 0 stored the admin flag false and warned a
  // Server-side user the account "isn't an admin".
  isAdmin = true;
  CHECK_FALSE(ParseAdminFromUserJson(json{{"user_level", nullptr}}, isAdmin));
  CHECK_FALSE(ParseAdminFromUserJson(json{{"user_level", "10"}}, isAdmin));
  CHECK_FALSE(ParseAdminFromUserJson(json{{"user_level", json::array()}}, isAdmin));
  CHECK_FALSE(ParseAdminFromUserJson(json::object(), isAdmin));
  CHECK_FALSE(ParseAdminFromUserJson(json::array(), isAdmin));
  CHECK(isAdmin);
}

TEST_CASE("An answer with no usable level settles the access level, failing open to manage", "[DvrAccess]")
{
  // Retrying would get the same answer, and the connection report waits for the level to be settled.
  bool known = true;
  CHECK(DvrAccessFromAnsweredUserJson(json::object(), known) == DvrAccess::kManage);
  CHECK_FALSE(known);
  known = true;
  CHECK(DvrAccessFromAnsweredUserJson(json{{"user_level", "ten"}, {"custom_properties", {{"dvr_access", "none"}}}},
                                      known) == DvrAccess::kManage);
  CHECK_FALSE(known);
  known = true;
  CHECK(DvrAccessFromAnsweredUserJson(json(), known) == DvrAccess::kManage);
  CHECK_FALSE(known);
}

TEST_CASE("An answer with a level gives that level", "[DvrAccess]")
{
  bool known = false;
  CHECK(DvrAccessFromAnsweredUserJson(json{{"user_level", 1}}, known) == DvrAccess::kView);
  CHECK(known);
  known = false;
  CHECK(DvrAccessFromAnsweredUserJson(json{{"user_level", 0}}, known) == DvrAccess::kNone);
  CHECK(known);
  known = false;
  CHECK(DvrAccessFromAnsweredUserJson(json{{"user_level", 10}}, known) == DvrAccess::kManage);
  CHECK(known);
}
