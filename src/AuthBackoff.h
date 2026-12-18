#pragma once

#include <chrono>

namespace dispatcharr
{

// How long, in seconds, EnsureAuthenticated() should refuse to retry
// Login() after `consecutiveFailures` in a row -- pulled out as a free
// function so the growth/cap behavior is unit-testable without
// DispatcharrClient's own auth-mutex/HTTP machinery. See
// ../tests/test_auth_backoff.cpp.
//
// Exists because EnsureAuthenticated() previously retried Login()
// unconditionally on every call with no memory of a prior failure --
// with wrong or role-incompatible credentials (confirmed live: a
// Dispatcharr "Streamer"-role account, see docs/API_NOTES.md), every
// periodic channel/EPG/recording refresh and every realtime-update
// WebSocket reconnect cycle re-POSTed to /api/accounts/token/
// indefinitely, a real reported way to trip Dispatcharr's own login
// rate-limiter (docs/CLOSED_ITEMS.md's "Auth retry loop never gives up or backs off" entry).
//
// consecutiveFailures <= 0 (no failure yet, or the most recent attempt
// succeeded) returns 0 -- retry immediately. Otherwise doubles from
// kInitialSeconds, capped at kMaxSeconds, so a transient blip still
// recovers reasonably quickly while a persistent hard failure backs off
// to a long, low-frequency retry instead of a tight loop. Deliberately
// resets only on a successful Login() (DispatcharrClient's own
// responsibility, not this function's) -- fixing the underlying
// credentials/role still needs a Kodi restart per README.md's
// "Configuration" section anyway, which re-zeroes this from a fresh
// process.
int ComputeLoginBackoffSeconds(int consecutiveFailures);

// Sibling of ComputeLoginBackoffSeconds() above, for
// PVRDispatcharr::StartRealtimeUpdateThread()'s own reconnect wait
// between connection attempts -- a separate, much shorter backoff
// scheme (2s doubling to a 60s cap, vs. Login()'s own 30s-1800s) since a
// dropped WebSocket connection is a routine, expected event (a network
// blip, Dispatcharr restarting) rather than the credentials/role
// problem ComputeLoginBackoffSeconds() guards against.
//
// wokenByNudge is true when the wait was cut short by a deliberate
// OnSystemWake() nudge rather than a natural timeout (see
// m_wakeRealtimeUpdateThread's own comment in PVRDispatcharr.h) --
// resets to kInitialReconnectBackoffSeconds in that case, so a
// wake-from-sleep retries right away instead of continuing to double
// whatever the backoff had already climbed to before sleep. Otherwise
// doubles, capped at kMaxReconnectBackoffSeconds. Pulled out as a free
// function (rather than left inline in the reconnect loop) so this
// decision is unit-testable without a real thread/condition
// variable/socket; see ../tests/test_auth_backoff.cpp.
constexpr int kInitialReconnectBackoffSeconds = 2;
constexpr int kMaxReconnectBackoffSeconds = 60;

int ComputeNextReconnectBackoffSeconds(int currentSeconds, bool wokenByNudge);

// Whether a realtime-update session that just ended (successfully
// connected, then later disconnected for any reason) lasted long enough
// to trust the connection itself as genuinely healthy, resetting
// backoff back to kInitialReconnectBackoffSeconds -- as opposed to
// treating it the same as a failed connect attempt (letting backoff
// keep growing via ComputeNextReconnectBackoffSeconds() instead). Fix
// for a real, confirmed-by-code-reading reconnect-storm risk (not yet
// reproduced live): the reconnect loop used to reset backoff to the
// floor the instant Connect() itself succeeded, before the session
// even had a chance to actually last. A handshake that succeeds but
// drops again almost immediately (a misbehaving reverse proxy, an
// overloaded server dropping connections right after accepting them)
// meant every single reconnect attempt reset backoff back to the floor
// again, so it never actually grew -- reconnecting every
// kInitialReconnectBackoffSeconds forever instead of backing off.
// kMinHealthySessionSeconds (30s) is comfortably longer than a
// handshake-then-immediate-drop, but far shorter than how long a
// genuinely working session actually lasts in practice (hours/days).
constexpr int kMinHealthySessionSeconds = 30;

bool WasSessionHealthy(std::chrono::steady_clock::duration sessionDuration);

// Whether a Login() failure should count toward EnsureAuthenticated()'s
// own consecutive-failure backoff above (ComputeLoginBackoffSeconds()) --
// added 2026-09-27, a 43rd-pass audit, fixing a real, confirmed gap
// found via a project-wide review, confirmed against Dispatcharr's own
// real current upstream source, not itself independently reproduced.
// Before this, EnsureAuthenticated() counted every Login() failure the
// same way regardless of *why* it failed -- but ComputeLoginBackoffSeconds()'s
// own comment is explicit that the backoff exists for a durable,
// retrying-sooner-won't-help failure (wrong or role-incompatible
// credentials), not a transient one. A curl transport failure (no
// response received at all, httpCode == 0 -- Dispatcharr unreachable,
// still starting up, or a network path not up yet) or a 5xx (Dispatcharr
// itself erroring) are exactly the transient case: without this
// distinction, an extended outage escalated the same backoff meant for
// a credentials lockout, so EnsureAuthenticated() could still refuse to
// even attempt Login() again for up to kMaxSeconds (30 minutes) after
// Dispatcharr had already recovered -- nothing about a network/server
// outage justifies that wait once connectivity is actually restored.
// 400/401/403 are genuine, durable rejections, and 429 a throttle, confirmed against
// TokenObtainPairView.post() (apps/accounts/api_views.py): 403 for its
// own network_access_allowed() policy block or a re-raised SimpleJWT
// validation error class DRF maps to 400, 401 for SimpleJWT's own wrong-
// credentials AuthenticationFailed, and 429 from its own
// LoginRateThrottle -- the exact rate-limiter this whole backoff exists
// to avoid tripping (docs/CLOSED_ITEMS.md's "Auth retry loop never gives up or backs off" entry), so a
// 429 is a signal to back off, not a reason to treat it as transient.
// The throttle (3 a minute per client address) counts successful
// logins too, so a 429 can come with correct credentials when several
// clients share an address; it backs off here all the same, and is
// reported as nothing (ReportForAuthFailure()).
inline bool ShouldCountTowardLoginBackoff(long httpCode)
{
  return httpCode == 400 || httpCode == 401 || httpCode == 403 || httpCode == 429;
}

// What EnsureAuthenticated() does after RefreshAccessToken() fails, by HTTP
// status (0 == no response at all). Three outcomes, each with its own
// history in this codebase (the 46th/47th-pass audits, 2026-09-27):
//   kRejected  -- 401/403: the refresh token itself is dead (expired, revoked,
//                 or Dispatcharr's own TokenRefreshView answering 403 for its
//                 network policy). Forget it and fall through to a full Login()
//                 for a fresh pair, with no transient cooldown -- this is not an
//                 outage.
//   kTransient -- no response or a 5xx: the same class
//                 ShouldCountTowardLoginBackoff() carves out for Login(). Apply
//                 the short transient cooldown and stop, rather than making a
//                 second full blocking call against a host that just failed to
//                 answer the first one.
//   kOther     -- anything else (a malformed body, an unexpected 4xx): fall
//                 through to Login() as always, keeping the refresh token.
// One exception to kTransient (added 2026-11-30): Dispatcharr 0.34.1 answers the refresh of a deleted user's token with
// a 500, so treating every 5xx as an outage retried the dead refresh token for good and an account deleted and
// recreated never logged in again (docs/CLOSED_ITEMS.md, "A token refresh answered with 500 for a deleted account is
// retried as an outage, so a recreated account is never logged in again"). So after a 5xx refresh EnsureAuthenticated()
// asks the server once more, with the access token it holds (ShouldProbeAccessTokenAfterRefreshFailure()): a 401 to
// that probe
// (`accessTokenProbeStatus`) means the server is up and refuses the token, which makes the refresh failure kRejected
// and costs one login under Login()'s own backoff; any other answer, or none, leaves it an outage. The server is asked
// rather than trusting whoever called: a caller that just got a 401 is not the only way here, since the pre-flight
// check of every API call refreshes once the token's expiry hint has lapsed (Kodi idle a few minutes, or a wake),
// before any 401 can be seen. No response at all to the refresh is never probed. Pulled out of EnsureAuthenticated() so
// the mapping is pinned by a test instead of resting on three inline conditions staying in agreement.
enum class RefreshTokenFailure
{
  kRejected,
  kTransient,
  kOther,
  // After a 5xx refresh, the probe with the held access token: refused (401), or answered (2xx). See below.
  kHeldTokenRefused,
  kHeldTokenWorks,
};

inline bool ShouldProbeAccessTokenAfterRefreshFailure(long httpCode)
{
  return httpCode >= 500 && httpCode < 600;
}

inline RefreshTokenFailure ClassifyRefreshTokenFailure(long httpCode, long accessTokenProbeStatus = 0)
{
  if (httpCode == 401 || httpCode == 403)
    return RefreshTokenFailure::kRejected;
  if (ShouldProbeAccessTokenAfterRefreshFailure(httpCode) && accessTokenProbeStatus == 401)
    return RefreshTokenFailure::kHeldTokenRefused;
  if (ShouldProbeAccessTokenAfterRefreshFailure(httpCode) && accessTokenProbeStatus >= 200 &&
      accessTokenProbeStatus < 300)
    return RefreshTokenFailure::kHeldTokenWorks;
  if (httpCode == 0 || (httpCode >= 500 && httpCode < 600))
    return RefreshTokenFailure::kTransient;
  return RefreshTokenFailure::kOther;
}

// kHeldTokenRefused leads to a login, but not on every cycle: the held token may only have expired (30 minutes in
// 0.34.1, and SimpleJWT checks expiry before touching the database), so a Dispatcharr whose web app is up while its
// database is down answers the probe 401 and the refresh and the login 500, and a login every 30 s would spend the
// server's login throttle (3 a minute per address) for the whole outage. So at most one such login per interval, and
// the refresh token is kept, so later cycles refresh and probe again rather than going straight to a login. A deleted
// and recreated account is then logged in again within the interval. A time point of zero is "never".
constexpr std::chrono::minutes kHeldTokenRefusedLoginInterval{5};

template <typename TimePoint> bool ShouldLoginAfterHeldTokenRefused(TimePoint lastLoginAt, TimePoint now)
{
  if (lastLoginAt == TimePoint{} || now < lastLoginAt)
    return true;
  return now - lastLoginAt >= kHeldTokenRefusedLoginInterval;
}

// kHeldTokenWorks: the refresh failed but the held token was just accepted, so the call goes ahead with it, trusted for
// this long before the next refresh is tried (its real expiry is unknown here).
constexpr std::chrono::seconds kHeldTokenWorksHint{60};

// Whether the short transient-failure cooldown turns an authentication attempt away. A cooldown armed by a call
// that only waited the short bound (ShortRequestTimeoutMs()) proves little about a server that is merely slow: a
// caller that is allowed the full connection timeout (an open, the guide fetch) goes ahead, where one armed by a
// full-length attempt or by the startup check's deferral (which exists to keep Kodi's own threads from waiting on a
// dead server) turns everyone away. A short-bounded caller is always turned away while a cooldown runs, so a stream's
// refresh, twice a second, cannot hammer a token endpoint slower than its bound or starve the others.
inline bool IsTransientCooldownBlocking(bool cooldownActive, bool armedByShortAttempt, bool callerHasShortBound)
{
  return cooldownActive && (!armedByShortAttempt || callerHasShortBound);
}

// What a short-bounded caller has left for its own refresh or login after waiting `waitedMs` for the auth flow lock,
// or 0 when that is too little to be worth an attempt. The lock is held across another thread's network calls, which
// can take the full connection timeout (30 s by default): a caller bounded to the short timeout (a stream's stop, a
// catch-up session, a live refresh) once waited all of it on the lock first, and then had its own whole bound to
// spend as well (docs/CLOSED_ITEMS.md, "A short-bounded call waits out another thread's full-timeout login or token
// refresh"). So the wait comes out of the bound, and what is left is the attempt's (a refresh that fails
// and falls through to a login gives the login the same again, as it always did). Too little left (under a second, or
// under the bound itself for a bound shorter than that) means no attempt: a request cut that short would only fail as a
// timeout and arm the transient cooldown against the next short caller, for a server that never had a fair chance to
// answer.
constexpr long kMinAuthAttemptMs = 1000;

constexpr long RemainingAuthBudgetMs(long boundMs, long waitedMs)
{
  const long left = boundMs - waitedMs;
  const long floor = boundMs < kMinAuthAttemptMs ? boundMs : kMinAuthAttemptMs;
  return left >= floor && left > 0 ? left : 0;
}

// Which gate of EnsureAuthenticated() turns a call away, in the order they apply once the caller holds the auth flow
// lock:
//   kHaveToken        -- a cached token is still valid (looked at again after taking the lock, because the thread
//                        that held it may have just authenticated): the call succeeds.
//   kLoginBackoff     -- consecutive credential rejections armed the escalating backoff.
//   kTransientCooldown-- a transport failure or 5xx armed the short fixed cooldown, and this caller is one it
//                        applies to (IsTransientCooldownBlocking()).
//   kProceed          -- none applies: refresh the token, else log in.
// The ORDER is the point. The cooldown is checked before any refresh or login, not only before Login(): a refresh
// token, once obtained, is never cleared by a failed refresh, so a cooldown placed after the refresh attempt let every
// thread of a mid-session outage hold the auth mutex through a full blocking refresh, the storm the 47th-pass
// audit closed (docs/CLOSED_ITEMS.md). Both blocking outcomes hand the caller the last login error.
enum class AuthGate
{
  kHaveToken,
  kLoginBackoff,
  kTransientCooldown,
  kProceed,
};

inline AuthGate DecideAuthGate(bool tokenStillValid, bool loginBackoffActive, bool transientCooldownBlocking)
{
  if (tokenStillValid)
    return AuthGate::kHaveToken;
  if (loginBackoffActive)
    return AuthGate::kLoginBackoff;
  if (transientCooldownBlocking)
    return AuthGate::kTransientCooldown;
  return AuthGate::kProceed;
}

} // namespace dispatcharr
