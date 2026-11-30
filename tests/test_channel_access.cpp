#include "ChannelAccess.h"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

using namespace dispatcharr;
using nlohmann::json;

// A Streamer account logged in normally and then got 403 for the channel list, which Kodi showed as connected with
// nothing in it (docs/CLOSED_ITEMS.md, "A Streamer-role account is reported as connected and shows an empty channel
// list with no explanation").
TEST_CASE("IsChannelListRefused is a 403 and nothing else", "[ChannelAccess]")
{
  CHECK(IsChannelListRefused(403));
  // 401 is the login's own failure, reported by ReportForAuthFailure(); the others say nothing about the account.
  for (long status : {0L, 200L, 401L, 404L, 429L, 500L, 502L, 503L})
    CHECK_FALSE(IsChannelListRefused(status));
}

TEST_CASE("ReportWhileChannelListRefused keeps access denied over a proof that the login works", "[ChannelAccess]")
{
  CHECK(ReportWhileChannelListRefused(ConnectionReport::kConnected, true) == ConnectionReport::kAccessDenied);
  CHECK(ReportWhileChannelListRefused(ConnectionReport::kConnected, false) == ConnectionReport::kConnected);
  // A server that stops answering is still reported as such, and nothing else is changed.
  for (ConnectionReport report :
       {ConnectionReport::kNone, ConnectionReport::kUnreachable, ConnectionReport::kAccessDenied,
        ConnectionReport::kServerMismatch, ConnectionReport::kDisconnected})
  {
    CHECK(ReportWhileChannelListRefused(report, true) == report);
    CHECK(ReportWhileChannelListRefused(report, false) == report);
  }
}

TEST_CASE("IsStreamerAccount reads user_level below 1 as the Streamer role", "[ChannelAccess]")
{
  CHECK(IsStreamerAccount(json{{"username", "s"}, {"user_level", 0}}));
  CHECK_FALSE(IsStreamerAccount(json{{"user_level", 1}}));
  CHECK_FALSE(IsStreamerAccount(json{{"user_level", 10}}));
  // No usable level: not known to be a Streamer.
  CHECK_FALSE(IsStreamerAccount(json{{"username", "s"}}));
  CHECK_FALSE(IsStreamerAccount(json{{"user_level", "0"}}));
  CHECK_FALSE(IsStreamerAccount(json{{"user_level", nullptr}}));
  CHECK_FALSE(IsStreamerAccount(json::array()));
}

TEST_CASE("DescribeChannelListRefused names the Streamer role only when the account has it", "[ChannelAccess]")
{
  CHECK(DescribeChannelListRefused(true).find("Streamer") != std::string::npos);
  CHECK(DescribeChannelListRefused(false).find("Streamer") == std::string::npos);
  CHECK_FALSE(DescribeChannelListRefused(false).empty());
  // A per-user network rule is refused the same way after a good login (the review of this change).
  CHECK(DescribeChannelListRefused(false).find("networks") != std::string::npos);
}
