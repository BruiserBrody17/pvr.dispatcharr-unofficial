#include "AuthBackoff.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>

using namespace dispatcharr;

TEST_CASE("ComputeLoginBackoffSeconds is zero with no failure yet", "[AuthBackoff]")
{
  CHECK(ComputeLoginBackoffSeconds(0) == 0);
  CHECK(ComputeLoginBackoffSeconds(-1) == 0);
}

TEST_CASE("ComputeLoginBackoffSeconds starts at the initial backoff on the first failure", "[AuthBackoff]")
{
  CHECK(ComputeLoginBackoffSeconds(1) == 30);
}

TEST_CASE("ComputeLoginBackoffSeconds doubles per additional consecutive failure", "[AuthBackoff]")
{
  CHECK(ComputeLoginBackoffSeconds(2) == 60);
  CHECK(ComputeLoginBackoffSeconds(3) == 120);
  CHECK(ComputeLoginBackoffSeconds(4) == 240);
}

TEST_CASE("ComputeLoginBackoffSeconds caps at 30 minutes", "[AuthBackoff]")
{
  CHECK(ComputeLoginBackoffSeconds(7) == 1800); // 30 * 2^6 = 1920, clamped
  CHECK(ComputeLoginBackoffSeconds(8) == 1800);
}

TEST_CASE("ComputeLoginBackoffSeconds never overflows for a very large failure count", "[AuthBackoff]")
{
  CHECK(ComputeLoginBackoffSeconds(1000000) == 1800);
}

// ---------------------------------------------------------------------
// ComputeNextReconnectBackoffSeconds
// ---------------------------------------------------------------------

TEST_CASE("ComputeNextReconnectBackoffSeconds doubles the current backoff on a natural timeout", "[AuthBackoff]")
{
  CHECK(ComputeNextReconnectBackoffSeconds(2, /*wokenByNudge=*/false) == 4);
  CHECK(ComputeNextReconnectBackoffSeconds(4, /*wokenByNudge=*/false) == 8);
  CHECK(ComputeNextReconnectBackoffSeconds(32, /*wokenByNudge=*/false) == 60); // capped, not 64
}

TEST_CASE("ComputeNextReconnectBackoffSeconds stays capped at 60 once already there", "[AuthBackoff]")
{
  CHECK(ComputeNextReconnectBackoffSeconds(60, /*wokenByNudge=*/false) == 60);
}

TEST_CASE("ComputeNextReconnectBackoffSeconds resets to the initial value on a wake nudge", "[AuthBackoff]")
{
  // The exact documented reason: retry right away after waking from
  // sleep instead of continuing to double whatever it had already
  // climbed to before sleep.
  CHECK(ComputeNextReconnectBackoffSeconds(60, /*wokenByNudge=*/true) == kInitialReconnectBackoffSeconds);
  CHECK(ComputeNextReconnectBackoffSeconds(2, /*wokenByNudge=*/true) == kInitialReconnectBackoffSeconds);
}

// ---------------------------------------------------------------------
// WasSessionHealthy
// ---------------------------------------------------------------------

TEST_CASE("WasSessionHealthy is false for a session shorter than the minimum", "[AuthBackoff]")
{
  CHECK_FALSE(WasSessionHealthy(std::chrono::milliseconds(100)));
  CHECK_FALSE(WasSessionHealthy(std::chrono::seconds(29)));
}

TEST_CASE("WasSessionHealthy is true at exactly the minimum duration", "[AuthBackoff]")
{
  CHECK(WasSessionHealthy(std::chrono::seconds(kMinHealthySessionSeconds)));
}

TEST_CASE("WasSessionHealthy is true for a long-lived session", "[AuthBackoff]")
{
  CHECK(WasSessionHealthy(std::chrono::hours(2)));
}

// ---------------------------------------------------------------------
// ShouldCountTowardLoginBackoff
// ---------------------------------------------------------------------

TEST_CASE("ShouldCountTowardLoginBackoff is true for a genuine credential/authorization rejection", "[AuthBackoff]")
{
  CHECK(ShouldCountTowardLoginBackoff(400)); // malformed request / SimpleJWT validation error
  CHECK(ShouldCountTowardLoginBackoff(401)); // wrong credentials
  CHECK(ShouldCountTowardLoginBackoff(403)); // network-policy block or role-incompatible account
  CHECK(ShouldCountTowardLoginBackoff(429)); // Dispatcharr's own LoginRateThrottle
}

