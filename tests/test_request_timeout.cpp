#include "RequestTimeout.h"

#include <catch2/catch_test_macros.hpp>

using namespace dispatcharr;

TEST_CASE("ShortRequestTimeoutMs is five seconds at the default connection timeout", "[RequestTimeout]")
{
  CHECK(ShortRequestTimeoutMs(30) == 5000);
}

TEST_CASE("ShortRequestTimeoutMs follows the configured timeout in proportion", "[RequestTimeout]")
{
  // A sixth of it, so a deployment that raised the connection timeout for a slow server gets a larger bound too.
  CHECK(ShortRequestTimeoutMs(60) == 10000);
  CHECK(ShortRequestTimeoutMs(90) == 15000);
  CHECK(ShortRequestTimeoutMs(120) == 20000);
  CHECK(ShortRequestTimeoutMs(150) == 25000);
}

TEST_CASE("ShortRequestTimeoutMs stops at thirty seconds", "[RequestTimeout]")
{
  CHECK(ShortRequestTimeoutMs(180) == 30000); // the setting's own maximum
  CHECK(ShortRequestTimeoutMs(181) == 30000);
  CHECK(ShortRequestTimeoutMs(100000) == 30000);
}

TEST_CASE("ShortRequestTimeoutMs never goes under five seconds for a sane timeout", "[RequestTimeout]")
{
  // The boundary below which the sixth would be shorter than the floor: 30 s gives exactly 5 s, 29 s is floored to it.
  CHECK(ShortRequestTimeoutMs(29) == 5000);
  CHECK(ShortRequestTimeoutMs(10) == 5000);
  CHECK(ShortRequestTimeoutMs(6) == 5000);  // the floor is below the timeout itself here
  CHECK(ShortRequestTimeoutMs(31) == 5166); // a plain sixth, not rounded
  CHECK(ShortRequestTimeoutMs(36) == 6000);
}

TEST_CASE("ShortRequestTimeoutMs is never longer than the timeout itself", "[RequestTimeout]")
{
  CHECK(ShortRequestTimeoutMs(5) == 5000); // the setting's own minimum: the bound equals the timeout
  CHECK(ShortRequestTimeoutMs(4) == 4000);
  CHECK(ShortRequestTimeoutMs(1) == 1000);
}

TEST_CASE("ShortRequestTimeoutMs tolerates a zero or negative timeout", "[RequestTimeout]")
{
  // Not reachable through the setting (minimum 5), but this is a bound on a request, so it must still be a usable
  // positive number if the config is ever handed something odd.
  CHECK(ShortRequestTimeoutMs(0) == kMinShortRequestTimeoutMs);
  CHECK(ShortRequestTimeoutMs(-30) == kMinShortRequestTimeoutMs);
}

TEST_CASE("ShortRequestTimeoutMs never decreases as the timeout grows", "[RequestTimeout]")
{
  long previous = 0;
  for (int seconds = 5; seconds <= 400; ++seconds)
  {
    const long now = ShortRequestTimeoutMs(seconds);
    CHECK(now >= previous);
    CHECK(now <= static_cast<long>(seconds) * 1000);
    previous = now;
  }
}

TEST_CASE("IsInProgressSteadyState is a refresh that already has segments and is not an open's cold start",
          "[RequestTimeout]")
{
  CHECK(IsInProgressSteadyState(false, true));
  CHECK_FALSE(IsInProgressSteadyState(false, false)); // nothing merged yet
  // A reopened recording is seeded from the segment cache, so it has segments, and is a cold start all the same.
  CHECK_FALSE(IsInProgressSteadyState(true, true));
  CHECK_FALSE(IsInProgressSteadyState(true, false));
}

TEST_CASE("ShouldSkipPlaylistAfterUnansweredLookup skips only for a server that did not answer", "[RequestTimeout]")
{
  // Steady state, the lookup failed with no HTTP status, and authentication was not the reason: nobody is answering.
  CHECK(ShouldSkipPlaylistAfterUnansweredLookup(true, false, 0, false));
  // Authentication refused the call (a cooldown or backoff): no request was made, and the playlist needs only the key.
  CHECK_FALSE(ShouldSkipPlaylistAfterUnansweredLookup(true, false, 0, true));
  // The server answered, however it answered.
  CHECK_FALSE(ShouldSkipPlaylistAfterUnansweredLookup(true, false, 404, false));
  CHECK_FALSE(ShouldSkipPlaylistAfterUnansweredLookup(true, false, 500, false));
  CHECK_FALSE(ShouldSkipPlaylistAfterUnansweredLookup(true, true, 200, false));
  CHECK_FALSE(ShouldSkipPlaylistAfterUnansweredLookup(true, true, 0, false));
  // A cold start never skips: its loop treats a failed refresh as retryable and its playlist may answer when the lookup
  // did not.
  CHECK_FALSE(ShouldSkipPlaylistAfterUnansweredLookup(false, false, 0, false));
}

