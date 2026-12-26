# Test coverage: what each tested module is for

Moved here from `CLAUDE.md` (2026-10-08), where this account had grown to about 200 KB and was loaded in full at the
start of every session. `CLAUDE.md` keeps the rules (what is tested, where, and the boundary); this file keeps the
history: why each module was extracted, which audit pass or live incident each test pins, and how it was confirmed.
Read the section for a module before changing it, and add new entries here, not to `CLAUDE.md`.

Older entries in `docs/OPEN_ITEMS.md`, `CHANGELOG.md` and the source comments that cite "`CLAUDE.md`'s own `<Module>` entry" mean
the module's section in this file.

Text below is as it was in `CLAUDE.md`; "this list", "the first group" and similar wording refers to the module list at
the start of the C++ part, and a phrase such as "the branch this addon lives on, not `master`" describes the project as
it was when written.

Small automated test suites exist on both the C++ and Python sides as of
2026-09-13 (the index below has the current list of modules), but both are
deliberately narrow -- only Kodi/Dispatcharr-independent pure/filesystem
logic is covered anywhere.

## Index

C++ modules (one `tests/test_<module>.cpp` each): [`ApiKeyRecovery`](#apikeyrecovery), [`ApiKeyRefusal`](#apikeyrefusal), [`AuthBackoff`](#authbackoff), [`BoundedParallel`](#test-extraction-passes-and-hardening-sweeps) (in the hardening sweeps), [`CatchupSessionCache`](#catchupsessioncache), [`CatchupSessionRequest`](#test-extraction-passes-and-hardening-sweeps) (in the test-extraction passes), [`CatchUpUtil`](#catchuputil), [`ChannelAccess`](#channelaccess), [`ChannelGroupFilter`](#channelgroupfilter), [`ChannelLineupChange`](#channellineupchange), [`ChannelNumber`](#channelnumber), [`ChannelParser`](#channelparser-and-timerruleparser), [`ChannelRenumbering`](#channelrenumbering), [`ConnectionReport`](#connectionreport), [`CurlCallbacks`](#curlcallbacks-and-redirectpolicy), [`DateTimeFormat`](#c-tests-catch2) (in the C++ introduction), [`DvrAccess`](#dvraccess), [`EdlDecision`](#edldecision), [`EpgProgramMatch`](#epgprogrammatch), [`EpgTagUtil`](#epgtagutil), [`ExceptionGuard`](#exceptionguard), [`GuideLoad`](#guideload), [`HlsViewerKeepAlive`](#hlsviewerkeepalive), [`HostSetting`](#hostsetting), [`InProgressSegmentCache`](#inprogresssegmentcache), [`JsonFieldUtil`](#jsonfieldutil), [`JsonResponse`](#test-extraction-passes-and-hardening-sweeps) (in the hardening sweeps), [`LiveEdgeMargin`](#liveedgemargin), [`LiveManifestParser`](#livemanifestparser), [`M3u8SegmentParser`](#m3u8segmentparser), [`ManagedRecurringRule`](#managedrecurringrule), [`PaddingHandoff`](#paddinghandoff), [`PaddingPush`](#test-extraction-passes-and-hardening-sweeps) (in the passes and sweeps; `DecidePaddingSyncSide()` in [`PaddingHandoff`](#paddinghandoff)), [`PendingTitleLookup`](#pendingtitlelookup), [`PluginRunResult`](#pluginrunresult), [`PluginUrlUtil`](#pluginurlutil), [`RealtimeUpdateParser`](#realtimeupdateparser), [`RecordedStreamRegistry`](#recordedstreamregistry), [`RecordingDirectory`](#recordingdirectory), [`RecordingEpgLinks`](#recordingepglinks), [`RecordingHttpUtil`](#recordinghttputil), [`RecordingParser`](#recordingparser), [`RecordingPlayState`](#recordingplaystate), [`RecordingVisibility`](#recordingvisibility), [`RecurringRuleEdit`](#recurringruleedit), [`RecurringRuleRenewal`](#recurringrulerenewal), [`RecurringRuleUtil`](#recurringruleutil), [`RecurringRuleWeekdays`](#recurringruleweekdays), [`RedirectPolicy`](#curlcallbacks-and-redirectpolicy), [`RefreshEvents`](#requesttimeout-refreshevents-and-serveroffsetcrosscheck), [`RequestTimeout`](#requesttimeout-refreshevents-and-serveroffsetcrosscheck), [`ReusableAnswer`](#reusableanswer), [`SegmentAppendOffsets`](#segmentappendoffsets), [`SegmentFetchFailure`](#segmentfetchfailure), [`SegmentLookup`](#segmentlookup), [`SeriesRuleMatching`](#seriesrulematching), [`SeriesRuleTextMatch`](#seriesruletextmatch-and-unicodetext), [`ServerOffsetCrossCheck`](#requesttimeout-refreshevents-and-serveroffsetcrosscheck), [`SettingsDuringConstruction`](#settingsduringconstruction), [`Sha1`](#websockethandshake-and-sha1), [`SocketWait`](#socketwait), [`Staleness`](#staleness), [`StreamPropertyUtil`](#streampropertyutil), [`StreamSeek`](#streamseek), [`StreamWarmUp`](#streamwarmup), [`StringUtil`](#c-tests-catch2) (in the C++ introduction), [`TimerIdentity`](#timeridentity), [`TimerRequestBuilder`](#timerrequestbuilder), [`TimerRuleParser`](#channelparser-and-timerruleparser), [`TimeshiftFileServerKeepAlive`](#timeshiftfileserverkeepalive), [`TimeUtil`](#recurringruleutil) (`LocalUtcOffsetMinutes`; `SaturatingTimeGm` is in the hardening sweeps), [`TimeZoneUtil`](#timezoneutil), [`UnicodeText`](#seriesruletextmatch-and-unicodetext), [`UnprobeableSegment`](#unprobeablesegment), [`UrlEncode`](#c-tests-catch2) (in the C++ introduction), [`WebSocketClient`](#websocketclient), [`WebSocketFrame`](#websocketframe), [`WebSocketHandshake`](#websockethandshake-and-sha1), [`XmlTvParser`](#xmltvparser).

Also: [Glue and threading notes (not unit-tested)](#glue-and-threading-notes-not-unit-tested), [test-extraction passes and hardening sweeps](#test-extraction-passes-and-hardening-sweeps) (2026-10-03 on, by date), [what the c++ suite does not test](#what-the-c-suite-does-not-test), the Python plugins' [`recording_edl`](#recording_edl) and [`timeshift_buffer`](#timeshift_buffer), [`tools/tests/`](#toolstests), [`kodi_smoke_test.py`](#kodi_smoke_testpy). The glue harness (`tests/glue/`, see its README) is cited in the module sections it checks.

## C++ (`tests/`, Catch2)

The current module list is `tests/CMakeLists.txt` (and the index above). The list below is the one `CLAUDE.md`
carried, frozen where it was last revised there and missing the later modules; it stays because older text refers
to it ("this list", "the first group").

**C++** (`tests/`, Catch2, wired into CI's `unit-tests` job, a standalone
CMake project separate from the addon's own `CMakeLists.txt` since that
one can only be configured through Kodi's own build harness -- see
`tests/CMakeLists.txt`'s own comment). Every module covered as of
2026-09-13: `XmlTvParser`, `TimeUtil`, `TimeZoneUtil`, `EpgTagUtil`,
`StringUtil`, `DateTimeFormat`, `UrlEncode`, `JsonFieldUtil`,
`CurlCallbacks`, `CatchUpUtil`, `RecurringRuleUtil`, `RecordingParser`,
`PluginRunResult`, `RealtimeUpdateParser`, `M3u8SegmentParser`,
`SegmentLookup`, `ChannelParser`, `TimerRuleParser`, `TimerIdentity`,
`LiveManifestParser`, `LiveEdgeMargin`, `RecurringRuleRenewal`,
`WebSocketFrame`, `SeriesRuleMatching`, `RecurringRuleWeekdays`,
`ChannelGroupFilter`, `AuthBackoff`, `WebSocketHandshake`, `StreamSeek`,
`SegmentAppendOffsets`, `PendingTitleLookup`, `RecordingVisibility`,
`Staleness`, `StreamPropertyUtil`, `PluginUrlUtil`, `RecordingHttpUtil`,
`RecordingDirectory`, `ChannelRenumbering`, `InProgressSegmentCache`,
`EpgProgramMatch`, `TimerRequestBuilder`, `SegmentFetchFailure`,
`CatchupSessionCache`, `ChannelLineupChange`, `ApiKeyRecovery`,
`HlsViewerKeepAlive`, `ChannelNumber`, `SeriesRuleTextMatch`, `UnicodeText`,
`CatchupSessionRequest`, `PaddingPush`, `ConnectionReport` (`PaddingPush` and the one before it added 2026-10-03, `ConnectionReport` 2026-10-12, see the
extraction note before the paragraph on what is deliberately not tested)
(the last three of the first group added 2026-09-26, alongside new
coverage added the same day to several already-listed modules -- see
each module's own comment; this second group of five already had their
own test files as of that date too, just missing from this list until
now; `RecordingDirectory` added the same day in a later, 21st, pass;
`ChannelRenumbering` added the same day in a still-later, 23rd, pass;
`InProgressSegmentCache` added the same day in a still-later, 28th,
pass; `EpgProgramMatch`/`TimerRequestBuilder` added the same day in a
still-later, 32nd, pass; `SegmentFetchFailure` added 2026-09-28, fixing a
real, live-confirmed bug -- see its own comment; `CatchupSessionCache`
added 2026-09-29, fixing a real, live-quantified-and-confirmed bug --
see its own comment; `HlsViewerKeepAlive` added 2026-09-30, fixing a
real, live-reproduced-and-re-verified bug -- see its own comment;
`ChannelNumber` added the same day, likewise live-confirmed and
re-verified; `SeriesRuleTextMatch`/`UnicodeText` added the same day too,
for the two series-rule title-matching gaps confirmed live).
`StringUtil` through `CatchUpUtil` in that list were
pulled out of `WebSocketClient.cpp`/`DispatcharrClient.cpp`
specifically so this small,
widely-used logic (Base64/lowercasing, the IPv6-literal-bracketing
`FormatHostForUrl()` every "host:port" URL/Host header this addon
builds shares (`DispatcharrClient::BaseUrl()`,
`BuildTimeshiftSegmentBaseUrl()` in `PluginUrlUtil.h`, and
`BuildWebSocketHandshakeRequest()`'s own `Host:` header in
`WebSocketHandshake.h`), Dispatcharr's own date-time
string formats, URL escaping, the null-safe JSON field
reader nearly every response parse in `DispatcharrClient.cpp` goes
through, the plain libcurl write/header callbacks -- none of which
touch a `CURL*` themselves, despite conceptually being curl callbacks --
and the segment-duration-estimate/catch-up-attempt-count math shared by
live-timeshift and in-progress-recording playback, each with real
documented incidents behind them) is unit-testable standalone.

`DateTimeFormat`, from the 2026-12-18 test-effectiveness sweep: `TimeFromIso()` reads a 19-character time with no zone suffix as UTC and
refuses one a character shorter (`tests/test_date_time_format.cpp`); with the length check at 18 or 20 it fails. Checked
by mutation.

### `ApiKeyRecovery`

`ApiKeyRecovery` is `ParseApiKeyListResponse()`,
`ClassifyApiKeyLookupFailure()` and `DecideApiKeyRecovery()` (added
2026-09-30, fixing a real, live-confirmed bug reported against 0.11.0 --
see `docs/OPEN_ITEMS.md`'s own entry): the pure decision core of
`DispatcharrClient::ObtainApiKey()`, which every "I need a working API key"
path now goes through (first-run setup, a stored key belonging to a
different account, and all five 401 self-heals). Dispatcharr keeps exactly
ONE key per account and `POST /api/accounts/api-keys/generate/` overwrites
it unconditionally (`APIKeyViewSet.generate()`, confirmed against its own
real upstream source), so this addon generating on first run and on every
401 silently revoked the key for every other client of the account --
other Kodi installs, scripts, MCP/automation tools -- just by being
enabled with an empty `api_key` setting. Reproduced live on the old build
two ways before fixing: a client starting with an empty `api_key`
replaced the account's existing key, and a 401 recovery replaced a key
another client had just rotated. `ObtainApiKey()` now reads the account's
existing key first (`GET /api/accounts/api-keys/`, `APIKeyViewSet.list()`:
`{"key": <str|null>}` for the caller, permission `Authenticated` only, so
any role) and adopts it as-is; `DecideApiKeyRecovery()` only chooses to
generate when the account has no key (`null`/`""`/whitespace) or an older
Dispatcharr can't report one (no `key` member, or a non-transient 4xx
such as 404/405), and refuses to generate on a *transient* lookup failure
(no response, 5xx, 408, 429, or an unusable 2xx body) -- rotating blind
could revoke a perfectly good key, so the caller's own retry tries again
later instead. A key equal to the one just rejected is still adopted
rather than regenerated: Dispatcharr resolves a key per request with a
plain `User.objects.get(api_key=...)` (no caching), so an equal key means
the 401 wasn't the key's fault, and the callers' existing
retry-once-then-give-up loops bound the cost. `GenerateApiKey()` is now
private and only reachable as that last resort, and `ObtainApiKey()` is
serialized by its own `m_apiKeyRecoveryMutex` (two threads recovering at
once could previously each generate a key and leave `m_config.apiKey`
holding the loser's).

`ReconcileGeneratedApiKey()` (added 2026-09-30, fixing a real,
live-reproduced residual in that fix -- see `docs/OPEN_ITEMS.md`'s same
entry) covers the one case where generating still happens concurrently:
two clients finding the account keyless at the same instant each generate
a key and Dispatcharr keeps only the last, so the earlier one's retry got
a 401 and its first open failed once (seen with a Linux and a Windows
client opening within ~3 ms). After a generate, `ObtainApiKey()` now
re-reads the account's key and switches to it when it differs from the one
just generated (`kAdoptServerKey`); a re-read that says "none", can't say,
or fails keeps the generated key (`kKeepGenerated` -- generating again would
only invite a loop). This resolves the near-simultaneous collision; it
moves the remaining failure window (another client's generate landing
between the re-read and the retry, about a round trip later) rather than
closing it.

`ApiKeyRecovery` also gained `ClassifyApiKeyDelivery()` and `DecideApiKeyStoreAction()` (added 2026-10-02, see `docs/CLOSED_ITEMS.md`'s "SetSetting*() swallowed while the settings dialog is open"): while the addon's own settings dialog is open Kodi swallows the addon's `api_key` write, and the old key it still stores later comes back through `OnAddonSettingChanged()` looking like a user edit and restarted the instance. `PersistApiKeyIfChanged()` reads the write back and remembers the stale value; a delivery equal to it is ignored and `ReassertApiKeySetting()` (background thread only) writes the real key again. Confirmed live with the dialog opened the way a user opens it.

### `ApiKeyRefusal`

`ApiKeyRefusal` (added 2026-11-30, `src/ApiKeyRefusal.h`, `tests/test_api_key_refusal.cpp`) keeps a refused API key off
the wire for the 60 s window of Dispatcharr's failed-key limit, ten refusals a minute per client address, after which
every key-carrying request from it answers 429 (`CLOSED_ITEMS.md`, "A 429 from Dispatcharr's failed-API-key limit ends a
recording read, and a refused key can trip the limit"). Nine cases: the key withheld for exactly the window and sent at
its end; any other key (recovered, or the user's) sent at once, with only the latest refusal kept; a keyless request's
refusal not restarting the window, and a clock that went back ending it; `ShouldRetryWithRecoveredApiKey()` retrying
only with a key other than the one the request was made for; the account's key looked up at most every 5 s while a key
is withheld (`TakeRecoveryTurn()`); and `IsWithheldKeyRefusal()` (a keyless 401 or 403, never another status). The wiring (`RecoverFromRefusedApiKey()` and
`ApiKeyToSend()` at each key-carrying request) is the glue stream scenarios `rec_refused_key` (10 refusals and 65
answers of 429 on the old code against the fake's copy of the limit, one refusal and none with the fix, and the
account's new key picked up within seconds, which the branch's first version missed for the whole minute) and
`rec_key_throttled` (a read through four 429s: the old code failed it at the first), both in CI. On 2026-11-30 429 joined
`IsTransientReadFailure()`'s statuses, with a row in its own case and in both read classifiers' transient loops
(`SegmentFetchFailure`, `RecordingHttpUtil`).

From the 2026-12-18 test-effectiveness sweep: the next refusal after a keyless one still withholds the key
(`tests/test_api_key_refusal.cpp`, a check between the two existing ones): with the empty-key guard in `NoteRefused()`
removed it fails. Checked by mutation.

2026-12-22 (`CLOSED_ITEMS.md`, "A refused key on the keep-alive or probe HEAD counts as a recovery attempt, ..."): a refusal
noted by a request with no recovery of its own (`NoteRefusedWithoutRecovery()`) allows a lookup at once, and further
refusals from the same burst leave the 5 s pace alone. The wiring is the glue scenario `ip_paused_new_key` (in CI). A
lookup that got no answer is repeated after 1 s instead of 5 (`NoteLookupFailed()`), and `IsLookupUnanswered()` says
whether a refused read should wait for one: from the first refusal until an answer, for at most 3 s after the first failed
lookup (`rec_dead_account`: no lookup can ever answer), never for another key or after the cooldown. Wired in `ip_paused_new_key lookup_fails` and `rec_new_key_lookup_fails`, where one failed read is a lost
stream, as it is in Kodi.

### `AuthBackoff`

`AuthBackoff` is `ComputeLoginBackoffSeconds()`, the pure exponential-
backoff-with-cap arithmetic behind `DispatcharrClient::EnsureAuthenticated()`'s
Login()-failure handling -- a real user-reported incident (found
2026-09-17): `EnsureAuthenticated()` previously retried `Login()`
unconditionally on every call, including from the realtime-update
WebSocket reconnect loop, so wrong or role-incompatible credentials
(confirmed: a Dispatcharr "Streamer"-role account, see
`docs/API_NOTES.md`) meant every periodic refresh and every reconnect
cycle re-POSTed to `/api/accounts/token/` indefinitely -- a real,
reported way to trip Dispatcharr's own login rate-limiter. Takes just
`consecutiveFailures` as a plain `int` rather than reading
`DispatcharrClient`'s own failure-count member directly, so the
growth/cap curve itself is unit-testable with no auth-mutex/HTTP
dependency; `EnsureAuthenticated()` still owns tracking that count and
resetting it on a successful `Login()`.

`AuthBackoff` also holds `ComputeNextReconnectBackoffSeconds()`, the
realtime-update WebSocket reconnect loop's own separate, much shorter
backoff scheme (2s doubling to a 60s cap), and `WasSessionHealthy()`
(added 2026-09-26, fixing a real reconnect-storm risk found via a
project-wide review, not reproduced live): whether a session that just
ended lasted long enough (`kMinHealthySessionSeconds`, 30s) to trust the
connection as genuinely healthy and reset backoff to the floor, rather
than resetting the instant `Connect()` itself succeeded -- which meant a
handshake that succeeds but drops again almost immediately (a
misbehaving reverse proxy, an overloaded server dropping connections
right after accepting them) reconnected every
`kInitialReconnectBackoffSeconds` forever instead of ever actually
backing off.

`AuthBackoff` also gained `ShouldCountTowardLoginBackoff()` (added
2026-09-27, a 43rd-pass audit, fixing a real, confirmed gap found via a
project-wide review, confirmed against Dispatcharr's own real current
upstream source, not itself independently reproduced):
`EnsureAuthenticated()` used to count every `Login()` failure toward
`ComputeLoginBackoffSeconds()`'s own escalating backoff the same way,
regardless of *why* it failed -- but that backoff's own documented
purpose (see its own comment) is specifically a durable,
retrying-sooner-won't-help failure (wrong or role-incompatible
credentials), not a transient one. A curl transport failure (no
response received at all) or a 5xx (Dispatcharr itself unreachable,
still starting up, or briefly erroring) is exactly the transient case:
without this distinction, an extended outage escalated the same backoff
meant for a credentials lockout, so `EnsureAuthenticated()` could still
refuse to even attempt `Login()` again for up to `kMaxSeconds` (30
minutes) after Dispatcharr had already recovered. Only 400/401/403/429
now count -- confirmed against `TokenObtainPairView.post()`
(`apps/accounts/api_views.py`): 403 for its own
`network_access_allowed()` policy block or a re-raised SimpleJWT
validation error DRF maps to 400, 401 for SimpleJWT's own wrong-
credentials `AuthenticationFailed`, and 429 from its own
`LoginRateThrottle` -- the exact rate-limiter this whole backoff exists
to avoid tripping, so a 429 is if anything a *stronger* signal to back
off, not a reason to treat it as transient. `Request()` gained an
optional `httpStatusOut` out-parameter (left null at every other call
site, so nothing else is affected) so `Login()` -- and, through it,
`EnsureAuthenticated()` -- can read the real HTTP status back out
(`0` for a transport failure, a curl-level sentinel no real HTTP
response ever produces) without needing to string-parse it back out of
`Request()`'s own error message.

That same `ShouldCountTowardLoginBackoff()` fix reopened a real,
confirmed regression it didn't have before (found via a project-wide
review one pass later, a 46th-pass audit, 2026-09-27, not itself
independently reproduced -- how much it hurts in practice depends on
whether an outage times out slowly rather than fails fast, so this
needs a live test against a blackholed host to fully confirm): a
transport failure/5xx correctly stopped escalating the same exponential
backoff a genuine credential rejection does, but was left with *no*
backoff at all -- `m_consecutiveLoginFailures` stays 0, so
`EnsureAuthenticated()`'s own gate never engages, so every call from
every thread (the background channel/EPG thread, now waking every
minute for a never-loaded state per the 43rd-pass fix; the recording-
refresh thread; the realtime-update WebSocket reconnect loop; and
Kodi's own per-channel `GetEPGForChannel()` sweep, now retrying every 5
minutes per that same fix) re-attempts a full blocking `Login()` --
holding `m_authMutex`, the same mutex `Request()`'s own token-copy and
`RefreshAccessToken()` also use, for the call's entire duration (up to
`timeoutSeconds`, 30s default) -- for as long as a genuine network
outage (a blackholed host, a firewall `DROP` causing a slow TCP-level
timeout rather than a fast refused/RST) lasts. Fixed with a new, short,
fixed, non-escalating cooldown (`m_transientLoginFailedAt`,
`kTransientLoginRetrySeconds` = 30s, matching
`ComputeLoginBackoffSeconds()`'s own first-failure wait but never
escalating past it) set on exactly the failures
`ShouldCountTowardLoginBackoff()` says shouldn't count toward the real
backoff -- checked the same way as `m_channelsLastFailedAt`/
`dispatcharr::IsRetryDue()` elsewhere in this codebase. While fixing
this, caught and fixed the same stale-failure-timestamp mistake in this
exact function before it ever shipped, one that `EnsureChannelsLoaded()`/
`EnsureEpgLoaded()` already had (see `docs/EPG.md`'s own entry on that
fix for the full account): `m_transientLoginFailedAt`/`m_loginBackoffUntil`
were about to be stamped from the same stale, pre-`Login()`-call `now`.

That same fix left one path completely unthrottled, caught and fixed
the very next pass (a 47th-pass audit, 2026-09-27, confirmed by code
trace, not itself independently reproduced): `EnsureAuthenticated()`
tried `RefreshAccessToken()` *before* either backoff gate, and
`RefreshAccessToken()` never clears `m_refreshToken` on its own failure
-- so once this addon has logged in successfully even once (covering
any outage that starts mid-session, as opposed to one right at addon
startup before any login has ever succeeded), every later
`EnsureAuthenticated()` call tried a full blocking `RefreshAccessToken()`
call -- holding the same `m_authMutex` -- completely bypassing both
gates. That made a mid-session outage the *more* common way to hit the
exact thundering-herd/serialization storm these gates exist to prevent,
not a narrow corner case of it. Fixed by moving both gates to run
before the refresh-token attempt too, and giving `RefreshAccessToken()`
its own `httpStatusOut` (matching `Login()`'s own pattern) so its
failure can be classified the same way: a 401/403 (the refresh token
itself genuinely rejected, not an outage) clears `m_refreshToken` so
it isn't retried forever and falls through to `Login()` for a fresh
pair of tokens; a transport failure/5xx sets the same transient cooldown
`Login()`'s own failures do and stops there, rather than also attempting
a second full blocking call against a host that just failed to answer
the first one.

2026-11-15: `RemainingAuthBudgetMs()`, the share of a short bound left for a refresh or login after waiting for the auth
flow lock (the 2026-11-14 sweep's MEDIUM, `docs/CLOSED_ITEMS.md`'s "A short-bounded call waits out another thread's
full-timeout login or token refresh"): no wait leaves the whole bound, a wait spends it, under a second left is no attempt, and
a bound under a second still gets its attempt when it did not wait. The lock wait itself (`try_lock_for()` in
`EnsureAuthenticated()`) is covered by the glue scenario `auth_flow_wait` (`close`, `catchup`, `handoff`, `status` and
`status_fresh`, all in CI; the first two fail on the old code at 29.7 s against a 5 s bound, and `status`, from the
branch's independent review, fails on the branch's first version: its give-up reported -1, which in an outage would have
had the live give-up blame the file server's port. `status_fresh`, from the branch's live check, fails on the second
version, which reported the last attempt's status: -1 again when the hung refresh is the first since a login).

2026-11-30: after a 5xx refresh `EnsureAuthenticated()` probes the server with the access token it holds, and
`ClassifyRefreshTokenFailure()` counts a 401 to that probe as a dead refresh token (`CLOSED_ITEMS.md`, "A token refresh
answered with 500 for a deleted account is retried as an outage, so a recreated account is never logged in again"). One
case pins it (`ShouldProbeAccessTokenAfterRefreshFailure()` only for a 5xx; a 401 probe making the failure a dead token;
a 2xx probe letting the call go ahead with the held token; every other probe answer, and no response to the refresh,
still transient), and another `ShouldLoginAfterHeldTokenRefused()` (at most one such login per 5 minutes); the wiring is
the glue scenario `auth_refresh_500` in five modes (refused, `lapsed`, `outage`, `works`, `expired`; in CI), the first
two failing on the old code and the last two on the branch's first probe version.

From the 2026-12-18 test-effectiveness sweep: `ClassifyRefreshTokenFailure()` treats a 300 or 302 from the probe as an outage and a 299
as the held token working (`tests/test_auth_backoff.cpp`): with the 2xx bound at 400 it fails. Checked by mutation.

### `CatchupSessionCache`

`CatchupSessionCache` is `ShouldReuseCachedCatchupSession()` (added
2026-09-29, fixing a real, confirmed, live-quantified bug -- see
docs/OPEN_ITEMS.md's own 2026-09-29 entry): whether
`DispatcharrClient::CreateCatchupSession()` can reuse its own last
result instead of POSTing another, redundant Dispatcharr catch-up
session. Confirmed against Kodi's own real current source
(`CPVRGUIActionsPlayback::PlayEpgTag()`, `PVRGUIActionsPlayback.cpp`,
and `CPVRPlaybackState::StartPlayback()`, `PVRPlaybackState.cpp`) that a
single catch-up play genuinely calls `GetEpgTagStreamProperties()`
twice, with identical `(channelUuid, programmeStart, durationMinutes)`
both times -- the first only to check `EPGPlaybackAsLive()` (which this
addon's own stream properties never set, per
`BuildCatchupStreamProperties()`'s own comment on the tried-and-reverted
history of that property), so the second call's own session is the only
one actually used; the first just sits in Dispatcharr's own store until
its own handshake expiry. Confirmed live, 2026-09-29: a single direct
`/api/catchup/sessions/` POST against the real lab instance took a
consistent ~0.31-0.32s, accounting for roughly 30% of catch-up
playback's own total ~1.1s startup delay when doubled -- a real,
user-perceptible cost, not a rounding error. Requires an exact match on
all three key fields (not just the channel -- a request landing within
the cache window for a genuinely different programme/duration must
never reuse a stale URL), and reuses `IsStaleSince()` (`Staleness.h`)
for the age check against a fixed 30-second `kMaxCatchupSessionCacheAge` (then; now
`kCatchupSessionCacheMaxAge`, 5 s, see below)
-- deliberately well under Dispatcharr's own 60-second catch-up-session
handshake expiry (`HANDSHAKE_TTL_SECONDS`, `apps/timeshift/sessions.py`)
so a reused URL is never handed out for a session that may have already
expired server-side. `CreateCatchupSession()`'s own cache hit skips
`EnsureAuthenticated()` and the network entirely, not just the POST
itself. Re-verified live: rebuilt, redeployed to the real Kodi test
client, and played a fresh already-aired programme -- informal
before/after `Player.Open` timing comparisons turned out too noisy
(single-sample, normal run-to-run jitter against a ~1.1s total dominated
by more than just the two POSTs) to cleanly show the expected ~0.3s
improvement, but new debug logging added alongside this fix (there was
none at all here before, despite this being a real blocking network
call) settled it directly: `CreateCatchupSession` logged a cache *miss*
for the first call, then a cache *hit* exactly 12ms later for the
second, confirming the redundant POST is genuinely skipped now.

The 30 s age turned out to be too long (`CLOSED_ITEMS.md`, "A catch-up replay 9 to 30 s after the first Play reuses a
session Dispatcharr has deleted", fixed 2026-11-16): Dispatcharr deletes a catch-up session 6.5 s after a viewing
connection closes, so a replay of the same programme inside the window was handed a URL that answered 401. The age is
now `kCatchupSessionCacheMaxAge` (5 s) in `CatchupSessionCache.h`, and `DispatcharrClient` holds the cache as a
`CatchupSessionCacheEntry` from that header. New tests pin a reuse 12 ms later (Kodi 21's second call), no reuse for a
replay 6.5 s later, and the age staying under 6.5 s (a compile-time check against Dispatcharr's two constants); the
last two fail on the old code. Kodi 22 asks once per Play, so on `Piers` the cache only serves a quick replay.

### `CatchUpUtil`

`CatchUpUtil` also gained `IsLikelySeekProbe()`/`ComputeShortGiveUpPosition()`
the same way, covering the "is this read likely one of ffmpeg's own
seek probes, or a genuine catch-up wait" decision (and the
`lastShortGiveUpPosition` update rule afterward) `ReadInProgressRecordingStream()`
and `ReadLiveTimeshiftStream()` each independently computed identically.

`EstimateSegmentDurationMs()` also gained an upper bound,
`kMaxSegmentDurationMs` (60 seconds, added 2026-09-26, a 39th-pass
audit, fixing a real, confirmed gap found via a project-wide review, not
itself independently reproduced): with no ceiling, one outlier segment
among the last `kSegmentDurationSampleCount` could dominate the average
and inflate `ComputeCatchUpAttempts()`'s own blocking-read budget from
seconds to potentially many hours (a lone 86400s segment -- the same
maximum `M3u8SegmentParser.cpp`/`LiveManifestParser.cpp`'s own UB/
overflow clamps still allow through -- averaged with 4 near-zero ones
turns into a roughly 14.4-hour blocking `Read()` call via the 3x-margin
formula). A genuine plausible trigger, not just a defensive guard:
Dispatcharr's own DVR ffmpeg command (confirmed against its real current
upstream source) doesn't remove a mid-stream PTS discontinuity from a
glitchy IPTV source, and the HLS muxer derives each segment's own
duration from PTS deltas.

2026-10-09: the live tail wait is taken in one-second slices (`kLiveTailWaitSliceMs`, `TailWaitEpisode`, `DecideTailWaitOutcome()`,
`HasTailWaitSliceElapsed()` in `CatchUpUtil.h`, unit-tested: episodes continue at one position and restart on a moved position or a
gap, the give-up decision needs the whole budget or a seek probe). The glue harness gained `live_tail_bound` (a frozen live tail: the
longest read, the `-1` retries before the first `0`, the total wait, and the stream resuming), which is how the change was measured
(4515 ms to 1004 ms); it is in CI's glue run. Its bound on the longest read is 2.5 slices since 2026-11-30, after the
1,800 ms one failed once on a busy runner (`CLOSED_ITEMS.md`); the unsliced 4,515 ms is still well past it. What no test reaches is how ffmpeg reacts to the `-1`s on a slow device; that was
checked by hand on a 64-bit phone on 2026-10-10 and showed no glitch (`docs/CLOSED_ITEMS.md`).

2026-10-11: the in-progress recording's tail wait uses the same slices (`ReadInProgressRecordingStream()` calls `HasTailWaitSliceElapsed()`,
`TailWaitEpisode` and `DecideTailWaitOutcome()`, so no new pure logic and no new unit test; the existing ones pin the decisions). The glue
harness gained `ip_tail_bound` (a frozen in-progress tail: same four measurements as `live_tail_bound`; it fails on the pre-change code with
one 4535 ms read and no `-1`), in CI's glue run. Checked live against a recording in progress, Stop latency at the tail 0.27 to 5.80 s before
and 0.28 to 1.37 s after (`docs/CLOSED_ITEMS.md`).

2026-11-02: reverted for the in-progress recording, which waits at the tail in one read again: Kodi reads a recording
again after a -1 only while its players hold data, so the slices ended playback a few seconds into a recorder stall
(confirmed live). `ip_tail_bound` now fails on any -1 at the tail and checks that one read waits out the budget (4535
ms) before the 0; on the sliced code it fails with four -1 answers. No unit test changes: the pure helpers it used
still serve the live tail.

2026-10-13: the live tail wait on a stalled buffer (`ComputeLiveTailWaitBudgetMs()`, `ComputeTailWaitSleepMs()`, `kLiveStallWaitBudgetMs`, `CatchUpUtil.h`, `tests/test_catch_up_util.cpp`): the 70 s budget only while the plugin answers, the ordinary budget when a refresh failed or for a seek probe or when it is already longer, and the refresh pause slowing to one per slice past the ordinary budget. The wiring is the glue harness's live tail scenarios: `live_tail_bound` (20 s of frozen buffer, no 0, slices under 1.8 s, a clean resume), `live_tail_ended` (the wait stops within four seconds of the plugin reporting the ffmpeg ended, in CI) and `live_tail_giveup` (the first 0 between 60 and 90 s, by hand, about 70 s). With the budget collapsed to the ordinary one a unit case and two glue checks fail. What no test reaches is Kodi's own tolerance of a minute of `-1` slices and the failover itself, measured live (`docs/TIMESHIFT.md`, "Upstream failover on a buffered channel: measured").

2026-10-25: what a live read answers once it gives up at the tail (`LiveTailGiveUpResult()`, `CatchUpUtil.h`,
`tests/test_catch_up_util.cpp`): -1 for a seek probe's give-up, 0 only for a wait that used its budget. A 0 leaves
Kodi's PVR stream at end of file until the next seek, so Kodi 21's two opening seeks on an HEVC channel ended playback
at its first stall; the case fails with the old 0. Kodi's end-of-file flag and `NextStream()` are not reachable from a
test; the stall and the seek timings were measured live on Kodi 21.3 and 22.0-RC1 (`docs/CLOSED_ITEMS.md`, "Server-side
mode: an HEVC channel's opening seek probe leaves Kodi at end of file, so its first stall ends playback").
2026-10-26: the glue harness gained `live_seek_probe`, which drives the real read: at a frozen live tail it seeks to the
end and reads at once, and the probe must answer -1 (measured: at once), the next read at the same position -1 after
one slice, and the stream must resume. The unit test covers only `LiveTailGiveUpResult()`; with the call site in
`ReadLiveTimeshiftStreamOnce()` put back to `return 0` every unit test still passed and this scenario fails, which a
review of the fix found.

### `ChannelAccess`

`ChannelAccess` (added 2026-11-30, `src/ChannelAccess.{h,cpp}`, `tests/test_channel_access.cpp`) turns Dispatcharr
refusing the channel list into what Kodi and the user are told (`CLOSED_ITEMS.md`, "A Streamer-role account is reported
as connected and shows an empty channel list with no explanation"). Four cases: only a 403 is a refusal (a 401 is the
login's, reported elsewhere); a refusal turns a later "connected" into "access denied" and leaves every other report
alone; the Streamer role read from `user_level` below 1, with no usable level not counting; and the notice naming the
role only for a Streamer. The wiring (`NoteChannelListRefused()`, `NoteChannelListReadable()`, the connection report
and the constructor's key step) is the glue scenario `streamer_account` (in CI), which fails on the old code at every
check, and without the masking in `OnConnectionObserved()` at its middle phase (an authenticated 200 while the list is
still refused).

### `ChannelGroupFilter`

`ChannelGroupFilter` is `FilterChannelGroupsWithChannels()`, dropping a
channel group with no member channels left in the just-fetched channel
list -- Dispatcharr's `/api/channels/groups/` returns every group that
has ever existed, including ones no longer enabled for any M3U account,
and "enabled" isn't itself a property of the group to check directly.

`ChannelGroupFilter` also has `FilterChannelGroupsByKind()` (2026-10-10, radio support): a group is listed under TV or Radio
by the channels it holds, so a group with both kinds appears in both lists and a server without the radio flag yields an
empty radio list. `ParseChannelJson()` reads `effective_is_radio` over `is_radio` (false when absent or null), and
`HasChannelLineupChanged()` treats a flipped flag as a change. The glue harness's `functional` scenario checks the same
through the real `PVRDispatcharr` (its fake has a radio channel in a mixed group).

### `ChannelLineupChange`

`ChannelLineupChange` is `HasChannelLineupChanged()` and
`ShouldTriggerKodiChannelSync()` (added 2026-09-29, fixing a real,
live-confirmed inefficiency -- see `docs/OPEN_ITEMS.md`'s own entry):
`EnsureChannelsLoaded()` used to poke Kodi
(`TriggerChannelUpdate()`/`TriggerChannelGroupsUpdate()`) on every
successful commit, so each otherwise-uneventful periodic refresh -- and
the concurrent duplicate startup fetch -- cost a full pointless channel/
group resync. The gate compares the old and new lineup
order-insensitively by id over every `Channel` field plus the group
`(id, name)` set, and additionally fires an unchanged lineup once 24h
have passed since the last poke, so a fire-and-forget trigger Kodi missed
isn't lost until the next real change. Also see
`tools/tests/test_timezone_settings_sync.py`, a cross-file check that
`TimeZoneUtil.cpp`'s `kKnownTimeZones` and `settings.xml`'s
`recurring_rule_timezone` options list the same zones (drift between them
already caused one real regression, 2026-09-09).

2026-12-25: `ShouldRefuseEmptyLineup()`: an empty list in place of a full one is refused at first and for a minute after,
then believed; with nothing held it is believed at once. The wiring is nine `fault_probe` entries in `tests/glue/ci.sh`
(`docs/CLOSED_ITEMS.md`, "A successful empty channel list wipes Kodi's channels").

2026-12-26: the same function also for the first answer of a new instance; a believed
empty list is not refused again. `ChannelListMaxAge()`: five minutes for an empty list, or less if less is configured.
`EmptyLineupRecheckDueAt()`: a failed look waits for its retry gate, without which the background thread would run once a
second for a whole outage. In the glue harness, five `fault_probe` entries (`docs/CLOSED_ITEMS.md`, "An empty channel list
at the first load after a Kodi start still wipes Kodi's channels" and the entry after it).

### `ChannelNumber`

`ChannelNumber` is `SplitChannelNumber()` and its accessors (three; the
tests-only key accessor was removed on 2026-11-30, its tests moved to
`FormatChannelGuideKey()` and `SplitChannelNumber()`'s own key) (added 2026-09-30, fixing a real, live-confirmed bug -- see
`docs/OPEN_ITEMS.md`'s entry on fractional channel numbers and
`docs/EPG.md`'s "Fractional channel numbers" section): Dispatcharr's
`channel_number` is a float server-side, so a subchannel like 5.1 is
real, but `Channel::channelNumber` was a plain `int` and
nlohmann::json's `get<int>()` silently truncates rather than throwing --
so 5.1 reached Kodi as channel 5, and two channels then read as the same
number to `FindAmbiguousChannelNumbers()`, which made *both* refuse a
guide. Confirmed live against three disposable channels numbered 88881,
88881.1 and 88882.5 (Kodi showed 88881/0, 88881/0 and 88882/0, and none
of the three got a guide in 8 minutes), and re-verified after the fix on
the same data (88881/0, 88881/1, 88882/5, all three with a guide).
`Channel::channelNumber` is now a `double`; `SplitChannelNumber()` derives
Kodi's channel number (the integer part), Kodi's sub-channel number (the
digits after the decimal point read as an integer -- lossy for a
leading-zero fraction and capped at nine digits, which is why nothing that
must tell channels apart uses it) and the guide-lookup key: the exact text
Dispatcharr's own `format_channel_number()` puts in `<channel id>` (an int
for a whole value, otherwise Python's `str(float)`, reproduced as the
shortest decimal string that reads back as the same double, through a
classic-locale stream so a comma-decimal Kodi locale can't turn "5.1" into
"5,1"). `HaveChannelNumbersChanged()`, `FindAmbiguousChannelNumbers()` and
both `m_epgByChannelNumber` lookups now compare that key text rather than
an int, so 5 and 5.1 are different channels everywhere. What Kodi can
display and what the export keys by are separate questions (changed
2026-09-30, fixing a real bug confirmed live -- see `docs/OPEN_ITEMS.md`'s
entry on null and zero channel numbers and `docs/EPG.md`): a number Kodi
can't show (0, negative, below 1) still has a key -- Dispatcharr exports
a channel numbered 0 as `<channel id="0">` -- and a channel with NO number
(`Channel::hasChannelNumber`, false for a null `channel_number`, which
`ChannelParser` otherwise reads as 0.0) is exported under its own id.
`FormatChannelGuideKey()` and `ChannelGuideKey()` (`ChannelRenumbering.h`)
produce that text for a whole channel, and numbers and ids share one
`<channel id>` space, so an unnumbered channel 77 and a channel numbered 77
are caught as ambiguous like any collision. Only a number that isn't
finite or is at least 1e15 has an empty key and is never looked up.

### `ChannelParser` and `TimerRuleParser`

2026-12-22: `WasSeriesEvaluationSkipped()` (`test_timer_rule_parser.cpp`): only the lone "concurrent evaluation in
progress" detail counts, not a rule skipped for a reason of its own or an oddly shaped answer. That the evaluation is
then asked for again is the glue harness's `fault_probe` with `eval_busy=1`, which the code before it fails.

`ChannelParser` (`ParseChannelJson()`/`ParseChannelGroupJson()`) and
`TimerRuleParser` (`ParseTimerRuleJson()`/`ParseRecurringRuleJson()`)
are the same per-item field-mapping-core pattern as `RecordingParser`,
applied to `DispatcharrClient::GetChannels()`/`GetChannelGroups()`/
`GetTimerRules()`/`GetRecurringRules()`'s own per-item loops --
`ParseChannelJson()` in particular preserves real documented fallback
chains (`channel_group` as a nested object or a bare id, `tvgId` from a
nested `epg_data` object or the channel's own effective/plain field, and
-- added 2026-09-26, fixing a real asymmetry found via a project-wide
review, confirmed against Dispatcharr's own real current upstream
source -- `name`/`channelNumber`/`logoId`/the bare-id `groupId` each
preferring their own `effective_name`/`effective_channel_number`/
`effective_logo_id`/`effective_channel_group_id` over the raw field,
the same per-field `ChannelOverride` mechanism `tvgId`/`epgDataId`
already preferred theirs for. The channel-number case matters beyond
display: Dispatcharr's own XMLTV export keys `<channel id>` by
`effective_channel_number` in its default `tvg_id_source` mode -- the
mode this addon's own channel-number-keyed EPG lookup already assumes
-- so an overridden channel number this addon didn't also read broke
EPG matching for that channel entirely, not just its displayed number).

2026-10-19: `ParseRecurringRuleJson()` reads a 100000-deep value inside `days_of_week` on a 1 MiB thread stack; it crashed
when `days_of_week` was bound through `cond ? x : json()` (see `RecordingParser` below for the mechanism).

From the 2026-12-18 test-effectiveness sweep: `ParseRecurringRuleJson()` keeps Sunday (6) from a parsed answer, which nlohmann holds as unsigned
(`tests/test_timer_rule_parser.cpp`; the existing case built a signed 6, so the unsigned branch's bound was untested), and
`ParseChannelJson()`/`ParseChannelGroupJson()` default a missing `id` and `catchup_days` to 0
(`tests/test_channel_parser.cpp`). The first fails with the unsigned bound at `< 6`, the second with any default moved
to 1. Checked by mutation.

### `ChannelRenumbering`

`ChannelRenumbering` is `HaveChannelNumbersChanged()` (added 2026-09-26,
a 23rd-pass audit, fixing a real, confirmed bug found via a project-wide
review, confirmed against Dispatcharr's own real current upstream
source, not itself independently reproduced): whether any channel
common to two channel snapshots (matched by id) has a different
`channelNumber` between them. Dispatcharr's own "compact numbering"
scheme (`apps/channels/compact_numbering.py`, whose own docstring says
as much) shifts every channel number after a hidden/unhidden one to
close the gap, so hiding a single channel in a compact-numbered group
renumbers every later channel in it. `GetEPGForChannel()` keys its own
cache by channel number, and this addon's own channel and EPG refreshes
run on completely independent timers (`channel_refresh_hours`, default
12h, vs. `epg_refresh_hours`, default 4h) with nothing telling the EPG
side a renumbering just happened -- so a shifted channel could show its
former neighbor's guide (or none at all) for up to the full
`epg_refresh_hours` window even after the channel list itself already
picked up the new numbers. `EnsureChannelsLoaded()` now resets
`m_epgLoadedAt` (not `m_epgLastFailedAt`, so the failure backoff still
applies) whenever this returns true, comparing against `m_channels`
before it's overwritten -- naturally false on a first load (an empty
snapshot has no common id to disagree on yet), no special-casing
needed. Also catches a channel *id* new to this addon reusing a number
a different, since-removed id used to hold (added 2026-09-26, a
24th-pass audit, fixing a real, confirmed gap in the fix above found
via a project-wide review, confirmed against Dispatcharr's own real
current upstream source, not itself independently reproduced):
`Channel.get_next_available_channel_number()` (`apps/channels/models.py`)
hands out the lowest free number, so deleting a channel and creating
(or auto-syncing) a brand-new one can reuse the exact same number an
id-only comparison would otherwise miss entirely, since the two
snapshots share no common id at all -- the identical
wrong-guide-shown symptom, just reached a different way. Deliberately
does NOT also trigger for a genuinely new number never seen before (a
brand-new channel with nothing to reuse) -- that's "no guide yet", not
"wrong guide", the same tolerated delay any newly-added channel already
has until its own next natural EPG refresh.

`ChannelRenumbering` also gained `FindAmbiguousChannelNumbers()` (added
2026-09-28, fixing a real, confirmed bug found live -- the exact
duplicate-channel-number EPG-collision this file's own comments already
cross-referenced before this fix existed): Dispatcharr genuinely permits
two channels sharing the same `channel_number`, and its own
unauthenticated `/output/epg` export (this addon's only export path)
has no way to disambiguate a collision -- both colliding channels get
exported under the identical `<channel id="N">`. Confirmed live against
a real instance: pulled the real XMLTV feed and found exactly the
predicted shape (two separate `<channel id>` tags for one number, no
disambiguation, with real `<programme>` entries attached to that one
shared id), then confirmed the practical consequence through a real
Kodi client -- one colliding channel's own guide was showing the
*other* colliding channel's real programme titles verbatim.
`PVRDispatcharr::m_ambiguousChannelNumbers`, recomputed alongside
`m_channels` on every `EnsureChannelsLoaded()`, now gates both
`GetEPGForChannel()` and `ResolveRecordingBroadcastId()`'s own
`m_epgByChannelNumber` lookups -- an ambiguous channel now reports
plain "no guide data" on both sides of the collision (matching the
existing null-`channelNumber` convention) rather than risk showing
either channel's guide as the wrong one's. Re-verified live after the
fix: the same two colliding channels both correctly reported empty
guides, with a debug log line identifying which channel/number
triggered it, while an unrelated, non-colliding channel's own real
guide (its full guide) was completely unaffected.

### `ConnectionReport`

2026-10-12: `ConnectionReport` (`ReportForAuthFailure()`, `ConnectionReportLatch`; `tests/test_connection_report.cpp`): the mapping from a login or refresh failure's HTTP status to what Kodi is told (400/401/403 access denied; no response and 5xx unreachable; 429, other statuses and silence under a caller's short deadline nothing), and the latch that hands the newest observation to the one thread that calls Kodi (a change is delivered once, a burst delivers only where it ended, a change undone before delivery delivers nothing, `CONNECTED` is held while the account's DVR access level is unknown and released after, and four observer threads against one deliverer end on the last state, run under the TSan job too). The wiring (the observer in `EnsureAuthenticated()`, the startup version failure, the worker thread, the held `CONNECTED`) is covered by the glue harness's `connection_state` scenario, not unit tests: healthy, 401, 429, server down at start and a 502 at login are in CI's glue run, down-then-back (`CONN_RECOVER=1`, 60 s) is by hand. The scenario found, before the live run, that a server down at start never reached the login layer (the startup version check defers the login), which is why that branch reports on its own. The scenario also exposed an old weakness of the harness, a random port that could collide with an earlier scenario's client port and leave the fake unstarted; `tests/glue/run.sh` now picks a free port and retries. What no test reaches is Kodi's own handling of the states; that was read in the Kodi 21 source and seen live (`docs/CLOSED_ITEMS.md`).

2026-10-12: `IsConnectLevelFailure()` and `LinkHealth` (`ConnectionReport.h`, `tests/test_connection_report.cpp`): which libcurl results count as the server being out of reach (a timeout does not, unless the connection was never established), and the streak rule over the run of request outcomes (three failures spanning ten seconds, a burst inside ten seconds is a blip, an answer ends the streak, a gap over a minute starts a new one, a 5xx and a non-connect failure neither count nor end one, an authenticated 2xx is "connected", an unauthenticated one or a 4xx is not), plus the latch turning an unreachable server into "lost" once the link was up and never back into "unreachable". The wiring in `Request()` (`NotifyLinkAttempt()`, the connect-time probe) is covered by the glue harness: `connection_loss` (connected, lost about eleven seconds after the server drops connections, nothing more while it stays down, connected half a second after it returns) and `connection_blip` (five seconds of failures report nothing), both in CI's glue run and clean under TSan. `AddTimer` is the scenarios' traffic generator, one request a second, since the harness has no client making requests on its own at that rate. What no test reaches is a real server that drops packets (the connect-time branch is unit-tested as a flag, not driven) and Kodi's own handling of the states (read in the Kodi 21 source and seen live).

2026-10-13: the server-mismatch report (`ReportForAuthFailure()` and `ConnectionReportLatch`, `tests/test_connection_report.cpp`): every status Dispatcharr's token endpoint never answers with (a 2xx that is not a token, a 3xx, 404, 405, 501) is `kServerMismatch`, the three credential statuses stay `kAccessDenied`, the gateway errors stay `kUnreachable` (501 is the one 5xx that is a mismatch), the 429 and unexplained 4xx stay silent, none of it depends on a caller's short deadline; the latch delivers a mismatch once and at once (not held like `CONNECTED`), corrects it to connected on the next login, and reports an outage after it as unreachable rather than lost. With the mismatch branch disabled the mapping test fails. The wiring is the glue harness's `connection_state` scenario with `login_status=404`, `405` and `200` (a login that answers without a token), all expecting `mismatch` and all in CI; with the branch disabled the 404 run reports nothing. What no test reaches is Kodi's own handling of the state, read in the Kodi 21 source and seen live (a plain web server, an everything-404 server, and a proxy that answered 404 for 40 s before forwarding to the real Dispatcharr; `docs/CLOSED_ITEMS.md`). What no test reaches is Kodi's own re-read and its menus, which were read in the Kodi 21 source and seen live (the closed entry on the view-only restart warning in `docs/CLOSED_ITEMS.md`).

2026-11-02: `ConnectionReportLatch::RequestResend()` (`tests/test_connection_report.cpp`): the delivered state is handed out once more on request (and only once), a lost connection is resent as lost, a request before anything was delivered sends nothing early and does not release a held `CONNECTED`, and a real change after a request is delivered as a change and uses the request up. The wiring (`ResendConnectionReport()` from `OnSystemWake()` and the recording-refresh tick) is the glue harness's `connection_resend` scenario: the stub drops every `ConnectionStateChange()` until the startup report has been attempted, as Kodi does while the client's calls are blocked, then a wake must bring `connected` to Kodi; on the code before the fix nothing arrived in 10 s. In CI. That Kodi drops the callback in that window, and ignores a state equal to the one it holds, was read in the Kodi 22 RC1 source, not reproduced (`docs/CLOSED_ITEMS.md`, "A connection state Kodi ignores while its PVR manager is stopped...").


2026-11-16: the connection string and backend hostname Kodi shows with these reports (`GetConnectionString()`,
`GetBackendHostname()`) come from the client's own connection settings, not the saved ones (`docs/CLOSED_ITEMS.md`,
"Kodi's connection notice names the configured server, not the one in use"). Not unit-tested (Kodi-facing); the glue
harness's `functional` scenario saves a different host and port after construction and expects both to still name the
server in use, and fails on the old code with the saved values.

### `CurlCallbacks` and `RedirectPolicy`

2026-12-01: `EtagHeaderCallback()` and `IsUsableEntityTag()` (`tests/test_curl_callbacks.cpp`), for the manifest
route's ETag (`docs/CLOSED_ITEMS.md`, "An unchanged live manifest is still sent in full"). The tag is read in any case,
with or without a space, strong or weak, trailing blanks dropped; other header lines leave it alone and a new status
line clears it. Since the addon sends it back as `If-None-Match`, a value that could not go back in a request header is
refused and clears what was held: unquoted, a quote, a space, CR, LF (a header injection attempt), non-ASCII, a lone
quote, empty, and one over `kMaxEntityTagBytes`; an empty tag and one exactly at the limit are kept.

`CurlCallbacks` also gained `BoundedStringSink`/`BoundedWriteCallback` and the three
per-call-site ceilings (API JSON 128 MiB, XMLTV 512 MiB, in-progress playlist 64
MiB, each chosen from a size measured live) -- an unbounded `WriteCallback` ended a
runaway response in `std::bad_alloc` thrown inside a C callback, so an overflow now
fails the transfer with an error naming the limit; the size multiplication is
checked before it wraps. `RedirectPolicy` is `ParseUrlOrigin()`/`IsSafeRedirectTarget()`,
the per-hop policy of `DispatcharrClient::PerformWithSafeRedirects()` (same host,
never https to http, no userinfo, absolute http(s) only; a different port is fine),
which replaced `CURLOPT_FOLLOWLOCATION` on every request that carries credentials,
because libcurl forwards an `X-API-Key` header and a 307/308 POST body to any host
(reproduced live: a login password re-sent to a different host). `Request()`'s 401 path
now goes through `InvalidateAccessTokenIfCurrent()` and `EnsureAuthenticated()`
instead of calling `RefreshAccessToken()`/`Login()` directly (11 logins and 11
refreshes in 170s became 3 and 1 against a proxy that answers every call 401).
All four confirmed live; see `docs/API_NOTES.md`.

`CurlCallbacks` gained `TransferAbortResult()`: every request carries a transfer-progress callback so
`DispatcharrClient::AbortInFlightRequests()` -- called first in `~PVRDispatcharr()` -- ends them at once, and the recording-refresh thread no longer holds its mutex across its network calls, which together took Kodi's exit with a request hung from 27.1 s to 2.1 s (live) and made the `notify_all()`-under-the-mutex fix safe. The guide fetch, the live segment fetch and the heartbeat POST had hand-built handles that missed that callback (fixed 2026-10-03), and -- the larger half, found when fixing them changed nothing live -- `GetEPGForChannel()` used to wait in `EnsureEpgLoaded()` on a guide fetch in progress (or run it) on Kodi's own PVR manager and EPG threads, which Kodi stops before it destroys the instance, so the destructor's abort flag was never reached while a guide download stalled (108.7 s to exit before, 3.7 s after). Only the background thread fetches the guide now; `GetEPGForChannel()` calls `RequestGuideFetchIfWanted()`, gated by `dispatcharr::ShouldAttemptGuideFetch()` (`Staleness.h`, unit-tested), and answers from the cache -- see `docs/CLOSED_ITEMS.md`'s "Kodi's own threads waited on the guide fetch, and two transfers could not be aborted at shutdown".

2026-11-30: `DescribeBoundedFetchFailure()`, the one place a failed bounded fetch's message is built (the API
response, the guide and the in-progress playlist each wrote it out before; `docs/CLOSED_ITEMS.md`, "DispatcharrClient:
finish the curl RAII conversion"). One case, through the callers' own `kApiResponseFetchText`,
`kXmlTvGuideFetchText` and `kInProgressPlaylistFetchText`, holds each form word for word (`docs/API_NOTES.md` quotes
the API's limit message): curl's error with its prefix (and a null error), the ceiling in MiB with and without the
API's suffix, and running out of memory winning over `exceeded`, which an allocation failure also sets.

From the 2026-12-18 test-effectiveness sweep: `IsUsableEntityTag()` refuses a bad byte as the first, last or only character of the tag, DEL,
and a missing closing quote, and `EtagHeaderCallback()` skips a tab after the colon (`tests/test_curl_callbacks.cpp`);
the byte ceilings gained upper bounds per address width (128/64, 512/256 and 64/32 MiB). They fail with the
character loop's start or end moved by one, the 0x7E bound at 0x7F, the closing-quote check removed, a space-only
skip after the colon and a 64-bit JSON ceiling ten times larger. Checked by mutation.

### `DvrAccess`

`DvrAccess` is `ComputeDvrAccess()`/`ParseDvrAccessFromUserJson()`/`CanManageDvr()`, mirroring the
server's `get_dvr_access()`; `GetCapabilities()` advertises timers/recording delete/rename only for an account that can manage (a view-only account used to be offered actions
that only failed; confirmed live, `supportstimers: false`).

2026-10-13: the account's DVR access level reaching Kodi (`SyncDvrAccessFromDispatcharr()`, `GetCapabilities()`), by the glue harness's `dvr_access` scenario against a fake that answers `user_level=1` (Dispatcharr's view-only default for a Standard user): after the connection report, a second capabilities read (what Kodi does on `CONNECTED`) hides timers, recording delete and rename and keeps the recordings list, and with the server unreachable until after Kodi's first read (`late`, about a minute, in CI) the addon queues no "Restart Kodi" advice. The late scenario fails against the old code with the warning's text and passes without it; the fast one (level known before the first read) cannot see the warning. The glue stub now keeps the text of each queued notification.

2026-11-02: `DvrAccessFromAnsweredUserJson()` (`tests/test_dvr_access.cpp`): an answer from `/api/accounts/users/me/` with no usable `user_level` (missing, not a number, not an object) settles the level as "manage" with `levelKnown` false, and one with a level gives that level. The wiring (`GetCurrentUserDvrAccess()` succeeding on such an answer, so the held `CONNECTED` goes out) is a `connection_state` run with `CTL="me_no_level=1"`, expecting `connected`; on the code before the fix it reported nothing in 4 s. In CI (`docs/CLOSED_ITEMS.md`, "CONNECTED is held back with no limit while the DVR access level is unknown").

2026-12-19: `ParseAdminFromUserJson()` (`tests/test_dvr_access.cpp`): the admin check reads a numeric `user_level` only,
and a `null`, a string, a list or no level leaves the flag alone and reports failure, which used to read as level 0 and
warn a Server-side user the account "isn't an admin" (`CLOSED_ITEMS.md`, "A `user_level` that is not a number read as
level 0..."). The fault behind it was reproduced in the glue harness (`f_me=nullfields`).

### `EdlDecision`

`EdlDecision` (2026-10-10) is `ShouldAskPluginForEdl()` and `WithoutBreaksCoveringRecording()`, with `ParseComskipInfo()`
in `RecordingParser`. The first reads the comskip result shapes `comskip_process_recording` writes (mark, no commercials,
cut, not installed, error) and only declines to ask where no EDL file can exist, so an older block with no `skipped` or
`segments_kept` key is still asked (a test pins that, the one that would lose markers if "completed without mode: mark"
were read as cut mode). The second drops a cut or commercial break covering nine tenths of the recording, clamped to the
duration, with the live numbers as its first test (an EDL of 35.27 s over a 33 s recording). The glue harness's
`functional` scenario checks both through the real `GetRecordingEdl()` against a fake plugin that counts its calls, and
fails with either decision disabled.

### `EpgProgramMatch`

`EpgProgramMatch` is `FindEpgEntryIndexCoveringRecording()` (added
2026-09-26, a 32nd-pass audit, fixing a real, confirmed bug found via a
project-wide review, confirmed against both Kodi's own real current SDK
source and Dispatcharr's own real current upstream source, not itself
independently reproduced): `PVRDispatcharr::GetTimers()` never called
`SetEPGUid()` on a one-time recording's timer, so Kodi had no direct
link back to the EPG tag it was recorded from. Kodi's own fallback probe
(`CPVRTimerInfoTag::GetEpgInfoTag()`, `PVRTimerInfoTag.cpp`) then tries
`GetTagBetween(timerStart-2min, timerEnd+2min)` instead, requiring the
EPG tag's own start time to fall at or after `timerStart-2min` -- but
`rec.startTime` can already be later than the programme's own real
start: `RecordingSerializer.validate()` silently clamps a past
`start_time` to `now` on create/update. Pressing "Record" on a
programme already more than 2 minutes into its own run therefore left
Kodi with no way to link the resulting timer back to its EPG tag at
all -- the guide kept offering "Record" instead of showing a recording
indicator, and a second press created a second, duplicate `Recording`
row server-side (Dispatcharr has no overlap guard of its own).
`FindEpgEntryIndexCoveringRecording()` finds the right entry anyway,
mirroring Dispatcharr's own server-side match
(`_match_epg_program_by_timeslot()`, `apps/channels/tasks.py`): the
entry with the largest overlap against the recording's own window, but
only when that overlap covers at least 80% of the recording's own
duration (a recording spanning multiple programmes with no single
dominant one returns no match, same as Dispatcharr's own "Custom
Recording" fallback for that case). This overlap-ratio approach works
despite the same clamped `rec.startTime`, for the same reason
Dispatcharr's own server-side auto-enrichment (which populates
`custom_properties.program` from this exact same clamped `start_time`)
is unaffected by it: both the overlap and the recording's own duration
are measured from the same clamped start, so the ratio stays consistent
regardless of how late the recording actually started -- unlike Kodi's
own fixed +/-2-minute window, which isn't. `GetTimers()` calls this
against this addon's own already-cached, channel-number-keyed XMLTV
data (`m_epgByChannelNumber`) and, on a match, computes the same
`ComputeBroadcastId()` (`EpgTagUtil.h`) `GetEPGForChannel()` itself
would have assigned that exact entry, so the two stay consistent.

`EpgProgramMatch` also gained `FindEpgEntryIndexByStartTime()` (added
2026-09-26, a 34th-pass audit, fixing a real, confirmed gap in the fix
above found via a project-wide review, confirmed against Dispatcharr's
own real current upstream source, not itself independently reproduced):
the overlap-ratio approach alone still fails a *padded* recording --
Dispatcharr's own web UI Guide "Record" button and series-rule-
materialized occurrences both apply global pre/post-padding directly to
`start_time`/`end_time`, which can push the overlap ratio below 80%
well before the programme is even over (fails once post-padding alone
exceeds a quarter of the programme's own remaining runtime), especially
combined with the same past-start clamp -- the exact pass-32 symptom
again, just reached via a Dispatcharr-web-UI-created recording instead
of a Kodi-created one. `FindEpgEntryIndexByStartTime()` matches by a
recording's own true, never-padded `Recording::programStartTime`
(`RecordingParser.cpp`, parsed from `custom_properties.program.start_time`
when present -- never present for this addon's own recordings, since
`CreateOneTimeRecording()` deliberately omits `custom_properties` on
create and Dispatcharr's own later enrichment for those only ever
backfills id/title/sub_title/description, never times) within a small
tolerance, tried first; the overlap-ratio function above is the
fallback when it isn't available or doesn't match. Both are now shared
by `GetRecordings()` too (previously only `GetTimers()` linked a
still-recording timer to its EPG tag, never a finished recording to its
own) via a new `PVRDispatcharr::ResolveRecordingBroadcastId()` helper --
see docs/OPEN_ITEMS.md for the one durability gap this doesn't close
(a match depends on the EPG entry still being present in this addon's
own cached guide, which drops an already-ended entry at its own next
XMLTV refresh).

`EpgProgramMatch` also gained `ResolveEpgOverlapWindow()` (added
2026-09-26, a 36th-pass audit, fixing a real, confirmed gap in the fix
above found via a project-wide review, not itself independently
reproduced): `ResolveRecordingBroadcastId()`'s own overlap-ratio
fallback always ran on the recording's own possibly-padded/clamped
`[recStartTime, recEndTime)`, even when `FindEpgEntryIndexByStartTime()`'s
own exact match had already failed for a *known*, non-zero
`programStartTime` (which happens routinely -- the durability gap just
above) -- risking a *wrong* match, not just a missing one, for a padded
recording: with enough post-padding relative to a short programme's own
duration, the padded window's own >=80% overlap can land on the *next*
programme instead, linking this recording's timer/EPGEventId to an
unrelated show for as long as it airs.
`ResolveEpgOverlapWindow()` prefers `[programStartTime, programEndTime)`
-- the recording's own true, never-padded programme window -- whenever
both are valid, all-or-nothing (never pairing one end from the
programme window with the other from the padded/clamped recording),
falling back to `[recStartTime, recEndTime)` only when they aren't. A
recurring-rule occurrence's own `program.start_time`/`end_time` are
never separately padded in the first place -- confirmed against
Dispatcharr's own real current upstream source,
`sync_recurring_rule_impl()` (`apps/channels/tasks.py`): both are
derived from the exact same `start_dt`/`end_dt` as the recording's own
top-level `start_time`/`end_time`, via a plain `Recording.objects.create()`
that never goes through `RecordingSerializer.validate()`'s own padding
logic at all -- so preferring the programme window there is a no-op for
that case, not a behavior change.

From the 2026-12-18 test-effectiveness sweep: `FindEpgEntryIndexCoveringRecording()` keeps the larger overlap when the next programme comes
second (`tests/test_epg_program_match.cpp`; every earlier case had it first): with the overlap comparison always true it
fails. Checked by mutation.

### `EpgTagUtil`

`GenreForCategories()` (2026-12-24) gives the genre type and sub-type for an entry's categories: the mapped type with
`EPG_GENRE_USE_STRING` as the sub-type, or that marker as the type when nothing maps. The glue harness's `functional`
checks both reach Kodi.

`EpgTagUtil` also gained `ShouldIncludeEpisodeDates()`,
`CategoriesIndicateSeries()`, `JoinCategories()`, and
`ComputeEpgTagFlags()`, covering four small field-mapping decisions
`GetEPGForChannel()`'s per-entry loop made inline -- the last mirrors
`EPG_TAG_FLAG_*` as raw bit shifts the same way `MapCategoriesToGenreType()`
already mirrors the content-mask constants.

`EpgTagUtil` also gained `ShouldOfferCatchup()` (added 2026-09-28, fixing
a real, confirmed bug found live: `GetChannels()`'s `SetHasArchive()`,
`IsEPGTagPlayable()`'s own `IsWithinCatchupWindow()` call, and
`GetEPGTagStreamProperties()` all used to ignore Dispatcharr's own
instance-wide and per-user catch-up on/off switches entirely --
`apps/timeshift/api_views.py`'s catch-up endpoint 403s "Catch-up is
disabled" when either is off, independent of any per-channel
`catchupEnabled` flag, so Kodi kept offering "Play" for an already-aired
programme that was always going to fail, with nothing surfaced to the
user beyond a debug log line. Folds a channel's own `catchupEnabled`
together with two new `PVRDispatcharr`-cached flags
(`m_catchupEnabledGlobally`/`m_catchupEnabledForCurrentUser`, fetched
once at construction via `DispatcharrClient::IsCatchupEnabledGlobally()`/
`IsCatchupEnabledForCurrentUser()` -- the latter reusing the exact
`/api/accounts/users/me/` response `IsCurrentUserAdmin()` already
fetches, just also reading `custom_properties.catchup_enabled` from it).
Both cached flags default `true` (fail open) on a fetch error, matching
`dispatcharr_is_admin`'s own established reasoning -- Dispatcharr's own
403 stays the authoritative enforcement either way, this is purely
about not advertising something that's going to fail.
`GetEPGTagStreamProperties()` also gained its own early-exit check using
the same function (with a `QueueNotification` explaining why) as defense
in depth for a stale cached "is playable" decision, rather than relying
on `IsEPGTagPlayable()` alone. Re-verified live against the real lab
account, both directions: with the per-user flag disabled (and Kodi
restarted, since these flags are startup-only, matching the admin-check
sync's own convention), `PVR.GetChannelDetails` correctly reported
`hasarchive: false`, and `Player.Open` on an already-aired broadcast was
rejected by **Kodi's own core** before ever reaching this addon at all
(`Invalid params`, confirmed via `kodi.log` that neither
`IsEPGTagPlayable`'s nor `GetEpgTagStreamProperties`'s own log lines
appear for that attempt) -- a strictly better outcome than the fix's own
defense-in-depth branch even anticipated, since that branch never needed
to run. Re-enabling and restarting confirmed `hasarchive: true` and real
catch-up playback both working normally again.

`EpgTagUtil` also gained `ComputeGuidePrevDays()` (added 2026-10-02): the guide fetch sends `?prev_days=N`, N the longest catch-up window among channels that offer catch-up (capped at the server's 30, none when no channel does), so catch-up works on a fresh install or guide reset instead of only for what Kodi cached before a programme aired. Measured: +25% guide traffic for any N >= 1, and 3/7/30 identical because the source only holds ~2 days of history; confirmed live that the request carries it.

From the 2026-12-18 test-effectiveness sweep: episode 1 alone sets `IS_SERIES` and `BuildXmlTvQuery(1)` asks for one day back
(`tests/test_epg_tag_util.cpp`); both fail with their `> 0` changed to `> 1`. Checked by mutation.

### `ExceptionGuard`

2026-11-02: `DescribeCurrentException()` (`ExceptionGuard.h`, `tests/test_exception_guard.cpp`): a `std::exception` is described by its own `what()`, a `std::bad_alloc` gets a non-empty description, anything else gets a fixed text, and the pointer stays valid while the handler runs (the rethrow inside does not copy). It is the log text of the guard on every PVR override, `CreateInstance()` and `SetSetting()`. The guards are the glue harness's `escaped_exception` (a recording transfer that throws `std::bad_alloc` inside `GetRecordings()`: `PVR_ERROR_FAILED`, a log line naming the override, and the next call working) and `escaped_exception_ctor` (a settings read that throws during the constructor, after the startup login has scheduled a connection report on a detached thread: the exception must reach the caller with that thread joined). Both end in `std::terminate` without the guards and both are in CI. The `addon.cpp` catches are not built by the harness (it constructs `PVRDispatcharr` directly) and were checked by reading (`docs/CLOSED_ITEMS.md`, "Nothing stops an exception crossing from a PVR callback into Kodi").

### `GuideLoad`

2026-12-22: `GuideLoad.h` (`tests/test_guide_load.cpp`): when an empty guide is refused (`ShouldKeepHeldGuide()`: only
while the held guide has a programme still to end, and channel ids with nothing under them count as empty), the counts
behind the "guide loaded" log line (`SummariseGuideLoad()`: nothing sent, ids that match no channel and shared numbers
each give a different picture), and the bounded, ordered text of the shared numbers. The wiring in `EnsureEpgLoaded()`
is the glue harness's `fault_probe` with `f_epg=emptytv`, which lost the whole guide before (`docs/CLOSED_ITEMS.md`, "A
well-formed guide with no programmes replaces a populated one for the whole refresh interval").

2026-12-24: which channels Kodi is told of after a load (`HasChannelGuideChanged()`, `ShouldTellChannelGuide()`,
`GuideKeysInLineupOrder()`): a guide that only aged is unchanged, and a programme added, moved, edited or taken away
before it ended is a change, checked for every field of `EpgEntry` one at a time (the comparison names every member, so a
new field does not compile until it is compared), and which of Kodi's calls count as it having come for a channel
(`IsWholeGuideAsk()`). When all are told is `ShouldTellAllGuides()` (`tests/test_staleness.cpp`). The wiring is the glue harness's `guide_triggers`
(`docs/CLOSED_ITEMS.md`, "Every guide load makes Kodi re-import every channel's guide, changed or not").

2026-12-25: asking again for what Kodi discarded at its start: when (`GuideRepeatDueAt()`: 10 s after Kodi
finished loading, or after the last channel it took; five minutes after it came for channels when that never shows) and for which channels (`GuideAsksToRepeat()`: discarded, still owed and
still in the lineup, in its order). The wiring is the glue harness's `guide_before_manager` (`docs/CLOSED_ITEMS.md`, "Kodi
discards the guide updates asked for before its PVR manager has started").

### `HostSetting`

2026-12-22: `NormalizeHostSetting()` (`HostSetting.h`, `tests/test_host_setting.cpp`): plain names and addresses are
untouched; blanks, a scheme and a path come off; a typed port and https are reported; an IPv6 literal's groups are never
read as a port, with or without brackets; anything not understood comes back as typed. The wiring is the harness's
`connection_state` with `HOST_SETTING` (a pasted address, the Port setting deliberately wrong) and its `no_username`
scenario; both were run with the fix taken out and fail (`docs/CLOSED_ITEMS.md`, "The host and username settings are
used unvalidated").

### `HlsViewerKeepAlive`

`HlsViewerKeepAlive` is `ShouldSendHlsViewerKeepAlive()`,
`ClassifyHlsKeepAliveResponse()` and `NextHlsKeepAliveDueAt()` (added
2026-09-30, fixing a real, live-reproduced bug -- see
`docs/OPEN_ITEMS.md`'s 28th-pass entry on it): the pure decision core of
`DispatcharrClient::MaybeSendInProgressHlsKeepAlive()`. Dispatcharr only
keeps a finished recording's HLS directory while its own
`dvr:hls_viewer:{id}` Redis key (20s TTL, set only by a `.ts` request)
exists, and a viewer paused past the recording's end sends nothing that
refreshes it -- so the directory was removed out from under a viewer still
holding unread segments, and resume then hit a wall of segment 404s
(confirmed live: 63 in ~8s, the player gave up 17s after resume). The
fix is a HEAD on the newest known segment every 10s (the constants are
`static_assert`ed to stay inside half the server's TTL), scheduled from
each request that itself lands on a `.ts` URL so a playing stream never
sends one, and driven from `RefreshInProgressRecordingManifest()` because
`GetStreamTimes()`'s polling is the one thing still calling in during a
pause (confirmed live: roughly twice a second). The one non-obvious rule,
locked in by a test: it stays quiet once the reader has caught up to the
tail (`position >= totalBytes`). Dispatcharr only finalizes a finished
recording after the viewer key lapses, and this addon only learns a
recording is finished from that finalization, so a keep-alive from a
reader waiting at the tail would hold the recording open forever waiting
for an EOF it prevents. Re-verified live after the fix: a real 3-minute
recording paused ~110s past its own end kept its HLS directory (playlist
still 200, not 302), resumed and played through to the real end with zero
segment 404s, stalled ~22s at the tail, ended by itself, and finalized
(`completed`, playlist 302) -- 12 keep-alives, every ~10.1s, all 200.

### `InProgressSegmentCache`

`InProgressSegmentCache` is `ShouldReseedInProgressSegmentCache()`
(added 2026-09-26, a 28th-pass audit, pure refactor extracted from an
inline check with no behavior change): the decision core of
`RefreshInProgressRecordingManifest()`'s own cross-open segment cache
(`m_inProgressSegmentCache`) update -- whether this cycle's cache entry
must be reseeded from the full current segment list rather than having
just this cycle's newly-probed segments appended to it. False (append
is safe) on every ordinary refresh cycle; true only after `finished`
briefly went true (erasing the entry) and then flipped back to false
again, the same pass-11-era gap `ResolveInProgressFinished()`'s own
non-sticky logic already documents -- appending onto the
freshly-recreated (empty) entry would otherwise silently drop every
earlier segment already known before that reset.

2026-10-17 (`Piers`): two decisions for two streams of one in-progress recording sharing its refresh
(`docs/CLOSED_ITEMS.md`, "Two streams of one in-progress recording each poll its manifest").
`CanReuseSharedInProgressManifest()` says when a stream may use the lookup and playlist another stream published
(`m_inProgressManifestSnapshots`): the tests pin the 500 ms window (one for forced refreshes too, after a 250 ms one
for them failed the glue scenario under ASan, see the closed entry), that a stream never takes a fetch it has
already used, its own included (the case that keeps a lone stream refreshing exactly as before), nor one older than
its last, and that a stream that has never refreshed (a second stream's cold start) may take a fresh one.
`SegmentSizesKnownToCache()` gives the sizes the cross-open cache already holds for a refresh's pending entries: the
tests pin taking them, nothing past the cache's end or for a different URL at the same index, and never another
stream's zero-byte placeholder. Mutation-checked: without the already-used rule, or with a zero size accepted, a test
fails. The wiring is the glue harness's `ip_two_share` (in CI), which counts the manifest requests on the fake: two
streams cost 2.0x and 2.1x what one does before, 1.0x and 1.2x after, against a 1.5x limit. Reworked 2026-12-23: at the
tail it had compared the pair with a separate run of one stream, which slows down on a busy machine while the pair does
not, so it failed once in a full `ci.sh` run (and every time with 30 to 45 ms added to each answer). It now compares the
requests with what the pair's own refreshes would have cost unshared (1.1x to 1.4x, limit 1.75x, exactly 2.0x without
the sharing). The polled phase had also stopped testing anything once a stream well behind the tail refreshed only every
5 s, the second stream still being at the start; it now runs after the tail phase, and fails without the sharing again.

2026-10-18 (`Piers`): `ShouldPruneInProgressSegmentCacheEntry()` says when the prune drops a cache entry: a day after
its last use for a recording still recording, 15 minutes for one a stream saw finished, which used to be erased at
once and made Kodi 22's stream-details probe size every segment again (`docs/CLOSED_ITEMS.md`, "Kodi 22's
stream-details probe of a just-finished recording sizes every segment again"). The tests pin both limits, inclusive.
Mutation-checked: with the finished limit at 24 hours the finished-entry test fails. The wiring is the glue harness's
`ip_finished_reopen` (in CI): two reopens of a 200-segment recording that has just finished cost 400 segment HEADs
before, 2 after, against a limit of 10. Confirmed live on Kodi 22.0-RC1 as well: 116 segment HEADs for the probe's two
opens before, 2 after (the closed entry has the details).
Its watch loop limits a stall (20 s with no byte and no end), not the whole read, since 2026-12-01: a flat 20 s ran out
on a loaded CI runner while the read was still advancing (`CLOSED_ITEMS.md`, "`ip_finished_reopen` reads a whole
recording against a flat 20 s budget").

2026-11-12 (`Piers`): `PlanInProgressSegmentCacheUpdateFor()` checks the join the append assumes. Two streams can size
one segment differently (one merged a zero-byte placeholder after giving up, the other sized it), and appending one's
segments onto an entry the other wrote left a hole a later open read 0 at (`docs/CLOSED_ITEMS.md`, "An in-progress
recording's shared segment cache can mix two streams' byte offsets"); an append whose first segment does not start
where the entry ends is now a reseed. The tests pin a hole and an overlap becoming a reseed, a joining append staying
one, and the count-only cases unchanged. The wiring is the glue harness's `ip_cache_diverge` (in CI, about 45 s): it
fails without the fix (read answered 0 at 118656 of 676776) and passes with it.

From the 2026-12-18 test-effectiveness sweep: `PlanInProgressSegmentCacheUpdate()` appends when more segments were probed than the stream
holds (`tests/test_in_progress_segment_cache.cpp`): without the guard on the subtraction the count wraps and it fails.
Checked by mutation.

### `JsonFieldUtil`

2026-12-22: `UsableId()` and `ParseItemsWithIds()`, the channel and recording list loops. Pinned: which `id` values count
(a whole number from 1 to `INT_MAX`; not a string, a fraction or a boolean), that a bad item among good ones is left out
and counted, that a list with no usable item fails and leaves the caller's list alone, and that an empty list succeeds.

`JsonFieldUtil` also gained `MergeDvrOffsetMinutes()`, `SetDvrOffsetMinutes()`'s
own merge-preserving PATCH body assembly -- Dispatcharr's PATCH replaces
the whole `value` blob rather than merging it server-side, so this sets
only the offset key(s) actually being changed and returns every other
already-present key (comskip settings, path templates, ..., and, as of
2026-09-26, the *other* offset when it isn't the one changing this
call) untouched. `preMinutes`/`postMinutes` are nullable (`const int*`,
changed from plain `int` in a 20th-pass audit, fixing a real, confirmed
bug found via a project-wide review, not itself independently
reproduced): a null pointer leaves that key exactly as `value`'s own
fresh fetch found it. Before this, `PVRDispatcharr::OnAddonSettingChanged()`'s
own "Dispatcharr's DVR padding is global-only, always push both
together" convention read whichever offset *didn't* just change from
Kodi's own local settings copy -- synced from Dispatcharr only once, at
addon construction -- so a genuine server-side change to the untouched
offset made since (Dispatcharr's own web UI, a second Kodi install)
silently reverted the next time the *other* offset was edited from this
Kodi, discarding `SetDvrOffsetMinutes()`'s own fresh GET of the real
current value in favor of a stale one. Originally guarded against a
real incident where a partial PATCH silently wiped a real instance's
own `dvr_settings` -- that protection (preserving every *other* key in
the blob) is unchanged. Also gained `IsTruncatedPaginatedResponse()` (added
2026-09-26, fixing a real gap found via a project-wide review, not
reproduced live): every `UnwrapListResponse()` call site
(`GetChannels()`/`GetChannelGroups()`/`GetRecordings()`/`GetTimerRules()`/
`GetRecurringRules()`/`FindCoreSettingsRow()`) already tolerated Django
REST Framework's `{"results": [...], "next": ...}` pagination envelope,
but never checked `next` itself -- `DispatcharrClient.h`'s own
top-of-file API summary documents the channel list specifically as
"paginated", so a genuinely multi-page response would have been cached
as a complete, successful fetch silently missing everything past page
one. Each call site now fails loudly instead when `next` is genuinely
non-null, rather than attempting to follow it and fetch more pages (a
bigger fix logged to `docs/OPEN_ITEMS.md`).

`FieldOr<T>()`'s own out-of-range guard (the 29th-pass UB fix) had a
boundary gap of its own, fixed 2026-09-27 in a 52nd-pass audit (fixing a
real, confirmed UB gap found via a project-wide review, confirmed with
UBSan against the vendored header, not reproduced live): for a 64-bit
integral `T`, `numeric_limits<T>::max()` isn't exactly representable as
a `double` -- it rounds *up* to exactly the next power of two, the same
value a genuinely out-of-range input (e.g. `9223372036854775807.0` for
`int64_t`) also parses to. The old `d > static_cast<double>(max)` check
compared `d` against that same already-rounded-up value, so an input
landing exactly on it read as in-range and reached an unchecked
`static_cast` to `T` -- undefined behavior. Fixed by comparing against
an explicit `max + 1.0` exclusive upper bound instead of `max` itself
with `>`. **Correction (2026-09-27, a 53rd-pass audit): this entry's own
original "no-op for a narrower type" claim about `+ 1.0` was backwards,
found via a project-wide review, confirmed by direct UBSan testing, not
itself independently reproduced.** For 64-bit `T`, `max + 1.0`
numerically rounds right back to `max` itself (already established
above) -- so `+ 1.0` genuinely is the no-op there, and switching the
comparison from `>` to `>=` is what actually fixes that case. For a
narrower type where `max` IS exactly representable (`int`, `uint32_t`,
...), `+ 1.0` is the opposite of a no-op: it's what keeps the true max
value itself correctly accepted under the new `>=` comparison, which
would otherwise wrongly reject it. Both together give the correct "one
past the true max" exclusive boundary either way -- 2^(bits-1) for a
signed type, 2^bits for unsigned, not a flat "2^bits" for both as this
entry originally, imprecisely, said.

2026-10-19: `FieldRefOrNull()` (a reference into the item, or to a shared null for an absent key or a non-object item)
replaces the `cond ? item[key] : json()` bindings that deep-copied a sub-object; the tests check the returned address is
the item's own and the null cases. Why it matters is in `RecordingParser` below.

2026-11-26: `CheckedListResponse()`, the one check every list endpoint's answer goes through (`DispatcharrClient`'s
`FetchList()` and `FindCoreSettingsRow()`; `docs/CLOSED_ITEMS.md`, "Structural refactors in DispatcharrClient"): the
tests pin each endpoint's error wording, a truncated page reported before a bad shape, the keys passed on to the
unwrap, and the returned pointer being into the response itself.

### `LiveEdgeMargin`

`LiveEdgeMargin` holds two templates (same `byteOffset`/`byteSize`/
`timeOffsetMs`-duck-typed approach as `SegmentLookup`/`CatchUpUtil`):
`ComputeLiveEdgeTailTarget()` computes a forward-seek clamp target
backed off from the true tail by the combined size of the trailing N
segments -- shared by `SeekInProgressRecordingStream()` (margin 1) and
`SeekLiveTimeshiftStream()` (margin 3), unifying what had been two
separately-written but mathematically-identical computations, each with
its own real confirmed-live incident behind the backoff (a "skip ahead
to live took ~10s" investigation, and separately a live-edge-only H.264
decode-error/audio-desync storm documented in
`docs/TIMESHIFT.md`'s "Packet corrupt" section).
`TrimToTrailingLiveEdgeMargin()` is `OpenLiveTimeshiftStream()`'s own
cold-start trim/rebase (discards everything but the trailing margin,
shifting the survivors so the oldest becomes local byte/time 0) --
confirmed live as necessary to avoid a `CDVDDemuxFFmpeg::SeekTime`
landing near the MPEG-TS 33-bit PTS wraparound point on a
long-running, reattached buffer.

`LiveEdgeMargin` also gained a third template, `ComputeLiveEdgeStartPosition()`
-- `OpenLiveTimeshiftStream()`'s own live-edge starting-position formula
(a segment-index-based backoff, distinct from `ComputeLiveEdgeTailTarget()`'s
byte-size-based one).

`LiveEdgeMargin` also gained `FirstAvailableLiveSegmentIndex()` and `LiveManifestParser`
`OldestLiveManifestSequence()` (added 2026-09-30, fixing a real bug reproduced live -- see
`docs/TIMESHIFT.md`'s "Resuming after the plugin's rolling buffer has moved on"):
`timeshift_buffer` lists `buffer_minutes` of segments (at most `_MAX_VISIBLE_SEGMENTS` since 2026-11-03) but ffmpeg's `-segment_wrap` recycles
filenames at twice that, and this addon's append-only address space kept listing segments the
plugin had let go of, so a position left behind the window (a long pause) read a recycled
file and the `Content-Range` cross-check ended the whole stream. The manifest's lowest
sequence now marks what is still real: `ReadLiveTimeshiftStream()` moves a stale position up to
it, `SeekLiveTimeshiftStream()` clamps to it, and `GetStreamTimes()` reports it as `PTSBegin`.
Reproduced with the server's `buffer_minutes` at 1 (182s pause killed playback), then re-run
with no fatal.

`LiveEdgeMargin` also gained `IsAtEndedTail()` (added 2026-10-02, with `timeshift_buffer` 0.7.0 -- see `docs/TIMESHIFT.md`'s "A dead ffmpeg no longer takes the rewind window with it"): a dead ffmpeg with a playlist on disk no longer raises `BufferFailedError` (which tore the buffer down at the first poll, wiping a paused viewer's rewind window); `get_live_manifest` returns the frozen manifest with `ended: true`, and the addon ends a read only when `ended` and the reader has consumed everything -- as EOF (0), not `-1`, which Kodi retries forever. Verified live before/after against a paused viewer (11 s of playback after resume with 0.6.9, ~72 s with 0.7.0).

2026-12-01: `ComputeLiveStreamTimesMs()`, the live buffer's `PTSBegin`/`PTSEnd` pair from one manifest state
(`DispatcharrClient::GetLiveTimeshiftStreamTimes()`, which replaced the four separately locked calls behind
`GetStreamTimes()`; `docs/CLOSED_ITEMS.md`, "`GetStreamTimes()` builds the live buffer's times from four separately
locked calls"). Cases: begin 0 until something has rolled off, begin at the oldest held segment, 0 when none of this
stream's segments is still held (the pruned list keeps its last one), and the inputs passed through unclamped (an
inversion is a merge bug for the glue `live` poller's shape check to catch). The member-state half, read after the poll
under one lock so a stream closed meanwhile, or closed and opened again, answers "not open", is the glue scenario
`live_times_close` and its `reopen` variant (each fails without its post-poll check: open, start 0, an empty range).

### `LiveManifestParser`

`LiveManifestParser` is the pure filtering core of
`DispatcharrClient::RefreshLiveManifest()`'s segment-merge loop --
the live-timeshift counterpart to `M3u8SegmentParser`, but for the
`get_live_manifest` plugin response's JSON `"segments"` array rather
than a raw m3u8 playlist. Keeps only sequences newer than the highest
one already merged, and drops a malformed entry (empty filename or
non-positive `byte_size`) rather than letting it corrupt the caller's
own cumulative byte/time offsets for every segment merged after it.
Deliberately does not compute `byteOffset`/`timeOffsetMs` itself, since
those are cumulative over the caller's own running totals (member
state) -- the caller still assigns those while applying each returned
entry in order. Also gained an upper clamp on `byteSize` (added
2026-09-27, a 52nd-pass audit, fixing a real, confirmed gap found via a
project-wide review, not reproduced live): unlike `durationMs`
(clamped since the 28th pass, see its own entry below), `byteSize` had
no upper bound at all, despite the exact same overflow risk --
`AppendSegmentOffsets()` sums each entry's `byteSize` into the caller's
own cumulative total, and two sufficiently huge values summed is signed
int64 overflow, undefined behavior in C++. No real HLS segment is ever
legitimately anywhere near the new, generous 1 TiB-per-segment ceiling.

2026-11-18: `IsValidManifestRouteName()` and `WrapManifestRouteAnswer()` (`tests/test_live_manifest_parser.cpp`), for
`timeshift_buffer` 0.8.19's manifest route (`docs/TIMESHIFT.md`, "The manifest from the file server (0.8.19)"): a plain
file name is accepted and anything that would change the URL refused (a slash, a query, `..`, a leading dot, a space, a
percent escape, a NUL, over 64 characters); only a 200 whose body is a JSON object with a string `status` is wrapped as
the action's envelope, the plugin's own error answers included, and a transport failure, any other status, a playlist, an
array, a missing or non-string `status` and a number the parser throws on leave the output untouched.

2026-11-18, the same day: `ReadStartAnswerManifestRoute()` (same file), for `start_buffer`'s answer naming the route so
the cold start's polls go there too: both fields as the plugin sends them are read; an older plugin's answer, either
field missing, null or of the wrong type, an unsafe name and a prefix `IsValidTimeshiftRoute()` refuses (an `@`
authority, a relative path) all return false with both outputs untouched.

2026-11-30: `IsUnchangedManifestRouteAnswer()` and `MergeLiveManifestSegments()` (same file), for the live manifest's
parse skip (`docs/CLOSED_ITEMS.md`, "The addon re-parses an unchanged live manifest on every poll"). Only a body equal
byte for byte to the last applied one matches, and nothing matches before one was applied, an empty body included. The
merge, moved out of `RefreshLiveManifest()` for this, appends newer entries at the running totals, drops what rolled off
and never moves the oldest sequence back; and merging the same answer a second time changes nothing (list, totals,
oldest sequence) over eight starting points: a fresh list, older and overlapping entries, an answer past everything held,
malformed entries newer than the newest valid one, only malformed entries past everything held, entries out of order,
no entries, and a list after the open's trim. Each of four mutations (no empty-body guard, the first entry read as the
newest, no pruning, the oldest sequence allowed back) fails a case.

2026-12-01: `ClassifyManifestRouteResponse()` (same file), for the manifest route's 304 (`timeshift_buffer` 0.8.21;
`docs/CLOSED_ITEMS.md`, "An unchanged live manifest is still sent in full"): a 200 is an answer with or without an ETag
sent, a 304 is "not modified" only when the poll asked with one and the 304 names the same tag (strong or weak,
either side) or none (a 304 naming another tag, one to a poll without a tag, or with the transfer failed, is a
failure), and every other status, 0 and 2xx/3xx/4xx/5xx alike, is a failure. The tag check was added after the
branch's review, as hardening.

### `M3u8SegmentParser`

`M3u8SegmentParser` is the pure parsing core of
`DispatcharrClient::RefreshInProgressRecordingManifest()`'s `#EXTINF`/
segment-URI scan -- parses an in-progress-recording HLS playlist into
only its newly-discovered segments (the append-only-merge skip-count
convention), resolving a relative segment URI against the playlist's
own base directory. Guards against a non-finite (`NaN`/`inf`) `#EXTINF`
duration escaping into a returned entry -- found via a project-wide UB
review, not reproduced live: `std::stod` (unlike `std::stoi`) accepts
either as valid input without throwing, and a non-finite double later
feeding a `static_cast<int64_t>()` in the caller would be undefined
behavior (the C++-side counterpart to the nan/inf parsing bugs this
project's own companion plugins already had fixed, see
`docs/TIMESHIFT.md`/`docs/RECORDING_EDL.md`). Also clamps a
finite-but-huge or negative `#EXTINF` duration (added 2026-09-26, a
28th-pass audit, fixing a real UB gap the non-finite guard above didn't
cover, found via a project-wide review, not reproduced live):
`std::isfinite()` alone doesn't catch e.g. `1e300`, and the caller's
own `static_cast<int64_t>(durationSec * 1000 + 0.5)` is still undefined
behavior once that's out of `int64_t`'s range once scaled -- the exact
class of bug already fixed in this project's own Python-side
`_parse_edl` (a finite value overflowing only once scaled). A negative
value (`"#EXTINF:-1,"` is a real M3U idiom, not just adversarial input)
also passed the old check and would make `timeOffsetMs`/
`totalDurationMs` non-monotonic. Clamps negative/non-finite to 0 and
anything over a generous 1-day-per-segment ceiling to that ceiling.

`M3u8SegmentParser` gained `RebaseRecordingSegmentUrl()`: segment URLs of the recording's own HLS path are pointed at the configured address instead of whatever address Dispatcharr
named (a reverse proxy that forwards no port made it the internal one) -- confirmed live, every segment request went through the configured address; other URLs are never rewritten,
so a playlist that names an address of the server's own ends up at the configured one (a segment URL naming a different host is no longer sent the key either, fixed 2026-10-04, see `docs/OPEN_ITEMS.md`).

### `ManagedRecurringRule`

`ManagedRecurringRule` (added 2026-10-02, fixing two real bugs -- see `docs/OPEN_ITEMS.md` and `docs/RECURRING_RULES.md`): which recurring rules the addon owns and may renew. Ownership is a `[Kodi]` tag at the end of the rule's stored name (`IsManagedRuleName()`/`AddManagedRuleMarker()`/`StripManagedRuleMarker()`; a rule has no free-form field), Kodi is shown the name without it,
`ParseRecordingFields()` strips it from the titles of the occurrences a rule generates, and `ShouldRenewRecurringRule()` renews only an owned rule -- reviving an owned, enabled one that has run past its end date, which used to stay dead because the addon could not tell it from a user's finished rule. `EvaluateInitialAdoption()`/`RecurringRuleAdoptionState` did the one-time tagging of rules that predate this (state persisted in
`recurring_rule_adoption.json`, resumable across restarts, skipping a rule with a recording starting; since 2026-12-19 no
new tagging starts, and a missing state file is done at once, the case its test pins, while a state file with rules
pending is still finished: `docs/CLOSED_ITEMS.md`, "A fresh install took over recurring rules made in Dispatcharr's web
UI"), and `HasActiveOrImminentOccurrence()` is the occurrence-safety check shared with renewal. Confirmed live against the real instance, including a rename through Kodi's edit dialog keeping the tag, and (2026-10-03) creation from Kodi's Add timer dialog: a rule typed in the dialog was stored at exactly the typed times with the tag, every day and a 30-day window, and Kodi listed it with its 31 occurrences (see `docs/CLOSED_ITEMS.md`'s "Unchanged recurring-rule times were re-sent on every edit for a rule near UTC midnight").

2026-11-12: `HasActiveOrImminentOccurrence()` compares `startTime - now` in 64 bits. An upcoming occurrence whose start
parsed to `kEarliestRepresentableTime` overflowed a 32-bit `time_t` there and stopped holding a rule PATCH back
(`docs/CLOSED_ITEMS.md`, "`HasActiveOrImminentOccurrence()` overflows a 32-bit `time_t`..."). The case with that start
fails under `unit-tests-32bit`'s UBSan with the old subtraction ("signed integer overflow") and passes with the fix.

### `PaddingHandoff`

`PaddingHandoff` (added 2026-11-24) is the record a PVR instance leaves in `padding_handoff.json` when a DVR padding
edit arrives after a change of server or account in the same instance's life (`docs/CLOSED_ITEMS.md`, "Changing the
server and the DVR padding in one save writes the padding to the server being left"): which sides were edited and the
host, port, `use_https` and username they are for. The tests pin the round trip, that a damaged or foreign file is
refused whole and leaves the output alone (missing keys, text for numbers, a fraction for the port, numbers for flags),
and that it applies only to the exact server and account it was made for. `DecidePaddingSyncSide()` beside it in
`PaddingPush.h` (tested in `test_padding_push.cpp`) is the startup sync's choice per side: show the server's value, or
keep Kodi's because it changed during construction, with an unreadable (negative) setting never an edit.

The wiring is covered by the glue harness's `padding_ctor` (eight modes, `moved_held` being `moved` under a held
construction as `CreateInstance()` does it) and `host_and_padding` (two) scenarios
(`tests/glue/README.md`), all in CI. That wiring is the constructor's baseline read, `OnRegistered()`,
`TakePaddingHandoff()`, `HandOffPaddingEdit()`, `m_restartPending`'s hold on the background sync, and the pushes. With
their part of the fix taken out, `moved`, `unsaved`, `early` and `late` each fail. `addon.cpp` is not built by the glue
harness, so `CreateInstance()`'s call is emulated. Kodi's own delivery order, re-delivery and restart are
live-checked.

From the 2026-12-18 test-effectiveness sweep: a handoff with only post-padding set survives the round trip
(`tests/test_padding_handoff.cpp`; the existing case set pre only): with the read of `post` removed it fails. Checked by
mutation.

### `PendingTitleLookup`

`PendingTitleLookup` is `PruneExpiredPendingTitles()`/
`FindPendingTitleForRecording()` (renamed from
`FindLatestPendingTitleForChannel()` in a 32nd-pass audit, when the
cache itself was re-keyed by recording id instead of channel id -- see
`docs/OPEN_ITEMS.md`'s own entry on the real corruption path that
fixed), the TTL-based prune and by-recording-id lookup behind
`ParseRecordingJson()`'s `PendingTitle` cache fallback (a short-lived,
best-effort bridge that fills in a recording's title from the "Record"
request that started it, before Dispatcharr's own async enrichment has
caught up) -- duck-typed the same way as `SegmentLookup`/`LiveEdgeMargin`
rather than depending
on the real, private `PendingTitle` type directly. The mutex guarding
the real cache, and the vector mutation itself, stay in
`ParseRecordingJson()` -- neither is available to a free function.

2026-11-16: `AddPendingTitle()` prunes expired entries before it appends, and `kPendingTitleTtl` (3 minutes) is the one
TTL both call sites use (`docs/CLOSED_ITEMS.md`, "Pending recording titles are pruned only when an untitled recording
arrives"): a guide-based create gets a titled recording back, so the prune in `ParseRecordingJson()`'s untitled branch
never ran and the list grew by one entry per recording. The tests add a hundred expired entries and one new one (one
left) and keep entries still inside the TTL.

### `PluginRunResult`

`PluginRunResult` is `DispatcharrClient::UnwrapPluginRunResult()`
(shared by every companion-plugin `run/` caller: `CallTimeshiftPluginAction()`,
`StopTimeshiftBuffer()`, `GetRecordingEdl()`, `RefreshLiveManifest()`) --
already had zero member-state dependency, so it moved out entirely
rather than staying behind a delegating wrapper; checks the outer
`{"success", "error"}` envelope every plugin `run/` response is wrapped
in, then the plugin's own inner `{"status", "message"}` result.

2026-10-19: it takes the response as an rvalue and moves the inner result out instead of copying it; a 100000-deep
result comes back on a 1 MiB thread stack, which crashed with the copy (see `RecordingParser` below for the mechanism).

2026-11-17: `IsPluginRunErrorEnvelope()` recognizes Dispatcharr 0.34's HTTP 500 that carries a plugin's own error
result, and `UnwrapPluginRunResult()` keeps the `result` object of a failed envelope (`docs/CLOSED_ITEMS.md`'s
"Dispatcharr 0.34 answers a plugin's own error with an HTTP 500"). Unit-tested: the 0.34 shape and the non-2xx answers
that are not it (no result, a null result, a `success` that is missing, `0` or `true`, a non-object body), and the
result kept or dropped on a failed envelope. In the glue harness, the fake's `plugin_v034_errors=1` sends the plugin's
error results in the 0.34 shape, and CI runs `live_late_start`, `live_fatal_ends tail` and `live_paused_replaced` with it;
all three fail on the code before the fix. `live_start_retryable` (`start_retryable_ms`) covers the `retryable` start in
both shapes.

2026-11-26: `PluginActionBody()`, the run/ body the five callers in `DispatcharrClient` used to build by hand: one case
for the shape, including an action with no params.

### `TimeshiftFileServerKeepAlive`

`TimeshiftFileServerKeepAlive` is `ShouldSendTimeshiftKeepAlive()`, `IsTimeshiftKeepAliveAnswered()`,
`NextTimeshiftKeepAliveDueAt()` and `DecideTailWaitFileServerCheck()` (added 2026-11-17): the decision core of
`DispatcharrClient::SendLiveTimeshiftKeepAlive()`, which keeps a paused live timeshift viewer's buffer alive through the
plugin's file server while Dispatcharr 0.34's task pool holds the plugin actions back, and lets a viewer waiting at the
live edge tell that from an outage (`docs/CLOSED_ITEMS.md`, "A paused viewer's timeshift buffer can be ended while
Dispatcharr's task pool is busy (and a viewer at the live edge loses playback)").
Tested: never for a fatal buffer, due at its time and not before, only a 2xx counts as answered (a 403 for a replaced
buffer and a transport failure do not), the interval after an answer and the shorter retry after a failure, and three
failed attempts still fitting inside the plugin's default 30 s idle timeout with each attempt's own 2 s bound (also a
`static_assert`), and the tail wait's check: a recent answer is enough, an older one is asked again, a failed attempt
is not repeated within the retry delay, a dead buffer is never alive. In the glue harness, `live_paused_queue_stall`
(the fake's `idle_reap_ms` and `api_delay_ms`) fails on the code before the fix (the buffer is reaped during the pause
and the resume read answers 0), and `live_edge_queue_stall` fails on the code before the tail-wait part (the wait
answers 0 five seconds into the stall).

2026-11-18: `ShouldTryManifestRoute()` and `ShouldSendTimeshiftHeartbeatAction()`, the addon's half of the manifest
route (`docs/TIMESHIFT.md`, "The manifest from the file server (0.8.19)"): the route is tried once a manifest named it and
the retry delay after a failure has run out, never with an older plugin, and an attempt's own bound
(`kManifestRouteTimeout`) stays under the short request timeout's floor; the heartbeat action is skipped only while the
route is known and the file server answered within the interval. In the glue harness, `live_manifest_route` (the fake's
`manifest_route=1` and `route_status`, in CI) plays at the live edge for 12 s with no `get_live_manifest` or heartbeat
action and the route naming the viewer, pauses 12 s with no action and no keep-alive HEAD, then sees the action answer
while the route answers 503 (one route attempt in 5 s, reads going on) and the polls go back to the route after the
delay. With an unsafe route name (`manifest_route_name=..%2Fx`) it fails as an older plugin would, every poll on the
action. CI also runs `live_fatal_ends` (both), `live_paused_replaced` and `live_paused_queue_stall` with the route on,
and `live_fatal_ends behind` and `live_paused_replaced` with the route and 0.34's error replies together. For a buffer
that is gone (reaped, or replaced by another start: the fake's `live_gone`) the route answers 403 as the real file
server's token check does, so those runs take the real path: a route 403, the fallback `get_live_manifest` action
answering fatal (one call each), and the stream ending (2026-11-23; `docs/CLOSED_ITEMS.md`, the entry on the glue
fake's manifest route answer).
Since the fake's `start_buffer` names the route too, `live_manifest_route`'s open must poll no action, and
`live_route_cold_start` (a first segment 6 s late) must make every "not ready" poll on the route (13 in the run then, no
`get_live_manifest`), wait for the segment and read; with the addon's reading of `start_buffer`'s route switched off it
failed with 13 action polls and none on the route. `live_late_start` and `live_fileserver_unreachable` also run with
the route on: the unreachable port still fails the open at once and names the port. `live_paused_replaced` with the
route on now expects no heartbeat action at all (the route's polls refresh the viewer from the cold start on) instead of
one carrying the start token.

2026-11-30: `ShouldProbeTimeshiftFileServerOnOpen()` (same file), for the live open's probe (`docs/CLOSED_ITEMS.md`, "The
live open probes the file server it has just heard from"): it probes when the route has not answered, or answered at
another address (a manifest naming another port), and never without a base URL; a mutation that ignores the address
fails it. In the glue harness `live_manifest_route` now also requires an open served by the route to send no HEAD to
the file server (it fails with the probe forced back on), and a buffer that stops growing for 4 s to play on once it
grows, with all but the first of its unchanged route answers left unparsed (`UnchangedLiveManifestPolls()`; it fails
with the body never kept); CI also runs `live` and `live_chaos` with the route and 2 s segments.

2026-12-01: the fake's manifest route sends an ETag (an MD5 of its body) and answers 304 to an `If-None-Match` naming
it with `route_etag=1`, counting the polls that asked with a tag, the 304s and the body bytes sent. The new
`live_manifest_route_etag` scenario requires every route poll after the first applied answer to carry the tag (23 of
23 in a run), every poll during a 4 s stall to come back 304 with no body and be counted unchanged (20 of 20), and
play and the length to carry on once the buffer grows; it fails with the addon sending no `If-None-Match`, and with a
304 not handled as unchanged. CI runs `live_chaos` and `live_fatal_ends tail` with `route_etag=1` beside their tagless
route runs (which keep the byte compare covered, the path the new addon takes against plugin 0.8.20), and `live_manifest_route` now requires no `If-None-Match` to a
route that sent no tag.

From the 2026-12-18 test-effectiveness sweep: "never answered" and "never tried" are still read as such a few seconds after the steady
clock's zero, as on a box that has just booted (`tests/test_timeshift_file_server_keep_alive.cpp`):
`DecideTailWaitFileServerCheck()` probes and then waits, and `ShouldSendTimeshiftHeartbeatAction()` sends. Each fails
with its explicit "never" check removed. Checked by mutation.

### `PluginUrlUtil`

2026-11-22: the playlist URL builder and its five tests were removed (the 2026-11-22 refactoring sweep): the
only caller, `DispatcharrClient::StartTimeshiftBuffer()`, handed the URL to `OpenLiveTimeshiftStream()`, which discarded
it. The port-is-used case moved to `BuildTimeshiftSegmentBaseUrl()`'s tests, which already covered the IPv6 brackets.

2026-11-04: `BuildTimeshiftSegmentUrl()` builds the live segment URL with the buffer's token and `&viewer_id=<id>`
(`docs/CLOSED_ITEMS.md`'s "timeshift_buffer: a stop from the last listed viewer ends a buffer another viewer is still
reading"). Unit-tested: the token and the id are both carried, the redacted form replaces only the token, and an empty id
adds no param. The glue scenario `live_stop_token` (in CI) also checks that a segment read carried the same `viewer_id`
as the `stop_buffer` call (the fake records it, `/__lastsegviewer`).

2026-10-30: `IsDispatcharrOutOfReach()` and `BuildLiveFileServerLostMessage()` pick the notice for a live stream that
gives up mid-session with its file server failing the probe: "Can't reach the Dispatcharr server" only when the give-up's
refresh got no response or a 5xx (its token refresh's, when the token had lapsed), the port wording otherwise (nothing
known, a 4xx) (`docs/CLOSED_ITEMS.md`'s "A whole-server outage ends live playback with a notice that blames the file
server's port"). Unit-tested (the status classes and both wordings); the glue scenario `live_lost_notice` (in CI) ends a
stream with the whole server gone (the fake's `all_down`), again with the token lapsing as it goes, and with only the file
server moved. On the old code the first two named the port; on the first version of the fix the second did, which the
live check found.

2026-10-11: `IsTimeshiftFileServerReachable()` and `BuildTimeshiftFileServerUnreachableMessage()` (`PluginUrlUtil.h`, `tests/test_plugin_url_util.cpp`: any HTTP answer including the token-less 403 is reachable; a failed transfer is not, whatever stale status was left behind; the message names the port and the setting) decide the open-time probe of the plugin's file server. The glue harness gained the live_fileserver_unreachable scenario (the fake's fs_port knob reports a port nothing listens on: the open must fail at once with the port in the error, and succeed again once it is reachable; it fails on the old code, where the open succeeded; in CI's glue run). Checked live through a forwarder that exposed only the API port: 35.4 s of spinner before, 3.5 s to the notification after (`docs/CLOSED_ITEMS.md`).

### `RealtimeUpdateParser`

`RealtimeUpdateParser` is the pure wire-shape/relevant-event-type
classification core of `PVRDispatcharr::HandleRealtimeUpdateMessage()`
-- confirmed against Dispatcharr's own `consumers.py`/`utils.py`/
`tasks.py`/`api_views.py` for both the `{"data": {"type": ...}}` wire
shape and which event names on that shared "updates" channel are
actually recording/timer-relevant (everything else, e.g. EPG matching
progress, is silently ignored, not an error).

2026-11-26: `ClassifyRealtimeUpdateMessage()`, the one parse `PVRDispatcharr::HandleRealtimeUpdateMessage()` now does
for both questions (it used to parse each message twice, once for `ClassifyRefreshEvent()`, `RefreshEvents`, and once
here); the string versions of both stay, as wrappers of overloads taking the parsed message. The test checks a refresh
event gives no recording event, a recording event, and that malformed, non-object and irrelevant messages
give the same "neither" answer as the two string functions.

### `RecordedStreamRegistry`

2026-10-14 (`Piers` branch): several recorded streams open at once, as Kodi 22 allows. `RecordedStreamRegistry` (`src/RecordedStreamRegistry.h`, `tests/test_recorded_stream_registry.cpp`: ids count up from 1 and a freed number is never handed out again, 0 and negatives are never issued or found, `Remove` is idempotent, a stream removed while a caller holds it stays alive for that caller, `TakeAll` empties it, and concurrent add/find/remove never issue a duplicate, which the TSan job also runs) holds one state object per stream. `PlanInProgressSegmentCacheUpdate()` (`InProgressSegmentCache.h`, `tests/test_in_progress_segment_cache.cpp`) replaces `ShouldReseedInProgressSegmentCache()`: with several streams of one recording sharing the segment cache entry, a stream that is behind another must not cut the entry back (it did, by one segment per probe), so the plan is none, append from the entry's own length, or reseed, and the old reseed cases (an emptied entry, a short one) are kept as tests. The wiring is the glue harness: `rec_two_same`, `rec_two_distinct`, `ip_two_same`, `ip_two_distinct` and `mixed` open streams without closing any and check ids, the per-id real-time and times answers, every byte against the stream's own recording (the fake serves four recordings with different tags), independent positions and both close orders; `ip_open_while_playing` that a stream being read is not held up by another's 2.5 s cold start (longest read 46 ms there); `multi_close_race` Close from another thread against four readers; `multi_dtor` the destructor freeing every stream (leak detection on); and `pvr_harness streams2` the same through the C function table, including unknown ids. All in CI, and run under ThreadSanitizer by hand without a report. Mutation-checked: with `CloseRecordedStream()` closing every stream (the single-slot behaviour) the five two-stream scenarios and `streams2` fail. What no test reaches is Kodi 22 itself opening a second stream, which `docs/MANUAL_TESTING.md` covers on a Kodi 22 build. The first run of `ip_two_same` also found a race in the driver (its byte-pattern table was built lazily by two reader threads), not in the addon.

### `RecordingDirectory`

`RecordingDirectory` is `SanitizeRecordingDirectory()` (added
2026-09-26, a 21st-pass audit, fixing a real, confirmed bug found via a
project-wide review, confirmed against Dispatcharr's own real current
upstream source, not itself independently reproduced): mirrors
Dispatcharr's own `_safe_name()` (`apps/channels/tasks.py`) filename
sanitization -- strips the same forbidden-filename-character set
(`\ / : * ? " < > |`) and trims -- so `GetRecordings()`'s own
`SetDirectory(rec.title)` call matches the single flat per-show folder
Dispatcharr itself actually wrote the recording under. A title
containing a forward slash (e.g. "Alpha/Beta", "10/12") passed straight
through used to turn into a *nested* Kodi folder instead, confirmed
against Kodi's real source: `CPVRRecordingsPath` treats a raw `/` in
`Directory` as a path separator, and only the title itself gets
`CURL::Encode()`'d, not the directory. Falls back to `"Recording"` for
the rare case sanitizing consumes the whole title, matching this
addon's own already-existing "never an empty Directory" convention.
**Confirmed live 2026-09-30**: an API-created recording whose title has a
`/` in it appears under one flat folder named for the title with the slash
dropped, and a title containing every forbidden character
(`/ : * ? " < > | \`) under one sanitized folder, with no nested folder in
either.

### `RecordingEpgLinks`

`RecordingEpgLinks` remembers the
EPG programme start each recording was matched to (the broadcast id is `ComputeBroadcastId(channel, programme start)`), persisted as `recording_epg_links.json`, so a finished
recording's guide link survives the guide dropping the ended programme (file persistence confirmed live; tolerant parse, validated against channel and recording start, pruned, capped).

### `RecordingHttpUtil`

`RecordingHttpUtil` is `IsInProgressHlsRedirect()` (the pure
classification core of `OpenRecordingStream()`'s own "is this actually
an in-progress recording's HLS redirect, not a completed file" check)
and, added 2026-09-26 (a 22nd-pass audit, fixing a real, confirmed bug
found via a project-wide review, confirmed against Dispatcharr's own
real current upstream source, not itself independently reproduced),
`HasRecordingFileChanged()`: whether a completed recording's own file
appears to have been swapped out from under an already-open
`ReadRecordingStream()`. Dispatcharr's own `comskip_process_recording()`
runs automatically right after a recording finishes (when comskip is
enabled), and its own "cut" mode `os.replace()`s (or, on that failing, a
non-atomic `shutil.copy()` over) the original file with a shorter,
commercial-trimmed one -- reachable while a client is already
mid-playback if it started watching the recording right after it
finished, before comskip (which can take minutes) is done. Without this
check, `ReadRecordingStream()` kept using the length cached at open time
against the new, shorter file's actual bytes at the same offsets --
silently reading the wrong content with no error anywhere.
`ReadLiveTimeshiftStream()` already guards its own analogous case the
same way (a `Content-Range`-reported total disagreeing with a cached
size); this mirrors that, via the same `RecordingHeaderCallback`
(`CurlCallbacks.h`) already used by `OpenRecordingStream()`'s own probe.

`RecordingHttpUtil` also gained `ServerIgnoredRangeRequest()` (added 2026-10-02): a plain 200 to a ranged read past offset 0 means the server dropped `Range`; the recording reader ends the stream (EOF, once, notified) and the live-timeshift reader goes fatal instead of splicing the wrong bytes in (confirmed live behind a Range-dropping proxy).

From the 2026-12-18 test-effectiveness sweep: a 204 is a permanent read failure like any status other than 200 and 206
(`tests/test_recording_http_util.cpp`): with every 2xx accepted it fails. Checked by mutation.

### `RecordingParser`

`RecordingParser` is the pure field-mapping core of
`DispatcharrClient::ParseRecordingJson()` -- maps a single
`/api/channels/recordings/` item onto a `Recording`, including its
documented time-window/`custom_properties.status`-override
`isInProgress` logic (a real incident: a recording stopped early keeps
its originally-scheduled `end_time`, so the time window alone kept
reporting it in-progress after it actually finished -- see
`docs/RECORDINGS.md`) -- `status == "scheduled"` is authoritatively
upcoming (`isUpcoming = true`, `isInProgress = false`), `status ==
"recording"` is authoritatively in-progress, and any other non-empty
status is treated as finished (both false) -- confirmed against
Dispatcharr's own real current upstream source (an 18th-pass audit,
2026-09-26, cloned it into a scratchpad, never committed to this repo):
`sync_recurring_rule_impl()` (`apps/channels/tasks.py`) sets
`"scheduled"` on every future recurring-rule occurrence, and
`extend()`'s own status check (`apps/channels/api_views.py`) is the
canonical terminal set, `("completed", "stopped", "interrupted")`. An
earlier version of this fix (this session's 9th pass) treated any
non-empty status, including `"scheduled"`, as clearing `isUpcoming` --
a real regression caught before merging (the branch this addon lives
on, not `master`): every future occurrence of every recurring rule
vanished from Kodi's Timers list and incorrectly appeared in
Recordings instead, immediately on creation. Deliberately excludes
`ParseRecordingJson()`'s `PendingTitle`-cache lookup (member state
behind a mutex, not available
to a free function) and its final `"Recording <id>"` default title,
both of which stay in the thin wrapper that calls it first.

`RecordingParser` also gained `ParseRecordingEdlEntryJson()` the same
way, covering `GetRecordingEdl()`'s per-entry mapping and its
end-after-start validity filter -- and, as of 2026-09-26 (fixing a real
gap found via a project-wide review, not reproduced live), coercing an
out-of-range `type` value to `3` (COMBREAK): Kodi's own `PVR_EDL_TYPE`
is an unscoped enum with no fixed underlying type, so
`GetRecordingEdl()`'s `static_cast<PVR_EDL_TYPE>()` is undefined
behavior in C++ for a value outside its defined `0`-`3` range.

`RecordingParser` also reads the artwork enrichment (2026-10-10): `posterUrl`/`posterLogoId` and `seasonNumber`/`episodeNumber`.
The poster tests pin the one thing that is easy to get wrong: Dispatcharr writes `poster_logo_id` for every recording, and
with no programme poster it is the channel's own logo, so a poster exists only with a non-empty `http(s)` `poster_url`
(live: every recording with one had a logo id of its own, every one without carried the channel's). The number
tests cover both sources (`custom_properties`, then the programme snapshot), a season that is a year, season 0, and null,
string, fractional, negative and boolean values. The glue harness's `functional` scenario serves one enriched and one
plain recording and checks the thumbnail and numbers on what reaches Kodi, and fails with the thumbnail line removed.

2026-10-11: `DisplayTitleForRecording()` (`RecordingParser.h`, `tests/test_recording_parser.cpp`: a placeholder takes the channel's name, a real title is never replaced even when it looks like the placeholder, no known channel name keeps the placeholder) picks what Kodi shows for a recording nothing titled. The glue harness's functional scenario gained fake recording 910 (completed, no title, on a named channel: it must show the channel's name; it fails with the substitution removed) beside the titled 908. Checked live: a recording Kodi had listed as "Recording <id>" showed its channel's name (`docs/CLOSED_ITEMS.md`).

2026-10-19, deep nesting (`docs/CLOSED_ITEMS.md`, "Deeply nested `custom_properties` could overflow the stack on
Android"): `ParseRecordingFields()` bound `custom_properties`, its `program` and its `rule` through `cond ? x : json()`,
a prvalue that deep-copies the subtree with nlohmann's recursive copy constructor. The test puts a 100000-deep array
under each of the three in turn and parses on a thread with a 1 MiB stack (`tests/small_stack.h`, Android's default
thread stack); it crashed with SIGSEGV before the fix, and reverting any one of the three sites alone crashes it again.
The deep values are moved into the test's items, not written in an initializer list: that copies too, and under ASan's
larger frames it overflowed the main thread's 8 MiB before the parser ran. The same test shape covers `TimerRuleParser`
(`days_of_week`) and `PluginRunResult`; the three `DispatcharrClient.cpp` sites use the same `FieldRefOrNull()` and
run in the glue harness.

From the 2026-12-18 test-effectiveness sweep: `ParseRecordingFields()` reads comskip's result from `custom_properties`
(`tests/test_recording_parser.cpp`; `ParseComskipInfo()` was tested only on its own): with the call removed it fails.
Checked by mutation.

### `RecordingPlayState`

`RecordingPlayState` is the watched marks and resume points the addon keeps for recordings (`recording_play_state.json`,
2026-12-26; `docs/CLOSED_ITEMS.md`'s "Recordings carry no channel name, and Kodi keys their resume state on a path that
changes"): count and position set independently, a save only for a change, Kodi's negative position read as none, an
entry with nothing left dropped, nothing handed to another recording under the same id, the least recently changed entry
given up at the cap, tolerant parse. The glue scenario `play_state` drives the real calls: a restart with a rename, the end
of a recording, a reused id, the server down, a delete, and a file that is damaged, cannot be opened or read, was left as
`.tmp` (held or not), or cannot be saved; and a mark set while the list is being built must be in that list. The merge of
what the file holds with what was set before it could be read is `MergeStoredPlayStates()`, unit-tested by field.

### `RecordingVisibility`

`RecordingVisibility` is `IsListedAsRecording()`/`IsListedAsTimer()`/
`ShouldUseGrowingBufferPlayback()` (whether a recording belongs under
Kodi's Recordings vs. Timers view, and whether it needs the
growing-buffer read path), `ResolveInProgressFinished()` (the
non-sticky in-progress-manifest-refresh decision `RefreshInProgressRecordingManifest()`
uses), `ShouldStopInsteadOfDelete()` (`DeleteTimer()`'s Stop-vs-Delete
decision, erring toward Stop whenever either Kodi's own possibly-stale
`forceDelete` or a fresh server lookup says a recording is still in
progress -- a real, confirmed data-loss fix: Kodi's cached timer state
lagging `recording_refresh_minutes` behind used to let a recording that
had genuinely already started reach the destructive `DeleteRecording()`
path instead of `StopRecording()`) -- **confirmed live 2026-09-30**:
`PVR.DeleteTimer` on a timer that was actually recording stopped the
recording and kept it (server status `stopped`, file recorded, listed by
Kodi as a finished recording), while the same call on a not-yet-started
timer deleted it, and `IsAlreadyFinishedRecording()`
(added 2026-09-26, fixing a second data-loss risk the fix above didn't
cover: a recording short enough to both start and finish inside one
`recording_refresh_minutes` interval could still show as a SCHEDULED
timer to Kodi's stale cache even though it already completed normally
-- checked before `ShouldStopInsteadOfDelete()` in `DeleteTimer()`, and
when true, neither Stop nor Delete runs at all, since there's nothing
left recording and the file is real, wanted content, not an empty
timer). `IsAlreadyFinishedRecording()` also gained a second call site in
`UpdateTimer()` (added 2026-09-26, the missed counterpart of the
`DeleteTimer()` fix): the same stale-cache window let an edit on an
already-finished recording fall into the "not yet started" PATCH
branch, resending an already-past `end_time` that Dispatcharr's own
validation rejects outright -- failing even a harmless title-only edit,
since `RenameRecording()` was never reached once that PATCH failed
first.

`IsListedAsTimer()` also gained a `time_t now` parameter and a new
companion, `IsMissedOccurrence()` (both added 2026-09-26, a 20th-pass
audit, confirmed against Dispatcharr's own real current upstream
source, not itself independently reproduced): a recurring occurrence
whose entire scheduled window elapsed before Dispatcharr ever moved it
out of `status=="scheduled"` (e.g. Dispatcharr/Celery down for its
whole window -- the same scenario `RecurringRuleRenewal`'s own
`endTime > now` fix above already accounts for on the renewal side)
stays `isUpcoming` forever, since nothing server-side ever revisits
such a row afterward (`purge_recurring_rule_impl` only deletes
`start_time >= now` rows; startup recovery only resumes/finalizes a row
still in-window or already `"recording"`). Before this,
`IsListedAsTimer()` listed it as a perpetual SCHEDULED timer Kodi itself
never expires (its own pruning only applies to a non-client-owned
timer, confirmed against Kodi's real source) and this addon can't
safely edit either (any edit's PATCH sends an already-past `end_time`,
rejected outright). `IsMissedOccurrence()` excludes it from
`IsListedAsTimer()` (an in-progress occurrence still wins outright,
regardless of its own `endTime` -- not "missed", just running past its
originally-scheduled end per `ParseRecordingFields()`'s own
status-override handling); `IsListedAsRecording()` already excluded it
(still `isUpcoming`), so a missed occurrence is now simply invisible in
Kodi rather than stuck in an unreachable, unfixable state.

`RecordingVisibility` also gained `ClassifyOneTimeTimerEdit()` and its
`OneTimeTimerEditAction` enum (added 2026-09-26, a 22nd-pass audit): the
pure classification core of `UpdateTimer()`'s own one-time-recording
branch, an inline, order-sensitive 4-way decision (in progress -> missed
occurrence -> already finished -> not yet started) that two separate
earlier passes (20 and 21) each added a new case to, each time
inserting it at a specific point in what used to be an if/else-if chain
to get the ordering right relative to the others. Extracted so that
ordering is locked in by a test (including that `isInProgress` must win
over every other case, even when another case's own condition would
also otherwise match) instead of resting on each future change getting
it right again by inspection.

`RecordingVisibility` also gained `ShouldRetryInProgressColdStart()` (added
2026-09-30, fixing a real, live-confirmed bug -- see `docs/OPEN_ITEMS.md`'s
entry on the in-progress cold start): whether
`OpenInProgressRecordingStream()`'s cold-start loop should keep waiting
after a *failed* playlist fetch. It used to return on the first one, so a
recording opened within roughly its first three seconds -- before
Dispatcharr's HLS directory or `index.m3u8` exists, both of which the
`hls()` view answers with a 404 -- failed every time (6 of 6 live), even
though the same loop's 45s budget already waited patiently for a playlist
that exists but has no segment yet. Deliberately narrow: only an HTTP 404
(not a 3xx, which means the directory was already removed and the file is
complete, nor a transport failure, 401 or 5xx) *and* a lookup that
succeeded and says the recording is in progress right now, so a finished,
failed or deleted recording still fails fast instead of burning the whole
budget. `FetchRawInProgressPlaylist()` gained an `httpStatusOut` for it and
`RefreshInProgressRecordingManifest()` a `coldStartRetryableOut`. Re-verified
live: opens made 0.9-1.0s after creation retried the missing playlist 2-3
times and reached advancing playback in 4.1-5.8s (4 of 4). (Two trials in
an earlier run looked like failures but were the test harness stopping the
recording mid-wait after ~8s -- exactly the not-in-progress case this
declines to retry.)

`RecordingVisibility` also gained `IsInProgressContentGone()` (added
2026-09-30, fixing a real, live-confirmed bug -- see `docs/OPEN_ITEMS.md`'s
entry on an in-progress recording deleted while watched): whether an
in-progress stream's server-side HLS content is permanently gone. A
recording deleted on the server while a viewer sat at its tail (real-time
updates off, so Kodi couldn't learn of it any other way) made the addon
alternate a recording lookup and a playlist fetch, every one a 404, at
~7.8/s for ~100s until Kodi's own no-data timeout closed the stream --
`ResolveInProgressFinished()`'s "a failed lookup is unknown" rule swallowed
the lookup's 404, and the refresh throttle only arms on a successful
refresh. Requires that the stream already had segments (so a young
recording whose HLS directory isn't there *yet* is never mistaken for a
gone one), a playlist that definitively answered 404 or a redirect, and
either a lookup that answered 404 (deleted) or one that succeeded and says
the recording is no longer in progress (finished, directory removed); a
lookup that merely failed stays unknown and one that says the recording is
still in progress never counts (a naturally completing recording's status
is only written after its directory is removed). `DispatcharrClient` sets a
sticky `InProgressRecordingStreamState::contentGone` on a yes, after which
refreshes return without a request and a read needing an uncached segment
returns EOF (not `-1`, which Kodi retries near-immediately); a segment 404
runs one throttled refresh so a mid-buffer viewer finds out too. Re-verified
live: after the delete the addon made exactly two requests and went silent
(vs 766 over 98s), for a viewer at the tail, paused, and playing
mid-recording, and for a paused viewer whose recording finalized and lost
its directory while the addon couldn't reach the server.

`RecordingVisibility` also gained `IsRecurringOccurrenceReschedule()` (added 2026-09-30,
fixing a real bug confirmed live -- see `docs/OPEN_ITEMS.md`'s entry on moving one
recurring occurrence): `UpdateTimer()` refuses a start/end change on a recording that
belongs to a recurring rule. Dispatcharr's hourly `maintain_recurring_recordings` only
checks for a recording at the rule's *original* slot, so it recreated that slot beside the
edited occurrence (a duplicate provider stream, seen 48 minutes after the edit), and any
rule-level PATCH -- including this addon's own `end_date` renewal -- purged and regenerated
every future occurrence, reverting the edit (seen four minutes after one). A title or
channel edit doesn't move the slot and is unaffected.

`RecordingVisibility` also gained `GateFinishedOnEndList()`, with `M3u8HasEndList()`
(`M3u8SegmentParser.h`) (added 2026-09-30, fixing a real bug reproduced live -- see
`docs/OPEN_ITEMS.md`'s entry on a user Stop stranding the final segment and
`docs/RECORDINGS.md`): Dispatcharr's stop endpoint writes `status = "stopped"`
synchronously while ffmpeg is torn down afterwards, and measured live the playlist stayed
one segment short, with no `#EXT-X-ENDLIST`, for about three seconds after the flip, then
gained the final segment and the tag in one write -- so a viewer at the live edge was
handed EOF a segment early (`finished=1` at its final byte count, a further segment
probed 2.6s later). `RefreshInProgressRecordingManifest()` now holds `finished` false
while the status says finished but the playlist has no tag, with a 15-second grace for a
recording that dies without writing it; the path where Dispatcharr already removed the HLS
directory (a redirect/404 on the playlist) is not gated. The same change removed the
refresh's separate `Range: 0-0` API-key re-check of the playlist URL (and its
`IsApiKeyValidFor()` helper), which duplicated what `FetchRawInProgressPlaylist()` already
proves: 130 playlist GETs per 40s at the live edge became 65.

`RecordingVisibility` gained `DecideDeleteTimerAction()`: a failed server lookup is no longer guessed past -- 404 is
already-gone, `forceDelete` keeps Stop, anything else is refused (confirmed live), and it can never reach Delete unverified (tested exhaustively).

`DecideInProgressColdStartStep()` gained `kFinishedPlaylistGone` (2026-10-18): a failed refresh whose playlist is gone
(404 or a redirect) on a recording the lookup says has ended sends `OpenRecordedStream()` to the finished file instead
of failing. Found live: Dispatcharr left `_hls_dir` set on an interrupted recording for days, so it was routed to the
HLS path. Unit-tested in `tests/test_recording_visibility.cpp`; the glue scenario `finished_hls_gone` opens such a
recording through the C function table (its playlist redirecting to the file: the file's bytes, not real-time; no
playlist and no file: a failure with no notification) and fails on the code before the change.

`IsViewerRequestedOpen()` (2026-10-18): an open is the viewer's own only when the last `GetRecordingStreamProperties()`
call was for the same recording, at most three minutes before (Kodi makes that call only before playing; its thumbnail
loader opens without it), so the "no file" notice is shown only then. Found live: on Kodi 22, browsing the recordings
list showed it 14 times in about 70 s. Unit-tested in `tests/test_recording_visibility.cpp`; the glue scenario
`no_file_notice` (a probe: none; Play: one; the next probe: none) fails on the code before the change.

`GetRecordingEdl()`'s short bound (2026-11-23, `docs/CLOSED_ITEMS.md`'s "Fetching a recording's EDL uses the full
request timeout"; not unit-tested, it is a request): the glue scenario `edl_slow`, run at `TMO=30`, holds the fake's
`get_edl` for 40 s and expects no entries within 9 s, then answers after 1.5 s and expects the break. The held half
fails on the code before (30005 ms).

### `RecurringRuleEdit`

`RecurringRuleEdit` is `ComputeRecurringRuleEditPatch()`, `RecurringRuleEditPatch` and `ComputeEndDateForOpenEndedRuleEdit()` (added 2026-10-02, fixing
two real bugs, both confirmed live -- see `docs/OPEN_ITEMS.md` and `docs/RECURRING_RULES.md`): a recurring-rule edit sends only the fields the user changed, diffed
against `m_reportedRecurringRules` (the rules as `GetTimers()` last handed them to Kodi -- NOT the cache, which is refreshed between Kodi filling its dialog and the user
saving; the first version diffed against the cache and reverted a change made elsewhere, caught live), a no-change save sends nothing, and a rule with no `end_date` is given
a rolling-window one because the server refuses any save of it otherwise. `BuildRecurringRuleUpdateBody()` now takes the patch (end_date only when it carries one). The diff compares times of day modulo one day and `ComputeRecurringRuleFields()` wraps its results into [0, 86400) (2026-10-03, see `docs/CLOSED_ITEMS.md`'s "Unchanged recurring-rule times were re-sent on every edit for a rule near UTC midnight"): the Kodi-derived side used to arrive unwrapped (-7200 for a 22:00 rule behind UTC, 108000 for a 06:00 rule far enough ahead) against the server's wrapped value, so an unchanged rule of that shape was re-sent -- and its occurrences regenerated -- on every edit (reproduced and re-verified live through Kodi's own timer dialog).

`ComputeReportedRecurringRuleToken()` and `ReportedRecurringRuleHistory` (added 2026-10-22, fixing an audit finding
reproduced live in Kodi 22's and Kodi 21's timer dialogs before the fix and gone after it; `docs/CLOSED_ITEMS.md`, "A refresh while Kodi's timer dialog
is open can revert another client's change to a recurring rule") replace the single last-reported baseline: Kodi's
dialog edits a copy taken when it opened, so a refresh while it is open made the newest report the wrong baseline. The
tests pin that the token follows every reported field and both instants (and only them), that an edit is diffed
against the report it carries the token of rather than a newer one (fails with the token ignored), that the report's
own instants come back with it, the newest-report fallback for an unknown token, forgetting a rule no longer reported,
de-duplicating an unchanged refresh, and the eight-report bound. The glue harness's `functional` scenario runs the same
sequence through the real `GetTimers()`/`UpdateTimer()` against the fake (`recurring_rename` knob).

2026-11-26: `BuildRecurringRuleEditPatch()`, the PATCH assembly that `UpdateTimer()` did inline (the structural
refactors of `PVRDispatcharr`, `docs/OPEN_ITEMS.md`): one table test of eleven cases, an unchanged save, a bare toggle,
the ownership marker kept on an owned rule's rename and not added to one that is not owned (nor sent when the name did
not change), the shown-as-reported times kept against re-derived ones and a moved start sent alone, an open-ended rule
given an end date (from today, or from a start date still ahead) and none for a rule without the field, and every
field sent with no cached rule.

From the 2026-12-18 test-effectiveness sweep: `RecurringRulePatch::IsEmpty()` is false for each of the eight fields set alone, whatever
its value (`tests/test_recurring_rule_edit.cpp`): it fails with `IsEmpty()` always true, with a field dropped from it, or
with an `&&` changed to `||`. Checked by mutation.

### `RecurringRuleRenewal`

`RecurringRuleRenewal` is `ShouldRenewRecurringRule()`, the per-rule
decision core of `PVRDispatcharr::RenewRecurringRules()`'s loop --
whether a rolling recurring rule's `end_date` should be pushed forward
this cycle, skipping a disabled rule, one whose `end_date` has already
passed (added 2026-09-26, fixing a real bug found via a project-wide
review: a negative `daysLeft` was never caught by the "comfortably
inside the window" check below it, so an expired-but-still-enabled
rule fell through to the same renewal logic as one genuinely nearing
its window limit, silently resurrecting it), one still comfortably
inside its window, one with an occurrence currently recording or
starting within a safety margin (also requiring `rec.endTime > now`,
added 2026-09-26 in a 19th-pass audit, confirmed against Dispatcharr's
own real current upstream source, not itself independently reproduced:
without it, a recurring occurrence that never actually ran -- e.g.
Dispatcharr/Celery down for its whole window -- stays at
`status=="scheduled"` forever with both start and end time now in the
past, per `ParseRecordingFields()`'s own authoritative handling of that
status; its `rec.startTime - now` is then always a large negative
number, always less than the safety margin, so it read as permanently
"imminent" and silently blocked this rule from ever renewing again,
right up until its own `end_date` ran out and this same function
started refusing it as expired instead -- defense in depth around
Dispatcharr's
own regeneration behavior), or -- erring toward skipping rather than
renewing blind -- one where `GetRecordings()` itself failed and that
occurrence-safety check can't be evaluated at all.

`RecurringRuleRenewal` also gained `ShouldExtendRecurringRuleEndDateOnUpdate()`
(added 2026-09-26, fixing a real gap the fix above opened): whether
`PVRDispatcharr::UpdateTimer()`'s own recurring-rule edit should also
restore a stale `end_date`, since `UpdateRecurringRule()`'s own PATCH
deliberately omits it -- without this, a rule left disabled long enough
for its `end_date` to pass, then re-enabled from Kodi, stayed enabled
with an already-past `end_date` forever, since the periodic renewal
loop now correctly refuses to touch one. Requires a genuine
`wasEnabled=false -> enabled=true` transition, not just the post-edit
`enabled` value alone (refined the same day, in a later pass, fixing a
real gap found via a project-wide review: checking only the post-edit
state fired on *any* edit of an already-enabled rule -- a rename, a
schedule tweak -- not just an explicit re-enable, reopening the
"don't resurrect an expired rule" protection above through an edit that
had nothing to do with enabling anything). Also guards against a
zero/unparseable `cachedEndDate` (added 2026-09-26, a further pass of
the same review): that's the same "no end_date at all" sentinel
`ShouldRenewRecurringRule()` already relies on for a genuinely
open-ended rule -- without this guard, re-enabling one would give it a
brand-new finite `end_date`, silently converting "records forever" into
"records only while this addon keeps running to renew it".

`RecurringRuleRenewal` also gained `ComputeRecurringRuleEndDateForStartDateChange()`
(added 2026-09-26, a 19th-pass audit, confirmed against Dispatcharr's
own real current upstream source, not itself independently reproduced):
whether `PVRDispatcharr::UpdateTimer()`'s own recurring-rule edit needs
to push `end_date` forward *before* its main PATCH, not after -- a
distinct failure from `ShouldExtendRecurringRuleEndDateOnUpdate()`
above, reachable on a plain schedule edit to an already-*enabled* rule,
not just a disabled->enabled transition. `UpdateRecurringRule()`'s PATCH
omits `end_date`, relying on `RecurringRecordingRuleSerializer`'s
partial-update fallback to the instance's existing value -- but that
same `validate()` rejects `end_date < start_date`, and (an overnight
rule's own case, where the two dates can land equal)
`combine(end_date, end_time) <= combine(start_date, start_time)` too.
Kodi's own First Day picker offers dates up to a year out, against a
renewed rule's own cached `end_date` sitting at most
`kRecurringRuleWindowDays` out, so moving First Day forward past (or,
for an overnight rule, onto) the rule's own current `end_date` used to
fail the edit outright with a 400. `UpdateTimer()` now extends
`end_date` first (via `ExtendRecurringRuleEndDate()`) whenever this
returns nonzero, before ever sending the main PATCH.

`RecurringRuleRenewal` also gained `HasRecurringRuleEndDatePassed()`
(added 2026-09-26, a 31st-pass audit, fixing a real, confirmed gap
found via a project-wide review, confirmed against Dispatcharr's own
real current upstream source, not itself independently reproduced):
whether `PVRDispatcharr::GetTimers()` should display an enabled
recurring rule as `PVR_TIMER_STATE_ERROR` rather than a healthy
`PVR_TIMER_STATE_SCHEDULED` once its own `end_date` has passed --
`ShouldRenewRecurringRule()` above already refuses to push such a
rule's `end_date` forward again (deliberately, since it can't tell an
addon-managed rolling-window rule apart from one a user created
directly via Dispatcharr's own web UI with a genuine, finite
`end_date`), so before this, a rule in exactly that state displayed as
perfectly healthy while silently recording nothing at all.
Gained an `offsetMinutes` parameter (added 2026-09-26, a 36th-pass
audit, fixing a real, confirmed off-by-one-day bug in the fix above,
also confirmed against Dispatcharr's own real current upstream source,
not itself independently reproduced): the original `endDate <= now`
check ignored that Dispatcharr's own `end_date` is *inclusive* --
`sync_recurring_rule_impl()`'s own day-generation loop
(`apps/channels/tasks.py`) still schedules a real occurrence ON the
`end_date` day itself (in Dispatcharr's own configured system timezone,
not UTC), only skipping a day once `target_date > end_limit` -- so a
rule was flagged `PVR_TIMER_STATE_ERROR` the instant UTC clock reached
midnight of the `end_date` calendar day, which for a zone behind UTC
(e.g. America/New_York) is still the *previous evening* in
Dispatcharr's own local time, up to a full day or more before that
rule's own last occurrence had even aired. Now uses
`endDate + 86400 - offsetSeconds` -- the UTC instant marking
Dispatcharr's own local calendar moving past `end_date` entirely,
via the same offset convention `ComputeRecurringRuleDisplayTimes()`'s
own `firstDayOut` already uses -- deliberately conservative (a whole
extra day's margin) rather than also accounting for the `end_date`
occurrence's own end-of-day/overnight-rollover time, matching this
codebase's own established tolerance elsewhere for "a valid day, not
necessarily the exact moment". Deliberately *not* applied to
`ShouldRenewRecurringRule()`'s own `endDate <= now` check in the same
pass -- see `docs/OPEN_ITEMS.md` for why that half needs its own
design decision first (it would remove an existing, if accidental,
protection against the "which rules does this addon actually own"
ambiguity that function's own comment already documents).

2026-11-24: `IsRecurringRuleRenewalDue()` (`docs/CLOSED_ITEMS.md`, "Every recording refresh cycle fetches the recordings
list and the recurring rules twice") is the part of `ShouldRenewRecurringRule()` that needs no recordings, so
`RenewRecurringRules()` fetches them only when some rule is due or the one-time adoption is pending. Tested: due past the
end date, with no end date, and with less than half the window left, not with half or more; never for a disabled rule
or one the addon does not own; and, across end dates and enabled states, `ShouldRenewRecurringRule()` equals it with the
recordings answered and is false with them failed, which is what lets a cycle with no rule due skip them. The wiring is
the glue scenario `refresh_fetches` (two CI runs, the adoption already done): no GET of the recordings in the start
pass with no rule due, and one GET and one renewal with an owned rule five days from its end (`seed_due_rule`).
Mutation-checked: fetching them always fails the first, never the second.

### `RecurringRuleUtil`

`RecurringRuleUtil` is the pure integer-arithmetic core of
`PVRDispatcharr::ComputeRecurringRuleFields`, pulled out of
`PVRDispatcharr.cpp` instead -- it converts Kodi's UTC start-end-time-of-day/
first-day and its own weekday bitmask (which Kodi's dialog sets in its own
*local* calendar with no conversion at all, unlike start/end/first-day --
see `ComputeRecurringRuleDayShift()` below; this entry's own earlier
"Kodi's UTC-based weekday bitmask" wording was wrong, corrected in a
33rd-pass audit, 2026-09-26) into Dispatcharr's own
representation via plain modulo-86400 day/time-of-day math, with the real
timezone shifts (bridging to Dispatcharr's own non-UTC-by-default system
timezone, and Kodi's own local timezone, see below) taken as explicit
offset parameters rather than computed internally. Its own inverse, `ComputeRecurringRuleDisplayTimes()`,
rolls an overnight rule's (e.g. 23:00-01:00) displayed end time forward
a day (added 2026-09-26, confirmed against Dispatcharr's own real
current upstream source that its scheduler already treats
`end_time <= start_time` as crossing midnight the same way -- an
18th-pass audit cloned it into a scratchpad, never committed to this
repo) -- before this, such a rule displayed an end time before its
start time in Kodi's Timers list.
`ComputeRecurringRuleDisplayTimes()` also gained a `resolveOffsetMinutes`
callback parameter in place of a single pre-resolved `offsetMinutes` int
(added 2026-09-29, fixing a real, confirmed, LIVE bug -- see
`docs/OPEN_ITEMS.md`'s 2026-09-29 entries): resolving the offset only
once, at `startDate`'s own UTC midnight, was wrong by the DST delta for
any rule whose `startTimeOfDaySeconds` itself falls on the *other* side
of a transition landing that same calendar day -- confirmed live against
a real fall-back-date rule, off by exactly one hour,
wrong from the very first `GetTimers()` read of a freshly
server-created rule, not just after an edit round trip. Resolves this
via a fixed-point iteration (start from the offset at `startDate`,
tentatively convert, re-resolve at that tentative result, repeat),
capped at 2 refinements as a defensive bound, not because more are ever
expected to matter -- this addon only ever computes a simple +/-1h DST
delta (`TimeZoneUtil.cpp`), so this converges immediately in every real
case. The single refined offset is reused for `endTimeOut`/`firstDayOut`
too, matching this function's own pre-existing "one offset for the
whole rule" design. `AddTimer()`/`UpdateTimer()`'s own edit-path
`ComputeRecurringRuleFields()` needed no equivalent change: it already
resolves at `timer.GetStartTime()`, a real absolute instant handed in
directly, not a startDate+time-of-day combination that needs resolving
before it's even known which side of a transition it lands on, so it
never had this specific chicken-and-egg problem. Re-verified live after
the fix, against the exact same real rule that reproduced the bug: the
addon was rebuilt, redeployed to the real Kodi test client, and
`PVR.GetTimers` then reported the rule's correct start instead of the
hour-early value.

`RecurringRuleUtil` also holds `ComputeRecurringRuleDayShift()` and
`RotateWeekdaysBitmask()` (added 2026-09-30, fixing a real bug confirmed
against Kodi's own real source and live -- see `docs/OPEN_ITEMS.md`'s own
entry): a repeating timer's weekday list and first day are read in Kodi's
local calendar (the dialog sets `m_iWeekdays` straight from its checkboxes
and only ever swaps the *date* part of first day, while start/end time are
converted with libc's `localtime()` of each instant,
`CPVRTimerInfoTag::ConvertUTCToLocalTime()`/`ConvertLocalTimeToUTC()`, so
per date, daylight saving included), but Dispatcharr reads `days_of_week`
and `start_date` in its own zone, so the two calendars disagree about which
day an occurrence falls on exactly when its UTC time of day lands on
different sides of midnight in the two zones -- by
`floor((U + offD)/86400) - floor((U + offK)/86400)` days for UTC time of day
`U` and both offsets taken at that occurrence's own instant, independent of
its date. `ComputeRecurringRuleFields()` (which now takes a
`kodiOffsetMinutesAt` resolver, rotates the weekday list forward by that
shift, and takes `startDateOut` from first day's *Kodi-local date* -- Kodi's
offset at first day itself -- moved by it, where it used to take the
Dispatcharr-local date of the firstDay *instant*) and
`ComputeRecurringRuleDisplayTimes()` (the same resolver, reporting the
`dayShiftOut` the caller rotates the list back by, and naming `firstDayOut`
as Kodi-local *noon* of the first occurrence's Kodi date -- noon so the date
survives a transition that day and a local midnight that doesn't exist or
happens twice -- so the round trip stays exact) are the identity whenever
the two zones agree, at every time of year. **A first attempt read Kodi's
offset once, at "now", assuming one cached bias for every date (what
`CDateTime::GetTimezoneBias()` is -- used elsewhere in Kodi, not by timer
conversion); caught live the same day: a Monday-Friday rule whose
start date was in the other daylight-saving period from today read
shifted weekdays in a Kodi that was in the *same* zone as its Dispatcharr.**
Zero Kodi/`DispatcharrClient` dependency, so unit-testable: besides
hand-worked vectors, the suite checks both directions against a model
written without the formula (for every pair of 27 real-world offsets, the
instants Dispatcharr would record equal the instants the Kodi dialog's rule
describes), the same for every pair of nine real zones from the addon's own DST table in
transition-free stretches, display-then-edit round-trip identity, no
start-date drift over repeated edits, and that Kodi and Dispatcharr in the
same daylight-saving zone never shift a rule on any day of the year -- and
each of nine deliberate mutations of the implementation makes it fail. Kodi's
own offset comes from `TimeUtil.h`'s `LocalUtcOffsetMinutes(at)` (the process's
own local offset at an instant via `localtime_r()`/`localtime_s()`, the same
call Kodi's own timer conversion makes), tested on POSIX against `TZ` strings
needing no tzdata, including the exact fall-back instant.

`RecurringRuleUtil` also holds `TruncateRuleTimesToWholeMinutes()` (added
2026-09-30, fixing a real bug found live -- see `docs/OPEN_ITEMS.md`'s entry on
dialog-carried seconds): `AddTimer()` (create only, never `UpdateTimer()`, since
Kodi echoes the seconds it was shown on every edit) drops the seconds Kodi's dialog
carried on a new recurring rule's start and end time, which reached Dispatcharr as
`HH:MM:28`-`HH:MM:28`. It leaves both alone when truncating would collapse a
start/end pair that differed into an equal one, because Dispatcharr reads
`end <= start` as an overnight rule.

From the 2026-12-18 test-effectiveness sweep: an end time inside a spring-forward gap resolves to the offset before it, as the start's
case already did (`tests/test_recurring_rule_util.cpp`): with the end's refinement loop run once or three times it fails
(both give 08:30 for the 09:30 end). Checked by mutation.

### `RecurringRuleWeekdays`

`RecurringRuleWeekdays` is `ComputeRecurringRuleWeekdaysBitmask()`,
converting Dispatcharr's `days_of_week` list into a Kodi `PVR_WEEKDAY`
bitmask -- confirmed against Kodi's real header that the two share the
same 0=Monday..6=Sunday bit order, so no reordering is needed, just a
plain `1 << day` (the calendar-day rotation between Kodi's zone and
Dispatcharr's is applied on top of this, see `RecurringRuleUtil`).

### `RequestTimeout`, `RefreshEvents` and `ServerOffsetCrossCheck`

Three modules from the same stretch were not in this list: `RequestTimeout` (`ShortRequestTimeoutMs()`, a sixth of the
connection timeout clamped to 5-30 s, the bound of Stop, the steady-state refreshes and the authentication before them;
`IsInProgressSteadyState()` and `ShouldSkipPlaylistAfterUnansweredLookup()`), `RefreshEvents` (`ClassifyRefreshEvent()`
reads Dispatcharr's realtime `epg_refresh`/`m3u_refresh` events, and `ScheduleGuideRefetchForEvent()` puts the guide
fetch 60 s later, 330 s until 2026-12-24, at least 300 s after the last guide load, and never pulls in a renumbering's later one, see `docs/EPG.md`) and `ServerOffsetCrossCheck` (reads the UTC
offset Dispatcharr actually applied from a recurring rule and its upcoming occurrences, bounded to an hour from the table,
followed instant by instant when the zone's older rules explain it, adopted after two evaluations in a row and forgotten
when the zone setting changes). The glue harness wires the last two in CI: `refresh_events` and `offset_cross_check`
(`tests/glue/ci.sh`, `pvr_driver.cpp`).

2026-10-11: `ColdStartWallClockBudgetMs()` (`RequestTimeout.h`, `tests/test_request_timeout.cpp`: the live and in-progress budgets at the default timeout, growth with a raised timeout, never under the healthy wait) bounds both open cold-start loops by wall-clock time. The glue harness gained `live_silent_open` (`get_live_manifest` never answers; in CI's glue run; fails on the old code by running past its kill timer) and `ip_silent_open` (by hand, about a minute: a playlist that 404s slowly). Checked live through a forwarder that held the manifest request: the open ended at 61 s (`docs/CLOSED_ITEMS.md`).

2026-10-12: `ColdStartTryLimit()` (`RequestTimeout.h`, `tests/test_request_timeout.cpp`: the base count without a plugin answer, the extended one for a "not ready" answer, never below the base) lets the live cold-start loop wait up to about 30 s while the plugin keeps answering "live playlist not found" without `fatal`. The glue harness gained `live_late_start` (the fake's `manifest_not_ready_ms` knob; in CI's glue run): it fails on the pre-change code at 15.0 s with the reporter's symptom and passes at 25 s on the new code; `live_silent_open` is unchanged (a try with no plugin answer keeps the 15 s allowance and the 45 s budget).

2026-10-13: `ColdStartWallClockBudgetMs()` now adds `ShortRequestTimeoutMs()` instead of a full timeout (`tests/test_request_timeout.cpp`: the budgets at the default, and at 30, 60, 90 and 180 s the budget is under the timeout, so a try that used the whole timeout is the last). The glue harness's silent-server scenario also runs at the 30 s timeout (`ci.sh`) with an assertion stated against a fixed 20 s rather than the budget function's own value, because the driver derived its budget from the function under test and so excused a mutant; with the old formula the scenario fails at 60.5 s, with the new one it passes at 30.0 s. Checked live (`docs/CLOSED_ITEMS.md`).

2026-12-24: `LiveColdStartSleepMs()` and `IsColdStartAllowanceUsed()` (same files): 100 ms between tries only while the manifest route answers "not ready" and only for the first 10 s of the wait, 500 ms otherwise; the allowance is the old count of tries when every sleep is 500 ms, and a loop run through both sleeps 29.5 s, as before. In the glue harness `live_route_cold_start` now needs at least 25 route polls in 6 s (it fails with 13 when the short sleep is set to 500 ms), and `live_late_start` (first segment after 25 s) also caps the polls: at most 55 on the action and 140 on the route. `live_route_lost_cold_start` (the route answers 503 from 2 s on) holds the action to every half second; it fails when a lost route no longer clears `routeAnsweredBaseUrl`.

From the 2026-12-18 test-effectiveness sweep: the case for the clock-change skip in `CrossCheckServerOffset()` was vacuous: its samples agreed
with the table, so it passed with the skip removed. It now uses samples an hour off on each side of a change (just inside
the day before, and up to a second short of a day after), which the skip must ignore and a table without the change must
not (`tests/test_server_offset_cross_check.cpp`). It fails with either half of the skip removed, with the skip removed
whole, and with its one-day reach a second short on either side or pointed the wrong way. Checked by mutation;
`docs/CLOSED_ITEMS.md`'s entry on checking the table against the server carries the correction.

### `ReusableAnswer`

`ReusableAnswer` (added 2026-11-24, `src/ReusableAnswer.h`, `tests/test_reusable_answer.cpp`) is the short memo
`DispatcharrClient` keeps of its last answer from `/api/core/settings/` and from `/api/accounts/users/me/`, reused for
30 s (`docs/CLOSED_ITEMS.md`, "Startup fetches the core settings and the current user three times each"). Tested:
nothing before an answer is stored, reuse up to the limit and not a second after, a later answer replacing the stored
one, a time before it counting as too old, `Forget()` dropping it, and an answer fetched before a `Forget()` not being
stored after it (the ticket), which is what keeps a read that started before the padding write from being reused as
current afterwards. The wiring is the glue scenario `startup_fetches` (in CI): one GET of each endpoint at startup and
after the background thread's first cycle, and exactly one fresh settings read for a padding edit's push. Mutation-checked:
with the memo never reused, three of each; with the push's merge read taken from the memo, none. The memo's being
dropped after the padding PATCH (`Forget()`) is pinned by `host_and_padding 0` and `padding_ctor 0 moved` instead: with
it removed both fail ("Kodi's padding setting was reverted to 1"), the new instance's padding sync reading the answer
the handed-off push stored before its PATCH. The ticket's wiring is covered by the unit test only, the race being a
matter of timing.

2026-11-30 (`CLOSED_ITEMS.md`, "A deeply nested core-settings or current-user answer overflows the stack again" and "The
response size caps bound the bytes read, not the memory the parse builds"): the memo shares the parsed answer instead
of copying it in and out, and `ParseJsonResponseBody()` (`JsonResponse.h`, `tests/test_json_response.cpp`) cuts off a
container nested past `kMaxJsonNestingDepth` and fails past `kMaxJsonResponseValues`, through a SAX handler that builds
what `json::parse()` builds. Five cases: a deep value cut off at the bound with its siblings kept and the first container
past the bound dropped whole (an object member with its key, an array element), a document exactly at the bound kept and
reported as complete, a deep answer's result copied and dumped on a 1 MiB stack (`RunOnSmallStack`), the value bound
(exactly the bound passes, one more fails, a left-out subtree does not count), and agreement with `json::parse()` on
ordinary, duplicate-key and malformed documents, a failed parse leaving the output untouched. The glue scenario
`deep_answers` (in CI) is the wiring: it crashes the old code under AddressSanitizer, and with the fix the constructor's
syncs read the deep answers and the padding push refuses to write back a settings answer with a part left out. Since
2026-12-22 a second run (`deep_answers 0 refused`) has the push's settings read answered 401 first: the retry's answer must
be refused too.

### `SegmentAppendOffsets`

`SegmentAppendOffsets` is `AppendSegmentOffsets()`, the identical
`byteOffset`/`timeOffsetMs` assignment `RefreshInProgressRecordingManifest()`
and `RefreshLiveManifest()` each performed once per newly-discovered
segment while merging it into their own running totals -- against two
differently-typed segment info structs, so this returns the new
offsets rather than writing into one directly; the caller still applies
them to its own struct and advances its own totals via the same call.

### `SegmentFetchFailure`

`SegmentFetchFailure` is `ShouldGiveUpAfterSegmentFetchFailure()` (added
2026-09-28, fixing a real, confirmed bug found live while reproducing a
paused-viewer heartbeat scenario, not specific to it): the bounded-retry-
vs-give-up decision behind `ReadLiveTimeshiftStream()`'s new
`HandleLiveTimeshiftSegmentFetchFailure()` helper, called on a segment-
body fetch failure (a transport-level curl error, or an HTTP status other
than 200/206/404). Before this, such a failure just `return -1`'d
unconditionally, forever -- Kodi's own core retries a `-1` read near-
immediately rather than giving up, so a single dead/replaced buffer
turned into an unbounded, zero-backoff request storm against the same
doomed URL, confirmed live at ~7-8 requests/sec sustained indefinitely
(1,230 identical failed fetches over ~2m37s in one test run), with
Kodi's own UI showing normal-looking advancing playback throughout --
a silent hang, not a diagnosable failure. The fix mirrors the existing
"caught up to the tail" branch's own already-established pattern
(`RefreshLiveManifest(force=true, ...)`, checking its `fatalOut`) rather
than inventing a new one, and adds a small fixed bound
(`consecutiveSegmentFetchFailures`, a new per-Open() counter on
`LiveTimeshiftStreamState`) as a fail-safe for the one case a plain
manifest refresh can't positively resolve on its own: a stale
`access_token` cached from before the buffer died and got silently
replaced by a fresh one for the same channel, which `get_live_manifest`'s
own response has no way to signal, since it never carries an
`access_token` (only `start_buffer`'s/a reattach's response does).
Re-verified live against a real Kodi client and the real lab instance,
reproducing the exact original precondition (a real pause long enough to
build a genuine unread-segment backlog, then the buffer torn down while
still paused): exactly one failed fetch was logged before the stream was
marked fatal, down from 1,230+, with nothing further sent to the server
afterward. One caveat found the same live check, left as a distinct,
out-of-scope concern rather than chased further this pass: Kodi's own
player still didn't proactively notice the stream had gone fatal and
stop/error out on its own within the ~2 minutes this check waited, even
though every `Read()` was by then returning `-1` immediately -- a
separate, Kodi-core-level question from the server-hammering bug this
fix actually closes.

`SegmentFetchFailure` also gained a duration to `ShouldGiveUpAfterSegmentFetchFailure()`, `SegmentFetchRetryDelayMs()`, `IsTransientReadFailure()` and `ShouldKeepRetryingTransientRead()` (added 2026-10-02, fixing a real bug found by the manual-testing pass and confirmed live -- see `docs/CLOSED_ITEMS.md`'s "A brief server outage ended playback for good" and `docs/MANUAL_TESTING.md`): four refused segment fetches in about two seconds used to mark a live stream fatal for good, and a completed or in-progress recording's read returned -1 on the first transport failure (ending playback once Kodi's read-ahead drained, about 8 s into an outage). A live give-up now needs the failure streak to have lasted 30 s as well as reached four, with the retry delay doubling from 250 ms to 2 s; a recording read retries an unreachable server or a 502/503/504 for up to 20 s inside the one `Read()`. A manifest refresh that positively reports the buffer gone still ends the stream at once. The live retry happens *inside* the one `Read()` call (`ReadLiveTimeshiftStream()` wraps `ReadLiveTimeshiftStreamOnce()`, 25 s budget): returning zero-byte reads to Kodi instead ended playback after about five seconds when nothing was buffered ahead. The decisions are unit-tested, the loops are glue.

### `SegmentLookup`

`SegmentLookup` is `FindSegmentContainingPosition<SegmentT>()`, a
template (duck-typed on a `byteOffset`/`byteSize` member pair, matching
`CatchUpUtil`'s own templating approach) shared by
`ReadInProgressRecordingStream()` and `ReadLiveTimeshiftStream()` --
finds which known segment, if any, contains a given byte position in
that stream's own cumulative address space. Was identical, duplicated
logic in both functions before this extraction.

### `SeriesRuleMatching`

`SeriesRuleMatching` is `MatchRecordingsToSeriesRules()`, the matching
core of `PVRDispatcharr::GetTimers()` -- which recording belongs to
which series rule (by `channelId`+`title`, the same identity
`DeleteSeriesRule()` uses), and each rule's own earliest upcoming/
in-progress match. Exists because a series rule has no fixed time of
its own; without this it displayed as the Unix epoch ("12/31/1969") in
Kodi -- a real confirmed-live display bug, not a cosmetic nitpick. The
title comparison is case-insensitive (added 2026-09-26, fixing a real
mismatch found via a project-wide review, confirmed against
Dispatcharr's own real upstream source rather than just its API shape:
`apps/channels/tasks.py`'s `evaluate_series_rules_impl()` matches
"exact" `title_mode` case-insensitively, `title__iexact`) -- a rule
whose title differed only in case from the matching recording's own EPG
title still recorded correctly server-side, but this addon's own
client-side re-linking never matched it, reintroducing the same
Unix-epoch display bug via a different path.

`SeriesRuleMatching` also reads a rule's own `title_mode`/`description`/
`description_mode` and strips/folds with Unicode-aware helpers (added
2026-09-30, fixing two real, live-confirmed gaps -- see
`docs/OPEN_ITEMS.md`'s series-rule title-matching entries and
`docs/RECORDINGS.md`'s 2026-09-30 update to the epoch-bug history). A
materialized recording carries only a `program` snapshot, never a reference
to its rule, so linking means re-running the rule's filters against it, and
this used to re-implement only `title__iexact` and only for ASCII.

From the 2026-12-18 test-effectiveness sweep: `MatchRecordingsToSeriesRules()` reads the rule's `description_mode` (regex is unsupported,
search is a whole-word match, empty or exact is a substring) and keeps a link to rule 0 and an earliest recording at
index 0 (`tests/test_series_rule_matching.cpp`). They fail with the mode line removed or parsed as a title's, and with
the "not yet linked" and "no earliest yet" checks at `<= 0`. Checked by mutation.

### `SeriesRuleTextMatch` and `UnicodeText`

`SeriesRuleTextMatch` is `MatchSeriesText()` and `ParseSeriesTextMode()`,
mirroring Dispatcharr 0.31.0's own `_evaluate_series_rules_locked()` (the
parser brought to 0.34.1 on 2026-11-23, below):
`"exact"` is a case-insensitive whole-string match, every other title mode
but `"regex"`/`"search"` (so `"contains"` and any name the server doesn't
know) is `parse_text_query()`'s `icontains` with its AND/OR/quote/
parenthesis grammar (strictly left to right, operators only as a whole
" AND "/" OR ", a quote atomic only as a whole operand (from 0.34.1:
also expanded in place next to other text), the last-"("/
first-")" pairing that leaves a stray ")" behind a nested group, an empty
operand neutral rather than match-everything), `"search"` anchors each term
on a true `\y` word boundary, and a description always goes through the
same parser and is ANDed with the title. A regex filter is reported
`kUnsupported` and leaves the rule unlinked (PostgreSQL's regex syntax isn't
ECMAScript's) -- the status quo for every non-exact rule before this. Checked
against the real upstream parser, loaded unmodified with Django's `Q`
faked, on ~108,000 random query/text pairs: zero disagreements; 110 curated
ones are the test table. `UnicodeText` is `FoldCaseForDatabaseMatch()`,
`StripUnicodeWhitespace()` and `IsDatabaseWordCodePoint()` (UTF-8, no
locale, invalid bytes passed through): Python's `str.strip()` whitespace set
(so a trailing no-break space in a stored-unstripped rule goes) and simple
uppercase folding from `src/UnicodeTables.inc`, generated by
`tools/gen_unicode_tables.py` from glibc's `towupper()`/`iswalnum()` -- what
PostgreSQL's `UPPER()` and `\y` use on a libc-collation database -- rather
than from Python, whose full `str.upper()` mapping differs (a sharp s
becomes "SS", 27 Greek letters expand to two code points). The lab
database's locale was settled live first (an `icontains` for "ünder" found a
channel named "ÜNDER"). Verified exhaustively against glibc/Python for all
1,112,064 scalar values, and live: real Kodi against the real instance,
eleven rules covering every mode beside eight recordings, each linked or
left unlinked exactly as predicted. On 2026-11-01 (the 2026-10-23 sweep's "A search-mode series rule costs terms
times text length per recording", `CLOSED_ITEMS.md`) each distinct term is searched for once per call, an operand
after a settled result is skipped, and a call past `kMaxSeriesMatchWork` (charged per byte scanned and per place the
scan stops at a term's first byte) is `kUnsupported`; four tests pin the repeated-term case (5.7 s
at -O2 before; by the work charged since 2026-11-29, after a time bound failed an instrumented CI build, through the
`MatchFoldedSeriesText()` overload that reports it), the skipped operands, the declines and a term whose first byte fills the text, and the new matcher
agreed with the old on 6,000,000 random query/text pairs.

2026-11-23 (the 2026-11-21 sweep's "Series-rule text matching follows Dispatcharr 0.31's query parser", `CLOSED_ITEMS.md`):
the parser follows 0.34.1's two changed rules. An unclosed "(" makes its expression match nothing (four rows, one new:
`a OR (b` against "a"), and a quoted phrase next to other text is put back in place (five rows, four new, among them a
whole-word one and two phrases side by side). Every row was evaluated through the real 0.34.1 parser first, and the
changed ones fail on the code before. From the branch's review, a query whose server-side expansion leaves a NUL in a
term (`"A" "B"P0"C"`) is declined, with three controls that are not. The sweep's differential against 0.34.1 found no disagreement in 260,000 random
pairs and 30,000 quote-heavy ones (the code before: about 4,400 per 20,000); it lives outside the repo, with the
sweep's other repros.

2026-11-29: two mutation survivors of the 2026-11-28 bug sweep pinned (`docs/CLOSED_ITEMS.md`'s entry on the four
behaviours). An eleven-phrase query expands its two-digit key `\0P10\0` (one-digit keys only fails it), and `P01`
between the keys of phrases 2 and 3 is evaluated while `P1` there is declined (dropping the leading-zero rule fails it).

From the 2026-12-18 test-effectiveness sweep: two rows in the curated table: a term directly before a group with no operator is ANDed with
it, as Dispatcharr 0.34.1's `parse_text_query()` does (its `before_op` stays `&`), so `news (late)` matches "late news"
and not "late show" (`tests/test_series_rule_text_match.cpp`). With every such term read as an OR it fails. Checked by
mutation.

### `SettingsDuringConstruction`

`ConstructionDeliveryTracker`, the bookkeeping behind re-delivering a settings save that arrived while a PVR instance
was still being constructed (`docs/CLOSED_ITEMS.md`, "A settings save delivered while the PVR instance is still being
constructed is dropped", 2026-11-16). Templated on the thread id so the tests use plain ints; `CAddonDispatcharr`
(`addon.cpp`) uses `std::thread::id` under its own `m_instancesMutex`. The tests pin: a delivery from another thread
during a construction is reported once at its end; the constructor's own writes (same thread) are not; deliveries
before or after a construction are not; two concurrent constructions are tracked separately (one's own write counts
against the other); ending a construction that was never begun changes nothing.

The rest is wiring. `PVRDispatcharr::RequestSettingsRedelivery()` waits on its tracked thread for Kodi's first
`*Amount()` call (`m_kodiAskedForBackendProperties`), which only Kodi's PVR GUI info thread makes, after the PVR manager
has finished loading the client, then writes the hidden `settings_redelivery`. The glue harness's `settings_redelivery`
scenario covers it: no write within 2.5 s while the addon's own background channel load runs, nor after Kodi-style
`GetChannelGroups()`, `GetChannels()`, `GetTimers()` and `GetRecordings()` calls, then the write within about a second of
the first `GetChannelsAmount()`; and a second instance destroyed while its re-delivery waits goes in milliseconds and
writes nothing. With the wait removed it fails twice; with the flag set in `GetChannels()` (the first version) it fails
the load check. `redelivery_destroy` (2026-11-29, the 2026-11-28 bug sweep's "A background thread can write
`settings_redelivery` while the PVR instance is being destroyed", `CLOSED_ITEMS.md`) destroys an instance while its
released re-delivery is inside `RunSettingsSyncs()`'s zone request: nothing may be written during the destroy, which
fails on the code before the fix. `addon.cpp` is not built by the glue harness, so `CreateInstance()`/`SetSetting()` and Kodi's
re-delivery, restart dialog and restart are live-checked.

From the 2026-12-18 test-effectiveness sweep: the older of two constructions may end first and still reports the delivery it missed
(`tests/test_settings_during_construction.cpp`; every case ended the newest first): with `EndConstruction()` searching
only the last entry it fails. Checked by mutation.

### `SocketWait`

`SocketWait` is `WaitForSocketReady()` (added 2026-10-02): the socket wait behind `WebSocketClient`, `poll()` on POSIX (no 1024-descriptor limit; `select()`/`FD_SET` was undefined behaviour past it and for `CURL_SOCKET_BAD`), refusing an invalid socket up front; tested with socketpairs, including a descriptor numbered 1500.

### `Staleness`

`Staleness` is `IsStaleSince()`/`IsRetryDue()`/`ShouldThrottleRefresh()`
(the shared cache-staleness/failure-backoff/throttle sentinels behind
every `Ensure*Loaded()` pair and the live-timeshift/in-progress-recording
manifest refresh throttle) and `ShouldFetchChannels()` (the full gating
decision for `EnsureChannelsLoaded()`, combining channel staleness, a
pending groups-only retry, and the channels-failure backoff into one
call). `ShouldFetchChannels()` gained a `forceStale` parameter (added
2026-09-26, a 26th-pass audit, fixing a real, confirmed bug found via a
project-wide review, confirmed against Dispatcharr's own real current
upstream source, not itself independently reproduced): bypasses only the
ordinary channels-staleness check, not the failure backoff, so a caller
can force a channel refresh attempt without risking hammering a server
that's genuinely failing. `EnsureEpgLoaded()` now calls
`EnsureChannelsLoaded(/*forceStale=*/true)` immediately before its own
XMLTV fetch -- this addon's own channel and EPG refreshes run on
completely independent timers (`channel_refresh_hours`, default 12h, vs.
`epg_refresh_hours`, default 4h), so at these defaults a server-side
channel renumbering (Dispatcharr's own "compact numbering" scheme) is
far more likely to have its very next XMLTV refresh land *before* the
next channel refresh, not after -- the exact opposite ordering
`HaveChannelNumbersChanged()`'s own detection (`ChannelRenumbering.h`)
can't help with, since that only fires when the *channel* side notices a
renumbering first. Without this, the new XMLTV (already keyed by
Dispatcharr's own new channel numbers) got parsed and committed while
`m_channels` still held the old ones, silently pairing each renumbered
channel with its former neighbor's guide for however long the channel
side stayed stale (routinely most of a 12h window) -- a failed forced
fetch here doesn't block the XMLTV fetch itself, and channels now
effectively refresh at least as often as the EPG does as a deliberate
side effect. `EnsureChannelsLoaded()`'s own renumbering-detected branch
also now clears `m_epgByChannelNumber` outright, not just its own
loaded-at timestamp, so a subsequent forced re-fetch that's itself
delayed or fails leaves a renumbered channel showing no guide rather
than continuing to serve the wrong one (confirmed against Kodi's own
real source that its EPG update merges entries and keeps a channel's
existing tags when this addon returns none for it, rather than blanking
the display).

`ChooseInProgressRefreshInterval()` (added 2026-11-25, from the 2026-11-22 refactoring sweep's "In-progress recording
playback re-fetches the lookup and the whole playlist up to twice a second") picks the interval
`ShouldThrottleRefresh()` gets for an in-progress recording's unforced refreshes: 5 s for a reader more than 30 s of
content behind the known tail, 500 ms otherwise, and 500 ms for 3 s after a seek or a segment 404 and while the last
refresh left segments unmerged. The tests pin both sides of the threshold, the prompt window's edge, the unmerged and
nothing-known cases, a day-long recording whose bytes-times-milliseconds overflows 64 bits, and the margins between the
constants (the prompt window outlasting the short interval, the near-tail band several far intervals wide). The two
exceptions that matter on the untested side are pinned by the glue harness, each confirmed by reverting it:
`ip_far_poll` (a deleted recording far behind ended with "can't be read" after 3 s without the 404 window) and
`ip_cascade` (half a 400-segment backlog still unmerged at its 3 s deadline without the unmerged case; it merges in
about 1 s). `docs/RECORDINGS.md`'s "Fetch efficiency" section has the reasoning.

`Staleness` also gained `HasNeverLoadedSuccessfully()` (added 2026-09-27,
a 40th-pass audit, fixing a real, confirmed bug found via a project-wide
review, confirmed against Kodi's own real current SDK source, not itself
independently reproduced): whether a cache has never successfully loaded
even once, distinct from `IsStaleSince()`'s own "merely stale" check --
`PVRDispatcharr::GetChannels()`/`GetChannelsAmount()`/`GetChannelGroups()`/
`GetChannelGroupsAmount()`/`GetChannelGroupMembers()` all called
`EnsureChannelsLoaded()` and unconditionally returned `PVR_ERROR_NO_ERROR`
regardless of whether it actually succeeded, even on an addon instance
where the underlying Dispatcharr fetch has *never* once succeeded (so
`m_channels`/`m_groups` are still at their initial empty state, not
merely stale). Confirmed against Kodi's own real source that this is a
real data-loss bug, not just a wrong error code: `CPVRClients::ForClients()`
(`addons/PVRClients.cpp`) only adds a client to its own `failedClients`
list when a per-client call returns something other than
`PVR_ERROR_NO_ERROR`/`PVR_ERROR_NOT_IMPLEMENTED`, and
`CPVRChannelGroup::HasValidDataForClient()` (`PVRChannelGroup.cpp`) treats
a client NOT in that list as having reported valid (if empty) data --
safe to delete any channel or group member missing from what it just
returned. Since this addon never returned anything but
`PVR_ERROR_NO_ERROR` from these five callbacks, Kodi read an empty
channel/group list, on an instance that had never loaded anything, as
authoritative and deleted every channel, channel-group membership, and
associated EPG entry from its own database rather than merely leaving
the stale-but-present ones in place until the next successful refresh.
Fixed by returning `PVR_ERROR_SERVER_ERROR` from each of the five
callbacks instead, gated on a new, groups-specific `m_groupsLoadedAt`
timestamp (`PVRDispatcharr.h`) for the three group-related callbacks and
the existing `m_channelsLoadedAt` for the two channel-related ones --
kept deliberately separate rather than reusing one flag for both, since
groups are best-effort in `EnsureChannelsLoaded()` (a channels-only
success still advances `m_channelsLoadedAt` on a cycle where the groups
fetch itself fails, especially the very first one, when there's no
previously-known-good groups list to fall back to either) and checking
`m_channelsLoadedAt` alone for the groups callbacks would miss exactly
that case. `GetChannelGroupMembers()` checks only `m_groupsLoadedAt`,
not both: `EnsureChannelsLoaded()` never even attempts the groups fetch
unless the channels fetch already succeeded that cycle, so
`m_groupsLoadedAt` advancing already implies channels loaded too.
The same pass also independently re-verified (not just assumed
equivalent from the channels case) and fixed the identical bug in
`GetTimersAmount()`/`GetTimers()`, gated on `m_recordingsCachedAt`/
`m_timerRulesCachedAt` (both already used the same zero-`time_point`
"never loaded" sentinel, `EnsureRecordingsLoaded()`/
`EnsureTimerRulesLoaded()`'s own comments) -- confirmed against Kodi's
own real current SDK source that `CPVRTimers::UpdateEntries()`
(`PVRTimers.cpp`) deletes a client-owned timer missing from a just-
returned list via the exact same `failedClients`-membership check as
`CPVRChannelGroup::HasValidDataForClient()`, so every real series rule,
recurring rule, and pending one-time recording could vanish from Kodi's
own Timers list, not just its EPG-linked display. Deliberately did NOT
extend the same fix to `GetRecordingsAmount()`/`GetRecordings()` --
confirmed against Kodi's own real current SDK source that it would have
no effect there even if added: `CPVRRecordings::UpdateFromClients()`
(`PVRRecordings.cpp`) makes two back-to-back `ForClients()` calls into
this addon (`GetRecordings(false, ...)` then `GetRecordings(true, ...)`,
the `deleted` branch), sharing one `failedClients` vector that
`ForClients()` itself unconditionally clears on entry to each call, so
the second call always wins regardless of what either returns -- unlike
`CPVRTimers::Update()`, which also makes two such calls
(`UpdateTimerTypes()` then `GetTimers()`) but where the *last* one is
what survives, and this addon's own `GetTimers()` is that last call --
the reason the fix helps there but not for `GetRecordings()`.
**Correction (2026-09-27, a 50th-pass audit): the reasoning above for
*why* the second call wins was itself wrong, found via a project-wide
review, confirmed against Kodi's own real current SDK source, not
itself independently reproduced.** This entry originally said the
`deleted` branch "always returns `PVR_ERROR_NO_ERROR` unconditionally",
implying that return value is what lets the second call wipe out a real
failure the first recorded. That branch's own return value is
irrelevant, because it never runs at all:
`CPVRClient::GetRecordingsAmount()`/`GetRecordings()` (`PVRClient.cpp`)
gate the `deleted=true` call on
`m_clientCapabilities.SupportsRecordingsUndelete()` -- never declared
true anywhere in this addon -- via `DoAddonCall()`'s own
`bIsImplemented` parameter, which short-circuits to
`PVR_ERROR_NOT_IMPLEMENTED` *before* ever calling into this addon's own
function for that call. `ForClients()` also explicitly excludes
`PVR_ERROR_NOT_IMPLEMENTED` from counting as a failure at all
(`currentError != PVR_ERROR_NO_ERROR && currentError !=
PVR_ERROR_NOT_IMPLEMENTED`) -- so even setting aside that this addon's
own `deleted`-branch code is unreachable, returning anything else from
it wouldn't change what counts as a failure either. The conclusion
(no effect from adding the guard here) still holds, just for the
simpler, more fundamental reason already given above (the
unconditional `clear()` on entry to each `ForClients()` call). See each
function's own comment (`PVRDispatcharr.cpp`) for the full account.
That same `GetTimersAmount()`/`GetTimers()` fix introduced its own real,
confirmed regression, caught and corrected one pass later (a 41st-pass
audit, 2026-09-27, confirmed against Dispatcharr's own real current
upstream source): both functions gated on a single, shared
`m_timerRulesCachedAt` ever having advanced, but that one timestamp only
ever advanced when *both* the series-rules fetch and the recurring-rules
fetch succeeded in the same cycle (`EnsureTimerRulesLoaded()`'s own
long-standing "don't cache a partial result" design) -- and the two are
gated by different Dispatcharr-side permission classes:
`SeriesRulesAPIView.get_permissions()`'s GET only needs `IsDVRViewer`
(view or manage), but `RecurringRecordingRuleViewSet.get_permissions()`
needs `IsAdminOrDVRManager` for every method, including GET. A Standard
account with no `custom_properties.dvr_access` set at all defaults to
`"view"` (`apps/channels/dvr_access.py`'s own `get_dvr_access()`
docstring: "Absent or unrecognized: view (opt-out via explicit none)"),
so such an account's `GetRecurringRules()` call gets a permanent 403,
never a transient failure that might eventually clear. Before the
pass-40 fix this was harmless (recurring rules just stayed an empty
list forever, series rules/one-time recordings still displayed fine),
but the pass-40 fix's own never-loaded guard made this account's
*entire* Timers list -- one-time recordings and series rules included --
return `PVR_ERROR_SERVER_ERROR` forever instead. Fixed by splitting
`m_timerRulesCachedAt` into two independent timestamps,
`m_seriesRulesCachedAt`/`m_recurringRulesCachedAt` (`PVRDispatcharr.h`; the recurring one, written but never
read, was removed on 2026-11-22),
each committed independently based on its own fetch's own success --
`GetTimersAmount()`/`GetTimers()` now gate only on
`m_seriesRulesCachedAt` (recurring rules stay best-effort, exactly as
before pass 40), matching the same channels-vs-groups split
`m_groupsLoadedAt` already established one pass earlier. (The
recurring-rules timestamp, written but never read, was removed on
2026-11-22.)
`GetEPGForChannel()` also gained the same `HasNeverLoadedSuccessfully()`
guard (added 2026-09-27, a 43rd-pass audit, fixing a real, confirmed
bug found via a project-wide review, confirmed against Kodi's own real
current SDK source, not itself independently reproduced): it used to
return `PVR_ERROR_NO_ERROR` with zero tags whenever channels or EPG had
never successfully loaded even once, telling Kodi's own
`CPVREpg::Update()` (`Epg.cpp`) this was a genuinely completed, empty
scan rather than a transient startup gap -- `UpdateFromScraper()`'s own
`client->GetEPGForChannel(...) == PVR_ERROR_NO_ERROR` check short-
circuits `Update()`'s own `UpdateEntries()` call (which sets/persists
`m_lastScanTime`) only on an *error* return, so a success-with-nothing
result made Kodi wait its full advanced-settings
`m_iEpgUpdateEmptyTagsInterval` (2 hours by default) before asking
again for that channel, rather than the much shorter
`m_iEpgUpdateCheckInterval` (5 minutes) an error return actually
triggers. `CPVREpg::IsValid()` never looks at scan success/failure (only
the channel's own client id), so returning an error here doesn't risk
the EPG table itself being torn down. Deliberately checked before the
per-channel/per-EPG-entry lookups, not folded into their own existing
`!ch`/cache-miss "nothing to report" cases -- a genuinely unknown
channel, or a real channel with no guide data once channels/EPG have
actually loaded at least once, should stay a plain empty success, not
force Kodi to retry every 5 minutes forever for a channel that will
never have guide data regardless.

`Staleness` also gained `ShouldUseShortChannelEpgRefreshWait()` (added
2026-09-27, a 43rd-pass audit, fixing a real, confirmed gap found via a
project-wide review, not itself independently reproduced):
`PVRDispatcharr::StartChannelEpgRefreshThread()`'s own background loop
used one fixed sleep interval (`kChannelEpgRefreshCheckMinutes`, 10
minutes) between attempts regardless of whether channels/EPG had ever
successfully loaded, so a first-ever load failure right at addon
startup (Dispatcharr not yet reachable -- a slower-booting server than
the Kodi device itself, or a VPN/network path that comes up after Kodi
does) left the *next* attempt a full 10 minutes away, even though
`ShouldFetchChannels()`'s own 1-minute failure-retry gate
(`kChannelEpgFailureRetryMinutes`) would otherwise have allowed a retry
much sooner -- true whenever channels or EPG have never successfully
loaded even once, in which case the loop now sleeps for
`kChannelEpgFailureRetryMinutes` instead. Combined with the
`GetEPGForChannel()` fix above (Kodi's own per-channel EPG retry
cadence also recovers much sooner once it can no longer mistake a
startup gap for a completed scan), this closes most of a real,
confirmed startup-unplayable window: previously, a device that boots
before its Dispatcharr server (or whose network path comes up after
Kodi does) could leave every channel showing but unplayable for up to
the full 10-minute (or, without the `GetEPGForChannel()` fix, up to
2-hour) window even after Dispatcharr became reachable again.
This same fix reopened a real regression risk in `kForceChannelRefreshMinAgeMinutes`'s
own throttle (`PVRDispatcharr.h`, caught and corrected a pass later, a
45th-pass audit, 2026-09-27, not itself independently reproduced): that
constant's original 2-minute margin was chosen specifically to absorb a
background-thread loop that only iterated once every 10 minutes at the
time -- once this fix shrank that loop's own wait to 1 minute for as
long as channels/EPG have *never* successfully loaded (not just briefly
at startup, but indefinitely for a fetch that's been failing since its
very first attempt, e.g. a Network Access 403 present from initial
install), a 2-minute margin no longer absorbed the loop's new cadence at
all -- `EnsureEpgLoaded()`'s own forced channel+groups refetch (and both
`Trigger*Update()` calls) fired again roughly every 2-3 minutes,
indefinitely, amplified further by `GetEPGForChannel()`'s own
now-every-5-minutes-per-channel retry (up from every 2 hours) each also
calling `EnsureEpgLoaded()`. Raised to 10 minutes, restoring the same
amplification rate a persistent failure had before this fix shipped --
see `kForceChannelRefreshMinAgeMinutes`'s own comment for the full
account, and `docs/OPEN_ITEMS.md`'s already-logged "no backoff on a
persistent EPG failure" entry, which this interacts with but does not
fully resolve.
The never-loaded and startup-recovery fixes above (`HasNeverLoadedSuccessfully()`, the
`PVR_ERROR_SERVER_ERROR` returns, `ShouldUseShortChannelEpgRefreshWait()`) were
**confirmed live 2026-09-30**, previously source-only: with Dispatcharr unreachable at
Kodi startup (the addon pointed at a dead port), Kodi kept all of its channels and groups
and the guide data -- its TV database on disk had identical row counts afterward -- and
the addon retried on a steady 1-minute cadence with no escalation; once a forwarder made
the server reachable it recovered in 64 seconds and everything (channels, groups, timers,
recordings, guide) came back. Timers and recordings read empty during the outage, which is
expected: Kodi does not persist them across a restart, it re-fetches them from the addon.

`Staleness` also gained `ShouldCountTowardEpgFailureBackoff()` and
`ComputeEpgFailureRetryInterval()` (added 2026-09-30, fixing a real gap -- see
`docs/OPEN_ITEMS.md`'s entry on the `/output/epg` retry): a *durable* guide-fetch
rejection (any 4xx but 408, chiefly the Network Access 403, which Dispatcharr logs as
an `epg_blocked` system event every time) doubles the retry interval from one minute
to a 30-minute cap, while an outage (no response, 5xx, 408) stays on the flat
one-minute retry -- the same durable-versus-transient split
`ShouldCountTowardLoginBackoff()` makes for `Login()`. `EnsureEpgLoaded()` and
`EnsureChannelsLoaded()` also serialize their fetch-and-commit on a mutex each, so two
callers that both see a stale cache (at startup, the background thread and Kodi's EPG
thread) fetch once; that part is threading, not pure logic, and was confirmed live (one
`/output/epg` request at startup) rather than unit-tested. Confirmed live too: a 403 from
a proxy produced attempts at 0, 60, 180, 420 and 907 seconds.

`Staleness` also gained `MarkStaleForWake()` (added 2026-09-30, fixing a real
mechanism that could not be reproduced, since suspend could not be tested): every
staleness check runs on `steady_clock`, which does not advance during suspend,
so `OnSystemWake()` now ages the channel and guide loaded-at timestamps to
just-stale (never to the zero "never loaded" sentinel, which would make
`GetChannels()` and friends report an error on a cache holding real data) and
`DispatcharrClient::InvalidateAccessToken()` drops the cached token's
freshness hint.

`Staleness` gained `IsFetchStillCurrent()`: per-cache generation counters (bumped by the invalidation triggers and a channel renumbering)
stop a fetch that was already running from committing its pre-change result as fresh (unit-tested helper; not exercised live).

`Staleness` also gained `kGuideRefetchAfterRenumber`, `IsGuideRefetchPending()` and `IsGuideRefetchDue()` (added 2026-10-02, fixing a gap confirmed live -- see `docs/EPG.md`): a detected channel renumbering schedules one more guide fetch 330 s later, past Dispatcharr's 300 s guide cache that a manual renumber does not invalidate (a fetch 70 s after one still listed the old number; the follow-up listed the new one). The scheduling and clearing live in `PVRDispatcharr` (`m_epgRefetchDueAt`) and were confirmed live, not unit-tested.

2026-11-29: `ChooseInProgressRefreshInterval()`'s boundary itself, with one byte per millisecond so the content ahead is
exactly 30,000 ms: that backs off, a millisecond less keeps the short interval (`<=` fails it; the 2026-11-28 bug sweep).

### `StreamPropertyUtil`

`StreamPropertyUtil` is `BuildLiveChannelStreamProperties()` (the pure
field-mapping core of `GetChannelStreamProperties()`'s own live-channel
stream-property decision) and, added 2026-09-26 (a 24th-pass audit),
`BuildCatchupStreamProperties()`: the same pattern applied to
`GetEPGTagStreamProperties()`'s own catch-up branch -- always a plain
streamurl+isrealtimestream=false+mimetype, plus (only when
`enable_catchup_ffmpegdirect_seek` is on) `inputstream.ffmpegdirect`
with its own `is_realtime_stream=false`. Extracted specifically to lock
in this exact property set with tests: this branch has the richest
tried-and-reverted history in `PVRDispatcharr.cpp` (setting
`inputstream.ffmpegdirect.stream_mode`, forcing `open_mode=ffmpeg`, and
`PVR_STREAM_PROPERTY_EPGPLAYBACKASLIVE` were each tried and reverted
after live testing showed each made catch-up seeking measurably worse,
not better -- see `GetEPGTagStreamProperties()`'s own comment for the
full account), so a test pinning down exactly what this returns (and,
just as importantly, what it deliberately never sets) guards against a
future change silently reintroducing one of those dead ends.

2026-10-24: `BuildLiveStreamUrl()`, the live proxy URL `GetLiveStreamUrl()` returns, joined it. Its test pins
`?output_format=mpegts` ahead of Kodi's `|Connection=close`: without it Dispatcharr's Default Output Format (HLS since
0.33.0, or fMP4) decides what Kodi receives (`docs/CLOSED_ITEMS.md`, "Pin the live proxy's output format to MPEG-TS").
`tests/test_stream_warm_up.cpp` checks the warm-up strips only the Kodi option and so asks for the same format, and the
glue harness's `warm_up` scenario checks the URL handed to Kodi. The plugin's `_proxy_url()` tests pin the same query
for the buffer's own connection.

2026-12-22: `WithCertificateOption()`, Kodi's `verifypeer=false` for the URLs it fetches itself. Pinned: nothing is added
with verification on, over plain HTTP, or for another host, port or scheme, and an option already there is followed by
`&`, not a second `|`. The glue harness's `tls_urls` runs the addon against the fake over self-signed HTTPS and checks
the live, catch-up, logo, guide icon and poster URLs it hands over; that Kodi honours the option is a live check.

### `StreamSeek`

`StreamSeek` is `ResolveSeekPosition()`, the `SEEK_SET`/`SEEK_CUR`/
`SEEK_END` switch and negative-result validation duplicated identically
across `SeekRecordingStream()`, `SeekInProgressRecordingStream()`, and
`SeekLiveTimeshiftStream()` -- unified into one function each of the
three now calls, taking the stream's own current position and a
reference length (the recording's own length, or `nullptr`-equivalent
`-1` when not yet known, for the `SEEK_END`-with-unknown-length guard)
as plain parameters.

### `StreamWarmUp`

2026-10-15 (`Piers` branch): Off and Local mode start the channel before Kodi 22 plays it. `StreamWarmUp.h` (`tests/test_stream_warm_up.cpp`: which modes are warmed, the URL without Kodi's `|options`, the budget (four times the short request bound, 20 s to 60 s), when to keep trying (503, 502, 504, a plain 500 and a transport failure) and when to give up (404, 401, 403, a 200 with no body, the spent budget), and the hold time (`kWarmHoldMs`, 10 to 30 s, stopped at once by a stop request)) holds the decisions; `DispatcharrClient::StartLiveStreamWarmUp()` is the thread and the curl transfer. The wiring is the glue harness's `pvr_harness warm_up`: the fake serves `/proxy/ts/stream/<uuid>` (HEAD 405 until 2026-12-01, then HEAD 200 as Dispatcharr 0.34.1 answers it, a slow first request, 503s, a stream that runs until the client leaves, and `proxy_open_now` in `/__stats`), and the scenario checks through the C function table that the call returns within 300 ms while the channel takes 1.5 s to start (it runs on Kodi's main thread: a version that waited froze the interface for 2.7 to 6.2 s per cold open, measured live), that the connection attaches and stays attached, that a second call replaces it, that a 404 is asked once and leaves nothing attached, that 503s and a 500 are retried a second apart and the warm-up attaches once the proxy lets it, that server-side mode makes no request, and that destroying the client releases the connection. With the warm-up disabled six checks fail, and with the hold time at zero the stays-attached check fails; run under ThreadSanitizer by hand without a report. What no test reaches is Dispatcharr's own proxy and Kodi 22's probing, which are the live results in `docs/CLOSED_ITEMS.md` ("Kodi 22: the first attempt to play a channel nobody is watching failed in Off mode (HTTP 503)").

From the 2026-12-18 test-effectiveness sweep: `DecideWarmStreamStep()` lost its `gotData` parameter and `kReady` answer. The only caller
passed a literal `false` (a request that brought data has attached the hold and returned before asking), so the branch
could not be reached and its test pinned nothing the addon did; the case for a 200 that ended with no data giving up
stays. No behaviour change.

### `TimerIdentity`

`TimerIdentity` is `ComputeSeriesRuleClientIndex()`, the hash-based
`(title, tvgId)` identity scheme `PVRDispatcharr::GetTimers()` uses to
give a series rule -- which has no real numeric id in Dispatcharr's own
API -- a stable Kodi `ClientIndex`, masked into the lower 30 bits so the
high "series rule" flag bit is never disturbed.

`TimerIdentity` also gained `DecodeTimerClientIndex()` (the
series-rule/recurring-rule/plain-recording classification and id
decoding `UpdateTimer()`/`DeleteTimer()` each independently re-derived
from a timer's `ClientIndex`) and `ComputeRecordingExtendMinutes()`
(`UpdateTimer()`'s own "extend an already-recording timer" delta-to-
whole-minutes conversion, ceiling rather than flooring, and
non-positive-delta rejection). It also holds `ShouldRenameOnTimerEdit()`,
guarding both of `UpdateTimer()`'s one-time-recording branches against
Kodi's own stale cached copy of a timer's synthesized "Recording <id>"
placeholder title being mistaken for a real rename and sent back,
permanently overwriting a real, since-enriched title -- and (added
2026-09-26, fixing a real gap found via a project-wide review: the
recurring-rule branch never got the equivalent guard when the one above
was added) `ResolveRecurringRuleNameForUpdate()`, the recurring-rule
counterpart -- since `UpdateRecurringRule()`'s own single PATCH has no
separate "don't touch name" option the way a one-time recording's
`RenameRecording()` call does, this resolves the actual value to send
instead of deciding whether to skip a separate action.

`TimerIdentity` also holds `ResolveSeriesRuleMatchTitle()` (added
2026-09-26, fixing a real bug found via a project-wide review: Kodi's
own timer-settings dialog treats "Search guide for"
(`GetEPGSearchString()`) as the actual EPG-title match pattern for a
series timer and "Name" (`GetTitle()`) as a separate, purely cosmetic
label -- confirmed against Kodi's own source -- but
`AddTimer()`/`UpdateTimer()` sent `GetTitle()` to `CreateSeriesRule()`
as the match pattern and never read `GetEPGSearchString()` at all,
silently dropping any edit to "Search guide for" and letting an edit to
the cosmetic "Name" field change the match rule instead). Falls back to
`title` only when `epgSearchString` is empty, matching Kodi's own
dialog convention for a brand-new timer. `DeleteTimer()`'s own rare
cache-miss fallback (`PVRDispatcharr.cpp`) now calls this too (added
2026-09-26, a 19th-pass audit, fixing a real gap found via a
project-wide review: it previously took `timer.GetTitle()` directly) --
a series rule whose match pattern differs from its displayed name
silently failed to delete on that fallback path otherwise, the same
failure mode `ResolveSeriesRuleTvgId()` (`docs/RECORDINGS.md`) already
exists to avoid on the tvg_id half of that same title+tvg_id delete
identity.

`ComputeSeriesRuleClientIndex()` gained an `epgSourceId` parameter
(added 2026-09-29, fixing a real, confirmed bug found live and fixed
the same day -- see `docs/OPEN_ITEMS.md`): Dispatcharr's own series-rule
upsert matches by `(title, tvg_id, epg_source_id)`, not just the first
two, so two genuinely distinct rules pinned to different EPG sources
used to collide onto the identical `ClientIndex` here. Normalizes any
non-positive value to a single canonical "unpinned" before hashing,
matching Dispatcharr's own `parse_optional_epg_source_id()` treating
anything `<= 0` the same way. `FindSeriesRuleIndexByClientIndex()`'s own
duck-typed `RuleT` now needs an `epgSourceId` member too, alongside the
`title`/`tvgId` it already required.

`TimerIdentity` also gained `ShouldReplaceSeriesRuleOnEdit()`: a series-rule edit that changes title or `tvg_id` creates the new rule first and deletes the old only after
that succeeds (source-only changes are excluded on purpose, see its comment).

`TimerIdentity` also holds `ShouldPersistTypedTimerTitle()` (added 2026-10-13, see `docs/CLOSED_ITEMS.md`, "Keep a title
the user typed for a manual timer"): true for a manual timer (no guide entry) whose title is not the channel's name,
which is when `AddTimer()` writes the title with `RenameRecording()` right after the create. Six cases: a typed name,
the channel's own name (what Kodi's dialog sends for an empty or "New Timer" name, and instant recordings), a guide timer,
an empty or blank name, an unknown channel name, and a whole-name case-sensitive comparison. The `functional` glue scenario
adds a manual timer with a typed name and one carrying the channel's name and checks the fake server's stored recordings:
only the typed one is renamed (mutation-verified: with the call disabled the scenario fails twice). Its instant recording
now carries the channel's name, as Kodi's does.

2026-10-13: `IsSeriesRuleSafeToDeleteFromKodi()` (`TimerIdentity.h`, `tests/test_timer_identity.cpp`): only an empty series-rule title is refused (Dispatcharr's delete of one purges every upcoming recording on the rule's tvg_id; a whitespace-only title is truthy to the server and filters to nothing), and the three-case pairing with `ShouldReplaceSeriesRuleOnEdit()` (an edit that re-keys an empty-title rule is refused, one that keeps its identity is not). The wiring is the glue harness's `functional` scenario: a channel-less description-only rule seeded into the fake (`seed_empty_title_rule`), read back as a timer; a re-keying `UpdateTimer()` and a `DeleteTimer()` must be refused and send neither a DELETE nor a POST, the rule must remain, an identity-keeping edit must be posted, and a titled rule must still delete. With the predicate always answering "safe", two unit cases and five glue checks fail. What no test reaches is the server's purge itself (confirmed live on disposable data, and Kodi's own handling of the refusal, seen live: `PVR.DeleteTimer` failed with the rule and a recording on its tvg_id both surviving).

2026-11-12: `IsEncodableTimerId()` (`TimerIdentity.h`, `tests/test_timer_identity.cpp`): a recording's or recurring
rule's id becomes a ClientIndex only between 1 and 0x1FFFFFFF, below the recurring-rule bit; outside it the index
decoded as another kind of timer (a recording 0x20000005 as recurring rule 5, whose delete removes the rule and its
future recordings; `docs/CLOSED_ITEMS.md`, "A recording or recurring-rule id outside 1 to 0x1FFFFFFF..."). The tests
pin both ends, 0, negatives and bits 29 and 30, and the round trip through `DecodeTimerClientIndex()` for both kinds.
`GetTimers()` and `GetTimersAmount()` leave such a timer out alike. The wiring is the glue harness's `timer_id_range`
(in CI): a huge one-off recording and a huge recurring rule seeded beside an ordinary rule 5; with the range check
disabled it fails four ways, the first a one-off timer with ClientIndex 0x20000005, rule 5's own index.

2026-11-12: `HasUnpinnedSiblingSeriesRule()` and `SeriesRuleDeleteTakesSibling()` (`TimerIdentity.h`,
`tests/test_timer_identity.cpp`): Dispatcharr's delete scoped to a source also matches the unpinned rule with the same
title and `tvg_id` (confirmed live; `docs/CLOSED_ITEMS.md`, "Deleting a pinned series rule also deletes an unpinned one
beside it"), the mirror of `HasPinnedSiblingSeriesRule()`. The tests pin both directions, two sources that leave each
other alone, and a lone rule. The wiring is the glue harness's `functional`, which seeds the pair: on the code before
the fix it fails five ways (the pinned delete accepted, its DELETE sent, both rules gone, and the same after a re-key).

2026-11-16: `FindSeriesRuleIndexByClientIndex()` answers `kAmbiguousSeriesRuleIndex` when two rules with different
identities share a ClientIndex (`docs/CLOSED_ITEMS.md`, "Two series rules can share one Kodi ClientIndex"); before, the
first match won, so an edit or delete of the second acted on the first. The unit test searches "Show <n>" titles for a
colliding pair at runtime (the pair depends on the standard library's `std::hash` and the pointer width), checks both
orders and that an unrelated rule is still found, and fails on the old code; the old "first match on a collision" case
became "one rule listed twice", which is still the first. The wiring is the glue harness's `functional`, which seeds
the pair it finds into the fake (`seed_colliding_rules`): an edit and a delete of the second rule must be refused with
no POST or DELETE sent, and both rules must remain.

2026-12-01: `DecideSeriesRuleDelete()` and `PlanSeriesRuleEdit()` (`TimerIdentity.h`, `tests/test_timer_identity.cpp`):
`DeleteSeriesTimer()`'s and `UpdateSeriesTimer()`'s decision ladders, moved out of `PVRDispatcharr.cpp` unchanged
(`docs/CLOSED_ITEMS.md`, "PVRDispatcharr: the per-kind timer methods keep an early-return shape most cannot use"). Two
tables pin the order of the refusals (ambiguous index, not in the cache, no title, a sibling the delete would take) and
an edit's outcome (ambiguous, a re-key of a rule with no title, or a save that does or does not replace the old rule,
an unsourced rule given a source and a rule found by channel alone among them). Mutation-checked: testing "no title"
after "sibling" fails the first; dropping the `foundOldRule` guard, or checking the ambiguous index after the re-key
refusal, fails the second. The glue harness's `functional` scenario checks the wiring by return codes and the fake's
effects (no POST or DELETE sent, the rules left); that each refusal's log line, notification and error text moved over
unchanged was checked by reading the diff, not by any test.

From the 2026-12-18 test-effectiveness sweep: `ShouldReplaceSeriesRuleOnEdit()` treats EPG source 1 as pinned and
`ComputeRecordingExtendMinutes()` turns an hour into 60 minutes (`tests/test_timer_identity.cpp`); they fail with the
source check at `> 1` and the division by 59. Checked by mutation.

### `TimerRequestBuilder`

`TimerRequestBuilder` is the pure request-body/query-string assembly for
the timer-CRUD HTTP calls in `DispatcharrClient.cpp` (added 2026-09-26, a
32nd-pass audit, pure refactor extracted from each call's own inline
JSON literal, no behavior change): `BuildSeriesRuleRequestBody()`
(`CreateSeriesRule()`'s own POST/upsert body -- omits `channel_id`/
`tvg_id` when not applicable, the 18th-pass 400 fix), `BuildRecurringRuleUpdateBody()`
(`UpdateRecurringRule()`'s own PATCH body -- includes `end_date` only when
the edit's patch carries one, i.e. adoption and the rolling-window end date
an open-ended rule must be given (`RecurringRuleEdit.h`); an ordinary edit
omits it, which `RecurringRecordingRuleSerializer`'s own partial-update
fallback depends on), `BuildOneTimeRecordingPatchBody()`
(`UpdateOneTimeRecording()`'s own PATCH body -- always includes both
`start_time`/`end_time`, confirmed live that omitting either crashes
server-side), and `BuildSeriesRuleDeleteQuery()` (`DeleteSeriesRule()`'s
own query-string suffix, via the already-tested `UrlEncode()`). None of
these had any test coverage before this, despite each one's own
documented, incident-backed invariant -- pulled out specifically so a
future edit can't silently violate one without a test catching it.

`TimerRequestBuilder` also gained `BuildOneTimeRecordingCreateBody()`
(added 2026-09-26, a 39th-pass audit, fixing a real, confirmed,
previously-undocumented dependency found via a project-wide review,
confirmed against Kodi's own real current SDK source, not itself
independently reproduced -- this same finding was actually raised, then
wrongly dismissed as a non-issue, by an earlier, 32nd-pass audit that
stopped reading Kodi's own source one step too early; see this
function's own comment for the corrected account): `CreateOneTimeRecording()`'s
own POST body, mapping a non-positive `start` to `now` before sending
it. Kodi's own instant recording genuinely sends a start time of exactly
0 -- `CPVRTimerInfoTag::CreateFromDate()` (`PVRTimerInfoTag.cpp`) briefly
sets the timer's start to the real current UTC time only to build its
own "Instant recording: ..." display string, then deliberately resets it
back to the raw `0` sentinel immediately afterward before the timer is
ever handed to this addon. This has only ever worked in practice because
`RecordingSerializer.validate()` silently rewrites any past `start_time`
to `now` server-side (confirmed against Dispatcharr's own real current
upstream source) -- an undocumented reliance on that clamp, not
something this addon ever did on purpose.

`BuildOneTimeRecordingCreateBody()` also gained an
`includeEpgProgramWindow` parameter (added 2026-09-29, fixing a real,
confirmed, live-verified bug -- see `docs/OPEN_ITEMS.md`): when true,
adds `custom_properties: {"program": {"start_time", "end_time"}}` --
title/id deliberately omitted so Dispatcharr's own later auto-
enrichment still runs. `RecordingSerializer.validate()` only applies
the instance's own configured pre/post padding when
`custom_properties.get("program")` is a dict -- `CreateOneTimeRecording()`
previously never sent one at all (see its own comment on why, above),
so a recording created by pressing "Record" in Kodi's own EPG guide got
exactly the raw EPG start/end times, no padding, regardless of this
addon's own `recording_pre/post_offset_minutes` settings.
`DispatcharrClient::CreateOneTimeRecording()` gained a matching
`isEpgBased` parameter; `AddTimer()`'s one-time-recording branch
(`PVRDispatcharr.cpp`) passes `timer.GetEPGUid() != PVR_TIMER_NO_EPG_UID`
-- a manual, non-EPG recording is deliberately excluded, since it has no
real programme window to associate with the padding mechanism in the
first place. Confirmed live, twice, not just from source: first, that
this narrower (title/id-free) shape genuinely merges into Dispatcharr's
own later enrichment rather than replacing it (the real risk a full,
title-including `custom_properties` on create is separately documented
to trigger) -- two real recordings, one with this shape and one with
none, both came back fully enriched within seconds of the same async
task. Second, after implementing, that the fix itself works end-to-end
against a real Kodi client and the real lab instance: pressing "Record"
on a real EPG guide entry produced a recording padded by exactly the
instance's own configured `-1`/`+2` minutes, correctly matching a
directly-comparable Dispatcharr-side-created recording's own padding
from the same instance. One real, separate finding surfaced by this
same live re-verification, NOT caused by this fix and not something
this addon's own client code can control: Dispatcharr's own recording
auto-enrichment (`prefetch_recording_artwork`/`run_recording`,
`apps/channels/tasks.py`) queries a channel's raw `epg_data` foreign
key, not its effective/override one (`ChannelOverride.epg_data_id`,
the same per-field override mechanism `ChannelParser.cpp`'s own
`effective_epg_data_id` preference already accounts for on this
addon's own side) -- confirmed live that a channel with an EPG override
configured can have its recordings silently never enrich for a slot
outside the raw source's own coverage, even though this addon's own
guide display (correctly using the effective source) shows real
programme data for that exact slot. See `docs/OPEN_ITEMS.md`'s own
separate entry for the full account -- a Dispatcharr-upstream gap, not
an open item for this addon to act on.

`BuildSeriesRuleRequestBody()` also gained `titleMode`/`description`/
`descriptionMode`/`untaggedIsNew`/`epgSourceId` parameters, and
`BuildSeriesRuleDeleteQuery()` gained `epgSourceId` (both added
2026-09-29, fixing a real, confirmed bug found live and fixed the same
day -- see `docs/OPEN_ITEMS.md`): Dispatcharr's own `SeriesRulesAPIView.post()`
does a full `existing.clear(); existing.update(rule_record)` on match,
and `rule_record` only ever includes these fields when the request
itself sends them -- so every edit from this addon (which never sent
any of them) silently reset a rule's own `title_mode`/`description`/
`description_mode` customized via Dispatcharr's own web UI back to
their plain defaults, confirmed with a real round-trip against a real
test rule. None of these five have any Kodi-side UI of their own, so
`AddTimer()`'s create path passes empty/zero sentinels (nothing cached
yet to echo) while `UpdateTimer()`'s edit path passes the cached
`TimerRule`'s own last-known values -- an edit to an unrelated field no
longer collaterally resets them. `title_mode`/`description_mode` follow
the same "empty omits the key" convention `tvgId` already used;
`description` reuses it too, since an empty description produces the
exact same server-side outcome as omitting it entirely (Dispatcharr's
own default is also `""`). `untaggedIsNew` is only ever sent alongside
`mode=new`, mirroring Dispatcharr's own `if mode == "new" and
untagged_is_new` gating. `epgSourceId` omits `epg_source_id` for any
non-positive value, the same convention `channelId` already uses for
`channel_id` -- separately closing a real data-loss bug in
`BuildSeriesRuleDeleteQuery()`: Dispatcharr's own delete only restricts
by `epg_source_id` when the request supplies one, so omitting it (as
every call used to) matched and removed *every* EPG source's own copy
of a rule sharing `title`+`tvg_id`, not just the pinned copy the user
meant to delete.

`TimerRequestBuilder` also gained `ChannelToSendOnOneTimeEdit()`
and a `channelId` on `BuildOneTimeRecordingPatchBody()` (added 2026-09-30, fixing
a real bug confirmed live -- see `docs/OPEN_ITEMS.md`): Kodi's edit dialog
lets a scheduled one-time recording's channel be changed, and the PATCH used
to drop it silently. A bare `{"channel": ...}` PATCH is a 500 server-side, so
it is sent beside both times; only a real channel that differs from the
recording's own is sent.

`TimerRequestBuilder` gained the programme lookup on 2026-10-13 (`docs/CLOSED_ITEMS.md`, "Recordings made from Kodi miss
their title and description when padding pushes them under Dispatcharr's 80% rule"): `BuildProgramLookupQuery()` (the
channel and a one-second window either side of the start), `ParseProgramLookupResponse()` (a paginated or bare list; a
programme qualifies when it starts when the timer does and has a positive id and a title, one that also ends when the
timer does wins; null fields dropped; anything unusable returns null) and `BuildOneTimeRecordingCreateBody()`'s
`programFields` argument (added next to the window only for an EPG-based recording; null and empty fields left out).
The glue harness's `functional` scenario covers the client side: the fake answers `/api/epg/programs/search/`, the
recording the addon creates carries the looked-up id and title, and with the endpoint answering 404 the timer is still
created.

2026-10-31 (`docs/CLOSED_ITEMS.md`, "ParseProgramLookupResponse() and the timer body copy server subtrees of any
depth"): both copies keep only an integer `id` and string text fields (`IsProgramFieldValue()`). One test feeds a
100,000-deep `description` to `ParseProgramLookupResponse()` and to `BuildOneTimeRecordingCreateBody()`'s
`programFields` on a 1 MiB stack (`tests/small_stack.h`), and checks the wrong-typed fields (a numeric `tvg_id`, a
string `id`, an object `sub_title`) are dropped; the old code crashed the test binary.

2026-10-13: `SeriesRuleTitleModeForSetting()` and the `kSeriesTitleMode*` values (`TimerRequestBuilder.h`, `tests/test_timer_request_builder.cpp`: the three choices, Exact being "" so the key is omitted and the request is unchanged, any value outside the list sending nothing, the values matching the `settings.xml` options, and the body a new rule carries). The glue harness's `functional` scenario creates series rules under each setting value through `OnAddonSettingChanged()` and reads what reached the fake server; with the wiring reverted to an empty mode it fails for Contains and Whole words. The cross-file test `tools/tests/test_settings_ids_sync.py` covers the setting's id and its strings.

From the 2026-12-18 test-effectiveness sweep: the series-rule body, the series-rule delete query and the one-time recording patch
each send an id of 1 (`tests/test_timer_request_builder.cpp`; every case used larger ids): each fails with its `> 0`
changed to `> 1`. Checked by mutation.

### `TimeZoneUtil`

2026-12-22: `DesiredRecurringRuleTimezoneSetting()` also takes the current setting and the server zone it was last synced
against, to tell a zone the user picked from one selected for the server's previous zone; `IsAlwaysUtcZone()` and
`IsRecurringRuleOffsetUnset()` decide the notice for an offset nobody set. The glue harness's `zone_unlisted` runs the
real sync, disables a rule and saves two timers in each of its four cases.

`TimeZoneUtil` also has an alias table and `CanonicalKnownZoneName()` (added
2026-09-30, fixing a real gap confirmed against a real V8 -- see
`docs/RECURRING_RULES.md`): Chromium's `Intl.supportedValuesOf('timeZone')`,
which Dispatcharr's settings page stores verbatim, offers `Asia/Calcutta`,
`Europe/Kiev` and `America/Indianapolis` rather than the table's modern
names, so picking those zones in Chrome left recurring timers on the manual
offset. `ComputeKnownZoneOffsetMinutes()` accepts any alias (those three plus
IANA's `backward` links: `US/*`, `Canada/*`, country-name ids) and
`SyncTimezoneFromDispatcharr()` selects the canonical name in the dropdown.

2026-10-27: `America/Winnipeg` gained `kPermanentDaylightFromNov2026Utc` (tzdata 2026e keeps Manitoba at UTC-5 from
2026-11-01; `docs/CLOSED_ITEMS.md`, "Manitoba stays on UTC-5 from 2026-11-01, but the offset table still falls it
back"), found by `tools/tests/test_timezone_table_vs_zoneinfo.py` failing on a 2026e machine. Winnipeg and its aliases
`Canada/Central` and `America/Rainy_River` joined the permanent-daylight transition vectors and the legacy
`applyZoneRuleChanges=false` case, `test_server_offset_cross_check.cpp` runs `JudgeServerOffset()` against the real
Winnipeg table (a pre-2026e server reads as legacy zone data, not as a constant difference), and the pytest leaves out
just Winnipeg and its aliases on a 2026c/2026d database (recognised by Winnipeg's January 2027 offset, checked against
PyPI's `tzdata` 2026.4) instead of failing there. With the table row reverted, three Catch2 cases and three pytest
checks fail.

2026-11-29: `America/New_York` at its 2040 transitions, a second either side of each plus mid-winter and mid-summer,
the first case past 2037 to reach `NthWeekdayOfMonth()` (skipped on a 32-bit `time_t`; a wrong year after 2037 fails
it; the 2026-11-28 bug sweep).

From the 2026-12-18 test-effectiveness sweep: Europe/Paris's 2040 transitions (25 March and 28 October, 01:00 UTC; the instants from Python's
`zoneinfo`) (`tests/test_timezone_util.cpp`, skipped with a 32-bit `time_t`): with `LastWeekdayOfMonth()` clamping the
year to 2037 it fails; the US helper's case from the 2026-11-28 bug sweep
was the only one past 2037. Checked by mutation.

### `UnprobeableSegment`

`UnprobeableSegment` is `ShouldProbeOnlyLeadingSegment()`, `UpdateUnprobeableSegmentTracker()` and
`CountMergeableSegments()` (added 2026-10-01, fixing a real bug reproduced live -- see `docs/OPEN_ITEMS.md`'s entry and
`docs/RECORDINGS.md`'s "Two live checks of the in-progress read path"): what `RefreshInProgressRecordingManifest()` does about a playlist
entry it cannot size. One such segment used to stop playback there for good, flood the server (~14 HEADs a second, the whole unmerged tail
re-probed every refresh and the sizes thrown away), run a blocking read's full 200-255 s catch-up budget, and hold the finished recording
open indefinitely, since every probe refreshes Dispatcharr's viewer key. Now a leading segment that failed last refresh is probed alone, and after five
failed refreshes spanning 30 s it is merged as a zero-byte placeholder (offsets stay exact; a few seconds of picture are lost) with one logged
warning. Reproduced by rewriting the playlist's absolute segment URLs through an HTTP-aware proxy (they bypass a plain forwarder), re-verified
against the same fault: 47 probes of the one segment in 30 s, playback to the real end, the recording finalized. `LiveEdgeMargin` also gained
`ClampSeekToTail()` (same day, the other open item from those checks): a seek past the tail target lands on it, or on the current position when the reader
is already past it, so a forward seek at the tail never moves backward (live: 262,144 to 1,310,720 bytes back before, 0 in ten of ten after).

2026-11-23: `ShouldProbeNextBatch()` and `ProbedPrefixLength()` (the 2026-11-21 sweep's MEDIUM, `docs/CLOSED_ITEMS.md`'s "A cold open of an
in-progress recording can block for many minutes while segment probes hang"): the probe fan-out starts no batch after one with a failed probe or
past the open's budget, and the tracker is armed only within the entries it probed. Tests: both stop conditions and no deadline; the prefix with
cache-sized leading entries, nothing run and the leading-alone refresh; a fan-out stopped by its deadline arms nothing (reading its unprobed
entries as failures would bring back the fifteenth sweep's one-segment-per-refresh cascade) and one stopped by a failure arms the failed entry.
`RunInBoundedBatches()` (`BoundedParallel`) gained the `keepGoing` check before each batch after the first and returns how many indices ran
(`tests/test_bounded_parallel.cpp`: asked once per later batch, never before the first; a stop mid-way runs whole batches only). The glue
harness's `ip_cold_probe_stall hang` and `slow` (CI) and `heads` (by hand) fail on the code before; `slow` also fails on the branch's first
version, whose steady-state refreshes had no probe deadline (a 48 s length call after the open).

2026-11-26: `SegmentsToProbe()` and `CountUnsizedAfterMerge()`, moved out of `RefreshInProgressRecordingManifest()` by
the `DispatcharrClient` structural refactor: the entries among the first `probeCount` that the cache did not size
(with the leading segment alone, a clamp past the end, nothing pending), and the unsized count behind the merged ones,
which includes entries never probed and leaves out a leading segment given up on. The glue harness's in-progress
scenarios pass unchanged.

### `WebSocketClient`

`WebSocketClient` reads now run against absolute deadlines -- one per
`ReceiveTextMessage()` call and one per frame -- so a ping flood or a frame dripped in a byte at a time can no longer keep the realtime thread from returning; `tests/test_web_socket_client.cpp` exercises it against a real local server (the first test coverage of that class), and a live run confirmed the realtime push still works.

2026-10-09: `WebSocketClient` gained a test for a stop during a blocked send (a server that floods pings and never reads fills the
client's pong sends until one blocks; the stop must end it within a slice; skipped on a kernel whose buffers absorb the flood). 2026-10-13: the test failed on CI (the 64-bit and 32-bit jobs of one push) and, reproduced, in about 3% of runs with twelve copies running on eight cores: the jam is real and the stop is honoured within a tenth of a second, but the client has momentarily drained its receive buffer and the loop that sees the stop is its read wait, so the error reads "read abandoned" instead of "send abandoned". The test now accepts either shutdown message and keeps the time bound; with the stop check removed from `SendAll()` it still fails (3 of 3, the client stays blocked until the 60 s deadline), and with the change 180 of 180 loaded runs pass.

From the 2026-12-18 test-effectiveness sweep: five failure paths gained tests against the local server: a peer that closes without a close
frame ends the read at once with "closed by peer", a handshake never answered fails at the connect timeout, a pong send
blocked with no stop request ends at the send deadline (skipped like the stop test when the kernel absorbs the flood), a
continuation with a 64-bit length is refused before it can wrap the running total, and a new text frame inside a
fragmented message is a protocol error. Each fails with, in turn, the zero-byte read check removed, the handshake
deadline sixty times longer, the send deadline removed or a hundred times longer, the per-frame size check removed, and
the fragmentation error ignored. Checked by mutation. Not tested: the TLS options (`CURLOPT_SSL_VERIFYPEER` and
`CURLOPT_SSL_VERIFYHOST` from `verifySsl`); the local server speaks plain TCP, and a TLS one would need a certificate the
client either trusts or is told not to check, which is more harness than the two lines are worth. A mutant there
survives; use_https with and without verification stays a live check.

### `WebSocketFrame`

`WebSocketFrame` is `BuildMaskedControlFrame()`, the RFC 6455
masked-frame byte-layout builder behind `WebSocketClient::SendPong()`/
`SendClose()` -- covers the FIN/opcode/MASK-bit header byte, the
extended 2-byte length prefix for a payload over 125 bytes (defensive;
never actually hit in practice, a pong payload always echoes a
spec-capped-at-125-byte ping), and the mask-key XOR cycling. Takes the
mask key as an explicit parameter rather than generating it internally
(a real caller always does, via `RandomBytes()`, per the spec's own
masking requirement), so the exact byte output is testable against a
known key. The same file also holds the decode counterpart used by
`WebSocketClient::ReceiveTextMessage()`: `ParseFrameHeaderBytes()` (the
FIN/opcode/MASK-bit/7-bit-length-field bit-twiddling from a frame's
first 2 header bytes), `DecodeExtendedPayloadLength16()`/
`DecodeExtendedPayloadLength64()` (the big-endian 126/127 extended-length
sentinels), and until 2026-11-30 an unmask helper for the receive path,
removed with that path's masked-frame branch once `IsValidServerFrame()`
refused every masked frame before it (its three tests went with it). Also holds
`DecideWebSocketDataFrameAction()` (added 2026-09-26, fixing a real bug
found via a project-wide review, not reproduced live): the
accumulate/drop/complete decision for a just-received data frame,
tracking which kind of message (none/text/binary) `ReceiveTextMessage()`
is currently assembling across fragmented (continuation, opcode `0x0`)
frames. Replaced an inline switch that had two bugs -- a dead `if (fin
&& !assembling) continue; continue;` branch, and a non-FIN binary
frame's own continuation frames (which share opcode `0x0` with a text
message's continuations; RFC 6455 doesn't tag which message type a
continuation belongs to) getting silently accumulated and returned as
text once FIN arrived.

`WebSocketFrame` gained `IsValidServerFrame()` (a server never masks; a control frame is <= 125 bytes and unfragmented).

### `WebSocketHandshake` and `Sha1`

`WebSocketHandshake` is `IsWebSocketHandshakeAccepted()`, the plain
HTTP-101-response-header check `WebSocketClient`'s own connect path
uses to confirm the server actually upgraded the connection rather than
just returning an ordinary HTTP response -- extracted the same way as
`WebSocketFrame`'s own frame-level helpers, just for the handshake
response instead of a data frame. (Already extracted and tested before
this list was last revised; only the doc entry itself was missing.)
Also holds `BuildWebSocketHandshakeRequest()` (added 2026-09-26): the
RFC 6455 handshake request itself, taking the already-generated
base64-encoded `Sec-WebSocket-Key` nonce as an explicit parameter (same
convention as `WebSocketFrame.h`'s own mask-key parameter) so its exact
byte layout is testable against a known key. Doesn't validate the
peer's own `Sec-WebSocket-Accept` response header against that key --
see `docs/OPEN_ITEMS.md`'s entry on that known spec-compliance gap.

`WebSocketHandshake` also holds `ComputeWebSocketAccept()`,
`FindWebSocketAcceptHeader()` and `IsWebSocketHandshakeAcceptedForKey()` (added
2026-10-01, fixing a gap RFC 6455 section 4.1 requires a client to close, reproduced
live: a proxy rewriting `Sec-WebSocket-Accept` still made the old build report
"connected"): an exact, case-sensitive comparison against base64(SHA-1(key + the
RFC's GUID)). `Sha1` is the small dependency-free SHA-1 behind it, tested against the
FIPS vectors, a million `a`s and every padding-boundary length against a reference.

From the 2026-12-18 test-effectiveness sweep: a `101` status line with no reason phrase is accepted (`tests/test_web_socket_handshake.cpp`):
without the bare-status match it fails. Checked by mutation.

### `XmlTvParser`

`XmlTvParser`'s own `ParseEpisodeNum()` gained a guard against a real
signed-integer-overflow UB gap (fixed 2026-09-27, a 42nd-pass audit,
found via a project-wide UB review, not reproduced live): `parsed + 1`
at `INT_MAX` is undefined behavior, and a provider's own XMLTV feed is
untrusted input. **Correction (2026-09-27, a 51st-pass audit): this
entry's own original reasoning for how `parsed == INT_MAX` is reachable
was factually wrong, found via a project-wide review, confirmed by
direct compilation (g++ -std=c++17), not itself independently
reproduced live beyond that.** `std::stoi` does NOT clamp an overlong
digit string to `INT_MAX` -- it throws `std::out_of_range` for any value
outside `int`'s range (confirmed: `"99999999999999999999"` and
`"2147483648"` both throw; `"2147483647"` itself parses to `INT_MAX`
cleanly), so an overlong string is already caught by the existing
`catch (const std::exception&)`, never reaching this guard at all. The
only way `parsed == INT_MAX` is reachable is the field being the exact
literal string `"2147483647"` -- still untrusted provider EPG input, and
still real, undefined-behavior-risking overflow for that one value, so
the fix and its conclusion (treat it as unknown, same as any other
unparseable value) are unchanged -- only the "how is this reachable"
explanation was wrong.

`XmlTvParser` also gained `ParseOnscreenEpisodeNum()` (added 2026-09-29,
fixing a real, confirmed gap found via a project-wide review, confirmed
against Dispatcharr's own real current upstream source, not itself
independently reproduced live -- see `docs/OPEN_ITEMS.md`'s own entry,
including a live check against a real multi-day XMLTV sample that
found zero onscreen-only entries on that specific instance, so this
fixes a real, confirmed-from-source mechanism without itself confirming
it currently bites this addon's own lab account): a fallback for
`<episode-num system="onscreen">`, used only when no `xmltv_ns` entry is
present on the same programme at all. Dispatcharr's own XMLTV export
(`apps/output/epg.py`) only emits `xmltv_ns` when *both* season and
episode are known -- an episode-only programme (no season) is instead
exported solely as an onscreen value like `"E12"`, which `ParseEpisodeNum()`
never reads (it only looks at `system="xmltv_ns"`), silently losing that
episode's own number, its `EPG_TAG_FLAG_IS_SERIES` flag, and (per
`ShouldIncludeEpisodeDates()`) its Year/FirstAired display. Recognizes
`S<n>E<m>`/bare `E<m>` case-insensitively; unlike `ParseEpisodeNum()`'s
own 0-indexed `xmltv_ns` convention, an onscreen number is already
exactly what it says, so neither field gets a `+1` adjustment here.
Leaves both unknown for anything else (no episode marker at all, `S`/`E`
with no digits after it, or trailing garbage after the digits) rather
than guessing, the same "don't guess" convention `ParseEpisodeNum()`
already uses. `ShouldIncludeEpisodeDates()` (`EpgTagUtil.h`) needed no
code change but did need an explicit decision this entry's own earlier
pass had deliberately deferred (see that function's own comment): an
episode-only match now flows through its existing `episodeNumber > 0`
branch like any other known-episode case, since the placeholder-`<date>`
problem that function guards against is specifically a programme with
*no* episode identity of its own repeating one `<date>` across genuinely
distinct airings -- not true of an onscreen-sourced episode number,
which is a real, deliberate per-episode identity a provider chose to
express without a season.

2026-11-29: a programme's `<icon src>` is kept only as an `http(s)` address (`docs/CLOSED_ITEMS.md`'s entry on the
guide icon's scheme). Twelve cases: `http` and `https` kept; `smb://`, a UNC path, `nfs://`, `ftp://`, `special://`,
POSIX and Windows paths, `zip://`, a leading space and empty cleared (nine fail without the check).

2026-11-30: `Parse()` fails with nothing kept past `kMaxXmlTvProgrammes` (`CLOSED_ITEMS.md`, "The response size caps bound
the bytes read, not the memory the parse builds"). One case: exactly the bound passes with skipped programmes not
counted, one more fails with an empty result, and the default follows the byte ceiling.

2026-11-30: each channel's vector is reserved to its programme count and trimmed after skipped programmes
(`CLOSED_ITEMS.md`, "The XMLTV parse leaves each channel's programme vector with spare capacity"). One case: a synthetic
guide with skipped programmes on one channel and a channel whose programmes are all skipped (no key), parsed with
the default bound and with a bound the count stops short of; capacity equals size on every channel each time. It fails
on the old code, with the reservation but no trim, and with every counted channel reserved up front.

2026-12-01: `EpgEntry` lost `channelXmltvId` and keeps the icon and credits in `EpgEntryExtras` behind a pointer that
is null without them (`CLOSED_ITEMS.md`, "`EpgEntry` is 352 bytes, most of it inline strings few programmes use").
Six cases: compile-time checks that the last member ends at the sum of the members' sizes (no padding between two
members), that the struct is that sum rounded up to its alignment, and, through a structured binding of all fourteen
members, that none was added or removed (a fourth bool would change no size), plus 192 bytes on 64-bit libstdc++; no extras for a plain programme, nor for a refused icon with empty credit
elements; each of the four fields alone allocates them with only that field set; copying an entry copies the extras
(construction and assignment, an entry without them clearing the target's, self-assignment, a move keeping the
pointer, `Set()` of an empty value releasing it); programmes keyed by their `channel` attribute. The consumer block in
`GetEPGForChannel()` is checked by the glue `functional` scenario (the fake's guide carries each kind by the title's
last digit).

From the 2026-12-18 test-effectiveness sweep: `ParseXmlTvTime()` refuses a 13-digit time (`tests/test_xmltv_parser.cpp`): with the length
check at 13 it fails. Checked by mutation.

2026-12-19: `NormalizeXmlTvDateToW3C()` takes the date from 8 to 14 digits (a prefix of `YYYYMMDDhhmmss`), alone or with
a space and an offset, and leaves 15 digits, digits run into a letter and `YYYYMM` with an offset alone. Before, 14
digits passed through and Kodi read the month from the wrong characters (`CLOSED_ITEMS.md`, "A 14-digit XMLTV `<date>`
reached Kodi unchanged...").

Since 2026-12-24 the parse removes each programme's node from the DOM once it has moved past it (`docs/CLOSED_ITEMS.md`, "The
guide parse keeps the whole XML tree alive while it builds the guide map"). "Skipped programmes between good ones cost no
neighbour anything" pins that no entry is lost or damaged by it: 1,200 good programmes on three channels, with skipped
ones of every kind between them and as the last node. The memory saved is a measurement, not a test.

### Glue and threading notes (not unit-tested)

`EnsureEpgLoaded()` defers when the forced channel refresh it follows did not happen (not unit-tested -- member state --
and not exercised live), and `OpenLiveStream()` no longer re-checks the timeshift mode a settings save could flip between Kodi's two callbacks.

`DispatcharrClient`'s auth state has two plain mutexes (2026-10-02, `docs/CLOSED_ITEMS.md`'s "m_authMutex held across a network round trip"): `m_authStateMutex` for the token fields and failure state, never held across a network call, and `m_authFlowMutex` held across the login/refresh calls by a thread that has to authenticate. `EnsureAuthenticated()` answers a valid cached token with the state lock alone, so reading the token no longer waits out another thread's login (29.7 s before, 0 ms after, with a hung server); lock order is flow, then state. Threading glue, confirmed live, not unit-tested.

`DispatcharrClient` stream locking (added 2026-10-02, see `docs/CLOSED_ITEMS.md`'s "No locking around live-timeshift / in-progress stream state"; threading glue, confirmed live rather than unit-tested): each growing stream has a state mutex (never held across a network call, a sleep or another locking call), a refresh mutex (one manifest refresh at a time; an unforced caller that finds one running returns) and a curl mutex (held while the persistent handle or cached segment bytes are in use; `Close` takes it first), plus a session counter that makes a function which released the state lock around a network call discard its result if the stream was closed or reopened. The rules and lock order are in the comment at `m_liveStateMutex` in `DispatcharrClient.h`; keep to them when touching a read, seek, refresh, open or close path. A second thread forcing refreshes duplicated a segment in the in-progress byte stream before this (20 times in 150 s) and never after. On the Linux Kodi 21 client every stream callback ran on one thread (measured), so the race is a platform-contract guard there, not an observed Kodi behaviour.

`PVRDispatcharr::m_recordingsEverLoaded`/`m_seriesRulesEverLoaded` (2026-10-02, see `docs/CLOSED_ITEMS.md`'s "GetTimers reported a server error right after a timer change"): what `GetTimers()`/`GetTimersAmount()`'s never-loaded guard reads, instead of a zero cached-at timestamp, because invalidation and a fetch discarded as out of date both leave that timestamp zero while the data is held -- which made Kodi log a spurious server error around every timer change. The timestamps remain freshness only.

`PVRDispatcharr` also retries four startup-time reads it used to make once
(DVR padding, the admin check, the two catch-up flags) from the background
thread until each has answered (`RetryDeferredServerSyncs()`, added
2026-09-30), resends a DVR-padding edit whose push failed instead of letting
the next sync revert it, and reads back the settings it writes that latch a
"done" flag, because Kodi drops an addon-initiated `SetSetting*()` while this
addon's own settings dialog is open (confirmed live -- only when the dialog is
opened through Add-ons -> Configure, not `GUI.ActivateWindow`); the realtime
thread refreshes timers and recordings on a reconnect. That is threading and
Kodi-settings glue, confirmed live rather than unit-tested -- see `docs/EPG.md`.

`TrackDetachedThread()` starts nothing once `m_shuttingDown` is set, and the destructor drains the detached-thread
list again after it stops the worker threads (2026-10-19, `docs/CLOSED_ITEMS.md`'s "A background task scheduled during
shutdown can crash Kodi"): the channel/EPG thread, stopped only after the first drain, could schedule a connection
report into a list nobody joined again, a joinable `std::thread` destroyed with it. Pinned by the glue scenario
`dtor_late_report` (in CI), which parks that thread with the stub's log gate until the drain is done; it ended in
`std::terminate` on the old code.

The manifest refresh throttle is stamped on every attempt, not on success (2026-10-19, `docs/CLOSED_ITEMS.md`'s "A
failed live-manifest refresh skips the 500 ms throttle"), in both `RefreshLiveManifest()` and
`RefreshInProgressRecordingManifest()`. Member state, so not a unit test: the glue scenario `live_refresh_throttle` (in
CI) polls the length and the duration as `GetStreamTimes()` does and counts `get_live_manifest` calls on the fake, with
it answering 429 (280 in 3 s before the fix, 6 after). The guide download's redirect limits (same day, "The XMLTV
download follows redirects with no limit or protocol restriction") are pinned the same way by `epg_redirect`, run once
with a redirect loop and once with a redirect to an `ftp://` listener. `SyncDvrPaddingFromDispatcharr()`'s second
`IsSafeToSyncPaddingFromServer()` check after its writes, and `PersistApiKeyIfChanged()` skipping unchanged owner
stamps, are Kodi-settings glue and stay untested ("Two small unsynchronised spots in `PVRDispatcharr`",
"`PersistApiKeyIfChanged()` writes three settings on the stream read thread").

A fatal live stream answers 0, not -1 (2026-10-20, `docs/CLOSED_ITEMS.md`'s "A live stream marked fatal leaves Kodi
buffering instead of ending"): Kodi retries a channel's -1 until end of file, so only a 0 ends it. Member state and a
Kodi notification, so not a unit test: the glue scenario `live_fatal_ends` (in CI, `tail` and `behind`) turns the fake's
manifest fatal with the reader at the live edge, or behind it with the buffer gone (its segments and the manifest
route answering 403, the action fatal), and requires a 0 within 5 s, a 0 at once on every later read, and exactly one
notification about the timeshift buffer (the stream
harness's stub now counts notifications, as the PVR one does).

A recycled live segment (a 404) goes to the bounded retry handler instead of answering 0 (2026-10-29,
`docs/CLOSED_ITEMS.md`'s "A recycled live segment answered 0, so playback ended at the next stall"). The response
classification was already unit-tested (`ClassifyLiveSegmentResponse()`); what changed is the read path's answer, so
the glue scenario `live_segment_recycled` (in CI) pins it: a real recycle under an idle reader must be skipped with no
0, and 404s on segments the manifest still lists must end the stream through the give-up rule with one notice and a
bounded number of requests. On the old code the first phase answered 0 on every read and the second ended nothing.

A live read that lands in a gap goes to the same handler (2026-11-01, `docs/CLOSED_ITEMS.md`'s "A live read that lands
in a gap answers 0 while the buffer is alive"). No new pure logic (the gap is `FindSegmentContainingPosition()`
answering nothing, already tested); the glue scenario `live_read_gap` (in CI) pins the read path's answer: a
`GetStreamTimes` poller's refresh prunes the segment being read while the fake holds the read's heartbeat, the stub
counts the "is a gap" line so the scenario fails if it is not reached, and no read may answer 0. On the old code it
answered 0 once per run, at the gap.

A paused viewer's polls answered `fatal` mark the stream fatal, and the heartbeat carries the buffer's token
(2026-11-02, `docs/CLOSED_ITEMS.md`'s "The live heartbeat carries no access token"). No new pure logic
(`PollLiveManifest()` is a refresh plus the fatal mark under the session check); the glue scenario
`live_paused_replaced` (in CI) pins it: the fake records the heartbeat's params, answers the polls of a 10.5 s pause
`fatal`, then stops, so only the addon's own mark can end the resume, which must answer 0 at once with one notice and
no overdue heartbeat. On the old code it failed all four checks.

A run of failed live segment fetches is handed back to Kodi in one-second slices instead of being retried inside one
read for up to 25 s (2026-10-29, `docs/CLOSED_ITEMS.md`'s "A Stop during a run of failed live segment fetches holds
Kodi's interface for up to 25 s"). The decision, `DecideLiveSegmentRetryStep()` (`SegmentFetchFailure.h`), is unit-tested
(try again inside the slice, hand back with -1 after it however long the run, stop at teardown). The read loop itself is
glue: `live_outage_handback` (in CI) answers 503 for every segment for 12 s and requires no read over 2.6 s, no 0, at
least four reads handed back, at most 15 segment requests and a resume once the segments answer again. On the old code
the first read blocked for 25.8 s and answered 0.

The API-key owner stamps are written whenever the key is confirmed for a changed owner, not only when the key itself
changes (2026-10-20, `docs/CLOSED_ITEMS.md`'s "The owner stamps are not rewritten when the address changes but the key
does not"): `WriteApiKeyOwnerStampsIfChanged()`, from `PersistApiKeyIfChanged()`, the constructor and
`OpenRecordedStream()`. It needs Kodi's stored values and a server lookup, so not a unit test: the glue scenario
`owner_stamps` (in CI, plain and `late`) starts with the right key and a stale `api_key_host`, and requires one lookup,
the stamp rewritten and no lookup at a second start; on the old code the stamp stayed and every start looked the key up.
A third CI run, `owner_stamps 8000 late newkey` (2026-10-31, `docs/CLOSED_ITEMS.md`'s "OpenRecordedStream() writes the
API-key owner stamps before the key they vouch for"), starts with another account's key and has the first recording
open fetch a new one; the stub records the stored `api_key` at each `api_key_host` write, and any but the new key
fails. On the old code the stamp was written beside the old key.

No Kodi setting is written from the thread in Kodi's `CreateInstance()` (2026-11-24, `docs/CLOSED_ITEMS.md`'s "Kodi 22
crashes when the addon restarts after a change of server address"): `m_settingsWritesHeld` holds the constructor's
writes (the API key, the owner stamps, the DVR padding, the zone, the admin flag) until the instance is registered, and
`RunSettingsSyncs()` makes them on a thread of its own. The two pure decisions about the held key are unit-tested
(`ClassifyApiKeyDeliveryWhileHeld()`, `DecideHeldApiKeyStoreAction()`, `tests/test_api_key_recovery.cpp`): Kodi
delivering what it stored when the write was held back, even nothing, is not an edit, and the held key is written only
over that value. Kodi's lock order is not something the harness has, so the glue scenario `held_writes` (four CI runs)
checks the rules themselves: it starts with all five out of date, the stub logs each write with its thread, and after
each write the scenario delivers every setting again to the instance on that thread, as Kodi does. Plain, with a slow
fake: no write before registration or on the creating thread, all stored within about 0.05 s of registration (not
behind the first channel and guide download), the stamp only beside the new key, no re-delivery asking for a restart.
`missed`: with a save that came in during construction, nothing is written until Kodi asks for the backend's amounts,
and a dialog save delivering the empty key Kodi still holds is not an edit. `typed`: a key entered in that window stays,
and nothing is written after the restart it asks for. `stored_typed`: a key Kodi has stored but not yet delivered is
not written over. `padding_ctor 0 moved_held` runs the server-and-padding save through a held construction and
`RequestSettingsRedelivery()`. Mutation-checked once per rule (`CLOSED_ITEMS.md` lists the seven). The crash and the
fix were checked live on Kodi 22 RC2 (the same entry).

`RefreshAccessToken()` keeps a rotated refresh token (2026-10-31, `docs/CLOSED_ITEMS.md`'s "RefreshAccessToken() drops
a rotated refresh token"). A network path, so the glue harness: the fake's `rotate_refresh` knob plays SimpleJWT with
rotation and blacklisting on, and `auth_refresh_rotated` (in CI) lapses the token four times and requires four
refreshes, no 401 and no password login. On the old code two of the four were rejected and fell back to a login.

2026-11-12: the fake's series rules follow Dispatcharr's own `SeriesRulesAPIView` (read at v0.33.0): upsert by
(`tvg_id`, `title`, `epg_source_id`) with the unpinned rule upgraded in place, and a delete that always compares
`tvg_id`, compares `title` when sent, and with a source matches that source's rule and an unpinned one. Before, it
replaced on (`title`, `tvg_id`) and deleted every rule with the title, so a delete that sent a wrong `tvg_id` or no
source passed. The `functional` scenario's four seeded sibling rules now fail it: three failures with `tvg_id` left out
of `BuildSeriesRuleDeleteQuery()`, one with the source left out.

### Test-extraction passes and hardening sweeps

A test-extraction pass on 2026-10-03 (a pure refactor, no behaviour change;
the addon was rebuilt through Kodi's harness afterwards) pulled five more
decisions out of the mixed-purity functions that made them inline:
`ClassifyRefreshTokenFailure()` (`AuthBackoff.h`, the 401/403-vs-transient-vs-
other mapping `EnsureAuthenticated()` applies after a failed token refresh),
`PlanRecurringRuleAdoption()` (`ManagedRecurringRule.h`, which pending rules an
adoption cycle tags and which it defers), `BuildCatchupSessionBody()`/
`ResolveCatchupPlaybackUrl()` (`CatchupSessionRequest.h`, the 480-minute
duration cap and the relative `playback_url` join), `PendingPaddingPush` with
`ApplyDirectPaddingPushResult()`/`ApplyPaddingRetryResult()` (`PaddingPush.h`,
the per-side pending DVR padding edit, its clear-only-what-was-sent rule and
the give-up-after-three-retries rule, replacing three members on
`PVRDispatcharr`), and `ParseXmlTvTime()` (now public in `XmlTvParser.h`, so the
"+0530"/"-0400"/malformed-offset handling is tested directly rather than only
through whole documents). The Python side gained direct tests for
`timeshift_buffer`'s `_same_buffer_instance()` and the smoke harness's
`_time_to_seconds()`. `CatchupSessionRequest.h` gained
`CatchupSessionDurationMinutes()` on 2026-10-19: the catch-up `duration` rounded up rather than down, 0 (none sent) when
the end is not after the start, and a span over the 480-minute cap capped before it is narrowed to an int. Its tests fail
on the old `(end - start) / 60` (`docs/CLOSED_ITEMS.md`, "Pressing Play on a recording can freeze the UI for the full
request timeout").

A second pass the same day pulled out three more: `DecideInProgressColdStartStep()`
(`RecordingVisibility.h`, the per-attempt step of `OpenInProgressRecordingStream()`'s
cold-start loop -- open, wait, fail, or stop on a recording finished with no
segment -- locking in that a failed refresh never consults stale flags and only a
young recording's missing playlist is retried), `ResolveLiveSeekTarget()`
(`LiveEdgeMargin.h`, the live seek's tail clamp followed by its head clamp, head
winning when the rolling window has moved past the tail margin) and
`DesiredRecurringRuleTimezoneSetting()` (`TimeZoneUtil.h`, the canonical-name-or-
"manual" choice `SyncTimezoneFromDispatcharr()` writes). `timeshift_buffer`'s
`_get_live_manifest()` lost its playlist text parse to `_parse_live_playlist_lines()`
(media sequence plus `(sequence, filename, duration_ms)` triples), tested directly;
the parse now also skips an `#EXTINF:` followed by a blank line, which used to
stat() the channel directory itself as a segment. That pass also made
`UpdateTimer()`'s recurring-rule end-date decisions accept the fresh server read
when the cache misses (docs/OPEN_ITEMS.md) -- checked live the same day and found
not reachable through Kodi, which unloads its timers whenever the client is
recreated, so a consistency change rather than a fix.

A third pass the same day added `DecideRedirectFollow()` (`RedirectPolicy.h`, which
statuses `PerformWithSafeRedirects()` follows, when a chain is too long, and when
a POST is repeated as a GET), pulled the two plugins' Plugins-page summary lines
into `_staging_dirs_message()` (`recording_edl`) and `_buffers_summary()`
(`timeshift_buffer`), and added two cross-file suites under `tools/tests/`:
`test_version_sync.py` (addon.xml.in against the CoreELEC package.mk, each
plugin.json against its plugin.py `Plugin.version`, and a CHANGELOG entry for
each current version -- which found nine plugin versions with no entry, written
then) and `test_settings_ids_sync.py` (every setting id the C++ references is
declared in settings.xml and vice versa, and every label/help id has a
strings.po entry).

A hardening sweep on 2026-10-04 (an Opus read-only pass; the fixes and tests are
`docs/OPEN_ITEMS.md`'s Fixed entries of that date) changed pure logic as well as adding
tests. `PaddingPush.h` numbers every padding edit (`BeginPaddingEdit()`,
`PaddingEdit`) so a late result can tell an older edit from a newer one, where
comparing values let a parked older value overwrite a newer successful push.
`CurlCallbacks` catches an allocation failure in `BoundedWriteCallback()`
(`BoundedStringSink::allocationFailed`; the unbounded sink beside it, which no caller
used, and its two tests were removed on 2026-11-30) and has lower response
ceilings on a 32-bit build. `ComputeGuidePrevDays()` reads a catch-up depth of 0 as
the 7-day default. `Recording::programTvgId` (from `custom_properties.program.tvg_id`)
lets `MatchRecordingsToSeriesRules()` link a channel-less series rule's recordings,
in a second pass after the channel-pinned rules. `PruneRolledOffLiveSegments()`
(`LiveEdgeMargin.h`) trims the live segment list. `TimeFromIso()` rejects out-of-range
fields and offsets, `XmlTvParser` drops a programme that ends at or before its start,
and `M3u8HasEndList()` tolerates trailing blanks. `WriteStateFileAtomically()` (not
unit-tested, Kodi VFS) writes the two persisted JSON files through a temp file.
New tests: the `WebSocketClient` paths against the local-server fixture (extended
lengths, fragmentation, ping/pong, close, protocol violations, handshake failures),
`dispatcharr-plugin/timeshift_buffer/tests/test_http_handler.py` (the plugin's file
server over a real loopback socket) and
`dispatcharr-plugin/recording_edl/tests/test_django_boundary.py` (`get_edl`, HLS
staging classification and scan roots against fake `apps.channels.models`/
`core.models` modules in `sys.modules`, which is how that boundary can be tested after
all). Four of the items it left open were fixed and live-verified the same day:
`IsSameOrigin()` (`RedirectPolicy.h`) gates the API key and every request to a segment
URL on the configured origin (`DispatcharrClient::IsOnConfiguredServer()`);
`timeshift_buffer` 0.8.1 reads a request through `_DeadlineSocketReader` against one
absolute 10 s deadline and caps concurrent connections at 256; `WebSocketClient` takes
a stop check (`SetStopCheck()`) and waits in 500 ms slices, so exit no longer waits out
the connect timeout (30.1 s to 5.0 s live); `ClassifyAdoptionPatchFailure()`
(`ManagedRecurringRule.h`) treats a 4xx other than 408/429 as permanent for a rule and
bounds the other retries. What stays open from it: the unpinned Kodi clone in CI, and
the small items in `docs/OPEN_ITEMS.md`.

A second sweep the same day (`docs/OPEN_ITEMS.md`, the eight "second hardening sweep"
entries) added `ParseJsonResponseBody()` (`JsonResponse.h`, every `std::exception` from a
response parse is a failed parse -- an integer beyond double range used to escape
`Request()` and end the process), `RunInBoundedBatches()` (`BoundedParallel.h`, the
probe fan-out that survives a thread that cannot be created), bounds on
`MatchSeriesText()` (`kMaxSeriesQueryBytes`, `kMaxSeriesQueryGroups`, beyond which a
rule is `kUnsupported`), range checks in `ParseXmlTvTime()`, and a `responseUnusable`
flag on `ShouldCountTowardEpgFailureBackoff()` for an oversized or unparseable guide.
`RunGuardedWorker()` (`PVRDispatcharr.cpp`, glue) keeps an exception out of the four
worker-thread bodies, and `SleepUnlessShuttingDown()` ends `AddTimer()`'s delayed refresh
at once on exit. `timeshift_buffer` 0.8.2 shortens the access token on ffmpeg's command
line to 120 s; the Python CI job installs ffmpeg and sets `REQUIRE_FFMPEG` so the
continuity-counter test cannot silently skip.

A third sweep the same day (the ten "third hardening sweep" entries in
`docs/OPEN_ITEMS.md`) added `SaturatingTimeGm()` and a one-line alias of it, removed 2026-11-30
(`TimeUtil.h`: on a 32-bit `time_t`, a date from 2038 on saturates instead of reading as
-1, which made a rule ending in 2099 look open-ended), made a 401 a retry-later adoption
failure, re-parks the newer padding value when two direct pushes finish out of order,
and gave `TrackDetachedThread()` and the three worker-thread creations the same
thread-creation guard `RunInBoundedBatches()` has. `timeshift_buffer` 0.8.3 records the
ffmpeg that owns each channel directory in `ffmpeg.owner.json`, so one whose Redis state
was lost is stopped by the orphan scrub or a fresh start instead of running forever
beside a second one, restores the socket timeout after the request headers (0.8.1 had
cut a slowly read large segment off after ten seconds), and caps connections per client
address.

A fourth sweep (the seven "fourth hardening sweep" entries in `docs/OPEN_ITEMS.md`)
found the scrub's stale orphan list stopping a buffer that had just been started: the scrub
(`_scrub_orphaned_dirs()`, `timeshift_buffer` 0.8.4) now re-checks each entry
(`_is_untracked_orphan()`) under that channel's start lock. The file server serves only
`live.m3u8` and `seg_<n>.ts`, in chunks. The series-query AND/OR scan is one linear pass
(identical to the old one on 200,000 random queries), `SaturatingTimeGm()` also clamps a
representable date above the ceiling, and `ClampedDurationSeconds()` (`RecordingParser.h`)
keeps a recording's duration from wrapping.

A fifth sweep (the seven fifth-sweep entries in
`docs/OPEN_ITEMS.md`) added a wall-clock budget to both blocking tail waits
(`ComputeCatchUpWallClockBudgetMs()`/`HasCatchUpBudgetElapsed()`, `CatchUpUtil.h`: twice the
attempts' own sleep time, at most 120 s, so one `Read()` cannot block 25 to 50 minutes against
a server that times out), and confined `recording_edl`'s `get_edl` read (`_is_under_any_root()`,
`_read_edl_text()`, `.edl` suffix, 1 MiB cap, regular files only; 0.2.2). `timeshift_buffer`
0.8.5 tears down an absent-state buffer under the start lock (`_teardown_untracked_buffer()`),
gives a response body one absolute deadline, and fetches the reaper's Redis client per tick.
Many exact-boundary tests came from the mutation pass.

A sixth sweep (the five "sixth hardening sweep" fix entries and one mutation entry in
`docs/OPEN_ITEMS.md`) fixed a series-rule channel edit that reset the rule's hidden fields
(`UpdateTimer()` now echoes all five from the cached rule whatever the channel;
`ShouldReplaceSeriesRuleOnEdit()` has a source-aware form), made a recording lookup
that does not describe the requested recording a failed lookup
(`IsRecordingResponseFor()`), range-checked integer `FieldOr<T>()` reads, and stopped
`DeleteTimer()`'s cache-miss fallback from issuing an unscoped series-rule delete.

A seventh sweep (the seven seventh-sweep entries in
`docs/OPEN_ITEMS.md`) corrected a regression in that series-rule echo
(`ResolveSeriesRuleSourceOnEdit()`: the EPG source pin is echoed only while the re-derived
`tvg_id` is unchanged, otherwise 0), made an older padding push's failure park the newer
successful value, bounded the recurring-rule name so the ownership tag cannot push it past the
server's 255 characters (`AddManagedRuleMarkerBounded()`), and, in `timeshift_buffer` 0.8.6,
took the file server's response size from `fstat()` of the open file and made the start-lock
release one atomic script.

An eighth sweep (the eleven eighth-sweep entries in `docs/OPEN_ITEMS.md`, the first of them
time-critical) added `permanentDaylightFromUtc` to `TimeZoneUtil.cpp`'s table
(`kPermanentDaylightFromNov2026Utc`: Vancouver and Edmonton stay on daylight time from
2026-11-01, so the table's fall-back would have put recurring rules an hour off) with
`tools/tests/test_timezone_table_vs_zoneinfo.py` comparing the table against the system's
zone data; redesigned `PaddingPush.h` around numbered edits (`BeginPaddingEdit()`; the result
callback of `SetDvrOffsetMinutes()` runs under the request's own mutex so results are applied
in landing order); added `ResolveRecurringRuleTimesOnEdit()` (a rule whose time falls in a
spring-forward gap keeps its stored times when Kodi hands back the instants `GetTimers()`
reported), `HasPinnedSiblingSeriesRule()` (a series delete never takes a source-pinned rule
with it), `IsValidCivilDate()` (February 30 is not a date) and `SanitizeServerErrorBody()`; and,
in `timeshift_buffer` 0.8.7, a monotonic SIGTERM grace, `_is_redis_response_error()` (a Redis
permission error is a `ResponseError` subclass) and an `OverflowError` guard in
`_int_setting()`. `tools/check_doc_refs.py` gained a fourth check, the `docs/X.md's "Title"`
form, over the docs and the source comments, and six dangling citations in `src/` were fixed.
The cross-worker wall-clock heartbeat ages were a recorded known gap here (closed for the reaper in `timeshift_buffer` 0.8.14, below).

A ninth sweep (the six ninth-sweep entries in `docs/OPEN_ITEMS.md`) resolved each side of a recurring-rule
edit on its own in `ResolveRecurringRuleTimesOnEdit()`, made the padding retry choose what to send under
the client's settings mutex (`DispatcharrClient::SetDvrOffsetMinutesChosen()`, `PendingPaddingEdits()`;
`GetDvrOffsetMinutes()` takes the same mutex, and `IsSafeToSyncPaddingFromServer()` /
`PendingPaddingPush::inFlightEdits` defer the startup sync while an edit is pending or in flight), serialized
the `recording_epg_links.json` save (`m_recordingEpgLinksSaveMutex`), made the tzdata cross-check skip on a
database older than 2026c, extended the citation checker to the comma and colon forms, and added tests for
every mutation survivor its pass found. No plugin code changed, so neither plugin was re-versioned.

A tenth sweep (the five tenth-sweep entries in `docs/OPEN_ITEMS.md`; no high or medium finding) made the
Plugins page's "Start Test Buffer" print the playlist URL with its access token (`timeshift_buffer` 0.8.8,
`_manual_test_hint()`; an API caller never gets the token in its message), extended `check_doc_refs.py`
again (the backtick citation form, `CLAUDE.md`/`CONTRIBUTING.md` via `EXTRA_CITING_FILES`, bold leads that
wrap across lines, quote-insensitive titles), made a padding push that threw report itself failed so
`inFlightEdits` cannot defer the startup sync forever, and added tests for every mutation survivor.

An eleventh sweep (the four eleventh-sweep entries and one known gap in `docs/OPEN_ITEMS.md`; no bug in the
code) made both the workflow and the documented hand rebuild build the plugin zips with `TZ=UTC zip -X -r`
(a bare `zip` publishes the build machine's timezone in every entry; `test_plugin_zip_contents.py` runs the
workflow's own command under a non-UTC zone), gated the `build-windows` job off for pull requests
from forks, corrected the lint and test scope in `CONTRIBUTING.md`/`CLAUDE.md`, and added `WebSocketClient`,
`SocketWait`, `CurlCallbacks` and `SanitizeServerErrorBody` tests for the mutation survivors (a hung suite
counts as a kill). ThreadSanitizer could not be run locally (recorded as a known gap).

A twelfth sweep (the five twelfth-sweep entries in `docs/OPEN_ITEMS.md`; no bug affecting correctness) bounded
`timeshift_buffer`'s per-worker manifest cache (0.8.9, `_remember_manifest()`, 16 channels), dropped the
never-committed icon from `addon.xml.in`, listed the five missing headers in `CMakeLists.txt` (both checked by
`tools/tests/test_addon_metadata.py`), started an `[Unreleased] -- addon` section in `CHANGELOG.md` (keep it
current as user-visible fixes land), and added tests for the plugin mutation survivors.

A thirteenth sweep (the three thirteenth-sweep entries and one known gap in `docs/OPEN_ITEMS.md`) found the
first real defect in a while by compiling the real `DispatcharrClient.cpp` against Kodi's dev-kit headers
with a stub runtime and driving it from 16 threads: sharing `CURL_LOCK_DATA_CONNECT` across threads crashes
stock libcurl 8.5.0, so the main share (`m_curlShareState`) now shares DNS and TLS sessions only, like the
probe share (the macOS-only reading in `docs/RECORDINGS.md` is corrected). Also `AsciiToLower()`/
`IsAsciiAlnum()` (`StringUtil.h`) replace `std::tolower`/`std::isalnum`, which follow Kodi's `LC_CTYPE`, and a
`PortableTimeGm` test that passed without a tz database now uses a POSIX zone string.

A fourteenth sweep (the four fourteenth-sweep entries and the updated glue-harness entries in `docs/OPEN_ITEMS.md`)
checked the scratch harness in as `tests/glue/` (see its README: the real `DispatcharrClient.cpp` and
`PVRDispatcharr.cpp` against Kodi's dev-kit headers, stub Kodi functions and a fake Dispatcharr, under ASan/UBSan or
TSan; its `ci.sh` scenarios run in CI since 2026-10-06 as the `glue-harness` job, and it is for running by hand after
touching the stream, auth or shared-curl paths) and fixed what it found on the
slow paths: `Request()`'s `timeoutMsOverride` (`ShortRequestTimeoutMs()` -- a sixth of the connection timeout, 5 s at the
default -- for `stop_buffer`, the live manifest refresh and the startup
version check; `DeferAuthenticationAfterUnresponsiveServer()` after a startup check that gets no response),
`PermanentReadFailureTracker` (`SegmentFetchFailure.h`: a recording read that keeps failing for a reason that will
not clear ends as EOF with a notification) and `IndexToArmTrackerAfterMerge()` (`UnprobeableSegment.h`). The timeout
changes alter runtime behaviour and need a live check before the branch merges.

A fifteenth sweep and its follow-ups (the fifteenth-sweep entries and the ones dated 2026-10-06 in
`docs/OPEN_ITEMS.md`) fixed a tracker-arming regression of the fourteenth (`IndexToArmTrackerAfterMerge()` takes the probed count),
bounded the authentication step and the in-progress steady-state requests like the live ones (`timeoutMsOverride`,
`ShortRequestTimeoutMs()`; Open's cold start keeps the configured timeout), made 500 a transient recording-read failure,
ended a ranged recording read when its buffer is full (`FixedBufferSink::abortWhenFull`), added `DescribeRecordingOpenFailure()`
(`RecordingHttpUtil.h`), pinned CI's Kodi to `KODI_COMMIT` and added the `unit-tests-tsan` job (Catch2 test discovery is
`PRE_TEST` for it); `timeshift_buffer` 0.8.10 holds `max_concurrent_buffers` across channels and trims `ffmpeg.log`.
Live-checked against the lab 2026-10-05/06; `tests/glue/` gained `live_blackhole_*`, `live_slow_open`, `ip_cascade`,
`ip_blackhole_close`, `rec_range_dropped` and `rec_open_missing`, each of which fails on the code it replaced.

A sixteenth sweep (the sixteenth-sweep entries in `docs/OPEN_ITEMS.md`) reworked that cross-check after finding it late for
the 2026-11-01 case it exists for, fixed regressions of the request bounds (an authentication cooldown no longer stops an
in-progress recording from growing, a reopened one keeps the configured timeout), moved the order-sensitive response
checks of a recording read and a live segment fetch into `ClassifyRecordingReadResponse()`/`ClassifyLiveSegmentResponse()`
(`RecordingHttpUtil.h`), made `tests/glue/`'s scenarios able to fail (and UBSan reports fail a CI run), and released
`timeshift_buffer` 0.8.12 (a byte budget on request headers, IPv6 peers counted by /64).

`DecideRedirectStep()` (`RedirectPolicy.h`) and `DecideAuthGate()` (`AuthBackoff.h`) were extracted from
`PerformWithSafeRedirects()` and `EnsureAuthenticated()` with table tests that pin the order of the checks: an unsafe redirect
target is refused before the hop limit is looked at, a redirect without a Location is handed back even at the limit, and the
login backoff and the transient cooldown both apply before any refresh or login (the 47th-pass storm). Mutation-checked: swapping
either order fails them. The last three (the recording open probe, the in-progress segment fetch and the segment span arithmetic) followed on
2026-10-10: `ClassifyRecordingOpenResponse()` and `ClassifyInProgressSegmentResponse()` in `RecordingHttpUtil.h` and
`ComputeSegmentReadSize()` in `StreamSeek.h`, with table tests that pin the order (the status before the in-progress
redirect, a size-limited probe read as a response, the 401 before the transient check, a 404 apart from other statuses) and the
span's edges (one byte left, none left, past the end, a zero request, an offset near the top of the 64-bit range).
Mutation-checked for two of the orders, and the glue harness's in-progress and recording scenarios drive the rewired callers.

The 2026-10-18 read-only audit's pure-logic findings were fixed together (`docs/CLOSED_ITEMS.md`, the entries dated
2026-10-18), each with a test that fails on the code it replaced (checked by running the new tests against the old `src/`,
under ASan/UBSan): `IsWebSocketHandshakeAccepted()` reads `Upgrade` as a header (no space after the colon, a protocol list,
not merely the text inside another header; `tests/test_web_socket_handshake.cpp`, and a local-server connect in
`tests/test_web_socket_client.cpp` with the refused handshake's logged response free of control characters);
`IsValidTimeshiftRoute()`/`IsValidTimeshiftPort()` (`PluginUrlUtil.h`, checked before the plugin token goes into a URL);
`UrlEncode()` without curl, pinned byte for byte to `curl_easy_escape` over all 256 byte values; `ReadNonEmptyStringField()`
(`JsonFieldUtil.h`, the access token `Login()` and `RefreshAccessToken()` store); `WithoutBreaksCoveringRecording()` clamping
both ends before the share is taken (an `int64` extreme was a UBSan-reported overflow); `IsWithinCatchupWindow()`
comparing ages in 64 bits (a 32-bit `time_t` overflow, so its test fails only in CI's `unit-tests-32bit` job, which this
workspace could not build); `SaturatingTimeGm()`'s floor (`kEarliestRepresentableTime`); `ParseEpisodeNum()` refusing a field
below -1 (-1 stays: it is Dispatcharr's season 0); `ParseNewLiveManifestSegments()` keeping only a strictly increasing run;
and the range-checked `days_of_week` (`ParseRecurringRuleJson()`) and adoption-state ids (`ParseAdoptionState()`).

2026-10-31 (`docs/CLOSED_ITEMS.md`, "SanitizeServerErrorBody passes C1 control characters into kodi.log"):
`SanitizeServerErrorBody()` blanks U+0080-U+009F and a stray 0x80-0x9F byte, decoding with `DecodeUtf8At()` first.
`tests/test_json_response.cpp` pins both forms of CSI and NEL, and that characters whose UTF-8 has 0x80-0x9F
continuation bytes (U+0100, U+2014, an emoji) pass unchanged; the first test fails on the old code.

2026-11-01, five fixes from the 2026-10-23 and 2026-10-31 sweeps (`docs/CLOSED_ITEMS.md`, the entries dated
2026-11-01). `TimeUtil`: `UtcCivilSeconds()` and `UtcCivilFromSeconds()` replace the libc behind `SaturatingTimeGm()` and
`GmTimeUtc()` (Windows' `_mkgmtime()`/`gmtime_s()` refuse dates outside 1970-3000), checked against known dates and,
field for field, against `timegm()`/`gmtime_r()` over about 1559-2380 (a 32-bit `time_t`'s whole range in the 32-bit
job); the bounds on a 64-bit `time_t` are a quarter of its range, so floor- and ceiling-valued times are now tested in
`ClampedDurationSeconds()`, `IsWithinCatchupWindow()`, `CatchupSessionDurationMinutes()`, `EpgProgramMatch` (now 64-bit
arithmetic, with the 4/5 coverage edge pinned) and `ComputeRecordingExtendMinutes()`; `IsoFromTime()`/
`DateStringFromTime()` clamp to years 0000-9999 and pad to four digits (`tests/test_date_time_format.cpp`), found by the
review of the fix.
Against the old `src/` all five floor-valued tests fail under ASan/UBSan, and the EPG-match and extend-minutes ones in a
32-bit UBSan build.
`SanitizeRecordingDirectory()` trims with `StripUnicodeWhitespace()` (Python's `str.strip()` set, as Dispatcharr's
`_safe_name()`); its Unicode-whitespace cases fail on the old code. `ClassifyApiKeyLookupFailure()` and
`ClassifyAdoptionPatchFailure()` pin -1, the status `Request()` now reports for a 401 whose re-login failed. The glue
scenario `auth_reauth_failed` (in CI) covers the request side: no retry on the old `/api/channels/channel-groups/` guess,
and -1 rather than 401 from a lookup whose re-authentication fails; both phases fail on the old code.

2026-11-26, the pure-logic structural refactors (`docs/CLOSED_ITEMS.md`, "Structural refactors in the pure-logic
modules"). `tests/test_time_util.cpp` pins the new `TimeUtil.h` pieces: `FloorDiv()`/`FloorMod()` on negative operands
(-7230 keeps its 30 seconds), `SecondsIntoUtcDay()` before the epoch and for a shifted 22:00, `DaysInMonth()` with the
century leap years and months outside 1-12, `WeekdayOfCivilDate()` past 2038 and before 1970,
`ValidatedUtcFromCivilFields()` (each field one past its range refused with the output left alone, a leap second and the
epoch accepted) and `ParseUtcOffsetSeconds()` (both forms and signs, and every malformed shape refused).
`tests/test_date_time_format.cpp` pins that a valid timestamp at the epoch still takes its offset (0 is also the parse
failure answer; the first version of the change returned early on it, caught before commit), and
`tests/test_xmltv_parser.cpp` the three offsets whose reading changed. `tests/test_json_response.cpp` covers
`ParseJsonOrDiscarded()` (a malformed document and a number past a double's range come back discarded, not thrown) and
`DumpJson()`. `tests/test_series_rule_text_match.cpp` runs every curated case through `MatchFoldedSeriesText()` on the
folded text and expects the same answers.

`JsonResponse`, from the 2026-12-18 test-effectiveness sweep: the keys of an object left out past the depth bound are not counted toward the
value bound (`tests/test_json_response.cpp`; the existing case used arrays, which have no keys): with the count taken
before the skip check it fails. Checked by mutation.

The glue harness, from the 2026-12-19 fault-injection and test-robustness sweeps (`tests/glue/README.md` has the
details):
- `fault_probe` is the PVR data surface under answer faults (`fake_dispatcharr.py`'s `f_<alias>=<mode>` knobs, one per
  endpoint and method: proxy and login pages, cut-off and dropped bodies, held requests, wrong shapes). Eight `ci.sh`
  entries pin what holds today: the channel, group, guide, recording and rule lists keep what Kodi had under those
  faults, a proxy's 502 page on every path reports the connection lost, catch-up session creation (which had no
  harness coverage) succeeds, fails cleanly on an HTML answer and stays bounded when never answered, and a realtime
  socket closed after each upgrade is not retried in a loop. The checks that fail today (ids read as 0, the timer
  helpers' full timeouts, an empty guide replacing a full one, repeated recordings fetches, the null `user_level`
  warning) are filed in `docs/OPEN_ITEMS.md` with their commands and go into `ci.sh` with their fixes.
- A scenario no longer passes without its fault. The fake answers 400 for a knob it never reads, and `run.sh` and the
  drivers' knob helper (`driver_common.h`) fail the run on it; `run.sh` fails when the fake never answered.
  `epg_redirect` requires its redirect served on the fake's counters and exactly six requests for the loop. `EXPECT_STATS` lets the
  `manifest_route=1` and `plugin_v034_errors=1` variants prove their knob was used. Before, a misspelt knob passed,
  and 20 of the 34 knob-carrying `ci.sh` scenarios passed with their knob removed.
- `run.sh` makes and removes the PVR driver's userdata folder, which every scenario used to leave in `/tmp`.
- The plugin-integration fake Redis client shares one connection under a lock; a connection per thread leaked about
  0.35 KB per file-server request, which looked like a plugin leak in a soak.

### What the C++ suite does not test

`PVRDispatcharr`/`DispatcharrClient`/`WebSocketClient`'s actual PVR API
surface, HTTP client, and socket handling -- where the real bugs live --
aren't attempted by this Catch2 suite (`WebSocketClient` has tests against a
local server, and `tests/glue/` compiles the real client and PVR code
against a fake Dispatcharr, a stub Kodi runtime and Kodi's own dev-kit
headers, which CI runs as the `glue-harness` job); a real Dispatcharr and a
real Kodi remain manual/live-hardware verification territory.

## Python plugins

### `recording_edl`

**Python** (`dispatcharr-plugin/{recording_edl,timeshift_buffer}/tests/`,
pytest, wired into CI's `unit-tests-python` job): `recording_edl` covers
`_parse_edl` (including a milliseconds-overflow regression: a
finite-but-huge value passes `isfinite()` on the raw seconds value but
overflows to `inf` once scaled by 1000, so the finiteness check runs on
the scaled value actually passed to `round()`) and `_edl_path_for`
(besides its path-traversal guard, also returns `None` rather than
raising for a non-dict `custom_properties` itself, non-dict `comskip`,
or non-str `edl`/`file_path` -- externally sourced from Dispatcharr's
own DB column, so its shape isn't trusted without checking -- and, added
2026-09-26 in a 23rd-pass audit, fixing a real, confirmed bug found via
a project-wide review and confirmed against Dispatcharr's own real
current upstream source: also returns `None` when `comskip` contains
`segments_kept`, the signal Dispatcharr's own default "cut" comskip mode
sets right after it deletes the `.edl` file it just cut against
(`os.remove(edl_path)`, `apps/channels/tasks.py`) -- that branch still
leaves `edl` pointing at the now-deleted filename, unlike the "mark"
mode or the no-commercials-skipped branch, neither of which ever
deletes it, so `segments_kept` -- not a `mode` key, which "mark" sets
but "cut" doesn't -- is the real distinguishing signal),
`_sidecar_base_name`, `_is_under_dotted_dir`,
`_prune_empty_directories`, `_resolve_scan_root`/`_dedupe_scan_roots`,
`_scrub_orphaned_recording_sidecars` end-to-end via `monkeypatch`ing its
one Django-model-dependent call (since 0.2.4 with `_orphaned_sidecar_names` as its pure per-directory rule, the
symlink and directory-owner cases rglob decided, the sorted removal order, and a count of `os.scandir` calls pinning
that each directory is listed once: the per-sidecar re-listing it replaced was quadratic, 2026-11-22 refactoring sweep), `_classify_hls_dir_info` (the pure
classification core of `_classify_dvr_hls_dir`, taking an
already-resolved `recording_exists`/`custom_properties` instead of
querying Django directly -- covers every classification (falling
into "referenced" rather than raising for a non-dict `custom_properties`
or a non-str/PathLike `_hls_dir` too, the same reasoning as
`_edl_path_for`'s own hardening -- the caller's own scan loop has no
try/except around this call, so one malformed entry used to abort the
whole scan), including
the "never delete the only surviving copy of a failed recording"
`preserved_failure` case), and `Plugin.run()`'s own dispatch and
response text for every action branch that's Django-free or where the
one Django-dependent call can itself be `monkeypatch`ed (the actual
response a client sees, not just the underlying helpers in isolation).

2026-12-22, 0.2.6: a folder only named like a staging folder is kept. `tests/test_recording_edl.py` pins which names
`_holds_only_staging_files()` accepts, that a folder, a link or a failed listing is refused, and that
`_classify_hls_dir_info()` answers `unrecognized` to a caller that says nothing about the contents.
`tests/test_django_boundary.py` runs the real list and delete over a library folder of that name (flat and with a season
folder) beside a real leftover: only the leftover goes. Both cases fail without the fix.

2026-11-29, still 0.2.4: the scrub walks by descriptors and removes as it lists (`docs/CLOSED_ITEMS.md`'s entries on
the scrub deleting a new recording's EDL and on the symlinked scan root), and `get_edl` takes only the recording's own
EDL name (the DVR-manage entry). `tests/test_recording_edl.py` hooks `_list_scan_dir()` to change the tree mid-walk:
a new recording and its EDL appearing while a later directory is listed (fails when the removals wait for the end of
the walk, as in 0.2.4), a directory swapped for a symlink after its parent's listing, a parent swapped for a link to a
look-alike tree after its child's listing (the decoy survives; fails with path-name removal); plus a scan root linked
to the recordings root and into `.timeshift` (refused, nothing touched; fails without `_real_scan_root()`), a root that
is or lies under a link to a stand-in Postgres directory (refused), a root under an execute-only parent (scrubbed), a
`/proc/self/fd` count around a visit that raises in the root and in a child, one error per unopenable root and depth
cap (these four fail on the version the branch's review read), a link to an empty directory (skipped, no error), the
32-level cap and `_read_edl_text()` refusing a link. The two older tests that counted `os.scandir` calls and patched
`Path.iterdir`/`Path.rmdir` now count `_list_scan_dir()` calls and patch it and `os.rmdir`. `_edl_path_for()` tests
cover the own name for four file names and refuse a sibling, a different case, `movie.mkv.edl` and a newline;
`tests/test_django_boundary.py` checks a `get_edl` run whose names carry a newline logs none raw, and a symlinked
sidecar inside the DVR directories is still read. Five older tests used an EDL name unrelated to the recording and now
use the recording's own.

2026-11-30, 0.2.5: the scan root's and the walk's directory-identity checks (`docs/CLOSED_ITEMS.md`, "`recording_edl`'s
scrub compares scan roots by path"). A test cannot mount, so `tests/test_recording_edl.py` gives the recordings root the
identity of another directory (`_recordings_root_identities()` patched) while `_RECORDINGS_ROOT` keeps its own name,
and optionally gives its parent the identity of `/data`, with a stand-in Postgres directory: that other name as the
root, a dot directory under it and the `/data` stand-in as the root (refused, nothing touched), a root above the
recordings root and one above the `/data` stand-in (scrubbed around it, one error, logged), and a library under it
(scrubbed). With both identity checks switched off the first four fail; with only the ancestor comparisons off, the two
`/data` cases fail. `_recordings_root_identities()` itself is checked against a linked recordings root (the folders
above both names) and a missing one.

2026-11-30, 0.2.5 as well: Dispatcharr's own folders beside the recordings root (`docs/CLOSED_ITEMS.md`,
"`recording_edl`'s scrub walks a DVR template that points inside `/data/db`"). Each name in `_DISPATCHARR_OWN_FOLDERS`
as the scan root and with the root inside it (refused, logged, nothing touched); `/data/media` beside it (scrubbed);
`/data/db` given the identity of another directory (`_dispatcharr_folder_identities()` patched) as the root and with the
root inside it (refused), and inside a library (walked around, one error, logged; also with no recordings root, which
the early return in `_recordings_root_alias_refusal()` once skipped); `_dispatcharr_folder_identities()`
itself (existing folders only, a file of a listed name left out). Switched off one at a time: the root check fails 28,
the name comparison 26 (the identity comparison still refuses those roots, with its own message), the identity comparison 2, the walk's
check 2, the early return's old form 1.

2026-11-30, folded into the unreleased 0.2.5: `_count_ts_segments()` counts with one `os.scandir` pass instead of
`iterdir()` plus a stat per file (`docs/CLOSED_ITEMS.md`, "Small leftovers to fold into a later change"). A test
builds names the two could read differently (a bare `.ts`, `..ts`, `.TS`, `d..ts`, `e.ts.`, `.ts.part`, a directory named
`dir.ts`, links to a file, to a directory and to nothing) and requires the new count to equal the old expression's.

2026-12-18, still the unreleased 0.2.6, from the 2026-12-18 test-effectiveness sweep (one deliberate break at a time
against the whole suite; each test below was checked to fail on the break it targets and pass on the real code). The
scrub's walk:
- `test_scrub_opens_each_child_through_the_parent_it_listed_when_that_parent_is_swapped`: the parent is swapped for a
  link to a look-alike tree after it is listed and before its child is opened. It pins the 2026-11-28 fix's open
  relative to the parent's descriptor; until now only the removal through it was pinned.
- One `/proc/self/fd` count each: around an ordinary scrub (a nested tree, one child refused as the recordings root
  under another name, one root that cannot be opened), and around `_open_dir_nofollow()` failing part-way. It pins the
  three normal-path `os.close()` calls; only a visit that raises was counted before.
- The 32-level cap at its boundary: a sidecar 32 levels down is removed and one 33 levels down is not, and
  `_MAX_SCAN_DEPTH` is asserted to be 32.
- One error, not two, for a child that cannot be listed or cannot be opened. Both the sidecar pass and the
  empty-directory pass walk it.
- A link sidecar whose target the same pass already removed: no error, the link is left. An orphaned link sidecar to an
  owned sidecar: the link is removed, the target kept. This pins `os.stat()` following the link and the
  `FileNotFoundError` clause.
- `_recordings_root_alias_refusal()` refuses a descriptor it cannot `fstat()` (fail closed).
- `_sidecar_base_name()` and the scrub leave `X.edl.bak`, `X.logo.txt.old` and `notes.edl.mkv` alone. A substring
  test in place of `endswith()` made them deletable sidecars.
- `_is_under_any_root()` accepts a root that is a symlink to the real directory: with `/data/recordings` a link,
  dropping its `realpath()` refused every EDL.

Left as equivalent: dropping `_remove_orphaned_sidecars_in()`'s `S_ISREG` check. The listing reports only regular
files and links to them, so the check matters only in a race between the listing and the removal.

2026-12-19, still the unreleased 0.2.6, from the eight-part sweep's fuzzing (`CLOSED_ITEMS.md`, "The plugins raised on
malformed action parameters..."): `get_edl` with `params` that is not an object (a list, a string, a number) answers
"recording_id is required", and a `recording_id` of infinity answers "Invalid recording_id" (the fake model's `int()`
raises `OverflowError` as Django's integer key does). Both failed with a traceback before.

### `timeshift_buffer`

2026-12-22: the failure's log line (`test_run_get_live_manifest_fatal_buffer_failure_tears_down`: one WARNING, its URL
cut to the host while the answer keeps it; none while a restart is replacing the buffer), `_urls_cut_to_host()` over the
shapes ffmpeg prints, and the INFO line of a finished teardown.

`timeshift_buffer` covers `_channel_dir`, `Plugin._resolve_channel_uuid`,
`_resolve_url_path` (`_resolve_request_path` until 2026-11-26), `_BufferRequestHandler._parse_range`, `_proxy_url`,
`_int_setting` (added 2026-09-26, a 20th-pass audit, fixing a real,
confirmed bug found via a project-wide review, not itself independently
reproduced: every one of this plugin's numeric settings was read with a
bare `int(settings_dict.get(key, default))` -- Dispatcharr's own
`_merge_settings_with_defaults()` only fills in a missing key, not one
present but emptied, and its own frontend number field can save a
cleared field as `""`, so clearing any one of these raised an uncaught
`ValueError` at the very top of `run()`, breaking every action for that
plugin instance, including `stop_buffer`/`stop_all` -- exactly the
actions someone would need to actually recover from a bad setting; its
own `minimum` parameter also floors an in-range-but-nonsensical parsed
value, e.g. a parsed `segment_seconds=0` dividing by zero in
`_compute_segment_counts` below, or `idle_timeout_seconds=0` making the
reaper treat every viewer as stale on every tick). Also gained a
`maximum` parameter (added 2026-09-26, a 21st-pass audit, fixing a real,
confirmed bug in the same class, found via a project-wide review, not
itself independently reproduced): an in-range-looking `http_port` above
65535 parsed fine as a plain `int`, but `socket.bind()` then raised
`OverflowError` -- not `OSError`, the only exception
`_ensure_http_server_running()` actually catches -- breaking every
action the same way an unparseable value did, since that call runs
unconditionally at the very top of `run()`, before action dispatch).
`_str_setting` (added 2026-09-26, a 23rd-pass audit, fixing a real,
confirmed bug found via a project-wide review, not itself independently
reproduced) is the same class of fix for a string setting instead of a
numeric one: `storage_path`/`internal_base_url` were read raw via a bare
`settings_dict.get(key, default)`, so clearing either in Dispatcharr's
settings UI silently redirected every buffer's files (and the HTTP file
server's own served root) to the worker process's own current working
directory (`Path("")`), or made every `start_buffer` fail against ffmpeg
with an unhelpful error, instead of falling back to the documented
default. Falls back to `default` for a missing, non-string, or
empty/whitespace-only (after `strip()`) value -- deliberately doesn't
reject a relative path, since that's unusual but not itself invalid.
`_internal_base_url()` (2026-11-20, 0.8.19; `CLOSED_ITEMS.md`'s "`timeshift_buffer` does not start on a modular
Dispatcharr 0.34 install with its defaults"): with the Internal base URL left at its default, a modular install
(`DISPATCHARR_ENV=modular`) where nothing answers on 127.0.0.1:9191 reads the stream from
`http://<DISPATCHARR_WEB_HOST or web>:<DISPATCHARR_PORT or 9191>` and an explicit `DISPATCHARR_INTERNAL_TS_BASE_URL`
wins, as Dispatcharr's own DVR does; where loopback answers (0.33's web container) it stays, blank variables count as
absent, one container keeps loopback without checking it whatever its variables, a changed value is used as typed, and
`_start_ffmpeg()` puts the result on ffmpeg's input. `_loopback_answers()` is checked against a real listening socket.
An autouse fixture clears the four variables, which a Dispatcharr container sets.
Since 2026-11-20 (`CLOSED_ITEMS.md`'s "`timeshift_buffer`'s default Internal base URL ignores `DISPATCHARR_PORT` on one
container") the default's loopback, on one container and in the modular loopback check alike, is on `DISPATCHARR_PORT`
(`_dispatcharr_port()`: nginx's own fallback to 9191 for anything that is not a whole number, kept for blank, unset,
non-ASCII digits and numbers no TCP port can be, which would raise `OverflowError` rather than `OSError` in the socket
check); a modular install's web-container fallback uses the same port. A default with a trailing slash now comes back
as the resolved URL without it.
`_buffer_failed_message()` names a refused, timed-out or unroutable connection and an unresolvable host (the line
ffmpeg's TCP layer writes, seen live as "Connection to tcp://127.0.0.1:9191 failed: Connection refused") instead of the
provider-limit hint.
`_compute_segment_counts` (the pure segment-count-sizing core of
`_start_ffmpeg`, including the `visible_segments * segment_seconds ==
buffer_minutes * 60` invariant `docs/TIMESHIFT.md` cites to rule out a
suspected audio-sync-error correlation, and the floor-at-1 edge case),
`_is_process_alive` (via `monkeypatch`ing `os.killpg`/`os.waitpid`/its
own `_read_proc_pid_stat` helper, including the documented conservative
"assume alive" fallback on a non-`ProcessLookupError` `killpg` failure
or an unreadable `/proc/<pid>/stat`, and the zombie-detection path this
adds: `kill(pid, 0)` alone can't tell a zombie -- already exited, not
yet reaped by its real parent -- apart from a genuinely running
process, since both answer signal 0 successfully; `_parse_proc_pid_stat`
(`_is_zombie_proc_stat` until 2026-11-26) is the pure `/proc/<pid>/stat`
parser behind that check, covering its own comm-containing-spaces-or-parens caveat),
`_build_ffmpeg_command` (the pure argv-assembly core of `_start_ffmpeg`,
including the `-headers`-must-precede-`-i` ordering and the deliberate
absence of `-reset_timestamps`), `_stop_ffmpeg`'s own SIGTERM/poll/
SIGKILL sequence (via `monkeypatch`ing `os.killpg`/`_is_process_alive`/
`time.time`/`time.sleep`, covering the escalate-to-SIGKILL-after-the-
deadline path, the no-poll-at-all path when SIGTERM itself fails
unexpectedly, and the zombie-treated-as-exited-not-still-running path --
see `_stop_ffmpeg`'s own comment on why its poll goes through
`_is_process_alive()` rather than a bare `os.killpg(pid, 0)`),
`_reaper_loop` for one real tick end-to-end (a one-shot fake
`stop_event` plus an in-memory fake Redis client standing in for
`_redis()`, covering fresh leadership acquisition, TTL renewal when
already leader, skipping all work when another process holds the
leader lock, and exception handling that still reaches the
between-tick `wait()`), `_ensure_reaper_running` (covering the real bug
fixed alongside this: a settings change made after the reaper thread's
first start must still reach it, via the module-level
`_latest_settings_dict` every `run()` call now updates unconditionally
rather than a closure frozen over whichever call happened to start the
thread), `_stream_attribution_headers` (client_ip
validation path only -- the username/JWT branch stays untested),
`_prune_stale_viewers` (replaced by `_stale_viewers()` in 0.8.14, below),
`_find_orphaned_channel_dirs`/`_scrub_orphaned_dirs` (via `monkeypatch`ing
their one Redis-dependent call), and `_get_live_manifest` end-to-end
against a real temp filesystem -- including regression tests for its
documented cache-invalidation incidents (the newest-segment-always-
restatted race, extended to also cover the fast nothing-changed-since-
last-read path -- see `docs/TIMESHIFT.md`'s own follow-up on that gap --
and the instance-token "Packet corrupt" bug).

`timeshift_buffer`'s own `Plugin.run()` dispatch and every action
handler (`start_buffer`, `stop_buffer`, `heartbeat`, `get_live_manifest`,
`list_buffers`, `stop_all`, `scrub_orphaned_buffers`) is covered too, the
same way as `recording_edl`'s: by `monkeypatch`ing the module-level
Redis-touching functions (`_get_buffer_state`/`_set_buffer_state`/
`_delete_buffer_state`/`_list_buffer_keys`/`_iter_buffer_states`) and
process-management functions (`_start_ffmpeg`/`_remove_channel_files`/
`_teardown_buffer`/`_is_process_alive`) each handler calls, plus the two
lifecycle calls `run()` itself makes unconditionally before ever
dispatching (`_ensure_http_server_running`/`_ensure_reaper_running`,
stubbed to no-ops -- a real HTTP server/reaper thread has no place in a
unit test). Covers real behavior previously untested at any level: the
reference-counted stop/reattach messages (dead-buffer cleanup and
fresh-start on `start_buffer`, the viewer-count-based decision between
"still active for other viewers" and a full teardown on `stop_buffer`),
the `access_token` retrofit for pre-upgrade state, and the
`BufferFailedError`-vs-plain-`RuntimeError` distinction in
`get_live_manifest` (only the former tears the buffer down and reports
`fatal: true`). `_classify_existing_buffer()` is the pure decision core
of `start_buffer`'s own existing-buffer branch -- "dead" (ffmpeg gone,
clean up and start fresh), "stopping" (`_teardown_buffer()` has marked
it mid-teardown, within `_TEARDOWN_GRACE_SECONDS`, so `start_buffer`
refuses instead of reattaching to -- or starting a duplicate alongside --
a buffer whose files/state are about to be removed out from under it, a
real race `_teardown_buffer()`'s own multi-second `_stop_ffmpeg()`
sequence otherwise left open), or "reattach" (the normal case, alive and
not recently marked stopping). "dead" only wins over a *stale* "stopping"
marker (older than the grace period, or one with no `stopping_since` at
all) so a crash partway through teardown still self-heals via the
existing cleanup path rather than getting stuck reporting "stopping" for
the full `_BUFFER_STATE_TTL`. The grace-period check itself (added
2026-09-26, a 27th-pass audit, fixing a real, confirmed race found via a
project-wide review, not itself independently reproduced) checks
`stopping`/`stopping_since` *before* `is_alive` now, not after: without
it, the process no longer testing alive (which `_stop_ffmpeg()` alone
can cause well before `_teardown_buffer()` actually finishes removing
files and deleting its own Redis state -- file removal for a large
buffer can itself take real time) read as "dead" for that entire
remaining window, letting a concurrent `start_buffer` spawn a brand-new,
untracked ffmpeg that the still-in-flight *original* teardown then
orphaned by deleting its state out from under it -- an ffmpeg left
holding a provider stream slot until the container restarts, not just a
theoretical race. The grace period only covers a teardown shorter than
`_TEARDOWN_GRACE_SECONDS`: one whose segment removal ran longer (a large
buffer, slow storage) reopened the same race until 2026-10-21, when the
teardown's last two steps stopped depending on it (`docs/CLOSED_ITEMS.md`,
"a teardown that outlasts its grace period can delete a restarted
buffer"; the tests are listed at the end of this section). The "stopping" refusal's own response also carries
`retryable: True` -- the same structured-signal convention as
`get_live_manifest`'s own `fatal` -- which is what lets the addon's own
`OpenLiveTimeshiftStream()` retry briefly instead of failing outright
when it lands in that window.

`Plugin.stop()` (Dispatcharr's own lifecycle hook, called on plugin
disable/delete/reload -- covered the same way, by `monkeypatch`ing
`_iter_buffer_states`/`_teardown_buffer`/`_scrub_orphaned_dirs`/
`_stop_http_server`) gained a `reason`-gated branch (fixed 2026-09-27, a
41st-pass audit, fixing a real, confirmed bug found via a project-wide
review, confirmed against Dispatcharr's own real current upstream
source, not itself independently reproduced): `PluginReloadAPIView`
(`apps/plugins/api_views.py`) calls `PluginManager.stop_all_plugins(reason="reload")`
-- fired by the Plugins page's own "Reload" button *and* its "refresh
all repos" button, on *every* enabled plugin, for *any* plugin
install/enable/disable/delete, not just this one -- before its own
`disable()`/`delete()` set `reason="disable"`/`"delete"`
(`PluginManager.stop_plugin()`, `apps/plugins/loader.py`). `stop()`
used to tear down every live buffer (`_stop_all()`/
`_scrub_orphaned_buffers()`) unconditionally regardless of which of the
three reasons triggered it, so pressing either Plugins-page button for
some *unrelated* plugin -- with no intent to touch this one at all --
ended playback server-wide for every viewer with server-side timeshift
active (the addon's own `get_live_manifest` then reports `fatal: true`).
Now skips that teardown specifically for `reason == "reload"`, falling
back to the full teardown for every other value including a
missing/unrecognized one (`"disable"`/`"delete"`, or a
Dispatcharr-internal `"shutdown"` its own test suite uses but no real
call site does) -- the reaper stop event and this module instance's own
HTTP server still stop unconditionally either way, since those are
purely in-process objects, not shared Redis/ffmpeg state. A distinct
bug from the already-logged `docs/OPEN_ITEMS.md` entry on a plugin
reload leaking a *stale* listener/reaper pair in every *other*
Dispatcharr worker -- that entry never covered this one worker's own
`stop()` tearing down real, running buffers it shouldn't have. Anything
touching Dispatcharr's own Django models or
Redis directly (the deferred imports inside `_dvr_sidecar_scan_roots`/
`_classify_dvr_hls_dir`, and the real `_redis()` client, the real HTTP
server, and real ffmpeg subprocess management on both plugins) stays
untested, on the same principle as the C++ side stopping at the Kodi SDK
boundary.

`_get_live_manifest_action()` also gained a `viewer_id` resolve-and-pass-
through into `_apply_heartbeat()` (fixed 2026-09-28, `timeshift_buffer`
`0.6.3`, fixing a real, confirmed bug found live: a paused viewer's own
per-viewer heartbeat -- distinct from the buffer-wide one this call
already refreshed -- went stale, since `get_live_manifest` is the
*only* thing a paused Kodi client still calls (via the addon's own
`GetStreamTimes()` polling; `SendTimeshiftHeartbeat()` only ever fires
from `ReadLiveTimeshiftStream()`, which a pause stops calling
entirely). A stale per-viewer heartbeat got pruned by the reaper, and
if every other viewer then stopped, the buffer was torn down out from
under the still-paused viewer -- confirmed live end-to-end against a
real Kodi client and the real lab instance, both before the fix
(pruned at the 30s mark matching `idle_timeout_seconds`) and after
(survived a full 50s window with zero manual intervention on the real
client's behalf, purely through Kodi's own automatic polling). The
matching C++-side fix (`DispatcharrClient::RefreshLiveManifest()` now
sends `m_liveTimeshiftStream.viewerId` in the request) has no test of
its own, on the same "DispatcharrClient's actual HTTP call-building
stays untested" principle as the rest of that boundary. Covered by two
new tests, `test_run_get_live_manifest_refreshes_the_calling_viewers_own_heartbeat`
and `test_run_get_live_manifest_ignores_a_viewer_id_this_buffer_does_not_know_about`
(since renamed, below; the latter confirming `_apply_heartbeat()`'s own existing
unknown-`viewer_id` no-op still holds through this new call site). Since
`timeshift_buffer` `0.6.5` an unknown `viewer_id` is re-added instead (a paused
viewer only ever calls `get_live_manifest`, so a viewer the reaper dropped
must come back through it); the test is now
`test_run_get_live_manifest_re_adds_a_viewer_id_this_buffer_does_not_know_about`.

`_acquire_start_buffer_lock()`/`_release_start_buffer_lock()` (added
2026-09-29, `timeshift_buffer` `0.6.4`, fixing a real, live-confirmed
race -- see `docs/OPEN_ITEMS.md`'s own entry for the full account,
including the real reload-propagation gotcha hit while re-verifying it)
are a per-channel `SET NX EX` lock (the same primitive `_reaper_loop`'s
own leader election already uses, just per-channel/short-lived instead
of singleton/continuously-renewed) wrapped around `_start_buffer()`'s
own classify-then-spawn sequence, closing a real race where two
near-simultaneous callers for the same channel could each spawn their
own ffmpeg process with only one ever getting tracked -- the other
permanently orphaned, invisible to the reaper/`stop_buffer`/`stop_all`
*and* the orphan-directory scrub (confirmed live: both processes write
into the same channel-uuid-named directory, so it still reads as
"tracked" once either one's own state write lands). Covered by its own
7 dedicated tests, reusing `_FakeReaperRedisClient` (the reaper tests'
own fake in-memory Redis client, since this is the same primitive):
acquire succeeds when free, fails when already held, is independent
per channel, and release only removes a lock still holding the exact
token it was given (not one a different caller has since legitimately
re-acquired after this caller's own hold outlived its TTL) -- plus two
`Plugin.run()`-level tests confirming the retryable-contention response
and that the lock is released even when the locked call itself errors.
The pre-existing classify-then-spawn body moved, unchanged, into a new
`_start_buffer_locked()`, called only while `_start_buffer()` holds the
lock.

`_apply_heartbeat()` also now re-adds a `viewer_id` missing from `viewers`
instead of ignoring it, and `_is_stale_access_token()` (`timeshift_buffer`
`0.6.5`, both added 2026-09-29, both live-confirmed -- see
`docs/OPEN_ITEMS.md`'s own entries) gives `get_live_manifest` a
positively-confirmed "your buffer was replaced" signal: the addon's
`RefreshLiveManifest()` now sends its cached `access_token`, and a
mismatch against the tracked state answers `fatal: true` without tearing
down the (healthy, someone else's) current buffer. Covered by retargeted + new re-add
tests, the stale-token unit cases, and a `Plugin.run()`-level
no-teardown test; the addon-side param stays on the untested
`DispatcharrClient` side of the boundary.

`timeshift_buffer` 0.8.16 (2026-10-25): the re-add has one exception. `stop_buffer` records the viewer as stopped
(`_record_stopped_viewer()`) and `_apply_heartbeat()` ignores a heartbeat from a stopped, unlisted viewer for
`_STOPPED_VIEWER_TTL_SECONDS` (`_was_stopped_recently()`); a reattach clears the mark (`_clear_stopped_viewer()`).
Eleven tests: the three helpers, the heartbeat rule (a mark that ran out, one from the future, a malformed map, a
listed viewer with a stale mark), and `Plugin.run()`-level stop-then-heartbeat, the stop of a never-listed viewer, and a
reattach that clears the mark; eight fail on 0.8.15. The plugin integration run's `race` scenario is the end-to-end
check (`docs/CLOSED_ITEMS.md`, "timeshift_buffer: a heartbeat that lands just after its viewer's stop re-adds the
viewer").

2026-11-30, folded into the unreleased 0.8.21: `start_buffer`'s reattach and `stop_buffer`'s removal of one viewer, the
last viewer-list mutations written inline as closures, are `_attach_viewer()` and `_detach_viewer()`
(`docs/CLOSED_ITEMS.md`, "Small leftovers to fold into a later change"). Seven tests: a viewer added with its stamp and
Kodi version, a viewer that stopped a moment ago brought back by an explicit start (the stop mark is cleared before
`_apply_heartbeat()`, which would otherwise ignore it), no duplicate and another viewer's mark kept, no id stamping
only the buffer, a token retrofitted, one viewer of two removed and marked, and an unlisted viewer marked so a late
heartbeat cannot add it. Dropping the mark clear, recording the Kodi version before the viewer is listed, marking
only a listed viewer, or dropping the token retrofit each fails one. The `Plugin.run()` tests above still cover both
through the actions.

`timeshift_buffer` 0.6.6 and `recording_edl` 0.2.1 (2026-10-01; unit-tested, live confirmation tracked in
`docs/OPEN_ITEMS.md`): `_clear_channel_dir()` empties a leftover channel directory on every fresh start
(a stale `live.m3u8` with high sequence numbers used to stall a new viewer, and an old directory mtime
exposed it to the reaper's orphan scrub); `_teardown_buffer()` re-reads the state and returns False without
touching anything if Redis now holds a different `pid`/`started_at` (a stale teardown used to destroy a
concurrent restart); `_create_http_server()` prefers a dual-stack `::` socket and falls back to IPv4 where
there is no IPv6 (covered with real loopback connections, skipped without IPv6 loopback);
and `recording_edl`'s `_dvr_hls_staging_scan_roots()` adds every DVR path-template root to the default
`/data/recordings` for the `.dvr_<id>_hls` listing/deletion, because Dispatcharr creates the directory beside
the recording's final file. New tests fail on the previous versions (13 for `timeshift_buffer`, 5 for
`recording_edl`).

`timeshift_buffer` 0.6.7's compare-and-set state writes
(`_update_buffer_state()`, `_cas_buffer_state()`) and orphaned-thread sweep
(`_stop_orphaned_threads()`) are unit-tested against a fake Redis that loses races
on demand and against two real imports of the plugin file; their live confirmation
on a real Dispatcharr was done 2026-10-01 (listener count 7/10/13/16 on 0.6.6, flat at 4 on 0.6.7;
three injected races lost on 0.6.6, held on 0.6.7).

`timeshift_buffer` 0.6.8 serializes `_ensure_http_server_running()`/`_ensure_reaper_running()` under locks (tested with eight simultaneous first calls, and that the tests fail without the locks; since 2026-10-29 the HTTP-server ones use a stub server rather than a real bind, which could fail on a busy CI runner).

`timeshift_buffer` 0.6.9 records the ffmpeg's start time (`pid_start_ticks`) and refuses to signal, or call alive, a pid whose start time changed -- a recycled pid is not our process (unit-tested, and checked against a real `/proc`).

`timeshift_buffer` 0.8.0 (2026-10-02, see `docs/TIMESHIFT.md`'s "1.0.6 follow-up" section and `docs/CLOSED_ITEMS.md`'s "Non-fatal Packet corrupt on server-side live timeshift"): the buffer's ffmpeg now uses the `hls` muxer (`-hls_time`, `-hls_list_size`, `-hls_delete_threshold` = the old 2x window's extra half, `-hls_flags delete_segments+omit_endlist`) instead of the `segment` muxer, because the `segment` muxer restarts every PID's MPEG-TS continuity counter in each file and the addon splices the files into one byte stream: one demuxer `Packet corrupt` per splice (measured 14 of 14; 82 lines against 0 in a scripted Kodi run before and after). Same `seg_%05d.ts` names and playlist shape, so the manifest parser and the addon are unchanged; old files are deleted rather than renamed over. `_build_ffmpeg_command()`'s tests include a real-ffmpeg check of the counters across files (skipped without ffmpeg).

`timeshift_buffer` 0.8.14 (2026-10-09) closed the host-clock-step gap in the reaper: `_IdleTracker` ages each heartbeat
value on a monotonic clock from when it last changed (`_stale_viewers()`, `_drop_stale_viewers()`), and the reaper
no longer subtracts two stamps. The tests drive real `_reaper_loop()` ticks against a fake monotonic clock
(a test driver): a forward step with an unchanged stamp keeps the buffer, a backward step still reaps an idle one, stamps
that run backwards while the viewer is watching keep it, the first sighting is age zero, the strict `>` boundary, a viewer
pruned while another keeps the buffer alive, a prune write-back that spares a viewer that registered or heartbeated in the
gap, leadership loss clearing what was seen, a vanished buffer being seen afresh, and the teardown's last look comparing
values instead of reading a clock. Mutation-checked: putting the old subtraction back fails five of them. Not covered:
nothing runs the reaper thread against a real stepped clock.

2026-10-10: `stop_buffer` no longer prunes other viewers (it compared two stamps in a request worker); `_prune_stale_viewers()` and its
four unit tests are gone. The reaper ends a buffer whose drop of stale viewers leaves none (`test_the_reaper_ends_a_buffer_whose_last_viewer_went_stale...`
pins one teardown and its `abort_if`; others pin a remaining viewer, a never-registered viewer list and a viewer registering before the drop),
`test_run_stop_buffer_leaves_other_viewers_to_the_reaper...` pins a stamp far behind the shared clock being left alone, and the boundary and
integer-id tests moved onto `_stale_viewers()`. The first and last of those fail against the previous plugin code.

2026-10-19 (`timeshift_buffer` 0.8.15): that early teardown ended a buffer whose viewers' API heartbeats had failed while
their segment reads still kept the buffer-wide heartbeat moving (`docs/CLOSED_ITEMS.md`, "The timeshift reaper can end a
buffer that is still being read"). It is gone; the drop leaves the decision to the buffer-wide idle check. The test that
pinned it became `test_the_reaper_keeps_a_buffer_whose_viewers_all_went_stale_while_its_segments_are_still_being_read`
(the viewer dropped, nothing torn down over six ticks of a moving stamp);
`test_the_reaper_ends_a_buffer_whose_viewers_and_buffer_wide_heartbeat_all_went_stale_exactly_once` and
`test_the_reaper_ends_a_buffer_left_with_a_stale_viewer_once_segment_reads_stop` pin when it does end, and
`test_the_reaper_writes_nothing_back_when_the_stale_viewer_heartbeated_before_the_drop` the declined write-back. The
first three fail against 0.8.14.

2026-10-21 (`timeshift_buffer` 0.8.15, `docs/CLOSED_ITEMS.md`'s two 2026-10-18 audit entries "a corrupt buffer state
aborts the orphan scrub" and "smaller hardening"): `test_scrub_skips_a_channel_whose_state_is_not_valid_json_and_scrubs_the_rest`
pins the scrub going on past a state that is not JSON; the `test_http_server_logs_*` tests call
`_BufferHTTPServer.handle_error()` inside an `except` (a client gone is one debug line, anything else goes to the plugin
logger, nothing to stderr); `test_start_buffer_caps_max_concurrent_buffers`, `test_start_ffmpeg_caps_buffer_minutes_at_a_day`,
`test_scrub_action_caps_the_idle_timeout` and `test_reaper_caps_the_idle_timeout` (a real reaper tick) pin the three
new upper limits where each value is read; `test_is_process_alive_false_for_another_users_process_with_a_different_start_time`
pins a `PermissionError` reaching the start-time comparison, and two `test_is_process_alive_true_for_a_permission_error_*`
tests that it still means "alive" with a matching start time or nothing to compare. All but those last two fail on the
previous plugin code. Not covered: a real client disconnecting from the real server (the handler's error path is driven
directly).

2026-10-21 (`timeshift_buffer` 0.8.15, `docs/CLOSED_ITEMS.md`'s "a teardown that outlasts its grace period can delete
a restarted buffer"): `test_a_slow_teardown_leaves_the_state_of_a_buffer_started_during_its_removal` (a replacement
written while the files are removed survives the teardown's delete, against the fake Redis with the real scripts'
semantics), the `test_delete_buffer_state_if_instance_*` tests (absent, deleted, an unreadable state left alone, a
heartbeat in between retried, the plain-delete fallback without scripting),
`test_remove_channel_files_leaves_a_directory_recreated_while_it_was_removing` (a real directory recreated mid-removal
keeps its new file), `test_remove_channel_files_removes_in_place_when_it_cannot_move_the_directory`,
`test_scrub_removes_an_idle_tombstone_and_keeps_a_busy_one_and_other_dot_directories`, `test_is_tombstone_name`, and
three `test_run_stop_buffer_*token*` tests (a stale token stops nothing, with or without a `viewer_id`; a replacement
between the first read and the atomic update is caught there; the current token still stops). Six fail on the
previous plugin code (the rest test new functions or the unchanged outcome). The addon's side, sending the token, is
the glue scenario `live_stop_token`. Not covered here: a real Redis running the scripts, and a real slow removal racing a
real `start_buffer` (both checked live on 2026-10-21, see that entry). The live run found that the tombstone the removal
made, `.<uuid>.<hex>`, was not a name `_is_tombstone_name()` accepts (`.<uuid>.removing-<hex>`): the scrub test had built
its tombstones by hand. `test_a_removal_cut_short_leaves_a_tombstone_the_scrub_recognises_and_removes` takes the name
from `_remove_channel_files()` itself and fails on the code before the fix.

2026-10-28 (`timeshift_buffer` 0.8.16, `docs/CLOSED_ITEMS.md`'s "removals under the 30 s start lock let a second start
run beside the first"): under a start lock a directory is only moved aside, and removed after the release
(`_move_aside_and_remove()`, `_deferred_removals()`). The reproducer,
`test_a_start_during_a_dead_buffers_removal_reattaches_instead_of_starting_a_second_ffmpeg`, runs a real `start_buffer`
over a real directory, the fake state Redis and a fake `Popen`, expires the locks inside the removal and starts again
there: the second start must reattach, with one ffmpeg spawned. `test_every_removal_a_start_makes_runs_after_it_releases_its_locks`
(dead, stale-config and leftover-directory cases) records the locks held at each `rmtree`, as do the untracked-teardown
and orphan-scrub tests; `test_a_dead_buffer_replaced_while_starting_is_left_to_its_new_owner` covers the dead branch's
instance-checked delete; two more cover a nested deferral and a directory that cannot be renamed (removed in place at
once), and `test_an_orphan_moved_aside_but_not_removed_is_left_to_the_tombstone_scrub` the scrub's report when the
deferred removal fails (`test_the_scrub_releases_the_lock_when_removing_fails` now fails the rename too).
`test_an_orphan_whose_ffmpeg_cannot_be_stopped_is_skipped_and_the_scrub_goes_on` pins the per-entry `OSError` handling a
first version of the change dropped (found by the review). The eleven new cases fail on the previous plugin code. Not covered here: a real slow removal racing a real second start, which was checked live with a slowed `rmtree` (see that entry), not on network storage.

2026-10-28 (`timeshift_buffer` 0.8.16, `docs/CLOSED_ITEMS.md`'s "on a Redirect-profile channel the buffer's ffmpeg sends
the account's token to the provider"): `_ffmpeg_input_headers()` gives ffmpeg no `-headers` for a channel whose stream
profile is Redirect. A fake `apps.channels.models` in `sys.modules` (beside the fake JWT modules) answers the profile
lookup: a Redirect channel gets `None` and no token is minted, a proxied one gets exactly
`_stream_attribution_headers()`'s string, a failed lookup gets `None` and an exception log, and two `_start_ffmpeg()`
cases check the spawned command line itself. Four of the five fail on the previous plugin code (the proxied command
line is the old behaviour). Not covered here: Dispatcharr's real 302 and what ffmpeg sends after it, checked live (see
that entry).

2026-10-31 (the plugin's 0.8.17, `docs/CLOSED_ITEMS.md`'s "string settings are not stripped, so a pasted space breaks
storage_path or internal_base_url" and "segment_seconds has no upper limit"): `_str_setting()` returns the value
stripped, pinned by a leading space on `storage_path` and by a `_start_ffmpeg()` case whose `internal_base_url` ends in
a space and a tab (ffmpeg's `-i` URL must not carry them); `segment_seconds` is capped at `_MAX_SEGMENT_SECONDS` (20, inside
the addon's 30 s cold start), pinned by a `_start_ffmpeg()` case with 3600 on a one-minute buffer (`-hls_time 20`,
`-hls_list_size 3`). All three
fail on the previous plugin code.

2026-10-31 (the plugin's 0.8.17, `docs/CLOSED_ITEMS.md`'s "a Redis outage logs a traceback per file-server request",
"a symlink loop under storage_path drops a file-server request", "a port that cannot be bound is logged as an error on
every plugin call" and "the Streams network allowlist applies to the viewer's address"): in `test_http_handler.py`, a
real symlink loop at the storage root and under a channel directory is 404 to GET and HEAD with no `handle_error`
traceback (on Python 3.12, where `resolve()` raises; 3.13 reaches the same 404 through the file check), a `Path` whose
`resolve()` raises pins the catch on any Python, and a `_get_buffer_state` raising a non-built-in connection error or a
`ValueError` is 503 three times with one log line and no heartbeat. In `test_timeshift_buffer.py`, three binds on a
held port log one error and two debug lines and a bind that works clears the throttle; `_LogThrottle` (the reaper's
once-per-interval rule for failures outside its loop) is tested with a fake clock for the count, a new key and
`reset()`; `_buffer_failed_message()` names a 403 in ffmpeg's log (the two lines ffmpeg's HTTP input writes) and keeps
the provider hint otherwise. The four behaviour tests fail on the previous plugin code; the helper tests have no
previous version. Not covered here: Dispatcharr's real network-access check and a Redis failure inside a real worker,
both checked live on 2026-11-01 (see those entries).

2026-11-02 (still the plugin's 0.8.17, `docs/CLOSED_ITEMS.md`'s "The live heartbeat carries no access token"): a
heartbeat whose `access_token` names a replaced buffer is answered `fatal` and leaves the state as it was, one with the
current token is recorded, and a replacement written while `get_live_manifest` builds its manifest is left exactly as
written (the caller is not added). The first and third fail on the previous plugin code.

2026-11-03 (still the plugin's 0.8.17, `docs/CLOSED_ITEMS.md`'s "timeshift_buffer: the 1440-minute cap makes manifests
heavy"): `_compute_segment_counts()` stops at `_MAX_VISIBLE_SEGMENTS` (7200) for a day of 2- and 1-second segments and
for 241 minutes of 2-second ones, and not for exactly 7200 or a day of 20-second segments; a `_start_ffmpeg()` case
with 1440 minutes of 2-second segments spawns `-hls_list_size 7200` and logs one warning naming the 240 minutes it
buffers, and one at exactly the cap logs none. The day cap's own `_start_ffmpeg()` case moved to 20-second segments so
the day still binds there. The first two fail on the previous plugin code.

2026-11-03 (still the plugin's 0.8.17, `docs/CLOSED_ITEMS.md`'s "timeshift_buffer: a start parked by another
greenlet's blocking work can outlive its start lock"): `_renew_start_buffer_lock()` extends a lock it still holds by
script, reports one taken by someone else or expired as lost without touching it, falls back to GET-then-EXPIRE when
Redis refuses scripts (a `NoPermissionError` subclass, bytes from Redis) and lets a connection error through. Through
`run()`: a start that lost either lock (the channel's or the slot's) before the spawn answers retryable with nothing
spawned, stopped or written and both locks released; one that lost either after the spawn stops its own ffmpeg (by pid
and start ticks) and writes no state; one whose renewal raises after the spawn stops its ffmpeg and raises; and one
still holding both renews them in order before the spawn and before the state write. `_start_ffmpeg()` has written its
owner file by its first `_shared_now()` call. The `start_locks` fixture and the tests' own run helper gained a renewal stub
(the fixture answers from its held set, the helper yes by default). All nine fail on the previous plugin code. From the branch's review:
`_start_ffmpeg()` reads the attribution headers before the reap and the clear; a reap that stopped something and finds
the locks gone raises `_StartLocksLost` with nothing spawned and the directory as it was, and through `run()` that is
a retryable answer with nothing written; a reap that stopped nothing does not ask; `_write_owner_file()` leaves a file
naming another running ffmpeg and warns, and replaces one naming a dead ffmpeg or its own. Five of those six fail on
the first version of the fix (the sixth pins what did not change). Not covered: real gevent parking, checked live instead on
2026-11-03 (that entry).

2026-11-04 (still the plugin's 0.8.17, `docs/CLOSED_ITEMS.md`'s "timeshift_buffer: a stop from the last listed viewer
ends a buffer another viewer is still reading"): `_viewer_id_from_query()` (named for the request path until
2026-11-26) reads a file-server request's `viewer_id` param (the first of several, percent-decoded) and ignores an
empty one or one over 128 characters;
`_touch_heartbeat()` refreshes the named viewer's own stamp as well as the buffer-wide one, only the buffer-wide one
for a request that names nobody, and does not add back a viewer stopped moments ago. `_apply_read_heartbeat()` writes
nothing for a request whose token names a replaced buffer (also through `_touch_heartbeat()`), and adds a new viewer
only below 32 while still refreshing listed ones (until 0.8.25, below). The sweep's scenario end to end:
viewers A and B, five reaper ticks over 75 s, each applying the reaper's own prune write-back, in which only B's
heartbeat action lands and A only reads segments, then B stops; A stays listed and the buffer is not torn down. The
scenario, the stamp test and the replaced-token read fail on the previous plugin code (the scenario at its teardown
check).

2026-11-09 (the plugin's 0.8.18, `docs/TIMESHIFT.md`'s "Every audio track, not just the first"): `_build_ffmpeg_command`
maps `0:v:0?` and the audio spelling it is given, and sets `-max_interleave_delta 100K`, all after `-i`; with no
spelling it is 0.8.17's argv plus `-sn`. The spelling comes from `_usable_audio_map()` (ffmpeg 6.1 and 8.1 each read only
one of `0:a:u?`/`0:a:u:?`): `_audio_map_maps_audio()` needs both streams listed under ffmpeg's `Stream mapping:` output (pinned on
real 6.1 output, including the default-pick fallback that maps one stream after skipping an invalid spelling),
`_select_audio_map()` takes the first that works, None when every one answered no, and "unset" when one could not
be tried; the cache probes once and warns once, a probe that could not run (timeout, fork failure) is not kept and
the next call probes again, a missing ffmpeg is a plain no, and on CI's ffmpeg exactly one spelling passes. `_start_ffmpeg()` re-checks the start locks after a first probe
and spawns nothing when they are gone, and does not ask again once probed; an autouse fixture pins the spelling for
every other `_start_ffmpeg()` test. Ten real-ffmpeg tests (same
skip-unless-`REQUIRE_FFMPEG` guard as the continuity-counter one, plus ffprobe, which CI's `ffmpeg` package ships) run
the plugin's own argv, with the spelling its probe picks, over generated streams: two audio languages and a data track give video, both languages in order
and no data stream; an audio-only source keeps both tracks; a source whose second audio PID is stripped (declared in
the programme map, never sent) still starts with the real tracks; a DVB subtitle stream and a teletext stream (raw
`dvbsub`/`dvbtxt` input, the bytes are in the test) each still start, without the subtitle; a long-GOP source cut
with no keyframe after the cut keeps its video; of two video renditions only the first is buffered; a video-only
source starts (the map's `?`); and the fallback argv starts a teletext source (its `-sn`). The last two fail on plain
`0:a:u` and on the fallback without `-sn`. Checked by
hand against earlier argv: on 0.8.17's the argv, two-language, audio-only, DVB subtitle (one audio track) and teletext
(the WebVTT failure, a pre-existing bug) tests fail; on the branch's first version (`0:v:u? 0:a:u? 0:s:u?`) both
subtitle tests, the mid-GOP one and the two-rendition one fail; the stripped-PID test fails on a plain `0:a?`. Not
covered: ffmpeg 8.1's side of the spelling split (CI has 6.1; the same source matrix was run in Dispatcharr 0.33.0's
container and live, `docs/TIMESHIFT.md`), and whether `-max_interleave_delta` shortens a real start (neither a stream
that stops after 0.3 s nor one never sent showed a holdback locally, so that flag rests on Dispatcharr's own finding).

2026-11-10 (still 0.8.18, `docs/TIMESHIFT.md`'s "A video stream that is declared and never sent"): the one restart
without the audio map. `_should_restart_without_audio_map()` (pure) is due at `_unsent_video_restart_due_seconds()`
and not a tenth before, never without ffmpeg's "Could not find codec parameters ... (Video:" warning (an audio
stream's does not count), once restarted, on the fallback argv or without a usable start time; the due time is pinned
for nine segment lengths and, for every length up to 18 s, leaves the restarted ffmpeg its 6 s plus a segment inside
the addon's 30 s. `_start_ffmpeg()` records its audio map and only the username and client address of its params
(never the `-headers` string), and with `use_audio_map=False` neither probes nor maps. `_restart_without_audio_map()`,
with an in-memory state store, the start-lock fake and a fake Popen: it marks the state restarting before the kill,
kills the old ffmpeg with SIGKILL, spawns one without `-map` whose headers are built from the stored params, and
adopts it with the viewers, heartbeats and access token kept, `restarted_from` set and the marker gone; it does nothing
while the channel's start lock is held, when the state is another instance, stopping or already restarted, once
`live.m3u8` exists, or for a storage path or port the buffer does not run on; a buffer marked stopping or deleted
while the new ffmpeg spawns gets that ffmpeg stopped, not adopted; a lock lost after the kill or a failed spawn clears
the marker. Through `Plugin.run("get_live_manifest")`: the overdue poll restarts and answers "not ready" (not fatal),
the next still-empty poll does not restart again, a start one second short of due is left alone, another viewer's poll
of the dead instance under a fresh marker (or after the adoption, holding the old state) answers "not ready" and
leaves the buffer, and one under a marker 31 s old tears it down as before. `_teardown_following_a_restart()` follows a
stop read before the adoption to the new ffmpeg and not into an unrelated instance. One real-ffmpeg test, on a stream
whose video PID's packets are removed: the mapped argv cuts only at the end of the input, the restart's argv cuts on
time with audio only, and the trigger's pattern matches this ffmpeg's warning. 24 of the 26 fail on the previous
plugin code (the "merely slow" guard and the run-out marker pass on both). The end-to-end runs with real ffmpeg over
HTTP are in the closed entry, not CI.

2026-11-13 (still 0.8.18, `CLOSED_ITEMS.md`'s "`timeshift_buffer` reaps a buffer that has not written its first
playlist yet as idle"): a `get_live_manifest` poll answered "not ready" refreshes `last_heartbeat` and the caller's own
stamp (`_touch_after_manifest_poll()`, shared with the answered poll), does not register the caller on a replacement
started while it was answered, and does not bring back a buffer torn down meanwhile. The first of the three fails on
the code before the fix; the other two pin the guards it shares with the answered poll. The reaper's side was checked
live, not here.

2026-11-13 (still 0.8.18, `docs/TIMESHIFT.md`'s "A stream switch that changes the video format (0.8.18)"): the
restart after a stream switch. Pure: `_stream_switch_step()` records a first sighting (or follows it when the proxy
switched after the buffer started), waits until a switch is the settle time old, restarts then, does nothing for the
same id, no id, a buffer stopping or one mid-restart, and thaws a buffer held for a switch that went back or whose
proxy channel went away; `_upstream_stream()` reads `stream_id` and `stream_switch_time` from
`live:channel:<uuid>:metadata` (bytes or str, an unreadable time as None, a Redis error as nothing);
`_switch_settle_seconds()` is the proxy's offset (6 s outside Dispatcharr) plus the margin; `continue_playlist` adds
`append_list+discont_start` and nothing else; `_dead_only_for_a_restart()` holds a dead ffmpeg as not ended while the
same instance is marked or once the adopted state names it; `_stream_limit_blocks_reconnect()` is true for a limit
that counts every connection and false with no limit, an unknown account or same-channel connections ignored;
`_stray_segment_names()` picks only `seg_N.ts` files below the first listed segment by more than the threshold.
With the restart rig (`_SwitchRig`: a playlist, segments and an owner file on disk, `os.killpg` recorded): the old
ffmpeg is frozen, the new one spawned with the append flags and the audio map, and only then the old one killed; the
directory is kept, the owner file passes to the new ffmpeg, and the adopted state has the new id,
`playlist_continued`, `restarted_from`, the token, the viewers and `input_params`; a new ffmpeg that exits inside the
overlap leaves the old one resumed, the owner file back on it and the switch recorded as handled; a failed spawn and a
lock lost before the spawn resume the old one; a buffer stopped during the restart has both ffmpegs stopped; a buffer
already restarted without the audio map stays on ffmpeg's own pick; an account whose limit counts the reconnect gets
no restart and the switch recorded; nothing happens for an id already followed, before the first playlist, for a dead
ffmpeg, a buffer stopping, another instance or a held start lock. Through `Plugin.run("get_live_manifest")`: the first
poll records, a switch too recent holds the ffmpeg once (SIGSTOP) and does not restart, the settled poll restarts once
and clears the hold, a later poll does nothing, a switch that goes back resumes the held ffmpeg, a limited account is
never held, an ended buffer is not restarted, and a poll between a kill and the adoption is not told "ended".
`_stop_ffmpeg()` resumes a stopped ffmpeg after its SIGTERM; `_is_stopped()` reads a real `sleep` process stopped and
resumed. The reaper's sweep deletes only a continued playlist's strays, not those of a buffer never continued or of
state from before 0.8.18. Two real-ffmpeg tests: the plugin's argv on an H.264 source, then the restart's argv on an
MPEG-2 source, gives one playlist numbered on, a discontinuity before the first new segment and the new segments in
the new format; and on a list that overflows, the segments the first ffmpeg kept past its list survive the
continuing one (the bug) until the sweep removes exactly them. `input_params` is now kept for every buffer (two
assertions changed with it), and the audio-map restart runs through the shared core with its tests otherwise
unchanged. From the second review: a stale `restarting_since` no longer stops a step, a switch less than the settle
time before the start is followed, a Redis error reading the proxy is "unknown" and leaves a held buffer held, a lock
check that raises after the hold resumes the old ffmpeg, a settings change resumes and records instead of holding, no
resume during a restart's overlap, a limit with unreadable settings blocks, and the settled poll starts one background
restart per channel and worker (`_InlineThread` runs it inside the poll for the tests). Kodi following the new format,
and the proxy's behaviour behind each guard, were checked live, not here.

2026-11-13 (still 0.8.18, `docs/TIMESHIFT.md`'s "Only Kodi 22 pays for the hold"): `_resolve_kodi_version()` takes
a plain int from 1 to 999 and nothing else (no string, bool, float or 0); `_record_viewer_kodi_version()` records a
viewer's version, forgets it when a later start sends none, and drops entries for viewers no longer listed (kept
from 0.8.19, below);
`_stream_switch_needs_hold()` is false only when every listed viewer is known to be on Kodi 21, and true for one on 22
or later, for a viewer whose addon did not say and for a buffer with no viewers. `start_buffer` records the version on
a fresh start and on a reattach. Through the switch rig: a buffer watched only from Kodi 21 is not held while the
switch settles and the settled poll restarts it as usual (the restart's own SIGSTOP, spawn, kill; fails without the
check), and a Kodi 22 viewer beside a Kodi 21 one still gets the hold. On the addon side, the glue scenario
`live_stop_token` checks `start_buffer` carries the version the stub Kodi reports (`kodi_stub.cpp`, `pvr_stub.cpp`).

0.8.19 (`docs/TIMESHIFT.md`'s "A disable or delete reaches every worker"), against `_FakeReaperRedisClient`: a reaper
that finds a stop token its worker has not adopted (none adopted, or an older one) stops this module's file server and
returns without taking leadership, reaping, scrubbing or waiting out another tick, whether or not another worker
leads, and one that finds no token or the adopted one reaps and scrubs as before; `stop()` writes a new token before
its teardown and another at its end for `disable`, `delete`, `shutdown` and no reason, none for `reload`, and still
tears down, scrubs and stops the listener when the writes fail; `run()` adopts the token before ensuring either
thread, and keeps the one it had when Redis cannot be read. From the branch's two review rounds: an action that runs
during the teardown (in the stopping worker, so the real `_ensure_reaper_running()` starts a reaper there) adopts the
first token, and the token `stop()` leaves is one it never adopted; it fails on both earlier versions of the branch. A
reaper whose server-lock re-check finds the token adopted meanwhile keeps the listener and finishes its tick; it fails
on the second version. Six of the nine test behaviour 0.8.18 lacked; the no-new-token, reload and failed-read cases pin
behaviour it already had. That every other worker's listener and reaper go away after a disable or delete was checked
live across several workers (`docs/CLOSED_ITEMS.md`'s entry), not here.

Also 0.8.19, two LOW findings from the 2026-11-14 sweep (`docs/CLOSED_ITEMS.md`): against `_FakeStateRedis`, a last
viewer's stop whose teardown a stream-switch restart's adoption lands just before follows the restart and stops the new
ffmpeg (it answered "still active for other viewers" and stopped nothing), and one whose adopted state has a viewer
again leaves it running. `_record_viewer_kodi_version()` now keeps other viewers' entries, listed or not, and
`stop_buffer` forgets the stopping viewer's (`_forget_viewer_kodi_version()`); through `Plugin.run`, a Kodi 21 viewer the
reaper pruned keeps its version across another device's start and its own re-adding poll, so the buffer is still not
held for a switch. Five tests fail on the previous plugin; the "has a viewer again" case passes on both.

2026-11-18 (still 0.8.19, `docs/TIMESHIFT.md`'s "The manifest from the file server (0.8.19)"): the file server's manifest
route, over a real loopback socket in `test_http_handler.py` with the poll itself monkeypatched: a good token gets the
poll's answer as JSON (with this request's viewer, token and the process's latest settings, marked as from the file
server, and no second state write), the plugin's error answers pass through as a 200, a missing or wrong token or an
unknown buffer is a 403 with no poll, a non-canonical uuid or any other path is an ordinary file request, HEAD is not
served, and a poll that raises or a token that cannot be read is a 503 (logged without the token). In
`test_timeshift_buffer.py`: the action's answer names the route, and a poll from the file server adds a new viewer only
below the read cap, refreshes a listed one and writes nothing for a replaced buffer's token, where the action adds one
whatever the count, both for the write alone and for the whole poll (`_answer_live_manifest_poll()` with only the
manifest build mocked, which fails with the flag dropped on its answered path). The route's settings come from the
latest action through Redis (`_publish_settings()`, `_route_settings()`), falling back to the process's own copy
before anything is published, for a value that is not JSON and while Redis is down, where publishing never raises.
`start_buffer`'s answer names the route too (`_manifest_route_fields()`), both on a new start and on a reattach, so the
addon's cold-start polls can go there.

2026-11-20 (still 0.8.19, `docs/TIMESHIFT.md`'s "Subtitles and teletext in the buffer (0.8.19)"): the `segment` muxer.
`_build_ffmpeg_command()` writes `-f segment -segment_format mpegts -individual_header_trailer 0`, the list size, `+live`
and the start number, nothing of the `hls` muxer's and no `-segment_wrap`, and maps the subtitle streams in the audio
map's spelling (`0:s:u?` beside `0:a:u?`, `0:s:u:?` beside `0:a:u:?`); with no audio map it is exactly 0.8.18's
fallback argv on the `hls` muxer plus `-start_number`. Real ffmpeg (the `REQUIRE_FFMPEG` guard): the continuity test
runs on both argvs; a DVB subtitle and a teletext stream are now in every segment, beside both audio tracks, with no
continuity break; a 10 s GOP joined 4 s before its next keyframe keeps its video; a join with no keyframe after it and
a video stream never sent both make the mapped argv exit with the probe's warning and "dimensions not set", which
`_should_restart_without_audio_map(alive=False)` takes at once (not for either line alone, a 403, a buffer already
restarted or on the fallback), and the fallback argv buffers both (video in the first, audio in the second); every
segment file stays on disk until the reaper's sweep, which keeps the list and its margin; and a restart on an MPEG-2
source after an H.264 one, through `_carry_playlist_over()` and the start number it returns, lists one run of
sequences with the new format after the old, on both argvs. Pure and on `tmp_path`: `_carry_playlist_over()` writes
`earlier.json` (no temporary file left) and numbers past the highest file on disk or else past the last listed, and
keeps the old `earlier.json` when the playlist cannot be read; `_listed_segments()` puts the carried-over entries
first across the skipped number, lists nothing twice before the new ffmpeg's first playlist, trims to the window, and
carries two earlier runs after a second restart; it numbers by file name, where the segment muxer wrote
`#EXT-X-MEDIA-SEQUENCE:0` for `seg_00003.ts` (`_numbered_by_filename()`, a list of other names left as listed);
`_parse_earlier_segments()` drops what is not JSON, not a list, not a segment name, out of order or of the wrong types;
`_listed_limit()`. `_get_live_manifest()` serves the carried-over segments first with their offsets, and a new
`earlier.json` is read although `live.m3u8` is unchanged (the cache key). The sweep runs for every buffer and counts
its margin from the first carried-over segment. The stream-switch rig now checks the start number spawned (2, past the
old playlist's two segments) and `earlier.json`; `playlist_continued` is gone. Through `Plugin.run("get_live_manifest")`:
a mapped start whose ffmpeg exited with the refusal at the end of a log whose head is 5,000 decoder errors is
restarted on the `hls` fallback and answered "not ready" 7 s in, and one that exited on a 403 is torn down as fatal,
as before. From the branch's review: the mapped argv carries `-fflags +flush_packets` before `-f`; `_listed_segments()`
ignores `earlier.json` with no limit; and a buffer with a playlist whose adopted switch-restart ffmpeg exited on the
refusal is restarted once on the `hls` fallback with `-start_number` past its segments and `earlier.json` written,
answered as not ended, where one that exited for another reason, was already restarted or is on the fallback stays
ended. A reaper tick over three idle buffers whose middle one raises in its viewer prune still sweeps all three,
tears down the other two and runs the orphan scrub, with one log entry naming that channel; three ticks over two
failing channels log each once; and `_iter_buffer_states()` skips a state whose channel is a list or a dict (all three
fail on the code before `_reaper_tick_buffer()`'s per-buffer guard). The behaviour tests fail on the previous plugin code (most argv tests also on its signature, which lost
`wrap_segments` and `continue_playlist`). Not covered: ffmpeg 9.0.2's side (the container matrix and the live check
are in the closed entry), and the reaper's 15 s cadence itself.

0.8.20, two LOW findings from the 2026-11-21 sweep (`docs/TIMESHIFT.md`'s "A start that races a disable, and settings
that reach every worker"): a buffer registered between `stop()`'s first scan and its last token is torn down after
that token; a `start_buffer` that finds the token changed since its worker adopted stops its own buffer after the
state write (holding the start lock), and one that finds it unchanged, or cannot read it twice, keeps it. The reaper's
getter returns the settings another process published over its own copy, and every reaper tick, leader or not,
restarts a running listener whose storage path or port the settings have moved off and leaves one that matches; a
listener that is not running is never started. From the branch's review: the start's check reads the token again after
one failed read and keeps the buffer only when both fail; `_route_settings()` falls back to the newest settings the
process has seen (published by its own action or read from the key) when the key is unreadable or gone, not to its own
older copy; a reaper whose stop event is set restarts no listener, and closes one it bound while the event was set;
and the orphan sweep finds a listener an old reaper bound just before its event was set. Each fails with its fix
reverted. The four stop-order tests now expect the second scan, and the manifest route's settings test the new
fallback. Every new test but the controls fails on 0.8.19.

0.8.20 also: the manifest's segment list is built once per change and reused (`docs/CLOSED_ITEMS.md`, "`timeshift_buffer`:
an unchanged manifest is rebuilt and re-serialized on every poll"). `_manifest_offsets()` (cumulative offsets and the
totals, an empty list), `_without_newest_segment()` and `_with_newest_segment_resized()` (each equal to a rebuild of
the changed list, a new list, the old one left as it was; an empty list unchanged) and `_encode_manifest_answer()` (the
spliced body decodes to the answer, the segment JSON is kept on the list and reused, plain JSON for any other answer)
are pure. On a real directory: an unchanged playlist returns the same list object; a newest segment that grew gives a
new list with the new size and total, stored for the next call; a changed playlist builds a new list; a newest segment
gone on the fast path is left out of the answer and not stored. The two tests that seed the cache now seed the new
entry shape. Mutation-checked: rebuilding on every call, not storing a resized list, not keeping the JSON and skipping
the fast path's newest-segment re-stat each fail at least one test (the last also the existing re-stat tests).
The manifest route's own test (`tests/test_http_handler.py`) sends a built list through the threaded file server: the
body decodes to the answer, `Content-Length` matches and the list keeps its JSON; it fails with the route back on plain
`json.dumps()`, which no other route test notices (they answer with a plain list).
Measured with a standalone script, not in the suite: a warm poll (manifest and body) went from 3.3 to 0.08 ms at 1,800
segments and from 13.3 to 0.72 ms at 7,200, the body the same JSON when decoded (the segment list moved last).

0.8.21: the manifest's segment entries carry the four fields the addon reads, compact JSON kept as bytes, and the file
reads outside `_manifest_cache_lock` under a per-channel lock (`docs/CLOSED_ITEMS.md`'s three 2026-11-30 manifest
entries). `_manifest_segments()` replaces the offsets builder, its test pinning the exact entry shape; the encoding
tests check compact bytes. Five tests on a real directory pin the locking: one channel's rebuild held inside
`Path.stat` while another channel's manifest answers (fails on 0.8.20), two polls of one channel during a held cold
rebuild reading its files once (fails without the per-channel lock), a rebuild not stored over an entry dropped or
replaced meanwhile and a resize not stored over a list stored meanwhile (these three fail when the store ignores
whether the entry moved on, and fail rather than hang on 0.8.20: the tests' stand-in requests take the lock with a
bounded wait), and a new buffer instance's rebuild replacing the old instance's entry.

0.8.21 also (2026-12-01): the manifest route's ETag and 304 (`docs/CLOSED_ITEMS.md`, "An unchanged live manifest is
still sent in full"). `_encode_manifest_answer()` now returns the body and its tag (the existing encoding tests
take the body); the tag is quoted hex; the same for equal bodies built from different lists and for a poll answered from the kept JSON and digest; different when any field outside the list
changes (`ended`, the message, the port, the route name, a total, the media sequence) and when the list changes (a
newest size that settled, a new segment, one rolled off, a duration); and absent, with plain compact JSON, for an
answer without a `_SegmentList`. `_if_none_match_matches()`: a table of exact, weak, listed, `*`, unquoted, case and
empty headers, and never a match without a tag. Through the threaded file server (`tests/test_http_handler.py`): a 200
carries the tag and a repeat with it gets a 304 with no body, the tag and `no-store`, after the poll ran a second
time; a changed answer gets a 200 with a new tag; an error answer gets no tag and a 200 even to `*`. Measured with a
standalone script, not in the suite: the warm poll costs the same with the tag (18.6 and 22.6 us at 1,800 segments,
42.5 and 42.6 at 7,200, within the noise), against 211 us to hash a full default body per poll.

0.8.20 also, two behaviour-preserving refactors from the 2026-11-22 sweep (`docs/CLOSED_ITEMS.md`,
"Structural refactors in `timeshift_buffer`").
`_setting()` reads each default and range from `_SETTING_SPECS`, in place of 23 call sites that each wrote them out.
The table is pinned to the values those call sites used (a literal copy in the test, so a changed default or range fails
it); every setting falls back to its default when unset or unusable, every number is clamped
to its range and every text is stripped, and `Plugin.fields` shows the table's defaults (one table test per setting).
`_start_lock()` replaces six acquire/try/finally blocks: the token while the block runs and the release after it, also
when it raises; None with no release when another holder has the lock; and, beside `_deferred_removals()`, the release
before the removals. The six blocks were rewritten mechanically with their bodies unchanged, and the existing suite
(start, restart, teardown and scrub contention) passes as before. Mutation-checked: no release on an exception, a
release without a token (four existing contention tests fail too) and a resolver that does not clamp (four existing cap
tests too).

0.8.20 also, fewer Redis round trips per file-server request (`docs/TIMESHIFT.md`, "Fewer Redis round trips per
file-server request (0.8.20)"). Counted through the threaded file server against a counting fake Redis, with the real
state functions (`tests/test_http_handler.py`): a segment read is the token check's GET and the heartbeat's EVAL, a
manifest poll those two and the stream-switch HMGET with no settings read, and a viewer registered between the token
check and the heartbeat survives (the EVAL is refused, the state read again and written once more).
`_update_buffer_state(initial=...)`: a current initial is written with no GET and the caller's dict left as it was; an
out-of-date one is refused and re-read; one whose state was deleted meanwhile ends "absent"; a plain dict without its
text is read again; and once this Redis has refused the script the initial is not used. `_shared_clock_reading()` is
pure (carried forward, too old, a monotonic clock going back, another client), and `_shared_now()` asks Redis once per
interval, at once for a new client and again after a failed reading. The existing token-check tests now expect the
state or None, and the test fakes of `_update_buffer_state()` take the new keyword. Mutation-checked: ignoring
`initial` (five tests fail), handing `mutate` the caller's dict, using `initial` after a refused script, reading the
clock on every stamp (four), reading the settings on every poll and a token check that answers True all fail at least
one test. The plugin integration scenarios (`tests/glue/plugin_integration/`, two worker processes and a real ffmpeg)
pass unchanged.

2026-11-26, still 0.8.20: the rest of the sweep's structural refactors (`docs/CLOSED_ITEMS.md`, "Structural refactors in
`timeshift_buffer`"), all behaviour-preserving. `_parse_proc_pid_stat()` is the one parser of a `/proc/<pid>/stat` line
(state and start ticks; the tests of the two parsers it replaces now run against it), `_start_ticks_differ()` and
`_pid_taken_by_another_process()` the one "still ours" check (a table of known and unknown start times, `/proc` read
only when a start time was recorded, and `_signal_tracked_ffmpeg()` and `_stop_ffmpeg()` leaving a recycled pid alone),
and `_is_stopped()` reads through `_read_proc_pid_stat()`, so a stub of it decides (the real-process test is unchanged).
The zombie check is pinned through `_is_process_alive()` for each state letter. `_claim_reaper_leadership()` takes a
free lease, renews its own (text or bytes) and leaves another's; `_LogThrottle.reset()` returns the count it drops,
which the reaper's recovery line reports (the loop's three error-throttle tests pass unchanged). `_parse_request_url()`
decodes the path and splits the query and raises on what `urlparse()` rejects; through the real file server a segment
GET, a HEAD and a manifest poll each parse once; a handler parses again for a new `self.path`; and for a rejected path
the manifest route and the viewer id still answer none while the path resolution and the token read raise (until
the 400 below, the same day).
`_still_running_instance()`: one table of states (stopping true, truthy, false, 0 or None; another pid or start time),
driven through each of the seven former sites -- the closures `mark`, `record`, `freeze` and `handled` captured from
their own functions, `adopt` through the restart rig, and the two locked restarts' own checks -- passes on the code
before and after; each closure's extra condition is pinned beside it. Also `_expected_text()` and
`_eval_unless_refused()` (no `eval`, a ResponseError or its NOPERM subclass, any other error raised). The three
body-deadline tests of `tests/test_http_handler.py` no longer wait on the wall clock: the plugin's `time` is a stand-in
whose monotonic clock the test moves past, or to just before, the deadline, the socket timeouts stay real, and a client
already cut off reads the rest at full speed. Mutation-checked: without the body deadline all three fail, without the
per-chunk clamp the stalled-write test fails. The suite went from 884 tests in about 35 s to 935 in about 22 s on one
machine. Run as two processes, the two files had taken the same total time as one, so separate processes would not have
halved it; the three tests' wall-clock waits were most of what was saved.

2026-11-26, still 0.8.20: a request target `urlparse()` rejects is answered 400 (`docs/CLOSED_ITEMS.md`'s entry).
`tests/test_http_handler.py` sends `GET` and `HEAD` with three such targets (bare, naming a real segment with its
valid token, naming the manifest route) over a real socket: `HTTP/1.0 400 Bad request`, no traceback line, one debug
line, no read of the buffer's state, no heartbeat; then a well-formed request on the same server is served. All 7 fail on the old handler. The unit
test of the readers behind the entry points now expects each of them to raise, since none is reached with such a
target.

2026-11-29, still 0.8.20: three bug-sweep fixes (`docs/CLOSED_ITEMS.md`'s entries). `tests/test_http_handler.py` sends
`GET` and `HEAD` for four over-long names (a long `seg_` name, which still matches the servable pattern, a long other
name, a long directory, a long name under a file) and expects 404 with no traceback and no heartbeat; the first three
dropped the connection before. `tests/test_timeshift_buffer.py` makes the state write after a fresh spawn raise and
expects the error to propagate with that pid stopped and both start locks released, and runs the stream-switch restart
thread inline (returning and raising) and expects `_close_thread_db_connections()` after it both times.

2026-12-18, still the unreleased 0.8.22, from the 2026-12-18 test-effectiveness sweep (each test checked to fail on the
break it targets):
- `/<A>/../<B>/seg.ts`. Both `_resolve_url_path()` directly and the file server, with A's token, refuse it (404). The
  token is checked against the first component and the path resolves inside `storage_path`, so the literal `..` guard
  is the only thing stopping one channel's token from reading another channel's segments. Removing it passed the whole
  suite. Its docstring, which called it redundant with `resolve()`, now says why it is not.
- The log redaction with a real token's shape (`token_urlsafe`, with `-` and `_`), compared exactly. The handler's
  log test also requires nothing after `token=REDACTED`: a redaction stopping at a non-word character, or after eight
  characters, passed before.
- The file server refuses a prefix of the token, its first character, and the token with a character added (403).
- A `Range` answer read to EOF on a raw socket carries exactly the range's bytes. `http.client` stops at
  `Content-Length`, so the existing tests could not see a server sending the whole file after a 10-byte header.
- The shipped `request_deadline_seconds` (10), `max_connections` (256) and `max_connections_per_client` (64). The
  server tests subclass with small values.
- `_iter_buffer_states()` skips a key whose value vanished between the listing and the read. `json.loads(None)` raises
  `TypeError`, which the `ValueError` clause does not catch.
- Tombstone near misses (`.<uuid>.removing-<hex>.bak`, 36 dashes in place of a uuid): `_is_tombstone_name()` rejects
  them and the scrub keeps them. The scrub `rmtree()`s what it takes for a tombstone.
- `start_buffer` on a dead buffer whose conditional state delete answers `contended` (as well as `replaced`) backs off
  retryable, without removing files or starting ffmpeg.
- `_parse_earlier_segments()` skips a four-field entry (unpacking raised) and a repeated sequence.
  `_merge_listed_segments()` drops a carried-over entry with live.m3u8's first sequence.
- `_write_owner_file()` stays best effort when the rename is refused (`PermissionError`).

2026-12-19, from the test-robustness sweep: an autouse fixture (`_only_our_own_processes_in_proc`) answers
`_read_proc_pid_stat()` for this process and its own children only, so the tests that use literal pids (1111, 1234,
4242) and stub `os.killpg` no longer read whatever real process holds that pid. A stopped one there (state `T`) made
`_stop_ffmpeg()` send an extra `SIGCONT` and ten tests fail; they pass under a fake `/proc` that answers every unused
pid as stopped.

Left untested on purpose:
- The body deadline's `remaining / body_min_rate_bytes_per_second` term. Only a timed slow reader shows it, which would
  be a flaky test.
- The `%zone` strip in `_client_key()`. Python 3.9 and later parse a scoped IPv6 address and drop the scope from the
  /64, so the case in `test_the_per_client_key_groups_an_ipv6_host_by_its_64` passes either way.

2026-12-19, still the unreleased 0.8.22, from the eight-part sweep's fuzzing (`CLOSED_ITEMS.md`, "The plugins raised on
malformed action parameters..."), each test failing without its fix: an unencodable `access_token` is a mismatch, not a
`UnicodeEncodeError`; `run()` treats `params` that is not an object as empty; a `username` or `client_ip` that is not a
string is absent, not an `AttributeError` before the best-effort block; and the damage-tolerant readers keep their
promise on deeply nested JSON (`_iter_buffer_states()`, `_parse_earlier_segments()`), an integer `started_at` too large
for a float (`_read_owner_file()`), a segment name with thousands of digits, 19 digits or non-ASCII digits
(`_numbered_by_filename()`, `_stray_segment_names()`) and a playlist name with a NUL (`_get_live_manifest()`).

2026-12-23, 0.8.23 (`CLOSED_ITEMS.md`, "A Redis failure at a timeshift restart's adoption write leaves the new ffmpeg
running untracked"): a test helper makes the write that names the new ffmpeg fail. Not stored: on both restart rigs no
ffmpeg is left alive, the marker is gone and the error propagates; with Redis gone for good from the spawn on, the new
ffmpeg is still stopped. Stored with the reply lost, or resent and refused: the new ffmpeg is kept and the restart
succeeds, unless a stop marked the buffer in between.

2026-12-23, still 0.8.23 (`docs/TIMESHIFT.md`, "A disable on a modular install (0.8.23)"): the sweep after a stop token,
on real directories with the processes and the clock faked. It ends the leftovers whose ffmpeg runs here at the first
look, removing files only after the lock is released, waits for a state the stop has not deleted yet, and leaves a
buffer with state, one whose state is unreadable, one whose start holds the lock, one whose state lands just before the
lock is taken, one whose ffmpeg is not in this container (another install's, a review finding; waited for while it has
state, since a poll may be replacing it) and any directory without an owner file. A folder the stop renamed but could
not empty is ended too, once idle if its ffmpeg is not here. A Redis error is retried, a removal that fails is tried
once, and the sweep is not on the reaper's thread. An action that adopts a token new to its worker starts one as well, a
fresh import's first action included, and an adopted or expired token starts none.

2026-12-23, still 0.8.23, deleting in the background: a stop answers while the removal is held up, with the channel's
name and state free, and the files go afterwards on a daemon thread; every action but the scrub hands its removals over,
also when it raises, and one with nothing to remove starts no thread; without a thread to be had they go at once; the
scrub action and the plugin's own stop on a disable delete before they return, and the scrub reports a directory once.
The other tests run such removals at once (the `background_removals` fixture).

2026-12-25, 0.8.24 (`docs/TIMESHIFT.md`, "A first packet with no timestamp (0.8.24)"): a generated stream with its own SPS
and PPS put in front of its first keyframe in a packet without a timestamp, as Dispatcharr 0.35 sends it, must be buffered
to its end on both argvs by the real ffmpeg. Each case runs the same stream without the added options as its control,
which must fail with "first pts and dts value must be set": a first version joined between keyframes, and that control
passed. A second test buffers a healthy stream on both argvs and compares every video timestamp, counted from the first
audio packet, with the source's: it fails without `-time_base:v`, which the first test cannot see.

2026-12-25, 0.8.25 (`CLOSED_ITEMS.md`, its five 2026-12-25 plugin entries). A read or manifest-route poll lists a viewer an
action registered, also after the reaper pruned it, but not an unknown one, nor a stopped one after its mark has run out;
a token holder's read does not keep the buffer past the last real viewer's stop. The stop's sweep ends a buffer in a
storage path only its state named, also when the channel already plays again in the new one, takes no live buffer for such a
leftover (a symbolic link to its folder, a state with no path, with one that is gone or with the same ffmpeg), goes on past
a path it cannot look in, logging each once, and the paths are in Redis before the token. A
hundred failed manifest polls log one traceback; another channel, another fault or a success in between logs again. A
playlist that vanishes before its read is "not found", one that may not be read is not. ffmpeg's 429 line gives the user's
stream limit as the cause. All fail on 0.8.24 except those that pin what must not change: an unreadable playlist still
raises, a stop goes on when the paths cannot be recorded, and a live buffer is left alone.

## Tools

### `tools/tests/`

**`tools/`** (`tools/tests/`, pytest, same `unit-tests-python`/`lint` CI
jobs as the two plugins): `tools/check_release_zip.py` (added 2026-10-07), the privacy gate every
release zip passes whoever built it, is tested against synthetic zips for each rule (a build-machine path as
text and as UTF-16 at both alignments, a blocklist term, an extra field, a zip comment, an unsafe entry name,
a debug file, an unstripped ELF built byte by byte, the release-set check, the allowlist being scoped to its
own members, and fail-closed without a blocklist) and by 16 deliberate mutations of the script, all caught;
it fails the real `0.11.0` Android zip that shipped the build machine's paths. `tools/scrub_zip_paths.py` (same
day) blanks the build machine's directory prefix inside a zip's members (each binary string containing it becomes `/build`
plus NULs, same size; a text member has the prefix overwritten) -- the
Android libraries statically link nghttp2 and OpenSSL, which carry their own build paths as string data that
stripping cannot remove -- and is tested for length, offsets, modes and members preserved and (eighteen mutations
caught) for a prefix too short or relative, a string that is not plain text and an absurdly long one all being refused; the gate, not the scrub, is what decides. `tools/check_doc_refs.py` itself -- the
doc-citation checker described below -- has its own full test suite,
since it's real parsing/matching logic wired into CI, not just a
one-off script. Covers the module's own text-normalization and
markdown-heading-extraction helpers (both plain `#` headings and this
project's bold-pseudo-heading convention), all three `check_*()`
functions against synthetic per-test docs/src/config (never this
repo's own real ones), its on-disk baseline load/save round-trip, and
its overall exit codes/`--update-baseline` handling/resolved-entry
reporting. Includes regression tests for bugs this checker's own module
docstring already documented as found-and-fixed during its development
(the multi-line file-lookback within a citing paragraph, the
`[X.md](X.md)`-style markdown-link citation form, and the earlier
gap that left both plugins' `plugin.py` files out of the function-name
corpus) -- previously fixed with no test locking any of them in.

`tools/tests/test_dependency_pins.py` (added 2026-10-02, closing three `docs/OPEN_ITEMS.md` entries on mutable pins): fails if any workflow `uses:` is
not `@<commit SHA>` with a `# vX.Y.Z` comment (moved together by hand now; Dependabot is not used), any FetchContent `GIT_TAG` is not a commit SHA, or the Windows job's
SHA256-pinned prebuilt archives (curl/OpenSSL/zlib, downloaded and hash-checked before being handed to Kodi's `add_internal()` as a local file) differ from `docs/BUILDING.md`'s copy.
Since 2026-10-25 it also fails if a workflow's `pip install` names a version inline instead of reading a requirements
file, if the files the workflows install are not exactly `tools/requirements-lint.txt` and
`dispatcharr-plugin/requirements-dev.txt`, or if a line in either is not `name==version`. The lint tools' versions had
been written into `build.yml` alone, and a dev workspace pinned its own copy by hand; the file is now the one place
(checked by putting the old inline pin back: two of the three tests failed).
2026-11-27: the test suite's nlohmann-json is the v3.11.3 release's `json.tar.xz` with a SHA256 `URL_HASH` instead of a
clone (`tests/CMakeLists.txt`; the 314 MB repository took ~21 s of every configure, five CI jobs, the archive 0.6 s; its
`include/`, `single_include/` and `CMakeLists.txt` are byte-identical to the pinned commit). Two new checks: every
`FetchContent_Declare` in the two CMakeLists.txt has exactly one immutable pin, a commit `GIT_TAG` or a `URL` with a
SHA256, and the archive's version is the one the addon's `GIT_TAG` names. Checked on altered copies: a dropped or short
hash, both pins at once and a moved version each fail the check meant for them.
2026-11-28: the addon's own `CMakeLists.txt` fetches the same archive (about 20 s off each platform build, and the
Windows build no longer clones the test files whose long names once passed `MAX_PATH`); fetched, hash-checked and
built with the system, Android and CoreELEC toolchains' CMake for both Kodi versions. The version check became: both
files' json declarations name the same URL and hash, so the test suite cannot drift from what the addon ships with.

`tools/tests/test_items_counts.py` (added 2026-11-20): `docs/OPEN_ITEMS.md`'s "Status at a glance" headline and
per-section table against the `####` entries actually under each section of `OPEN_ITEMS.md` and `CLOSED_ITEMS.md`.
The counts are moved by hand, and both branches had drifted one Fixed entry short (the headline also disagreeing with
the table's own rows); two of the three tests failed before the counts were corrected.

`tools/check_doc_refs.py`'s heading match now accepts only a citation that is a substring of a real heading.

2026-10-09: `tools/tests/test_time_conversion_guard.py` pins where the saturating and the plain UTC conversions may be called (the
two server-date parsers must saturate, nothing outside `TimeUtil.h` calls the C library's directly, the plain one's uses are
counted), and CI's `unit-tests-32bit` job runs the whole C++ suite built with `-m32`. Its first run caught
`FindEpgEntryIndexCoveringRecording()` failing an exact 80% overlap on x87 (a double ratio against 0.8); the check is integer
arithmetic now (`tests/test_epg_program_match.cpp` already pinned 79%, 80% and 100%).

2026-12-19, from the test-robustness sweep: `tools/tests/test_locale_ctype_guard.py` forbids the locale-dependent
character functions (`tolower`, `isalnum`, `isspace` and the rest; `isdigit` and `isxdigit` are locale-independent by
the C standard) in `src/` outside `StringUtil.h`, with the two remaining `isspace` uses on ASCII-by-contract input
counted. The Catch2 test of the Turkish-locale fix needs a Turkish locale, which no CI job installs, so putting
`std::isalnum` back passed the suite; the guard fails on it. `test_timezone_table_vs_zoneinfo.py` reads each alias of
`TimeZoneUtil.cpp` through the machine's database or, where the name is missing (Ubuntu 24.04 without
tzdata-legacy has none of `US/*`, `Canada/*`, `GB` ...), through its tz link (the machine's `tzdata.zi`, or the pinned
`tzdata` package in `dispatcharr-plugin/requirements-dev.txt`), with the rules still from the machine's database; an
alias neither knows fails. It used to skip such aliases silently, and pointing `US/Pacific` at `America/Denver` passed.

2026-10-19: `tools/tests/test_build_kodi_repo.py` covers `tools/build_kodi_repo.py`, which builds the Kodi repository's
site (`docs/BUILDING.md`, "Distribution: the Kodi repository"). It mirrors what Kodi does with the output, read from
Kodi's source: each of seven platforms' accepted `<platform>` names is offered exactly its own build from an index built
from zips tagged the way the real 0.14.0 release zips are (and the zips' own tags are shown to fail that), every Kodi
`ADDON_API` from 20.2 to a Kodi 23 pre-release reads only its own line's `<dir>` plus the repository's own, no index sits
in the directory users browse (the directory-cache failure seen live), and the landing page parses to just the
repository zip under Kodi's HTTP-directory rules. It also checks the refusals (version, PVR API of the other Kodi,
contradicting platform, unknown asset, duplicate platform, bad tag), that a failed run leaves the old index, that one
line's rewrite leaves the other alone, art copying, and that the repository zip is reproducible and passes
`check_release_zip.py`. The behaviour in Kodi itself was confirmed live (that section of `docs/BUILDING.md`).

2026-10-19: `tools/tests/test_scrub_zip_paths.py`'s `test_a_string_ending_at_the_prefix_keeps_nothing_of_it` pins that a
binary string ending at the prefix (`/home/<user>` with nothing after it, or no `/` after it) keeps nothing of the
user name, which the keep-the-last-component rule used to keep. `tools/tests/test_ci_build_needed.py` renames a file out
of a build path in a real repository (rename detection had listed only the new path and skipped the build) and pins the
workflow's `changes` step to `shell: bash` (pipefail) with the jobs building on an empty answer. CI's `unit-tests-32bit`
job now builds under UBSan, so a 32-bit-only overflow fails as the overflow, not only through a wrong answer a test
happens to check (`docs/CLOSED_ITEMS.md`, "The 32-bit unit tests run without UBSan").

2026-10-19: `tools/tests/test_check_release_zip.py` covers the gate's hardening from the 2026-10-18 audit
(`docs/CLOSED_ITEMS.md`'s four release-gate entries of that date): one timestamp per zip and one across the addon zips;
an extra field in a local header only (a zip written byte by byte, since `zipfile` writes the same field to both
headers); a symlink out of the zip (and the in-zip version chain the Linux and macOS zips carry still passing); an
archive inside the zip by name and by magic; a drive-letter entry name; a member inside a `.dSYM` bundle; `.zdebug_*`;
the new path patterns, with the noise found in the shipped zips pinned as must-pass; the blocklist's byte-order mark,
UTF-16 refusal, non-ASCII terms against UTF-8 content, a missing explicit path and an empty list; and
`check_release_contents` over a synthetic eight-zip release (a stale addon zip, CoreELEC's revision suffix, a plugin
whose two versions disagree). 33 of the new cases fail on the old gate. The gate passes over the shipped 0.14.0 release.

2026-10-26: `tools/check_doc_refs.py`'s function check looks each cited name up in a set of the source's `\w+` runs instead
of a word-boundary regex search over all of `src/` and both plugins per citation; that took about 30 s of the script's 32 s,
the new lookup about 0.2 s, with the same 168 findings in the same order on that day's docs.
`test_check_functions_flags_exactly_what_the_old_word_boundary_search_missed` pins that the two agree where a boundary is
easy to get wrong (underscores and digits run on; `::`, `.`, `->` and the ends of the text do not), and fails on a plain
substring lookup.

2026-10-27: `tools/tests/test_check_release_zip.py` covers the gate's three fixes from the 2026-10-23 and 2026-10-24
sweeps (`docs/CLOSED_ITEMS.md`'s release-gate entries of that date). A stale plugin zip: one left over from the previous
release (both of its versions agreeing, as in every zip shipped) fails on its version against the tree's
`dispatcharr-plugin/` and on its date against the addon zips, each half alone too, and a gate with no plugin sources
beside it fails rather than skipping; `_release()` now writes those sources next to its zips. Mixed-up zips: a library of
the wrong platform per asset (minimal ELF, PE and Mach-O headers built in the test), another addon's id, a library
`addon.xml` names but the zip lacks, a member outside the zip's own folder, and the library found through a symlink as
the Linux and macOS zips carry it. Unscanned bytes: data before, between and after the entries (in zips `unzip -t`
accepts), an entry comment, a directory entry with data, and a local header naming its entry differently (which had
crashed the gate). 30 cases fail on the old gate (some only because `check_release_contents` takes the plugin sources
now). The gate passes the shipped 0.14.0 and 0.14.1 sets when run with each tag's own plugin sources.

2026-10-27: `tools/tests/test_build_kodi_repo.py` covers the repository tool's three fixes from the 2026-10-23 and
2026-10-24 sweeps (`docs/CLOSED_ITEMS.md`'s `build_kodi_repo.py` entries of that date): a tag not naming the line's
branch (plain, the other line's, a typo, lower case), a release short of each of the six addon zips in turn, the other
line's CoreELEC build, the Linux zip renamed to the CoreELEC name and a revision on a non-CoreELEC build, and
`source_time()` against a temporary repository (a modified, an untracked and an ignored file refused, a file outside the
source ignored, `--time` still accepted). `test_each_lines_assets_are_a_release_gates_addon_assets` ties `KODI_LINES` to
this branch's gate. The tests that indexed a single zip now index a whole release, `_release()` taking the CoreELEC
suffix for Kodi 21's line. 14 cases fail on the old tool; both published indexes rebuild byte for byte.

2026-10-31: `tools/tests/test_check_release_zip.py` covers the gate's four fixes from the 2026-10-31 sweep
(`docs/CLOSED_ITEMS.md`'s release-gate entries of that date). A plugin zip against the gate's tree byte for byte: an
edited `plugin.py` and an added notes file (the finding's repro), a committed file the zip lacks, and a nested `tests/`
that must ship, since build.yml leaves out the top-level one only; `_release()` now writes the sources as the same files
as its zips, with a `tests/` and `__pycache__/` beside them. A desktop's folder metadata (`.DS_Store` at two depths,
`._*`, `__MACOSX/`, `Thumbs.db`, `desktop.ini`); a local header's time three hours and a day off the central
directory's (a byte-written zip `zipfile` still reads); an encrypted entry, in `check_zip` and in a plugin zip's
`plugin.json`; and a missing `$PRIVACY_BLOCKLIST` with a home list present. 12 cases fail on the old gate. The gate
passes the shipped 0.14.2 set run with that tag's plugin sources.

2026-11-10: the five tools fixes from the 2026-11-10 sweep (`docs/CLOSED_ITEMS.md`'s entries of that date).
`tools/tests/test_check_release_zip.py`: an entry's data span against what decompression returns, with one-entry zips
written byte by byte (`_crafted_zip`): text after a deflate stream's end, a stream running on past `file_size`, a stored
entry longer than its file, each read back clean by `zipfile`, with an exact stored, deflated and empty deflated entry
passing; bzip2 and LZMA entries; a repeated name, a pair differing only in case and a file beside a same-named
directory; a whole release whose Linux zip carries a stale `addon.xml` ahead of the right one, which the content checks
alone pass and the run fails; a NUL, a newline and DEL in a name; an empty `--expect-release` and four malformed ones
over seven of the eight zips; an empty `--blocklist` with `$PRIVACY_BLOCKLIST` set. 18 cases fail on the old gate.
`test_normalize_zip.py` and `test_scrub_zip_paths.py`: each copy of a repeated name keeps its own data (one case each,
both failing on the old tools). `test_ci_build_needed.py`: five names git quotes and one that is the byte 0xff, each
committed to a temporary repository with `core.quotepath` on and run through the script (6 cases fail on the old
filter); `_fake_git` now checks for the `-z` call. The new gate passes the shipped 0.14.3 set run with that tag's
plugin sources.

2026-11-15: the four tools fixes from the 2026-11-14 sweep (`docs/CLOSED_ITEMS.md`'s entries of that date).
`tools/tests/test_check_release_zip.py`: build-machine paths in entry names (a CMake install to `/home/...`, one at the
top of the zip, two runner work directories, `C/Users/...`) with no blocklist, and ordinary names that must pass;
one-entry zips written byte by byte (`_descriptor_zip`) carrying a term in the local header's CRC and size fields,
with and without flag 0x08, and in a signed and an unsigned data descriptor, each read back clean by `zipfile`, with
matching descriptors passing; a local header's version, flags and method differing from the central directory's; the
central entry's disk number, internal attributes and low external-attribute bits, with the values real writers set
(the CoreELEC packager's 0x8000) passing; and a term beyond ASCII in a UTF-8 name stored without the UTF-8 flag, in
NFD content, in another case, and typed decomposed, with a stray byte that must not join the text around it. 19 cases
fail on the old gate. `test_ci_build_needed.py`: a root `*.cmake`, `.gitattributes` and `.gitmodules` (4 cases fail on
the old filter). The new gate passes every shipped set from 0.13.1 to 0.14.4, and the 0.14.4 set with that tag's
plugin sources.

2026-11-23: the five tools fixes from the 2026-11-21 sweep (`docs/CLOSED_ITEMS.md`'s entries of that date).
`tools/tests/test_check_release_zip.py`: an addon whose `library_linux` names a symlink entry (to a real ELF) fails,
while the real zips' shape, the named versioned file regular and the bare names beside it symlinks to it, passes (the
old `test_the_library_is_found_through_its_symlink_chain` asserted the opposite and is replaced); a term beyond ASCII
stored as cp1252, as latin-1 and upper-cased as cp1252, and a term only cp1252 can hold, are found, while another
accented letter and a term no 8-bit code page holds are not. 5 cases fail on the old gate. `test_check_doc_refs.py`:
the new `check_doc_files()` reports a removed doc once per citing file however it is named there (bare path, relative
link with an anchor, heading citation), resolves a plugin README's links against the README, and passes an existing
doc, the `docs/X.md` placeholder, another project's `.../docs/X.md` URL and a `](X.md)` in C++; the two tests that
pinned the old silent skip now also expect the missing file from it. `test_ci_build_needed.py`: a root `depends/` path
builds, `docs/depends/` does not (1 case fails on the old filter). `test_addon_metadata.py`: every `tests/test_*.cpp`
is in `tests/CMakeLists.txt` and the reverse, with comments not counting as listed, plus a check of the check on a
synthetic tree. The gate's library check passes the shipped 0.14.5 and 0.13.5 addon zips (all twelve name a regular
file).

2026-11-26: the structural refactors in CI, `tools/` and the glue harness (`docs/CLOSED_ITEMS.md`'s entry).
`test_ci_build_needed.py`: three groups instead of one `build` flag, each path class held to each group (a Catch2 test,
`tests/CMakeLists.txt`, a glue file and a plugin file no longer build the addon; the metadata, the root CMake files and
`depends/` no longer run the glue job), the groups decided apart on one diff, and every `tools/*.py` or `*.sh` a gated
job's steps call on that job's own list (read from `build.yml`'s jobs, so a new tool in a step fails until it is
listed). `test_plugin_zip_contents.py` is rewritten for `tools/zip_plugins.py`, which replaced the workflow line it
used to extract and run: the zip's exact entries (a deeper `tests/` kept, the top one and every `__pycache__/` left
out), one UTC stamp equal to the commit's time with no extra field under a non-UTC zone, modes independent of the
checkout, the real plugins through `normalize_zip.py --check` and the gate, the gate's `_plugin_source_files` equal
to the zip's files, a bad command line building nothing, and CI and `docs/BUILDING.md` both running the tool.
`test_kodi_screenshot.py` (new): the script's client is the smoke test's, and an unreachable Kodi gives an error
line and exit 1 (a traceback on the old script).

2026-11-27: a fourth group, `unit`, gates the four Catch2 jobs (`unit-tests`, `unit-tests-32bit`,
`unit-tests-sanitized`, `unit-tests-tsan`) on `src/`, `tests/` and the shared workflow and tool paths. Over a sample of
120 runs about a third touched neither, and those spent most of their CI time compiling and running a suite that could
not have changed; lint and `unit-tests-python`, which holds the cross-file checks, still run on every push.
`test_ci_build_needed.py`: the paths that trigger the group and those that must not (the addon's metadata, root CMake
files, plugins, `tools/` and docs), a new fourth answer in every output and decision case, and eight gated jobs in
`build.yml` (four on `unit`), each failing on the old tool.

2026-11-27: a branch push whose head commit already passed a pull-request run answers false for every group
(`tools/ci_build_needed.py`), because a port is fast-forwarded onto its branch after its pull request's run and the push
run re-tested the same commit; over the same 120 runs that was about a tenth of CI's Linux time. The workflow also
cancels a pull request's older run when a newer push to it arrives. `test_ci_build_needed.py`: only a finished,
successful pull-request run of exactly that commit counts (a push or manual run, another commit, a failed, cancelled or
skipped run do not); only a branch push asks (never a pull request, a tag or a manual run); the request names the full
commit and carries the token in a header, never the URL; no URL, repository, token or full commit means no request; an
HTTP error, a network error, a timeout or a reply that is not the expected shape all fall back to the path lists without
printing the token; an unclear diff still builds everything; and the decide step is handed the API URL, repository and
token with `actions: read` granted (30 cases fail on the old tool).

2026-11-27: `unit-tests`, `unit-tests-32bit` and `unit-tests-sanitized` run the Catch2 binary as one shard per core
(`tools/run_catch2_shards.py`) instead of through ctest, which starts it once per test case (1,635); on an ASan build
that was 44 s through ctest and 7 s as shards on 8 cores. All shards share one seed, random per run and printed: Catch2
v3 shuffles by default and unseeded shards overlapped and missed cases, while seeded the shards' test lists add up to
the full list exactly. Six seeds passed under ASan, so no case depends on running in a process of its own.
`unit-tests-tsan` already ran one process per attempt and keeps its retry loop. `test_run_catch2_shards.py` (new),
against a fake binary: every shard runs once with the same seed; a failing shard fails the run and prints its whole
output with the seed to replay; hung shards are killed at one deadline, not one each in turn; a binary that cannot start
raises; and the three jobs call the tool while TSan does not. `test_ci_build_needed.py`: the tool is in the `unit` group.

2026-11-28: CI's downloads have limits, and its test-only builds use lower optimisation levels. From a second sweep
of 600 runs: the slow runs were bursts queued on the Linux runner, made worse by stalls nothing bounded (three jobs
about 65 minutes each in a stalled json clone, two 14-minute Kodi checkouts, apt installs up to 34 minutes). Every job
now has `timeout-minutes`, a git transfer under 1 KB/s for 60 s is abandoned (`GIT_HTTP_LOW_SPEED_*` for the whole
workflow, three tries on each Kodi fetch), `tools/ci_apt_install.sh` gives a silent connection 30 s, and the json
archive download has an `INACTIVITY_TIMEOUT` in both CMake files. The glue harness's ASan build and the TSan suite are
built at `-O0` and the 32-bit UBSan suite at `-O1` instead of Release's `-O3` (CI build steps 82-94 -> 43 s,
95-102 -> 56 s, 125-137 -> 95 s); the pre-fix `FindEpgEntryIndexCoveringRecording()` still misses the exact 80% overlap
on x87 at every level from `-O0` to `-O3`, so the 32-bit job keeps catching the bug it first found. `unit-tests-python`
runs pytest with pytest-xdist (`-n auto`; 28 -> 11 s for 1700 tests locally, three runs alike) and installs ffmpeg,
setting `REQUIRE_FFMPEG`, only when the `plugins` group changed. `test_ci_build_needed.py`: every job has a time limit,
and the ffmpeg install and `REQUIRE_FFMPEG` share one condition (both fail on the old workflow). The glue scenario
`ip_cache_diverge` (`stream_driver.cpp`) waits up to 20 s more for B to pass A: B's lead is a few hundred bytes, and
at `-O0` on a loaded runner it once trailed by one more segment at the fixed 7 s mark.

2026-11-28: `test_run_catch2_shards.py`'s hung-shard test runs with a 0.5 s timeout and a 1.5 s bound. At 2 s with a
10 s bound it cost 2 s of every `pytest tools/tests` and still passed with each shard waited out in turn (6 s);
it now fails that way, checked by making the tool wait for each shard's own full timeout.

2026-11-28: the `unit` group leaves out the five files the Catch2 suite never compiles or includes, directly or
through another header (`DispatcharrClient.cpp`/`.h`, `PVRDispatcharr.cpp`/`.h`, `addon.cpp`), and `tests/glue/`.
Replayed over every commit since 2026-10-20, 14 of the 74 that ran the four jobs on this branch (14 of 71 on Kodi
21's) changed only those, about 640 s of Linux work each. `test_ci_build_needed.py`: those paths skip the group and
names that only start like them do not; and a new test computes what the suite reads (`tests/CMakeLists.txt`, the
sources it names and every file they include, transitively), requires each to trigger the group and the unread rest of
`src/` and `tests/` to be exactly those five and the glue harness. It failed both ways it should, checked by a test
including `PVRDispatcharr.h` and by `tests/CMakeLists.txt` naming `DispatcharrClient.cpp`.

2026-11-29: the tooling findings of the 2026-11-28 sweeps and the 2026-11-29 documentation sweep (`CLOSED_ITEMS.md`,
each entry's "Fixed 2026-11-29"). `test_gen_unicode_tables.py` (new; `OUTPUT` pointed at a temporary file, glibc
stubbed out): `--help`, `-h`, an unknown flag, a bare word and two modes at once leave the file untouched, `--check`
does not write, no argument or `--write` does (all nine fail on the old script, whose `main()` read `sys.argv` only
for `--check`). `test_glue_ci_script.py` (new): a copy of the real `tests/glue/ci.sh` beside a stub `run.sh` that passes,
fails, or kills its own scenario's shell (each ancestor up to `ci.sh`'s pid): a killed scenario fails the run, is named
and every later result still prints; a missing `TMPDIR` fails; all passing passes with every scenario's line (three of
the four fail on the old script). `test_ci_build_needed.py`: a passed run counts only when one of its
`pull_requests` targets the pushed branch from the same repository id; another branch, another head repository, no
repository ids and an empty, absent or malformed list all leave the push to the path lists (the fixture's shape is the
primary forge's real runs API answer). `test_build_kodi_repo.py` and `test_check_release_zip.py`: an `http://` site or
download URL is refused without `--allow-http`; the zip built with it fails the gate, as does any repository addon
naming `http://` outside a comment, while a PVR addon's `http://` website does not. `test_check_release_zip.py`: the
release fixture's addon zips declare the four `kodi.binary.*` imports of the real 0.14.5 zips and carry the tree's
`resources/` (CRLF in the Windows zip); one zip importing another `global.main`, a missing import, a whole set for the
other Kodi line, no PVR import, an edited or lone-CR `settings.xml`, an extra or missing resource, CoreELEC's
`fanart.png` in another zip and a gate run without the tree's resources all fail, and `PVR_API_MAJOR` equals
`build_kodi_repo.py`'s major for the line with this gate's six asset suffixes. The new gate passes the real eight
0.14.5 zips from an export of `0.14.5-Piers` and fails all six addon zips from a later tree whose `strings.po` moved.
`test_settings_ids_sync.py`: every `strings.po` id is used by `settings.xml`, and `src/` calls no
`GetLocalizedString()`. `test_version_sync.py`: each plugin's `plugin.json` `name`, `description`, `author` and
`help_url` equal its `Plugin` class's, read with `ast`.

`test_claude_md_size.py` pins `CLAUDE.md` at 30 KB or less: the file is loaded in full at the start of every assistant
session and had grown to about 200 KB as each fix appended its own history, so a change that needs more than a pointer
there fails and goes to `docs/` instead (CLAUDE.md, "Keep this file short").

2026-11-29: `test_settings_ids_sync.py` checks that every visible setting whose id names a credential (`password`,
`api_key`, a token or a secret) has a masked (`<hidden>true</hidden>`) edit control; it fails on the `settings.xml` that
showed the API key in clear text.

2026-11-30: `test_build_kodi_repo.py`'s platform table had CoreELEC 21's 32-bit images accepting `linux-armv7`, but they
compile Kodi for ARMv8-A (`__ARM_ARCH_8A__`, not `__ARM_ARCH_7A__`), so Kodi 21 accepts only `all` and `linux` there
(GitHub issue #3; `docs/BUILDING.md`'s **Platform** bullet, read from Kodi's and CoreELEC's source). The table now
lists a real ARMv7-A Linux and that CoreELEC build separately, and
`test_kodi_21_offers_each_platform_its_own_build_and_32_bit_coreelec_nothing` builds a Kodi 21 index and checks what
each platform is offered. The CoreELEC gap is documented, not fixed (`OPEN_ITEMS.md`); the test fails if the CoreELEC
entry is retagged `linux`, which would give an x86_64 Linux Kodi 21 two entries, the ARM one with the higher version.

2026-11-30: `tools/ci_build_needed.py`'s `group_needed` is the one place "unclear builds everything" is decided, for
`decide()` (which ten assertions go through) and `main()` alike. `test_ci_build_needed.py`: every group built when the
files are unknown, none for an empty diff, and a mixed diff building the addon.

2026-12-02 (GitHub issue #4): the Linux release zip did not load on LibreELEC 13 (`version 'CURL_OPENSSL_4' not
found`): `build-unix` linked against Ubuntu's libcurl, whose symbols carry Debian's version. `tools/make_curl_link_stub.py`
builds an unversioned stand-in `libcurl.so` (soname `libcurl.so.4`) from the real library's exported functions, which
`build-unix` links against, and `check_release_zip.py`'s `curl_version_needs` fails a `-linux.zip` whose library needs
any libcurl version (`elf_version_needs` reads `.gnu.version_r`, the table `readelf -V` prints). Only the generic Linux
zip: the CoreELEC zips are linked against their own system's libcurl, and CoreELEC 21's defines `CURL_OPENSSL_4`
(the real `0.13.7` armv7 zip needs it). `test_make_curl_link_stub.py`: the `nm` parsing (versions stripped, data
symbols and the version names themselves left out, something without `curl_easy_init` refused) and, with a C compiler,
the mechanism on real linker output: a libcurl versioned the way Debian's is, an addon-shaped library linked against it
(the gate reports `CURL_OPENSSL_4`) and against the stand-in (nothing to report). `test_check_release_zip.py`: needs
read per library from an ELF built byte by byte, a `-linux.zip` failing and a `-coreelec-armv7.zip` passing with the
same library, and a damaged table failing rather than passing. The gate fails the real `0.14.7-Piers` and
`0.13.7-Omega` Linux zips and passes the other fourteen addon and plugin zips of those two releases. Checked by loading
each library with the C library's dynamic loader: the `0.14.7` library fails against a libcurl that defines another version with exactly the reporter's
message, and the library built through the harness against the stand-in loads against that one, an unversioned one and
Ubuntu's (`LD_DEBUG=bindings`: its curl calls bind to Ubuntu's libcurl).

2026-12-18, from the 2026-12-18 test-effectiveness sweep (each test checked to fail on the break it targets).

`test_check_release_zip.py`:
- Blocklist terms with regex metacharacters (`first.last+tag`, `name(1)`, `a[b`) match literally, in content and in an
  entry name. Without `re.escape()` in the byte view they never matched, or raised `re.error`.
- Each non-ASCII view is read with the right term set:
  - a Cyrillic term in UTF-16LE content;
  - an NFD-written term in UTF-16 text;
  - an entry name stored as UTF-8 without flag 0x800, in another case than the term;
  - one stored in cp1252 (0x9C);
  - one stored in cp437 (Greek letters no 8-bit view holds).
  Swapping a view's term set, or dropping NFC from the UTF-16 views, passed before.
- `--expect-release` rejects an `addon.xml` version that only starts with the release's (`9.9.9.1`, `9.9.91`,
  `9.9.9-1`), and a CoreELEC one with two revisions (`9.9.9.1.2`). `re.match()` in place of `re.fullmatch()` passed
  before.
- An addon zip holding a sibling folder named like its own (`pvr.dispatcharr-unofficial.bak/`,
  `pvr.dispatcharr-unofficial-extra/`) fails as "outside its folder".
- Every `ARCHIVE_SUFFIXES` entry and `ARCHIVE_MAGIC` mark (bzip2, xz, 7z, zstd).
- Both other spellings of the CI-runner path (`/runner/_work`, `/runners/_work`).
- A plain `__MACOSX/` entry.
- A zip64 end record (zipfile writes one with `ZIP_FILECOUNT_LIMIT` patched to 1).
- A single stray byte between entries.
- A deflated directory entry, which has `file_size` 0 and `compress_size` 2.
- Each allowed upstream string, alone, in a member only named like its library (`notlibcurl.dll.txt`,
  `libcurl.dll.txt`, `xzlib.dll`, `notlibssl.dll.txt`). Each must be flagged, which pins the anchors of both
  `ALLOWED_PATH_STRINGS` member-name regexes.

`test_check_doc_refs.py`:
- Checks 4 and 5 are run over a `src/*.cpp`, a `src/*.h` and a `plugin.py` citing file. Only a header was exercised
  before, so dropping either of the other two kinds from either check passed.
- `main()` is run with each of the five `check_*()` functions returning its own finding, and must print all five.
  Before, four could be dropped from it unnoticed, and CI's own run would still pass.
- The real `EXTRA_CITING_FILES` and `README_FILES` are read from a freshly loaded, unpatched copy of the module, since
  the autouse fixture replaces them in every other test:
  - `CLAUDE.md`, `CONTRIBUTING.md`, the workflows and `tests/glue/`;
  - `README.md` and both plugin READMEs.

`test_scrub_zip_paths.py`:
- `check_prefix()` refuses a five-character prefix (`/home`) and takes a six-character one.

2026-12-25: `test_glue_run_script.py` (new): a glue scenario only ever talks to its own fake. `run.sh` picked a free
port, let it go and handed it to the fake; another scenario's fake could take it in between and answer `run.sh`'s
readiness check while this one's was still starting, so the retry never ran. The scenario then shared the other one's
fake, and lost it when that scenario ended: one of 174 failed so in CI ("PVR: padding saved during construction, slow
server"), with the fake's `Address already in use` in its output, and passed on a re-run. The fake now takes port 0
itself and names the port it holds in a file; `pvr_driver.cpp`'s second fake and the `tls_urls` scenario's HTTPS
listener, which picked ports the same way, do the same. The tests: the real `run.sh` with a decoy server on the port it
would have picked (on the old script the scenario runs against the decoy and passes), eight fakes started together each
with a port and state of its own, and the HTTPS listener's port as `/__stats` reports it.

2026-12-26: `test_check_release_zip.py`, the page checksums of a macOS library's code signature
(`verified_code_hashes`; `docs/CLOSED_ITEMS.md`, "The release gate can mistake a checksum in the macOS library's
signature for a file path"). A small signed Mach-O is built around a page whose real SHA-256 holds a drive-path shape,
found by counting up. It passes, and so does a blocklist term met in that checksum. A path still fails in the code, in
the signature's identifier, after the signature and in place of the checksums, and so does the unlucky checksum once its
page has changed by one bit, or in a signature of another hash type or page size. A last page shorter than the rest is
verified too, and a file cut short or damaged at any byte of its header or signature does not crash the gate. Checked by
breaking the code: without the zeroing, without the comparison, with the last page not cut and with any hash type taken,
at least one test fails each time.

### `kodi_smoke_test.py`

`tools/kodi_smoke_test.py` (added 2026-09-29, fixing several real,
confirmed bugs found via a project-wide review -- see
`docs/OPEN_ITEMS.md`'s own entry) also gained a `tools/tests/`
suite of its own, for the same reason: this manual live-test harness's
own selection/lookup/arithmetic logic (which broadcast to pick, which
new timer(s) a create actually produced, whether a forward seek target
is still positive, matching a `"recording"`-state timer to its own
`PVR.GetRecordings` row) is exactly the kind of pure, Kodi/Dispatcharr-
independent logic this project's own "new pure-logic code gets a test
alongside it" convention already covers -- extracted into plain
module-level functions (`_match_recording_by_title`, `_windows_overlap`/
`_pick_conflict_free_broadcast`, `_select_new_timers`,
`_compute_forward_seek_target`, `_find_matching_recording`) the same way
`check_doc_refs.py`'s own checks are, each fixing a real bug a prior pass
found with no test guarding against a recurrence (a broadcast-selection
fallback that could pick a broadcast already confirmed live to hang Kodi
or fail with -32100; a seek-target formula that could go negative near a
recording's own end; an `endtime > now` heuristic that also matched an
already-finished, early-stopped recording). Also covers
`SmokeTestRun.record()`'s broadened exception handling (an unanticipated
exception from one check must not abort every check after it) and
`DispatcharrApiClient`'s new `ConnectionError`/`json.JSONDecodeError`
wrapping (matching `JsonRpcClient`'s own, already-confirmed-live
equivalent), via `monkeypatch`ing `urllib.request.urlopen`. The script's
own end-to-end behavior against a real Kodi/Dispatcharr instance stays
exactly as untested as before -- this is the same boundary as every
other Kodi/Dispatcharr-touching code in this project, not a new
exception to it.

2026-10-21 (`docs/CLOSED_ITEMS.md`, "Lab scripts put passwords on command lines"): `_resolve_password` (environment
first, even when empty; a prompt only at a terminal; an exit naming the variable otherwise; nothing without a user
name), `_base_url` (scheme, IPv6 brackets) and `main` refusing `--password` are unit-tested; the HTTPS path itself
is not driven against a TLS server.

The recording seek checks (`_seek_within_recording_and_verify`) poll `canseek` for up to
`RECORDING_CANSEEK_TIMEOUT_SECONDS` through `_wait_for_canseek`, the way the live timeshift check already did, instead of
reading it once (2026-10-16): a 32-bit phone with a cold hardware decoder reported `canseek=false` for a while after
`Player.Open` returned and skipped both checks on its first runs, while the same recordings seeked fine by hand a few
seconds later. Two tests drive the check on a fake clock (a late `canseek` gets past the wait; a recording that never
becomes seekable skips after exactly the timeout).

## Manual verification

See `docs/CLOSED_ITEMS.md`'s "No automated test suite exists" entry for
the full reasoning and what's still open on both sides. Verification of
everything else stays manual: smoke-testing against a real Dispatcharr
instance and real/emulated Kodi installs (Windows, macOS, Linux via Kodi
Flatpak, CoreELEC on an ODROID N2+), driven via Kodi's JSON-RPC webserver.

2026-12-01: `test_build_kodi_repo.py` checks that every `<path>` the repository tool writes into an index is plain names
joined by `/`: `..`, `.`, a leading or doubled `/`, a backslash, a `?`, an empty path and no path at all are refused
with no `addons.xml` written, and a repository addon version of `0.1.0/../../evil` is refused before the site is
created (it names the repository zip's file too). Kodi's one containment check on a zip's URL is a string prefix that a
`..` gets past (`docs/CLOSED_ITEMS.md`, "The Kodi repository checks nothing per zip"). All nine fail on the previous tool.