TEST_CASE("ShouldCountTowardLoginBackoff is false for a transport failure or a server error -- the real fix",
          "[AuthBackoff]")
{
  // The exact documented bug: without this distinction, an extended
  // Dispatcharr outage escalated the same backoff meant for a
  // credentials lockout.
  CHECK_FALSE(ShouldCountTowardLoginBackoff(0)); // no response received at all
  CHECK_FALSE(ShouldCountTowardLoginBackoff(500));
  CHECK_FALSE(ShouldCountTowardLoginBackoff(502));
  CHECK_FALSE(ShouldCountTowardLoginBackoff(503));
}

TEST_CASE("ShouldCountTowardLoginBackoff is false for an unrelated 2xx/3xx/4xx status", "[AuthBackoff]")
{
  CHECK_FALSE(ShouldCountTowardLoginBackoff(200));
  CHECK_FALSE(ShouldCountTowardLoginBackoff(404));
}

// ---------------------------------------------------------------------
// ClassifyRefreshTokenFailure
// ---------------------------------------------------------------------

TEST_CASE("ClassifyRefreshTokenFailure treats 401/403 as a dead refresh token", "[AuthBackoff]")
{
  CHECK(ClassifyRefreshTokenFailure(401) == RefreshTokenFailure::kRejected);
  CHECK(ClassifyRefreshTokenFailure(403) == RefreshTokenFailure::kRejected); // TokenRefreshView's network policy
}

TEST_CASE("ClassifyRefreshTokenFailure treats no response or a 5xx as transient -- the 47th-pass fix", "[AuthBackoff]")
{
  // Before this, a mid-session outage bypassed both login gates through the
  // refresh attempt; a transient failure now sets the same short cooldown.
  CHECK(ClassifyRefreshTokenFailure(0) == RefreshTokenFailure::kTransient);
  CHECK(ClassifyRefreshTokenFailure(500) == RefreshTokenFailure::kTransient);
  CHECK(ClassifyRefreshTokenFailure(502) == RefreshTokenFailure::kTransient);
  CHECK(ClassifyRefreshTokenFailure(599) == RefreshTokenFailure::kTransient);
}

// Dispatcharr 0.34.1 answers the refresh of a deleted user's token with a 500. When the server answers a probe with the
// held access token 401, it is up and refuses the token: not an outage, and a recreated account never logged in again
// (docs/CLOSED_ITEMS.md).
TEST_CASE("ClassifyRefreshTokenFailure reads a 5xx refresh by what a probe with the held token got", "[AuthBackoff]")
{
  CHECK(ShouldProbeAccessTokenAfterRefreshFailure(500));
  CHECK(ShouldProbeAccessTokenAfterRefreshFailure(503));
  CHECK(ShouldProbeAccessTokenAfterRefreshFailure(599));
  for (long status : {0L, 200L, 400L, 401L, 403L, 429L, 600L})
    CHECK_FALSE(ShouldProbeAccessTokenAfterRefreshFailure(status));
  CHECK(ClassifyRefreshTokenFailure(500, 401) == RefreshTokenFailure::kHeldTokenRefused);
  CHECK(ClassifyRefreshTokenFailure(503, 401) == RefreshTokenFailure::kHeldTokenRefused);
  // The server took the held token: go ahead with it (the review of the probe).
  CHECK(ClassifyRefreshTokenFailure(500, 200) == RefreshTokenFailure::kHeldTokenWorks);
  CHECK(ClassifyRefreshTokenFailure(502, 204) == RefreshTokenFailure::kHeldTokenWorks);
  // The probe failed too, or was not made: still an outage.
  // A redirect is not the token working either: only a 2xx is (the 2026-12-18 test-effectiveness sweep).
  CHECK(ClassifyRefreshTokenFailure(503, 299) == RefreshTokenFailure::kHeldTokenWorks);
  for (long probe : {0L, -1L, 300L, 302L, 403L, 500L, 502L})
    CHECK(ClassifyRefreshTokenFailure(500, probe) == RefreshTokenFailure::kTransient);
  // No response to the refresh is never probed, whatever a probe would have said.
  CHECK(ClassifyRefreshTokenFailure(0, 401) == RefreshTokenFailure::kTransient);
  CHECK(ClassifyRefreshTokenFailure(0, 200) == RefreshTokenFailure::kTransient);
  // The rest is unchanged by it.
  CHECK(ClassifyRefreshTokenFailure(401, 0) == RefreshTokenFailure::kRejected);
  CHECK(ClassifyRefreshTokenFailure(429, 401) == RefreshTokenFailure::kOther);
}