TEST_CASE("ColdStartWallClockBudgetMs is the loop's own waiting plus one short bound", "[RequestTimeout]")
{
  // Live loop at the default timeout: 30 tries of 500 ms, plus the 5 s short bound.
  CHECK(ColdStartWallClockBudgetMs(30, 500, 30) == 20000);
  // In-progress loop: 90 tries of 500 ms, plus 5 s.
  CHECK(ColdStartWallClockBudgetMs(90, 500, 30) == 50000);
}

TEST_CASE("ColdStartWallClockBudgetMs ends a silent server's open after its first timed-out try", "[RequestTimeout]")
{
  // The point of the short bound: one try that used the whole timeout already exceeds the budget, so no second
  // 30 s try starts. Held for the default and for a raised timeout, where the short bound grows to at most 30 s.
  for (int timeoutSeconds : {30, 60, 90, 180})
    CHECK(ColdStartWallClockBudgetMs(30, 500, timeoutSeconds) < static_cast<long>(timeoutSeconds) * 1000);
}

TEST_CASE("ColdStartWallClockBudgetMs follows the short bound and never drops under the healthy wait",
          "[RequestTimeout]")
{
  CHECK(ColdStartWallClockBudgetMs(30, 500, 180) == 45000); // the short bound tops out at 30 s
  CHECK(ColdStartWallClockBudgetMs(30, 500, 60) == 25000);
  CHECK(ColdStartWallClockBudgetMs(30, 500, 5) == 20000); // at the minimum timeout the short bound is the timeout
  CHECK(ColdStartWallClockBudgetMs(30, 500, 5) >= 30 * 500);
}

TEST_CASE("ColdStartTryLimit keeps the base count when the plugin gave no answer", "[RequestTimeout]")
{
  // A timeout or a refused connection is the stalled-server case: it must not earn the longer wait.
  CHECK(ColdStartTryLimit(false, 30, 60) == 30);
}

TEST_CASE("ColdStartTryLimit extends only for a plugin answer of not ready", "[RequestTimeout]")
{
  CHECK(ColdStartTryLimit(true, 30, 60) == 60);
}

TEST_CASE("ColdStartTryLimit never shortens the base count", "[RequestTimeout]")
{
  CHECK(ColdStartTryLimit(true, 30, 30) == 30);
  CHECK(ColdStartTryLimit(true, 30, 10) == 30);
}

TEST_CASE("LiveColdStartSleepMs looks often only while the manifest route answers", "[RequestTimeout]")
{
  CHECK(LiveColdStartSleepMs(true, 0) == 100);
  // The action, or no answer at all: every poll is a task in Dispatcharr's queue, so the step stays.
  CHECK(LiveColdStartSleepMs(false, 0) == 500);
}

TEST_CASE("LiveColdStartSleepMs goes back to the ordinary step for a slow channel", "[RequestTimeout]")
{
  CHECK(LiveColdStartSleepMs(true, 9900) == 100);
  CHECK(LiveColdStartSleepMs(true, 10000) == 500);
  CHECK(LiveColdStartSleepMs(true, 25000) == 500);
}

TEST_CASE("IsColdStartAllowanceUsed is the try count when every sleep is the ordinary one", "[RequestTimeout]")
{
  for (int tryLimit : {30, 60})
    for (int attempt = 0; attempt < 70; ++attempt)
      CHECK(IsColdStartAllowanceUsed(attempt * 500L, 500, tryLimit) == (attempt + 1 >= tryLimit));
}

TEST_CASE("A slow channel is waited for as long with the short sleeps as without", "[RequestTimeout]")
{
  // The loop as OpenLiveTimeshiftStream() runs it, against a route that answers "not ready" throughout
  // and at once, so the time waited is the time slept.
  long sleptMs = 0;
  int tries = 1;
  for (; tries < 1000; ++tries)
  {
    const int sleepMs = LiveColdStartSleepMs(true, sleptMs);
    if (IsColdStartAllowanceUsed(sleptMs, sleepMs, ColdStartTryLimit(true, 30, 60)))
      break;
    sleptMs += sleepMs;
  }
  CHECK(sleptMs == 29500); // 59 sleeps of 500 ms before
  CHECK(tries == 140);     // 100 short sleeps, 39 ordinary ones
}