// An expired held token is refused too, with the database down behind an answering web app: a login on every cycle
// would spend the server's login throttle for the whole outage (the review of the probe).
TEST_CASE("ShouldLoginAfterHeldTokenRefused allows one such login per interval", "[AuthBackoff]")
{
  using Clock = std::chrono::steady_clock;
  const Clock::time_point t0 = Clock::time_point(std::chrono::hours(1));
  CHECK(ShouldLoginAfterHeldTokenRefused(Clock::time_point{}, t0)); // never before
  CHECK_FALSE(ShouldLoginAfterHeldTokenRefused(t0, t0 + std::chrono::seconds(31)));
  CHECK_FALSE(ShouldLoginAfterHeldTokenRefused(t0, t0 + kHeldTokenRefusedLoginInterval - std::chrono::seconds(1)));
  CHECK(ShouldLoginAfterHeldTokenRefused(t0, t0 + kHeldTokenRefusedLoginInterval));
  CHECK(ShouldLoginAfterHeldTokenRefused(t0, t0 - std::chrono::seconds(1))); // a clock that went back
  CHECK(kHeldTokenRefusedLoginInterval == std::chrono::minutes(5));
}

TEST_CASE("ClassifyRefreshTokenFailure falls through to a login for anything else", "[AuthBackoff]")
{
  CHECK(ClassifyRefreshTokenFailure(400) == RefreshTokenFailure::kOther);
  CHECK(ClassifyRefreshTokenFailure(404) == RefreshTokenFailure::kOther);
  CHECK(ClassifyRefreshTokenFailure(429) == RefreshTokenFailure::kOther);
  CHECK(ClassifyRefreshTokenFailure(200) == RefreshTokenFailure::kOther); // a 2xx with an unusable body
  CHECK(ClassifyRefreshTokenFailure(600) == RefreshTokenFailure::kOther);
}

TEST_CASE("IsTransientCooldownBlocking turns a short-bounded caller away for as long as the cooldown runs",
          "[AuthBackoff]")
{
  using dispatcharr::IsTransientCooldownBlocking;
  // No cooldown, nobody is turned away.
  CHECK_FALSE(IsTransientCooldownBlocking(false, false, false));
  CHECK_FALSE(IsTransientCooldownBlocking(false, true, true));
  // A cooldown armed by a full-length attempt (or the startup deferral) turns everyone away.
  CHECK(IsTransientCooldownBlocking(true, false, false));
  CHECK(IsTransientCooldownBlocking(true, false, true));
  // One armed by a short-bounded attempt turns short-bounded callers away, so a stream's refresh cannot hammer the
  // token endpoint, but lets a caller that may wait the whole connection timeout (an open) try: a server that merely
  // answers slowly gets its chance.
  CHECK(IsTransientCooldownBlocking(true, true, true));
  CHECK_FALSE(IsTransientCooldownBlocking(true, true, false));
}

TEST_CASE("DecideAuthGate lets a valid token through whatever else is armed", "[AuthBackoff]")
{
  for (bool backoff : {false, true})
    for (bool cooldown : {false, true})
      CHECK(DecideAuthGate(true, backoff, cooldown) == AuthGate::kHaveToken);
}

TEST_CASE("DecideAuthGate applies the login backoff before the transient cooldown", "[AuthBackoff]")
{
  CHECK(DecideAuthGate(false, true, true) == AuthGate::kLoginBackoff);
  CHECK(DecideAuthGate(false, true, false) == AuthGate::kLoginBackoff);
  CHECK(DecideAuthGate(false, false, true) == AuthGate::kTransientCooldown);
}

TEST_CASE("DecideAuthGate proceeds to a refresh or login only when no gate applies", "[AuthBackoff]")
{
  // The 47th-pass storm: the cooldown must be a gate BEFORE the refresh attempt, so "proceed" is reached only with
  // no token, no backoff and no blocking cooldown.
  CHECK(DecideAuthGate(false, false, false) == AuthGate::kProceed);
}

TEST_CASE("RemainingAuthBudgetMs shares one bound between the lock wait and the attempt", "[AuthBackoff]")
{
  // No wait: the whole bound is the attempt's, as before.
  CHECK(RemainingAuthBudgetMs(5000, 0) == 5000);
  // A wait spends the bound; the attempt gets what is left.
  CHECK(RemainingAuthBudgetMs(5000, 1200) == 3800);
  CHECK(RemainingAuthBudgetMs(5000, 4000) == 1000);
  // Under a second left is no attempt at all (it would only time out and arm the cooldown for the next caller).
  CHECK(RemainingAuthBudgetMs(5000, 4001) == 0);
  CHECK(RemainingAuthBudgetMs(5000, 5000) == 0);
  CHECK(RemainingAuthBudgetMs(5000, 9000) == 0);
  // A bound shorter than the floor still gets its attempt when it did not wait.
  CHECK(RemainingAuthBudgetMs(800, 0) == 800);
  CHECK(RemainingAuthBudgetMs(800, 1) == 0);
  CHECK(RemainingAuthBudgetMs(0, 0) == 0);
}
