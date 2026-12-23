#pragma once

// DispatcharrClient talks to a Dispatcharr server's native REST API
// (NOT the Xtream Codes compatibility layer) so that DVR actions taken in
// Kodi map directly onto Dispatcharr's own recording engine.
//
// The endpoints this client calls, with the response shapes and auth
// requirements confirmed live or against Dispatcharr's source, are in
// docs/API_NOTES.md's "Confirmed against a live instance" table; the path
// constants are at the top of DispatcharrClient.cpp. (This header used to
// carry its own copy of that list, which drifted; trimmed 2026-11-29.)
// One shape worth knowing here: the channel list is a bare array unless the
// request sends `page` or `page_size` (0.34.1's ChannelPagination returns
// the whole list otherwise) and the addon sends neither, so the
// truncated-page guard in FetchList() is defence in depth.

#include "ApiKeyRecovery.h"
#include "ApiKeyRefusal.h"
#include "CatchUpUtil.h"
#include "CatchupSessionCache.h"
#include "ConnectionReport.h"
#include "DispatcharrTypes.h"
#include "DvrAccess.h"
#include "RecordedStreamRegistry.h"
#include "RecurringRuleEdit.h"
#include "RequestTimeout.h"
#include "ReusableAnswer.h"
#include "SegmentFetchFailure.h"
#include "UnprobeableSegment.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace dispatcharr
{

struct Config
{
  std::string host;
  int port = 9191;
  bool useHttps = false;
  std::string username;
  std::string password;
  bool verifySsl = true;
  int timeoutSeconds = 30;
  // Long-lived Dispatcharr API key, used only to authenticate recording
  // playback (see OpenRecordingStream()) -- unlike the JWT access token
  // (30-minute lifetime), this doesn't expire on its own. It CAN still go
  // stale, though: Dispatcharr keeps only one active key account-wide, so
  // any other client regenerating that account's key (another Kodi
  // install, a script) silently invalidates this one --
  // OpenRecordingStream()/ReadRecordingStreamImpl() detect that (a 401) and
  // self-heal by re-reading the account's current key and retrying (see
  // ObtainApiKey()). If left empty, the account's existing key is read
  // and persisted back to the addon's own settings on first use -- a new
  // one is only generated when the account has none; see PVRDispatcharr's
  // constructor.
  std::string apiKey;
};

// Thin, synchronous REST client. Callers (PVRDispatcharr) are responsible
// for running these off Kodi's calling thread where the PVR API allows it;
// none of the calls here touch Kodi's own API.
class DispatcharrClient
{
public:
  explicit DispatcharrClient(Config config);
  ~DispatcharrClient();

  // Logs in with username/password and stores the JWT pair. Safe to call
  // repeatedly; it is a no-op if a still-valid token is already held.
  // timeoutMsOverride, when positive, bounds the login/refresh request this call may have to make (a caller that
  // promises a short worst case, like Stop and the live-edge manifest refresh, must not wait out the configured
  // timeout in the authentication step before its own bounded request even starts -- found by the fifteenth
  // hardening sweep: Close took 30 s, not 5, once the token hint had lapsed during a blackhole).
  // httpStatusOut, if non-null, gets on failure the HTTP status of the login or token-refresh request this call made,
  // or of the one that armed the transient cooldown that turned it away (0 for no response); 0 too when a short-bounded
  // call gave up waiting for another thread's sign-in, which had its whole bound without an answer; -1 when nothing is
  // known (the login backoff after a rejected login). A whole-server outage outlasts the token, and the live give-up's
  // notice reads the server's state from this (RefreshLiveManifest()).
  bool EnsureAuthenticated(std::string& error, long timeoutMsOverride = 0, long* httpStatusOut = nullptr);
  // Forgets the cached access token's freshness hint so the next authenticated
  // call refreshes it first. For a wake from suspend: the hint is a
  // steady_clock deadline a few minutes out, and steady_clock does not advance
  // while the system sleeps, so a token minted just before a long sleep reads as
  // fresh long after the server's own lifetime has passed it.
  void InvalidateAccessToken();

  // `httpStatusOut`, if non-null, receives the list request's status (0 when no request was made): a 403 is an
  // account that may not read channels (ChannelAccess.h).
  bool GetChannels(std::vector<Channel>& out, std::string& error, long* httpStatusOut = nullptr);
  bool GetChannelGroups(std::vector<ChannelGroup>& out, std::string& error);

  // Receives what each login or token refresh proved about the link to Dispatcharr, and what the run of recent
  // requests says about it (LinkHealth, through NotifyLinkAttempt()); see ConnectionReport.h. May be called on any
  // requesting thread, sometimes with the auth locks held, so it must only record and return; it must be set before
  // the first request and not changed after.
  void SetConnectionObserver(std::function<void(ConnectionReport)> observer)
  {
    m_connectionObserver = std::move(observer);
  }

  // Makes every request in flight (and any started later) fail immediately. Called when
  // the addon instance is being destroyed, so shutdown does not wait out a request to an
  // unresponsive server -- see CurlCallbacks.h's TransferAbortResult().
  void AbortInFlightRequests()
  {
    m_abortRequests = true;
  }
  // Full-body caller must fetch and parse this with XmlTvParser; this
  // client only returns the raw document.
  // `httpStatusOut` (optional) receives the HTTP status, or 0 for a
  // transport failure -- EnsureEpgLoaded() needs it to tell a durable
  // rejection (Network Access 403) from an outage, see
  // dispatcharr::ShouldCountTowardEpgFailureBackoff().
  // `prevDays` > 0 asks for that many days of already-aired programmes too
  // (`?prev_days=N`), see dispatcharr::ComputeGuidePrevDays().
  // `responseUnusableOut` is set when the server answered but the body went past the size ceiling or
  // exhausted memory (no HTTP status is kept for those) -- see ShouldCountTowardEpgFailureBackoff().
  bool GetXmlTvGuide(std::string& xmlOut, std::string& error, long* httpStatusOut = nullptr, int prevDays = 0,
                     bool* responseUnusableOut = nullptr);

  // Plain live-stream URL passthrough for live_timeshift_mode's "Off"
  // setting -- no server-side buffering, no admin-account requirement.
  std::string GetLiveStreamUrl(const Channel& channel) const;
  // Starts `streamUrl` (what GetLiveStreamUrl() returned) on Dispatcharr's proxy in the background and returns at once;
  // the connection stays attached, draining the stream, until dispatcharr::kWarmHoldMs after its first bytes. Kodi 22
  // probes the URL and then plays it, and Dispatcharr answers its real request with 503 while the channel is still
  // starting or has just seen its last client leave (dispatcharr::ShouldWarmLiveStream()); a client of the addon's own
  // that is there throughout keeps the channel from ever being empty. It must not wait: the caller,
  // GetChannelStreamProperties(), runs on Kodi's main thread, and waiting for a channel to start would freeze the
  // interface for the whole start-up (2 to 7 s, up to dispatcharr::WarmStreamBudgetMs()). Retries in the background
  // while the proxy says the channel is not ready, and gives up on a final answer or when the budget is spent; failing
  // is harmless, Kodi then makes its request unwarmed as it did without this. One hold at a time: a new call stops the
  // previous channel's. Returns whether a warm-up was started.
  bool StartLiveStreamWarmUp(const std::string& streamUrl);
  // logoId is a Logo object's own id (Channel::logoId), not the channel's id.
  std::string GetChannelLogoUrl(int logoId) const;
  // `url` as Kodi should be given it when Kodi fetches it itself: see dispatcharr::WithCertificateOption()
  // (StreamPropertyUtil.h). The two functions above already answer that form.
  std::string UrlForKodi(const std::string& url) const;

  // Creates a catch-up (archived-programme) playback session via
  // POST /api/catchup/sessions/ and returns a fully-qualified, session-bound
  // URL that plays and seeks without needing any further auth for the life
  // of the session (a 10-minute *sliding* idle window, refreshed by each
  // range/seek request -- i.e. it doesn't expire mid-playback the way a
  // short-lived JWT embedded directly in the URL would). Only meaningful
  // for a channel with Channel::catchupEnabled set; programmeStart must be
  // the EPG entry's own start time, not when the viewer pressed play.
  bool CreateCatchupSession(const std::string& channelUuid, time_t programmeStart, int durationMinutes,
                            std::string& playbackUrlOut, std::string& error);

  // Starts (or, if already running, confirms) a server-side rolling live
  // buffer for a channel via this addon's companion Dispatcharr plugin
  // (dispatcharr-plugin/timeshift_buffer/ in this repo -- not built into
  // Dispatcharr itself, must be installed and enabled separately), and
  // keeps the buffer's access token (and, from timeshift_buffer 0.8.19, its
  // file-server route) for the reads that follow. The file server is always
  // reached over http:// regardless of the use_https setting, since the
  // plugin's minimal file server has no TLS of its own and isn't assumed to
  // sit behind whatever reverse proxy/TLS termination the main API port
  // might (see docs/TIMESHIFT.md for the limitation this implies if your
  // setup splits those differently). Requires the Dispatcharr account this addon is
  // configured with to be an admin account -- confirmed against
  // Dispatcharr's own source (apps/accounts/permissions.py) that the
  // plugin run endpoint requires IsAdmin (user_level >= 10) for POST, not
  // just any authenticated user.
  // retryableOut (when non-null) is set from the plugin's own "retryable"
  // response field -- true means the plugin expects this failure to clear
  // up on its own shortly (a buffer mid-teardown, see plugin.py's
  // _classify_existing_buffer(), or another start/attach for the channel
  // racing this one), unlike a genuinely permanent one (e.g. max_concurrent_buffers,
  // ffmpeg not found). OpenLiveTimeshiftStream() uses this to retry
  // briefly instead of failing outright -- a real gap found via a
  // project-wide review: this window is normally brief (bounded by
  // _stop_ffmpeg's own ~2s SIGTERM deadline, and file removal before plugin 0.8.23), but a
  // caller opening the same channel inside it used to get a hard,
  // non-retried failure.
  bool StartTimeshiftBuffer(const std::string& channelUuid, std::string& error, bool* retryableOut = nullptr);
  // Tells the plugin this specific viewer (m_liveTimeshiftStream.viewerId)
  // is done with the channel's buffer -- NOT an unconditional stop. The
  // plugin reference-counts viewers per buffer (registered by
  // StartTimeshiftBuffer()'s own viewer_id param) and only actually stops
  // the underlying ffmpeg process once the *last* registered viewer leaves;
  // if others are still registered, this just deregisters the caller and
  // the buffer keeps running for them. Called from
  // CloseLiveTimeshiftStream() and, for an open that fails after its
  // start_buffer, AbandonLiveTimeshiftOpen(); both synchronously -- see Close's own comment for
  // why a detached background thread here (an earlier version of this
  // fix) was itself a real bug: it let a fast channel switch (Kodi's own
  // back-to-back Close-then-Open) race the actual teardown, so a
  // provider's own concurrent-stream limit could still be fully consumed
  // by the channel just switched away from at the exact moment the new
  // channel's own Open() asked for a slot. See docs/TIMESHIFT.md's
  // "Concurrent viewers" section for the full account, including the
  // original bug this reference-counted design itself fixes (a buffer
  // staying exhausted well after its only real viewer stopped, since
  // nothing used to proactively tell the plugin so). Best-effort:
  // "nothing was running" is success, not an error. `accessToken` is the buffer's own token from start_buffer (empty
  // when there was none): the plugin then leaves alone a buffer that replaced this viewer's (another token).
  bool StopTimeshiftBuffer(const std::string& channelUuid, const std::string& viewerId, const std::string& accessToken,
                           std::string& error);

  // Bound for the requests a viewer waits on when the server is gone (Stop, steady-state refreshes, the startup
  // version check and the authentication before them, among others: RequestTimeout.h has the list); follows the
  // configured connection timeout.
  long ShortRequestTimeoutMs() const;
  // httpStatusOut, here and on the two rule lists: 0 when the server did not answer at all.
  bool GetRecordings(std::vector<Recording>& out, std::string& error, long* httpStatusOut = nullptr);
  // Confirmed live: GET /api/channels/recordings/{id}/ is a real,
  // standard DRF retrieve route -- same response shape as one item from
  // GetRecordings()'s own list, just scoped to a single recording.
  // RefreshInProgressRecordingManifest() uses this instead of a full
  // GetRecordings() call every ~500ms during in-progress playback, since
  // it only ever needs one recording's current state (was previously
  // O(every recording) just to check one id's isInProgress flag).
  // `httpStatusOut`, if given, is set to the real HTTP status the server
  // answered with, or left 0 when no response arrived at all (or
  // authentication itself failed first) -- lets a caller tell a lookup that
  // answered 404 (the recording is gone) apart from one that merely failed.
  // `authenticationNotCompletedOut`, if given, is set when authentication itself did not succeed (refused during a
  // backoff, or failed): no request about the recording was made, which is not the same as the server not answering it.
  bool GetRecordingById(int id, Recording& out, std::string& error, long* httpStatusOut = nullptr,
                        long timeoutMsOverride = 0, bool* authenticationNotCompletedOut = nullptr);
  // Fetches comskip-detected commercial-break markers for a completed
  // recording via this addon's companion Dispatcharr plugin
  // (dispatcharr-plugin/recording_edl/ in this repo -- not built into
  // Dispatcharr itself, must be installed and enabled separately, same
  // admin-account requirement as StartTimeshiftBuffer()'s own plugin).
  // Confirmed against Dispatcharr's own source that there is no other way
  // to reach this data over HTTP at all: the /file/ endpoint always
  // serves exactly custom_properties.file_path with no way to redirect it
  // at a sibling .edl file, and no generic static route reaches
  // /data/recordings/... either -- see docs/RECORDING_EDL.md for the
  // full investigation. Returns true with an empty `out` (not an error)
  // when the recording simply has no markers -- comskip never ran, found
  // nothing, or ran in "cut" mode (which deletes the .edl file once it's
  // done physically removing the commercials, so there's nothing left to
  // report) -- since that's the normal outcome for most recordings, not a
  // failure. Only returns false for a genuine call failure (plugin not
  // installed/enabled, wrong account, network error).
  bool GetRecordingEdl(int recordingId, std::vector<RecordingEdlEntry>& out, std::string& error);
  bool DeleteRecording(int recordingId, std::string& error);
  // Confirmed against the live schema: POST .../recordings/{id}/stop/
  // "Stop[s] a recording early while retaining the partial content for
  // playback" -- distinct from DeleteRecording(), which removes the file
  // entirely. Kodi's "Stop Recording" action (and "Delete" on a timer
  // it knows is still recording) both call this addon's DeleteTimer()
  // with forceDelete=true specifically to mean "this is still recording"
  // (confirmed against Kodi's own source, xbmc/pvr/timers/PVRTimers.cpp);
  // see PVRDispatcharr::DeleteTimer() for why that maps to this call, not
  // DeleteRecording().
  bool StopRecording(int recordingId, std::string& error);
  // Confirmed against Dispatcharr's real source (apps/channels/
  // api_views.py's RecordingViewSet.update_metadata), not its OpenAPI
  // schema -- DRF-spectacular's auto-generated requestBody for this
  // custom @action just reuses the whole Recording serializer and
  // doesn't mention title/description at all, despite the endpoint's
  // own docstring saying exactly that's what it updates. The real body
  // is a plain {"title": ...}; the view writes it into
  // custom_properties.program.title -- the exact field GetRecordings()
  // already reads on the way in (see its own comment) -- and sets
  // custom_properties.program.user_edited = true so the EPG
  // auto-enrichment task won't overwrite it on a later sync. Empty/
  // whitespace-only titles are rejected server-side (400), so callers
  // don't need their own blank-title guard on top.
  bool RenameRecording(int recordingId, const std::string& newTitle, std::string& error);
  // POST /api/channels/recordings/{id}/extend/, {"extra_minutes": N} --
  // deliberately NOT just another UpdateOneTimeRecording() PATCH call for
  // an in-progress recording. Confirmed against this endpoint's own real
  // source (apps/channels/api_views.py's RecordingViewSet.extend): a
  // generic PATCH goes through the model's normal .save() path, which
  // fires a pre_save signal that revokes the scheduled/running Celery
  // recording task -- i.e. would stop the recording rather than extend
  // it. This endpoint instead uses queryset.update() specifically to
  // bypass that signal; the still-running task's own 2-second polling
  // loop re-reads end_time from the DB and extends its deadline live.
  // That was the source as read on 2026-09-09; on 0.34.1 the pre_save
  // signal itself skips the revoke while the recording's status is
  // "recording" (apps/channels/signals.py), so a PATCH no longer stops a
  // running recording there. This endpoint stays the route for its
  // relative extra_minutes contract and its recording_extended push event.
  // Server-side rejects extra_minutes <= 0 (400) and an already-finished
  // recording (400, checked via custom_properties.status) -- both
  // surfaced to the caller as a plain false/error, not a crash.
  bool ExtendRecording(int recordingId, int extraMinutes, std::string& error);

  // True if Config::apiKey is already set. Callers use this to decide
  // whether ObtainApiKey() is worth calling at all. Deliberately reads
  // m_config.apiKey directly rather than through GetApiKey() -- safe
  // unlocked only because its one real call site (PVRDispatcharr's
  // constructor) runs before any thread that could concurrently call
  // ObtainApiKey() exists yet; do not add a second call site without
  // reconsidering that.
  bool HasApiKey() const
  {
    return !m_config.apiKey.empty();
  }
  // The connection settings (host/port/useHttps/verifySsl/timeoutSeconds)
  // this client was actually constructed with -- added 2026-09-27, a
  // 47th-pass audit, fixing a real, confirmed bug found via a
  // project-wide review, not itself independently reproduced: unlike
  // apiKey, none of these ever change after construction (a host/
  // username/etc. settings change always returns
  // ADDON_STATUS_NEED_RESTART instead, tearing down this whole
  // instance -- OnAddonSettingChanged()'s own comment), so this is safe
  // to call from any thread with no locking, the same reasoning as
  // m_apiKeyOwnerHost/m_apiKeyOwnerUsername (PVRDispatcharr.h).
  // StartRealtimeUpdateThread()'s own reconnect loop used to call
  // PVRDispatcharr::LoadConfigFromSettings() fresh on every iteration
  // instead -- a *live* settings read, not a construction-time snapshot
  // -- while using this client's own (construction-time) JWT
  // (GetAccessToken() below) for the connection itself. During the
  // window between a host/username change being delivered and Kodi's
  // own blocking NEED_RESTART OK dialog actually being dismissed (this
  // old, not-yet-destroyed instance keeps running the whole time,
  // confirmed against Kodi's real source, AddonStatusHandler.cpp), a
  // reconnect landing in that window sent the *previous* server's own
  // JWT to whatever *new* host/port was just typed in -- a real
  // credential-disclosure risk if that new host happens to accept it
  // (e.g. a cloned/staging instance sharing the same Django SECRET_KEY),
  // and at best a pointless connection attempt otherwise.
  void GetConnectionSettings(std::string& host, int& port, bool& useHttps, bool& verifySsl, int& timeoutSeconds) const
  {
    host = m_config.host;
    port = m_config.port;
    useHttps = m_config.useHttps;
    verifySsl = m_config.verifySsl;
    timeoutSeconds = m_config.timeoutSeconds;
  }
  // A currently-valid JWT access token, for the real-time-updates
  // WebSocket connection (see PVRDispatcharr's realtime-update thread) --
  // logs in/refreshes first via EnsureAuthenticated() if needed.
  // Dispatcharr's own WebSocket auth middleware only checks the token
  // once, at connect time (confirmed by reading its JWTAuthMiddleware
  // source), so an already-open connection keeps working past the
  // token's own 30-minute expiry; a fresh one is only needed when
  // (re)connecting.
  bool GetAccessToken(std::string& tokenOut, std::string& error);
  // Current API key, e.g. to re-persist it after OpenRecordingStream()/
  // ReadRecordingStreamImpl() have silently swapped a stale one for the
  // account's current key (see ObtainApiKey()) -- this client has no
  // knowledge of Kodi's settings storage, so the caller must notice the
  // change and save it itself. Thread-safe (m_apiKeyMutex) --
  // ObtainApiKey() can be triggered by a self-healing 401 recovery from
  // any of this client's several stream-opening call sites, on whichever
  // Kodi/background thread happens to be using them, concurrently with
  // another thread reading the key for its own request.
  std::string GetApiKey() const
  {
    std::lock_guard<std::mutex> lock(m_apiKeyMutex);
    return m_config.apiKey;
  }
  // Makes sure this client holds a working API key for the configured
  // account, storing it in this client's own config for immediate use by
  // OpenRecordingStream()/ReadRecordingStreamImpl() -- the caller must persist
  // it itself (see GetApiKey()). The one entry point for every "I need a
  // key" path: first-run setup, a stored key that belongs to a different
  // account, and every 401 self-heal.
  //
  // Reads the account's EXISTING key from Dispatcharr first
  // (GET /api/accounts/api-keys/) and adopts it as-is; only generates a
  // new one when the account genuinely has none, or an older Dispatcharr
  // can't report it. Dispatcharr keeps exactly ONE key per account and
  // generating overwrites it unconditionally (confirmed against a live
  // instance and its real upstream source), so every generate silently
  // revokes the key for every other client of that account -- other Kodi
  // installs, scripts, MCP/automation tools. This used to generate
  // unconditionally on first run and on every 401; a real report against
  // 0.11.0 showed just enabling the addon broke every other client on the
  // account, and a live two-install test (docs/OPEN_ITEMS.md) showed two
  // Kodi installs playing back at once churned the key roughly every 24s.
  // With this, every install and tool on one account converges on the one
  // shared key instead.
  //
  // Returns false without generating anything when the lookup itself
  // failed transiently (no response, 5xx, 408/429): rotating a key blind
  // could revoke a perfectly good one, so the caller's own retry
  // (OpenRecordedStream() re-tries on every open, each 401 path once per
  // read) tries again later instead. Serialized by m_apiKeyRecoveryMutex --
  // two threads recovering at once used to be able to each generate a key
  // and leave m_config.apiKey holding the loser's. Never logs the key.
  bool ObtainApiKey(std::string& keyOut, std::string& error);

  bool GetTimerRules(std::vector<TimerRule>& out, std::string& error, long* httpStatusOut = nullptr);
  // title is used as a client-side placeholder (see GetRecordings()'s
  // pending-title cache); the title Dispatcharr stores for an EPG-based
  // recording is the one of the guide programme it looks up (see the .cpp).
  // A manual timer's typed name is written separately by AddOneTimeTimer(), see
  // ShouldPersistTypedTimerTitle() (TimerIdentity.h). isEpgBased (added 2026-09-29, fixing a
  // real, confirmed, live-verified bug -- see dispatcharr::BuildOneTimeRecordingCreateBody()'s own comment,
  // TimerRequestBuilder.h) should be true only for a genuinely EPG-based timer (timer.GetEPGUid() !=
  // PVR_TIMER_NO_EPG_UID)
  // -- lets Dispatcharr's own configured pre/post padding actually apply
  // to a recording created by pressing "Record" in Kodi's own EPG guide,
  // which previously always got the raw, unpadded EPG start/end times
  // instead.
  // createdRecordingIdOut, when given, receives the new recording's id (0 if the response carried none), so a caller
  // can follow the create with a call about that recording (AddOneTimeTimer() writes a typed manual title this way).
  bool CreateOneTimeRecording(int channelId, time_t start, time_t end, const std::string& title, bool isEpgBased,
                              std::string& error, int* createdRecordingIdOut = nullptr);
  // Reschedules an existing one-time recording's start/end time via
  // PATCH /api/channels/recordings/{id}/. Sends start_time/end_time (and
  // a changed channel, below), never custom_properties -- confirmed two
  // things live against a
  // real EPG-matched recording before relying on either: (1) a PATCH
  // that omits both times crashed with an uncaught 500 on the Dispatcharr
  // version tested then (RecordingSerializer.validate() did `end_time <
  // now` with end_time still None on a bare partial update; 0.34.1's
  // validate() falls back to the stored times instead), so both fields
  // are always included, never a bare partial, which stays harmless on a
  // fixed server; (2) resending the *same* start/end time an EPG-matched
  // recording already had did NOT drift them via repeated pre/post-offset
  // reapplication, despite that being a real risk suggested by
  // validate()'s own source (it re-derives the offset-adjusted times
  // whenever custom_properties.program is a dict and both times are
  // present) -- confirmed live, not just theorized either way, so this
  // method sends exactly the new times without trying to work around a
  // compounding-offset bug that didn't actually reproduce.
  //
  // channelId (0 = leave unchanged) moves a not-yet-started recording to
  // another channel, alongside the two times (see
  // BuildOneTimeRecordingPatchBody()). Confirmed live 2026-09-30 that this
  // reschedules cleanly; Dispatcharr leaves the recording's
  // custom_properties.program snapshot (an EPG-derived title/subtitle/
  // description) as it was, so those stay the old channel's.
  bool UpdateOneTimeRecording(int recordingId, time_t start, time_t end, int channelId, std::string& error);
  // recordNewOnly maps to Dispatcharr's SeriesRuleRequest.mode ("new" vs
  // the server default "all") -- confirmed against the live schema: "all"
  // records every matching episode including reruns, "new" only
  // first-run ones.
  //
  // titleMode/description/descriptionMode/untaggedIsNew/epgSourceId
  // added 2026-09-29 -- see dispatcharr::BuildSeriesRuleRequestBody()'s
  // own comment (TimerRequestBuilder.h) for the real, live-confirmed bug
  // this fixes. AddSeriesTimer()'s create path (nothing cached yet) passes
  // the series_rule_title_mode setting's mode and ""/""/false/0 for the
  // rest; UpdateSeriesTimer()'s edit path passes the cached TimerRule's own
  // values so an edit doesn't collaterally reset them.
  //
  // evaluationPendingOut: the rule was saved, but EvaluateSeriesRules() could not confirm that its recordings are
  // scheduled, so it has to be called again later.
  bool CreateSeriesRule(int channelId, const std::string& tvgId, const std::string& titlePattern, bool recordNewOnly,
                        const std::string& titleMode, const std::string& description,
                        const std::string& descriptionMode, bool untaggedIsNew, int epgSourceId, std::string& error,
                        bool* evaluationPendingOut = nullptr);
  // Has Dispatcharr schedule the recordings of the rules for tvgId (all of them when empty). False when that is not
  // known to have happened: no answer in time, or another evaluation was running and this one was skipped. A refusal
  // is true, since asking again would not change it. timeoutMsOverride 0 is the configured timeout.
  bool EvaluateSeriesRules(const std::string& tvgId, long timeoutMsOverride = 0);
  // Series rules have no numeric id in Dispatcharr's API at all -- they're
  // deleted by DELETE /api/channels/series-rules/?title=...&tvg_id=...
  // (confirmed against the live OpenAPI schema), not by path id.
  //
  // epgSourceId added 2026-09-29 -- see
  // dispatcharr::BuildSeriesRuleDeleteQuery()'s own comment
  // (TimerRequestBuilder.h) for the real, confirmed data-loss bug this
  // fixes (omitting it deleted every EPG source's own copy of a rule
  // sharing title+tvgId, not just the one pinned copy the user meant).
  bool DeleteSeriesRule(const std::string& title, const std::string& tvgId, int epgSourceId, std::string& error);
  // Resolves the tvg_id that actually backs a channel's *effective* EPG
  // data row (its epgDataId), rather than trusting the channel's own
  // (possibly stale) tvgId field directly -- confirmed live against a real
  // instance: a channel-level EPG-data override had repointed epgDataId at
  // a different EPG source's row (an auto-channel-merge tool's doing)
  // without updating the channel's own tvg_id, so the channel's tvgId
  // matched a *different*, non-effective EPGData row entirely. Series-rule
  // create/evaluate on Dispatcharr's side matches purely by tvg_id, so
  // that stale value made it resolve against the wrong EPG copy and
  // silently schedule nothing -- POST .../series-rules/ and .../evaluate/
  // both reported success throughout. Best-effort: falls back to
  // fallbackTvgId (the channel's own tvgId) if epgDataId is 0 or the
  // lookup fails, so a channel without this kind of drift -- the common
  // case -- behaves exactly as before, at the cost of one extra request
  // per series-rule add/update/delete (a rare, user-triggered action, not
  // part of bulk channel refresh).
  //
  // False, with `error` set, when the server gave no answer: the fallback is then a guess, and a rule saved under the
  // wrong tvg_id reports success and never records. A refusal (an older server, a deleted row) still falls back.
  bool ResolveSeriesRuleTvgId(int epgDataId, const std::string& fallbackTvgId, std::string& tvgIdOut,
                              std::string& error);

  bool GetRecurringRules(std::vector<RecurringRule>& out, std::string& error, long* httpStatusOut = nullptr);
  // daysOfWeek: 0=Monday..6=Sunday (see RecurringRule's own comment).
  // startTimeOfDaySeconds/endTimeOfDaySeconds: seconds since midnight in
  // Dispatcharr's own configured system timezone, already offset-adjusted
  // by the caller (PVRDispatcharr::AddRecurringTimer(), through
  // ComputeRecurringRuleFields()) using
  // EffectiveRecurringRuleUtcOffsetMinutes() -- the zone table, a server
  // cross-check override, or the manual setting -- this method sends them
  // through as plain "HH:MM:SS" with no further conversion. startDate/
  // endDate: UTC time_t values (midnight); only the calendar date portion
  // is sent, as Dispatcharr's own start_date/end_date DateField expects.
  // Dispatcharr's serializer requires both start_date and end_date on
  // create despite the model declaring them nullable (confirmed against
  // its live validation code) -- endDate should already reflect the
  // caller's chosen "how far out" default (see AddRecurringTimer()), not left at 0.
  // `enabled` reflects Kodi's own timer-settings dialog Enabled toggle at
  // create time -- fixed for a real, confirmed bug found via a
  // project-wide review, not itself independently reproduced: this used
  // to always send `enabled: true` unconditionally, silently ignoring a
  // user unchecking Enabled while creating a new recurring timer (the
  // same dialog UpdateRecurringTimer()'s own edit path already honors this for,
  // since PVR_TIMER_TYPE_SUPPORTS_ENABLE_DISABLE -- see GetTimerTypes() --
  // is a per-timer-type capability Kodi's shared Add/Edit dialog applies
  // to both, not an edit-only affordance) -- a rule created disabled, to
  // stage it for later, instead started materializing and recording
  // occurrences immediately.
  bool CreateRecurringRule(int channelId, const std::string& name, const std::vector<int>& daysOfWeek,
                           int startTimeOfDaySeconds, int endTimeOfDaySeconds, time_t startDate, time_t endDate,
                           bool enabled, std::string& error);
  // Edits an existing recurring rule -- also how Kodi's own "enable/
  // disable" timer action reaches this rule type
  // (PVR_TIMER_TYPE_SUPPORTS_ENABLE_DISABLE), since Dispatcharr has no
  // separate enable/disable endpoint, just this same field on the rule
  // itself. Deliberately a PARTIAL PATCH that omits end_date -- confirmed
  // against RecurringRecordingRuleSerializer's own source that a missing
  // field falls back to the existing instance's value rather than
  // failing validation (unlike RecordingSerializer's create-oriented
  // validate(), this one was written partial-update-safe), so the rule's
  // existing end_date (set once at creation and topped up by the renewal,
  // see kRecurringRuleWindowDays's own comment in PVRDispatcharr.h) is
  // preserved automatically rather than needing to be
  // re-fetched and resent on every edit.
  //
  // Sends only the fields in `patch` (see RecurringRuleEdit.h) -- an edit of one
  // field no longer re-sends, and so reverts, the others.
  // `httpStatusOut` (optional) receives the response's HTTP status, 0 when there was none -- what
  // lets a caller tell a rejection that will repeat from a transient failure.
  bool UpdateRecurringRule(int ruleId, const dispatcharr::RecurringRuleEditPatch& patch, std::string& error,
                           long* httpStatusOut = nullptr);
  // One rule, fresh from the server (the cached list can be minutes old). A
  // missing rule is reported through `httpStatusOut` (404), not just `error`.
  bool GetRecurringRuleById(int ruleId, RecurringRule& out, std::string& error, long* httpStatusOut = nullptr);
  bool DeleteRecurringRule(int ruleId, std::string& error);
  // Extends an existing recurring rule's end_date forward -- a partial
  // PATCH sending only that one field, the same partial-update-safe
  // pattern UpdateRecurringRule() relies on. Called periodically by
  // PVRDispatcharr's background renewal, RenewRecurringRules() (see its own
  // comment, which also revives an owned rule past its end date this way),
  // and by UpdateRecurringTimer() before a start-date change and on
  // re-enabling a rule. The renewal keeps a
  // "permanent" recurring rule's materialized-occurrence window topped up,
  // now that CreateRecurringRule() itself sets a much shorter initial
  // end_date than it originally did -- confirmed live that Dispatcharr
  // eagerly materializes every occurrence between start_date and end_date
  // synchronously on create/update, not a lazy rolling window as this
  // addon's own docs used to (incorrectly) assume, so a single far-future
  // end_date isn't "cheap" the way it was once thought to be; periodic
  // small extensions here are what actually keeps that cost bounded.
  // Confirmed live, separately: an update like this one, that changes
  // end_date, only regenerates *future* (not yet started) occurrences --
  // an already in-progress or completed one survives untouched, same id,
  // same file, `started_at` unchanged -- see docs/RECURRING_RULES.md. The
  // renewal loop (PVRDispatcharr::RenewRecurringRules()) still skips calling
  // this at all for a rule with an occurrence currently recording or about
  // to start soon, as defense in depth rather than relying solely on that
  // server-side scoping; the edit-path calls rely on the server-side scoping.
  bool ExtendRecurringRuleEndDate(int ruleId, time_t newEndDate, std::string& error);

  // Dispatcharr's global recording pre/post padding, in minutes
  // (custom_properties has no per-recording/per-rule equivalent -- this
  // is genuinely global-only, confirmed against Dispatcharr's own
  // source). Only actually applied server-side to EPG-based scheduling
  // where custom_properties.program is present -- confirmed a
  // recurring (day-of-week) rule's own scheduler never reads or applies
  // this at all, a real inconsistency on Dispatcharr's side this addon
  // can't fix, just report accurately. An EPG-based timer this addon
  // creates sends custom_properties.program (since 2026-09-29, see
  // dispatcharr::BuildOneTimeRecordingCreateBody()), so its padding is
  // applied; a manual one-time timer sends none and is not padded.
  // docs/RECORDINGS.md, "Recording padding", has the account.
  bool GetDvrOffsetMinutes(int& preMinutesOut, int& postMinutesOut, std::string& error);
  // Read-modify-write: Dispatcharr stores this alongside several other,
  // unrelated settings (comskip mode/hw-accel, recording path templates)
  // in the same single JSON blob (CoreSettings key "dvr_settings") --
  // confirmed live that this is one shared row, not a dedicated one for
  // just padding. Fetches the current blob first and only changes the
  // two offset keys within it, so a naive whole-field overwrite doesn't
  // silently wipe out the unrelated settings sharing that same row.
  //
  // preMinutes/postMinutes are nullable: nullptr leaves that offset
  // exactly as this call's own fresh fetch found it, rather than
  // overwriting it with a value the caller supplies -- see
  // dispatcharr::MergeDvrOffsetMinutes()'s own comment (JsonFieldUtil.h)
  // for the real, confirmed bug this fixes.
  //
  // `onResult`, when given, is called with the outcome while the call still holds the
  // DVR-settings mutex, so the order callers learn their results in is the order the requests
  // reached the server (found by the 2026-10-04 eighth hardening sweep: results applied after
  // the call returned could be applied in a different order than the PATCHes landed, which no
  // bookkeeping can undo). It must not call back into this client.
  // The same push, but with what to send decided under m_dvrSettingsMutex: `choose` fills in the
  // sides to send (left empty = not sent), after any push that was ahead of it has finished. When it
  // leaves both empty nothing is sent, `onResult` is not called and true is returned.
  bool SetDvrOffsetMinutesChosen(const std::function<void(std::optional<int>& pre, std::optional<int>& post)>& choose,
                                 std::string& error, const std::function<void(bool)>& onResult);
  bool SetDvrOffsetMinutes(const int* preMinutes, const int* postMinutes, std::string& error,
                           const std::function<void(bool)>& onResult = nullptr);

  // Dispatcharr's own configured system timezone (CoreSettings key
  // "system_settings", field "time_zone"), as a raw IANA zone name --
  // confirmed live against a real instance. Shown read-only in
  // dispatcharr_timezone_info and used by SyncTimezoneFromDispatcharr()
  // to auto-select recurring_rule_timezone, whose built-in offset table
  // then drives EffectiveRecurringRuleUtcOffsetMinutes(); the manual
  // recurring_rule_utc_offset_minutes is the fallback for a zone not in
  // that table (docs/RECURRING_RULES.md).
  bool GetSystemTimeZone(std::string& timeZoneOut, std::string& error);

  // GET /api/core/version/ -- public, no auth required at all (confirmed
  // against the live source, core/api_views.py's `version` view:
  // @permission_classes([AllowAny])), returns {"version": ..., "timestamp":
  // ...} straight from Dispatcharr's own version.py. Used by
  // PVRDispatcharr::GetBackendVersion(), which previously had no real
  // server-version source and reported this addon's own protocol version
  // instead.
  // `httpStatusOut` (when non-null) is the HTTP status, or 0 when no response was received at all.
  bool GetServerVersion(std::string& versionOut, std::string& error, long* httpStatusOut = nullptr);

  // Starts the same short, non-escalating cooldown a transient Login() failure does, without attempting a
  // login: for a caller that has just learned the server is not answering (the startup version check timed out)
  // and would otherwise make every later startup call, beginning with the login, wait out a full timeout of its
  // own. The background thread's deferred syncs and the next EnsureAuthenticated() after the cooldown try again.
  void DeferAuthenticationAfterUnresponsiveServer(const std::string& reason);

  // GET /api/core/timezones/ -- requires auth (confirmed live: 401 without
  // it, matching its view's plain `Authenticated()` permission, unlike
  // GetServerVersion()'s AllowAny). Confirmed against the real source
  // (core/api_views.py's TimezoneListView): returns
  // {"timezones": [...], "grouped": {...}, "count": N} where "timezones"
  // is sorted(pytz.common_timezones), ~440 real IANA names. This addon
  // still can't compute a correct DST-adjusted offset for most of them
  // (see kKnownTimeZones's own comment for why only two DST families are
  // modeled) -- used only to distinguish, in the startup timezone-sync
  // diagnostic, "a real zone this addon just doesn't have DST rules for"
  // from "not a recognized IANA zone at all" for whatever Dispatcharr
  // reports itself configured to.
  bool GetSupportedTimezones(std::vector<std::string>& timezonesOut, std::string& error);

  // GET /api/accounts/users/me/ -- confirmed against the real source
  // (apps/accounts/api_views.py's UserViewSet.me): needs only ordinary
  // authentication, not admin, to read your own account -- a deliberately
  // low-privilege "check my own access level" endpoint, not the
  // admin-only user list/detail routes. Returns user_level among other
  // fields; confirmed against apps/accounts/permissions.py that IsAdmin
  // is exactly user_level >= 10 (matches Dispatcharr's own
  // User.UserLevel.ADMIN choice), and separately confirmed
  // CoreSettingsViewSet's update/partial_update actions (what
  // SetDvrOffsetMinutes() calls) require exactly that IsAdmin permission
  // -- this really is the same admin check the padding write itself
  // needs, not a guess. Used by SyncAdminStatusFromDispatcharr() (retried
  // from the background thread until it succeeds) to grey out the
  // recording-padding settings in Kodi's UI and to warn a non-admin
  // account configured for Server-side timeshift; not itself a permission gate
  // this addon enforces -- Dispatcharr's own server-side check is still
  // what actually matters.
  // Whether the logged-in account has Dispatcharr's Streamer role (ChannelAccess.h, IsStreamerAccount()), from the same
  // reused `users/me` answer as the admin check.
  bool IsCurrentUserStreamer(bool& streamerOut, std::string& error);
  bool IsCurrentUserAdmin(bool& isAdminOut, std::string& error);

  // CoreSettings key "system_settings", field "catchup_enabled" -- the
  // instance-wide catch-up on/off switch. Confirmed live 2026-09-28
  // (docs/OPEN_ITEMS.md) that Dispatcharr's own catch-up endpoint
  // (apps/timeshift/api_views.py) 403s "Catch-up is disabled" when this
  // is false, entirely independent of any per-channel catchupEnabled
  // flag -- see dispatcharr::ShouldOfferCatchup()'s own comment
  // (EpgTagUtil.h) for what this addon does with it. Defaults
  // enabledOut to `true` and returns the fetch's own success/failure
  // separately, so a startup-time caller can fail open (same reasoning
  // as IsCurrentUserAdmin()'s own comment: Dispatcharr's own 403 is
  // still the authoritative enforcement either way) rather than
  // spuriously hiding catch-up entirely just because this one read
  // failed.
  bool IsCatchupEnabledGlobally(bool& enabledOut, std::string& error);
  // The account's DVR access level (see DvrAccess.h), from the same
  // /api/accounts/users/me/ response IsCurrentUserAdmin() reads. False only when the request failed; an answer with no
  // usable user_level is a success with levelKnownOut false and the fail-open level (DvrAccessFromAnsweredUserJson()).
  bool GetCurrentUserDvrAccess(dispatcharr::DvrAccess& accessOut, bool& levelKnownOut, std::string& error);

  // GET /api/accounts/users/me/ -- same endpoint IsCurrentUserAdmin()
  // already calls, just reading a different field
  // (custom_properties.catchup_enabled) from the same response. Kept as
  // its own separate call rather than an extra out-parameter on
  // IsCurrentUserAdmin() itself, so each function still answers exactly
  // one question; the constructor's calls share one request
  // (GetReusableAnswer()). See IsCatchupEnabledGlobally()'s own comment for
  // the fail-open convention this matches.
  bool IsCatchupEnabledForCurrentUser(bool& enabledOut, std::string& error);

  // Raw byte-range recording playback, called through the addon's
  // OpenRecordedStream/ReadRecordedStream/SeekRecordedStream/
  // LengthRecordedStream. Kodi's kodi-dev-kit docs describe
  // PVR_STREAM_PROPERTY_STREAMURL as a fallback used only when an addon
  // doesn't implement these -- but confirmed against a real failure (a live
  // kodi.log showed Kodi's generic CCurlFile hitting a populated STREAMURL
  // directly, bypassing these entirely, including the 401-retry logic
  // below) that populating STREAMURL anyway is NOT harmless once these are
  // implemented: Kodi will happily use it instead, silently skipping this
  // code path. GetRecordingStreamProperties() deliberately leaves STREAMURL
  // unset for a completed recording for that reason. Only supports a
  // completed recording (a real, Range-seekable file) -- an in-progress one
  // is instead served via OpenInProgressRecordingStream() below.
  //
  // Kodi 22 may hold several recorded streams open at once, each under the id the open returned in `streamIdOut`;
  // every later call takes it. Ids are never reused and opening one stream closes nothing, so a Close for an old id
  // can arrive after the next stream's open. An unknown id (already closed, or never issued) is a harmless no-op or
  // an error value, never another stream's data.
  //
  // `notifyViewer` false keeps an HTTP failure in the log only, without DescribeRecordingOpenFailure()'s notification:
  // PVRDispatcharr::OpenRecordedStream() passes it only for an open the viewer asked for
  // (dispatcharr::IsViewerRequestedOpen()), since Kodi's thumbnail loader also opens recordings, repeatedly.
  bool OpenRecordingStream(int recordingId, int64_t& streamIdOut, std::string& error, bool notifyViewer = true);

  // Growing, seekable byte-stream access to the server-side live timeshift
  // buffer -- the actual consumer of StartTimeshiftBuffer() above. Exposes
  // the buffer to Kodi via OpenLiveStream/ReadLiveStream/SeekLiveStream
  // (PVRCapabilities::SetHandlesInputStream), the same "one growing/
  // seekable byte source, Kodi's own internal demuxer does the actual
  // MPEG-TS parsing and PTS-based seek refinement" pattern already proven
  // for completed recordings (OpenRecordingStream/ReadRecordingStreamImpl/
  // SeekRecordingStreamImpl, declared below), just against the companion plugin's
  // per-segment Range-served files instead of one Dispatcharr-served
  // recording file -- confirmed live: real pause/rewind/fast-forward/
  // live-follow on a real channel, including a 95-second rewind spanning
  // several manifest refreshes. This replaced an earlier STREAMURL +
  // inputstream.ffmpegdirect approach that routed through ffmpegdirect's
  // own generic HLS seek instead of Kodi's native demuxer -- confirmed
  // broken 100% of the time regardless of direction or position (see
  // docs/TIMESHIFT.md for that investigation). Calls StartTimeshiftBuffer()
  // itself first to ensure a buffer is actually running for this channel
  // (same as the plain-Play path already does).
  bool OpenLiveTimeshiftStream(const std::string& channelUuid, std::string& error);
  int ReadLiveTimeshiftStream(uint8_t* buffer, unsigned int size);
  int64_t SeekLiveTimeshiftStream(int64_t position, int whence);
  int64_t GetLiveTimeshiftStreamLength();
  // What PVRDispatcharr::GetStreamTimes() reports for the live buffer, read under one lock after one throttled
  // manifest poll, so the three always describe the same manifest (they were four separately locked calls, the
  // duration read after the poll and the begin before it). False when no live stream is open, including one closed (or
  // closed and opened again) while the poll ran, and while an open is still in its cold start (no anchor yet).
  //  - startTime: the real UTC moment of this session's byte 0/PTS 0 (LiveTimeshiftStreamState::wallClockAnchor). It
  //    must NOT be 0/unset: Kodi-core's CPVRGUITimesInfo::UpdateTimeshiftData() treats a falsy start time as "no real
  //    timeshift bounds available" and substitutes the current playback position for both its min and max time,
  //    which makes its "is timeshifting supported" check (end > start) always false and the seek bar's position
  //    fall back to raw wall-clock time -- confirmed live via screenshots: the displayed position kept climbing with
  //    real time wherever a seek landed, while the content itself did seek correctly. See docs/TIMESHIFT.md's
  //    "PVR.TimeshiftProgress*"/seek bar section.
  //  - beginMs/endMs: ComputeLiveStreamTimesMs() (LiveEdgeMargin.h). endMs must grow as the buffer does
  //    (kodi-dev-kit's PVRStreamTimes: "For Live TV, this must be ... point to end of the timeshift buffer").
  struct LiveTimeshiftStreamTimes
  {
    time_t startTime = 0;
    int64_t beginMs = 0;
    int64_t endMs = 0;
  };
  bool GetLiveTimeshiftStreamTimes(LiveTimeshiftStreamTimes& out);

  // FirstAvailableLiveByteOffset() under m_liveStateMutex, for a caller outside this class: the glue harness's stream
  // driver, whose random seeks had called the unlocked one without the lock its precondition asks for.
  int64_t LockedFirstAvailableLiveByteOffset() const;
  // How many manifest polls of the open live stream were skipped unparsed (IsUnchangedManifestRouteAnswer(), or a 304
  // to the last applied answer's ETag), for the glue harness, which has no other way to see that the skip happens
  // rather than only that playback is right.
  uint64_t UnchangedLiveManifestPolls() const;
  void CloseLiveTimeshiftStream();
  // Genuine "is a live-timeshift stream currently open" state, as opposed to
  // just "is server-side timeshift mode enabled in settings" -- the latter
  // doesn't change once a stream closes, so PVRDispatcharr's
  // CanPauseStream()/CanSeekStream()/IsRealTimeStream() need this to avoid
  // misreporting live-timeshift state after the stream has closed. (Recordings
  // are asked about per stream id instead: IsRecordedStreamRealTime(),
  // GetRecordedStreamTimes().)
  bool IsLiveTimeshiftStreamOpen() const;

  // Growing, seekable byte-stream access to an in-progress recording --
  // the same "expose a growing HLS source as one fixed-origin byte
  // address space, let Kodi's own native demuxer handle MPEG-TS parsing
  // and seek refinement" pattern as OpenLiveTimeshiftStream() above,
  // applied to a recording instead of a live channel. Replaced an earlier
  // STREAMURL + inputstream.ffmpegdirect approach (see git history /
  // docs/RECORDINGS.md) that needed a "play from start (seek)"
  // vs. "play live (follow, no seek)" toggle -- a limitation of routing
  // through libavformat's own HLS demuxer, which won't offer seeking
  // without a #EXT-X-ENDLIST-terminated (i.e. static, no-longer-growing)
  // playlist. CInputStreamPVRRecording extends the same
  // CInputStreamPVRBase as CInputStreamPVRChannel (confirmed in Kodi-core
  // source), so the stream-times/pause/seek/real-time callbacks apply
  // identically here (on Kodi 22 their per-stream forms,
  // GetRecordedStreamTimes()/IsRecordedStreamRealTime()) -- a recording reported
  // through those the same way the live buffer is gets real seek and
  // live-follow simultaneously, no toggle needed. Unlike live-timeshift,
  // there's no server-side buffer to start/stop: Dispatcharr's own DVR
  // task keeps writing the recording regardless of whether this addon is
  // reading it, so opening always starts at true byte 0, matching normal
  // recording/VOD conventions (and the existing completed-recording
  // behaviour). startTime is the recording's own real, known start time
  // (kodi::addon::PVRRecording::GetRecordingTime(), the exact value
  // PVRDispatcharr::GetRecordings() already populated it with) -- simpler
  // than live-timeshift's own "anchor at the trim point" approach below,
  // since a recording always starts at true byte 0 with a genuinely known
  // start time, no cold-start trim to anchor instead.
  // `finishedPlaylistGoneOut`, if given, is set true when the open failed because
  // the recording is over and its HLS playlist is gone
  // (InProgressColdStartStep::kFinishedPlaylistGone): the caller should open the
  // finished file with OpenRecordingStream() instead.
  bool OpenInProgressRecordingStream(int recordingId, time_t startTime, int64_t& streamIdOut, std::string& error,
                                     bool* finishedPlaylistGoneOut = nullptr);

  // The calls both kinds of recorded stream share, dispatched on the kind the id was opened as. Read returns 0 for an
  // unknown id (Kodi retries a -1 at once, which would spin); Seek and Length return -1.
  int ReadRecordedStream(int64_t streamId, uint8_t* buffer, unsigned int size);
  int64_t SeekRecordedStream(int64_t streamId, int64_t position, int whence);
  int64_t GetRecordedStreamLength(int64_t streamId);
  void CloseRecordedStream(int64_t streamId);

  struct RecordedStreamTimes
  {
    // The recording's own real start time (passed in at open) and how much of it exists so far, in ms. startTime must
    // not be 0/unset, for the Kodi-core reason in LiveTimeshiftStreamTimes::startTime's comment; here it is simply
    // the recording's real start, since a recording always plays from true byte 0.
    time_t startTime = 0;
    int64_t durationMs = 0;
  };
  enum class RecordedStreamLookup
  {
    kOk,
    kUnknownStream,
    kNoTimes // a completed recording: Kodi works its times out from the container
  };
  // For GetRecordedStreamTimes()'s ptsEnd, which must grow as the recording does (the live-timeshift equivalent is
  // GetLiveTimeshiftStreamTimes()). Triggers a throttled manifest refresh, which is also what keeps a paused
  // viewer's HLS key alive.
  RecordedStreamLookup GetRecordedStreamTimes(int64_t streamId, RecordedStreamTimes& out);
  // Whether the id is open here and, if so, whether it reads a growing source. True for an in-progress stream even
  // once it has finished, as the single-slot IsRealTimeStream() reported it before.
  bool IsRecordedStreamRealTime(int64_t streamId, bool& realTimeOut) const;
  // How many recorded streams are open; the glue harness asserts it returns to 0.
  size_t OpenRecordedStreamCount() const;

private:
  // Makes EnsureAuthenticated() stop trusting the cached token, but only if it
  // is still `rejectedToken` -- a request that was answered 401 uses this so
  // that a token another thread has already replaced isn't invalidated again.
  void InvalidateAccessTokenIfCurrent(const std::string& rejectedToken);

  // Ends the warm-up connection, if there is one. Does not wait for its thread (joined later, or at destruction).
  void ReleaseWarmHold();

  // The current live buffer's access token, read under m_liveStateMutex (empty before start_buffer has answered).
  std::string LiveTimeshiftAccessToken() const;

  // Refreshes this specific viewer's own last-seen time on the plugin side
  // (plugin.py's heartbeat action, viewer_id param). Segment reads refresh
  // it too since they carry the viewer id (BuildTimeshiftSegmentUrl(),
  // timeshift_buffer 0.8.17), so this is what keeps a viewer listed while it
  // is still reading but fetches nothing new (waiting at the live edge), on a
  // plugin without the manifest route: it is skipped while that route answers
  // (ShouldSendTimeshiftHeartbeatAction()). A pause stops the read path, so a
  // paused viewer is kept by PollLiveManifest()'s manifest poll and the
  // file-server keep-alive instead, never by this.
  // Needed so a viewer that later crashes without calling
  // StopTimeshiftBuffer() can be told apart, by the plugin, from one still
  // genuinely watching -- otherwise a stale viewer_id left behind by a
  // crash blocks the reference count from ever reaching zero for the
  // viewers who really do stop cleanly afterwards (see plugin.py's
  // _stale_viewers and docs/TIMESHIFT.md). Called periodically from
  // ReadLiveTimeshiftStreamOnce() while a stream is read, not on every read.
  // Best-effort: a failure here is logged, not surfaced to the caller --
  // losing one heartbeat isn't worth interrupting playback over, since the
  // buffer-wide heartbeat from this same read's own manifest/segment
  // fetches already keeps the buffer itself alive regardless. Bounded by
  // design to a small, fixed worst-case duration and never touches
  // EnsureAuthenticated()/Login()/RefreshAccessToken() -- see this
  // method's own .cpp comment for the live-reproduced stall this fixes:
  // riding along on ReadLiveTimeshiftStream()'s own thread means an
  // unbounded call here is an unbounded stall of Kodi's own demuxer read.
  // `bufferToken` is the access token start_buffer handed back, so the plugin can refuse a heartbeat for a buffer that
  // has since been replaced; empty sends none.
  void SendTimeshiftHeartbeat(const std::string& channelUuid, const std::string& viewerId,
                              const std::string& bufferToken);

  // Byte position of the oldest segment still real server-side -- see
  // dispatcharr::FirstAvailableLiveSegmentIndex(). 0 when nothing has rolled
  // off yet. The caller must hold m_liveStateMutex.
  int64_t FirstAvailableLiveByteOffset() const;
  // SetDvrOffsetMinutes()'s GET-merge-PATCH; the caller holds m_dvrSettingsMutex.
  bool SetDvrOffsetMinutesLocked(const int* preMinutes, const int* postMinutes, std::string& error);

  std::string BaseUrl() const;
  // Whether `url` (taken from a server-supplied playlist) is on exactly the configured
  // scheme, host and port: the only place the X-API-Key may be sent for it. A request to
  // anything else is not made at all -- see dispatcharr::IsSameOrigin().
  bool IsOnConfiguredServer(const std::string& url) const;
  // Whether the one warning about such a segment has been logged yet (it is retried every refresh).
  mutable std::atomic<bool> m_loggedForeignSegment{false};
  static void LogItemsWithoutId(const char* kind, size_t skipped, std::atomic<bool>& logged);
  std::atomic<bool> m_loggedChannelsWithoutId{false};
  std::atomic<bool> m_loggedRecordingsWithoutId{false};
  // httpStatusOut (added 2026-09-27, a 43rd-pass audit -- see
  // dispatcharr::ShouldCountTowardLoginBackoff()'s own comment,
  // AuthBackoff.h, for why): the real HTTP status /api/accounts/token/
  // returned, or 0 if no response was received at all (a transport
  // failure). EnsureAuthenticated(), the one caller, passes a real pointer
  // so it can decide whether this failure should count toward its own
  // consecutive-failure backoff.
  bool Login(std::string& error, long* httpStatusOut = nullptr, long timeoutMsOverride = 0);
  // Login()'s and RefreshAccessToken()'s store of an answer: the access token with its expiry hint, and the refresh
  // token unless `refreshToken` is null (each caller has its own rule for when an answer carries one).
  void StoreTokens(std::string accessToken, const std::string* refreshToken);
  // httpStatusOut (added 2026-09-27, a 47th-pass audit, fixing a real,
  // confirmed gap found via a project-wide review, not itself
  // independently reproduced -- see EnsureAuthenticated()'s own comment
  // for the full account): before this, EnsureAuthenticated() tried
  // RefreshAccessToken() *before* either of its own backoff gates, with
  // no way to classify a failure here the way Login()'s own
  // httpStatusOut lets it. A refresh token, once obtained, never expires
  // from this addon's own perspective until it's actually rejected --
  // unlike Login(), which only runs once per outage until its own
  // backoff clears -- so this was actually the *more* common path for a
  // mid-session outage to hit completely unthrottled, not a rare corner
  // of it.
  bool RefreshAccessToken(std::string& error, long* httpStatusOut = nullptr, long timeoutMsOverride = 0);

  // Finds the one CoreSettings row with the given key and returns its id
  // and full value blob (unmodified) -- GetDvrOffsetMinutes()/
  // SetDvrOffsetMinutes() (key kDvrSettingsKey) and GetSystemTimeZone()
  // (key kSystemSettingsKey) all need this same lookup, just against
  // different rows of the same /api/core/settings/ list.
  //
  // Reuses a recent answer (GetReusableAnswer()) unless reuseRecentAnswer is false, as for the padding write's
  // read-modify-write, which must merge into what the server holds now. `answerDroppedTooDeepOut` says whether the
  // parse of the settings list left anything out (ParseJsonResponseBody()), which that write must refuse.
  bool FindCoreSettingsRow(const std::string& key, int& idOut, nlohmann::json& valueOut, std::string& error,
                           bool* valueWasObjectOut = nullptr, bool reuseRecentAnswer = true,
                           bool* answerDroppedTooDeepOut = nullptr);

  // GET `path`, or the answer to it stored in `memo` if that is recent enough (ReusableAnswer.h): the constructor's
  // syncs read /api/core/settings/ and /api/accounts/users/me/ three times each. Only a successful answer is stored.
  // Null on failure. The answer is shared, never copied: nlohmann's copy recurses once per nesting level, and a copy in
  // and out of this memo overflowed a 1 MiB stack on a deep answer (docs/CLOSED_ITEMS.md, "A deeply nested
  // core-settings or current-user answer overflows the stack again").
  struct ReusedJsonAnswer; // the parsed answer and whether its parse left anything out; defined in the .cpp
  using ReusableJson = dispatcharr::ReusableAnswer<std::shared_ptr<const ReusedJsonAnswer>>;
  std::shared_ptr<const ReusedJsonAnswer> GetReusableAnswer(const char* path, ReusableJson& memo, std::string& error,
                                                            bool reuseRecentAnswer = true);
  // Guards the two memos below, never held across a request.
  std::mutex m_reusableAnswersMutex;
  ReusableJson m_coreSettingsAnswer{dispatcharr::kReusableAnswerMaxAge};
  ReusableJson m_currentUserAnswer{dispatcharr::kReusableAnswerMaxAge};

  // Shared by GetRecordings() (once per list item) and GetRecordingById()
  // (once, for its single item) so the two never drift apart -- same
  // Recording, whether Dispatcharr handed it over as part of a list or on
  // its own. `now` is passed in (rather than called here) so a caller
  // parsing a whole list only reads the clock once, not once per item.
  Recording ParseRecordingJson(const nlohmann::json& item, time_t now);

  // Fetches the raw HLS playlist text for an in-progress recording, with a
  // self-healing retry on a 401. Returns false (with `error` set) on a
  // genuine network/HTTP failure. `wasNotFoundOut`, if given, is set true
  // for a definitive HTTP 404, OR a 3xx redirect (Dispatcharr has genuinely
  // removed this recording's HLS directory, per docs/RECORDINGS.md's own
  // documented concat-plus-viewer-wait-grace removal), and false for every
  // other failure (a transient network/5xx blip) -- lets
  // RefreshInProgressRecordingManifest() distinguish "this recording is
  // genuinely gone" from "try again next cycle" instead of treating both
  // identically. The redirect case is real, confirmed against Dispatcharr's
  // own current upstream source, not itself independently reproduced: on a
  // *naturally*-completed recording (not a user Stop), the server's own
  // `hls()` view (apps/channels/api_views.py) 302-redirects a `.m3u8`
  // request to the permanent `/file/` endpoint once its own HLS directory
  // is gone, rather than 404ing the way a Stop/deleted-recording case does
  // -- this addon never sets CURLOPT_FOLLOWLOCATION here, so that 3xx
  // otherwise came back indistinguishable from a plain 5xx/network blip,
  // and RefreshInProgressRecordingManifest()'s own `finished` flag never
  // went true for this case. Called from RefreshInProgressRecordingManifest().
  // `httpStatusOut`, if given, is set to the last HTTP status the server
  // answered with (0 when no response arrived at all) -- what lets
  // RefreshInProgressRecordingManifest() tell a plain 404 ("no playlist yet,
  // the recording is very young") apart from a 3xx, which `wasNotFoundOut`
  // deliberately lumps together with it.
  bool FetchRawInProgressPlaylist(const std::string& playlistUrl, std::string& playlistText, std::string& error,
                                  bool* wasNotFoundOut = nullptr, long* httpStatusOut = nullptr,
                                  long timeoutMsOverride = 0);

  // The CURLSH* behind m_curlShareState, or nullptr if it failed to
  // initialise -- pass to CURLOPT_SHARE on every easy handle this client
  // creates (Request(), OpenRecordingStream()'s probe, ReadRecordingStreamImpl()'s
  // persistent handle) so they all pull from one DNS and TLS-session cache
  // (connections are not shared, see the constructor). Returns void* (actually CURLSH*) so this header doesn't need
  // <curl/curl.h>; defined in the .cpp, which does.
  void* GetCurlShare() const;

  // A second, separate CURLSH for ProbeSegmentByteSize()'s concurrent probe
  // burst only -- shares DNS/TLS-session but not connections, which first
  // sidestepped a real macOS-libcurl connection-cache crash under that
  // burst. The main share has dropped connection sharing too since, so the
  // two are configured alike. See m_probeCurlShareState's own comment.
  void* GetProbeCurlShare() const;

  // Appends "X-API-Key: <apiKey>" to a curl_slist if apiKey is non-empty,
  // returning the (possibly unchanged) list -- the "attach the current API
  // key if we have one" step every raw-curl call site below needs. `headers`
  // and the return value are void* (actually curl_slist*) for the same
  // <curl/curl.h>-avoidance reason as GetCurlShare().
  static void* AppendApiKeyHeaderIfPresent(void* headers, const std::string& apiKey);

  // Sets the small group of curl options every easy handle in this class
  // configures identically: SSL verification per m_config.verifySsl,
  // m_config.timeoutSeconds, and the given share handle (GetCurlShare() for
  // most callers, GetProbeCurlShare() for ProbeSegmentByteSize()'s
  // concurrent probe burst -- see its own comment for why that one's kept
  // separate). `curl`/`share` are void* (actually CURL*/CURLSH*) for the
  // same reason as GetCurlShare().
  void ApplyStandardCurlOptions(void* curl, void* share) const;

  // A HEAD of `url` (redirects not followed: a 3xx is the answer), bounded to `timeoutMs` for the connect and for the
  // whole request, with the X-API-Key header when `apiKey` is not empty. `started` is false when no easy handle could
  // be created (nothing was sent); otherwise `curlCode` is the CURLcode and `httpCode` the status, 0 if none came.
  struct HeadResult
  {
    bool started = false;
    int curlCode = 0;
    long httpCode = 0;
  };
  HeadResult Head(const std::string& url, long timeoutMs, const std::string& apiKey = std::string());

  // One short request to the timeshift_buffer plugin's file server (see dispatcharr::IsTimeshiftFileServerReachable()):
  // false only when nothing answered. A probe cut short by the shutdown abort says nothing, so it counts as reachable.
  bool ProbeTimeshiftFileServer(const std::string& url);
  // Set once the addon instance is being torn down: every request in flight, and every
  // one started afterwards, then ends at once instead of running to its timeout.
  // Mutable because ApplyStandardCurlOptions() is const and hands libcurl its address.
  mutable std::atomic<bool> m_abortRequests{false};

  // The warm-up connection StartLiveStreamWarmUp() keeps attached while Kodi starts a plain-URL channel. The worker
  // thread owns its curl handle; the owner only sets `stop` and joins.
  struct WarmHold
  {
    std::atomic<bool> stop{false};
    std::atomic<bool> finished{false}; // the worker has returned and can be joined without waiting
    std::thread worker;
  };
  void RunWarmHold(WarmHold& hold, const std::string& url, long budgetMs);
  // Stops `hold` and parks it to be joined; callers hold m_warmHoldMutex.
  void RetireWarmHoldLocked(std::shared_ptr<WarmHold> hold);
  // Joins the parked holds whose worker has returned; callers hold m_warmHoldMutex.
  void ReapWarmHoldsLocked();
  std::mutex m_warmHoldMutex;
  std::shared_ptr<WarmHold> m_warmHold;
  std::vector<std::shared_ptr<WarmHold>> m_retiredWarmHolds;
  std::function<void(ConnectionReport)> m_connectionObserver;
  void NotifyConnection(ConnectionReport report)
  {
    if (report != ConnectionReport::kNone && m_connectionObserver)
      m_connectionObserver(report);
  }
  // What one finished request says about the link, judged over the run of recent ones (LinkHealth). Not while the
  // instance is shutting down: the abort makes every request fail without saying anything about the server.
  LinkHealth m_linkHealth;
  void NotifyLinkAttempt(int curlCode, long httpCode, bool authenticated, bool connectNeverCompleted)
  {
    if (m_abortRequests)
      return;
    NotifyConnection(m_linkHealth.OnAttempt(std::chrono::steady_clock::now(), curlCode, httpCode, authenticated,
                                            connectNeverCompleted));
  }

  // curl_easy_perform() on `curl` for `startUrl`, following up to five redirects
  // but only ones dispatcharr::IsSafeRedirectTarget() allows (same host, never
  // https -> http); anything else is returned as the 3xx response. For requests
  // that carry credentials, in place of CURLOPT_FOLLOWLOCATION. `onRedirect`
  // runs before each followed hop to reset the caller's response buffers;
  // `switchPostToGet` repeats a POST answered 301/302/303 as a GET, as libcurl
  // does. Sets CURLOPT_URL itself. Returns a CURLcode (as an int, since this
  // header doesn't include <curl/curl.h>).
  int PerformWithSafeRedirects(void* curl, const std::string& startUrl, const std::function<void()>& onRedirect,
                               bool switchPostToGet);

  // GET /api/accounts/api-keys/ (APIKeyViewSet.list(): `{"key": <str|null>}`
  // for the authenticated caller, permission class `Authenticated` only, so
  // any role can use it) -- reads the account's current key WITHOUT
  // replacing it, unlike GenerateApiKey(). Always sets `lookupOut`
  // (classified via dispatcharr::ParseApiKeyListResponse()/
  // ClassifyApiKeyLookupFailure(), ApiKeyRecovery.h); returns whether the
  // request itself succeeded. Only ObtainApiKey() calls this.
  bool FetchCurrentApiKey(dispatcharr::ServerApiKeyLookup& lookupOut, std::string& error);

  // POST /api/accounts/api-keys/generate/ -- creates a new key and stores
  // it in this client's own config. LAST RESORT, only ever called from
  // ObtainApiKey() when the account genuinely has no key: Dispatcharr keeps
  // one key per account and this overwrites it unconditionally
  // (`user.api_key = secrets.token_urlsafe(40)`, confirmed against
  // Dispatcharr's own real upstream source), so every call silently
  // revokes the previous key for every other client of the account. Kept
  // private so nothing can reach for it directly again.
  bool GenerateApiKey(std::string& keyOut, std::string& error);

  // Performs one HTTP call. `body` is sent as the JSON request body for
  // POST/PATCH/DELETE-with-body; pass an empty object for bodyless calls.
  // On success, parses the response into `responseOut` (may be left null
  // for 204 No Content) and returns true. `httpStatusOut`, if non-null, is
  // set to the real HTTP status received, 0 for a transport failure (no
  // response received at all), or -1 when a 401 sent it to re-authenticate
  // and that failed, so the request was never retried and its answer is
  // unknown. Login() uses it so EnsureAuthenticated() can distinguish a
  // genuine credential rejection from a transient network/server failure
  // (dispatcharr::ShouldCountTowardLoginBackoff(), AuthBackoff.h); the
  // other callers act on a 404 or on "no response". `errorBodyOut`, if
  // non-null, receives a non-2xx response's body when it parses as JSON
  // (null otherwise); only RequestPluginRun() uses it. `droppedTooDeepOut`, if non-null, says whether the parse left
  // out a too-deep part of the answer (ParseJsonResponseBody()); only GetReusableAnswer() uses it.
  bool Request(const std::string& method, const std::string& path, const nlohmann::json& body,
               nlohmann::json& responseOut, std::string& error, bool withAuth = true, int retryOnAuthFailure = 1,
               long* httpStatusOut = nullptr, long timeoutMsOverride = 0, nlohmann::json* errorBodyOut = nullptr,
               bool* droppedTooDeepOut = nullptr);

  // A list endpoint's GET: EnsureAuthenticated(), Request(), then dispatcharr::CheckedListResponse() (JsonFieldUtil.h)
  // with `what` naming the endpoint in its errors. Returns the list, a pointer into `responseOut` (which must outlive
  // it), or nullptr with `error` set.
  const nlohmann::json* FetchList(const char* path, const std::string& what, nlohmann::json& responseOut,
                                  std::string& error, std::initializer_list<const char*> keys = {"results"},
                                  long* httpStatusOut = nullptr);

  // POST to a plugin's run/ endpoint through Request(), which also accepts Dispatcharr 0.34's HTTP 500 that carries
  // the plugin's own error result (dispatcharr::IsPluginRunErrorEnvelope(), PluginRunResult.h): that body becomes
  // `responseOut` and the call returns true, so the caller's UnwrapPluginRunResult() reads its "retryable", "fatal"
  // and status as it read them in the 200 an older Dispatcharr sent. `httpStatusOut` then says 200 too: the plugin
  // answered, and a caller must not take its answer for the server being out of reach (IsDispatcharrOutOfReach()).
  bool RequestPluginRun(const char* path, const nlohmann::json& body, nlohmann::json& responseOut, std::string& error,
                        long* httpStatusOut = nullptr, long timeoutMsOverride = 0);

  // Calls the timeshift_buffer plugin's run/ endpoint for `action` and
  // unwraps a {status, http_port, playlist_route} response shape, storing
  // the buffer's access token and, from 0.8.19, its manifest route. Only
  // StartTimeshiftBuffer() uses this now (SnapshotTimeshiftBuffer(), the
  // other original caller, was removed once server-side timeshift stopped
  // using STREAMURL+ffmpegdirect -- see docs/TIMESHIFT.md). Left as its own
  // function rather than folded into StartTimeshiftBuffer() since
  // RefreshLiveManifest() below is the same kind of "POST an action, unwrap
  // the envelope" call against a differently-shaped response, so the split
  // still documents the shared pattern even with one caller of this exact
  // signature.
  // retryableOut (when non-null) is set from the plugin's own structured
  // "retryable" response field, the same convention RefreshLiveManifest()'s
  // own fatalOut already uses for "fatal" -- see StartTimeshiftBuffer()'s
  // own comment for why this exists (a caller opening a channel while its
  // buffer is mid-teardown gets this instead of a permanent failure).
  bool CallTimeshiftPluginAction(const std::string& action, const std::string& channelUuid, std::string& error,
                                 const nlohmann::json& extraParams, bool* retryableOut = nullptr);

  Config m_config;
  // Guards only m_config.apiKey -- every other Config field is set once in
  // the constructor (from LoadConfigFromSettings()) and never written
  // again, so reading them elsewhere needs no synchronization; apiKey
  // alone can be rewritten later, at any time, by ObtainApiKey() when it
  // adopts the account's existing key (and GenerateApiKey() under it, as a
  // last resort) -- see ObtainApiKey()'s own comment; callable from several
  // different stream-opening code paths on whichever thread happens to be
  // using them. Mutable so the several const read sites (GetApiKey()) can
  // still lock it.
  mutable std::mutex m_apiKeyMutex;
  // The key whose refusal recovery could not get past (ApiKeyRefusal.h), under m_apiKeyMutex.
  mutable dispatcharr::RefusedApiKeyCooldown<> m_refusedApiKey;
  // The key to send on a request made on behalf of `heldKey`: empty while that key is in its refusal cooldown.
  std::string ApiKeyToSend(const std::string& heldKey) const;
  // After a 401 to a request that sent `sentKey` on behalf of `heldKey`: runs ObtainApiKey() and answers whether
  // there is now another key to retry with (ShouldRetryWithRecoveredApiKey()); if not, starts the cooldown for the key
  // that was sent, so the next reads stop adding refusals to Dispatcharr's failed-key limit.
  bool RecoverFromRefusedApiKey(const std::string& sentKey, const std::string& heldKey);
  // After a request sent without `heldKey` because it is withheld was refused (IsWithheldKeyRefusal()): looks the
  // account's key up again, at the pace TakeRecoveryTurn() sets, and answers whether there is now another key
  // to retry with.
  bool RecoverWithheldApiKey(const std::string& sentKey, const std::string& heldKey, long httpCode);
  // Whether a recording read refused with `httpCode` is to be tried again: a key other than `heldKey` is held by now,
  // or `heldKey` is withheld and it is not known yet if the account has another
  // (RefusedApiKeyCooldown::IsLookupUnanswered()).
  bool IsRefusalAwaitingApiKey(const std::string& heldKey, long httpCode) const;
  // A request that carried `sentKey` and has no recovery of its own (a HEAD) was refused: starts that key's cooldown,
  // and leaves the key lookup to the next request turned away without it (RecoverWithheldApiKey()).
  void NoteApiKeyRefused(const std::string& sentKey) const;
  // Serializes ObtainApiKey() end to end (unlike m_apiKeyMutex, which only
  // guards the string itself and is never held across network I/O): the
  // in-progress-recording manifest refresh and the read thread can each hit
  // a 401 at the same time, and two unserialized recoveries could each
  // generate a key, leaving m_config.apiKey holding whichever finished
  // storing last while the server holds the other's. Lock order:
  // m_apiKeyRecoveryMutex -> m_authFlowMutex -> m_authStateMutex ->
  // m_apiKeyMutex, never the reverse (nothing holding either auth mutex
  // ever calls ObtainApiKey()).
  std::mutex m_apiKeyRecoveryMutex;
  // Two mutexes, so that a thread that only needs the current token is never held up behind a login or refresh
  // (docs/CLOSED_ITEMS.md, "m_authMutex held across a network round trip"; it was one recursive mutex held across
  // the whole HTTP call, so the live read's manifest refresh, a heartbeat or the realtime thread could wait a
  // full request timeout for another thread's login):
  //   - m_authStateMutex guards the token fields and the login-failure state below. Held only for short reads
  //     and writes, never across a network call or a call that locks the other.
  //   - m_authFlowMutex serializes the login/refresh flow itself and is held across its network calls, but only
  //     a thread that actually has to authenticate ever takes it: EnsureAuthenticated() returns on a valid cached
  //     token before reaching it, and looks again after getting it (another thread may just have succeeded, or
  //     failed and set a backoff that answers for this call too).
  // Lock order: m_authFlowMutex, then m_authStateMutex. Login() and RefreshAccessToken() require the flow mutex
  // to be held and take the state mutex only to write their result. Neither needs to be recursive: nothing
  // under the flow mutex re-enters EnsureAuthenticated() (they call Request() without auth and without retry).
  std::mutex m_authStateMutex;
  // Timed: a short-bounded caller waits for it no longer than its bound (EnsureAuthenticated()).
  std::timed_mutex m_authFlowMutex;
  std::string m_accessToken;
  std::string m_refreshToken;
  std::chrono::steady_clock::time_point m_accessTokenExpiry;
  // Login()-failure backoff state, also guarded by m_authStateMutex -- see
  // AuthBackoff.h's ComputeLoginBackoffSeconds() for why this exists.
  // Reset to 0/empty by a successful Login() or token refresh
  // (EnsureAuthenticated()'s own job); otherwise lasts for this client
  // instance's lifetime, which is fine since a credentials/settings fix
  // makes Kodi restart the addon, which builds a new instance.
  int m_consecutiveLoginFailures = 0;
  std::chrono::steady_clock::time_point m_loginBackoffUntil;
  std::string m_lastLoginError;
  // A short, fixed, non-escalating cooldown for a transient Login()
  // failure (added 2026-09-27, a 46th-pass audit, fixing a real,
  // confirmed regression in the 43rd-pass fix that added
  // dispatcharr::ShouldCountTowardLoginBackoff() -- see its own comment,
  // AuthBackoff.h, for the fix that made this necessary): that fix
  // correctly stopped a transport failure/5xx from escalating the same
  // exponential backoff a genuine credential rejection does, but left a
  // transient failure with *no* backoff at all -- m_consecutiveLoginFailures
  // stays 0, so the gate above never engages, so `EnsureAuthenticated()`
  // re-attempts `Login()` on every single call from every thread during
  // an extended network outage (a blackholed host, a firewall DROP
  // causing a slow TCP-level timeout rather than a fast refused/RST).
  // `Login()` ran under the one auth mutex that `EnsureAuthenticated()`/
  // `RefreshAccessToken()`/`Request()`'s own token-copy all used (now split, see m_authFlowMutex) -- for its
  // own full blocking HTTP call (up to `timeoutSeconds`, 30s default), so
  // this addon's own several concurrent callers (the background channel/
  // EPG thread, now waking every minute for a never-loaded state per the
  // 43rd-pass fix, the recording-refresh thread, the realtime-update
  // WebSocket reconnect loop, and Kodi's own per-channel
  // GetEPGForChannel() sweep, now retrying every 5 minutes per that same
  // fix) would each serialize behind, then repeat, a full ~30s blocking
  // login attempt for as long as the outage lasts -- exactly the
  // thundering-herd/serialization storm AuthBackoff.h's own original
  // comment already documents a real incident for for bad credentials,
  // just reopened here for a genuine outage instead. Set (not escalated)
  // on any Login() failure ShouldCountTowardLoginBackoff() says shouldn't
  // count toward the real backoff; checked the same way as
  // m_channelsLastFailedAt/dispatcharr::IsRetryDue() elsewhere in this
  // codebase.
  std::chrono::steady_clock::time_point m_transientLoginFailedAt;
  // Whether that cooldown was armed by an attempt that only waited the short bound
  // (dispatcharr::IsTransientCooldownBlocking()).
  bool m_transientLoginArmedByShortAttempt = false;
  // The HTTP status of the failure that armed that cooldown (0 for no response), which EnsureAuthenticated() reports
  // for a call the cooldown turns away.
  long m_transientLoginFailedStatus = -1;
  // When a login last followed a 5xx refresh whose probe with the held token got 401 (kHeldTokenRefused,
  // ShouldLoginAfterHeldTokenRefused()); zero is never. Under m_authStateMutex.
  std::chrono::steady_clock::time_point m_lastHeldTokenLoginAt{};
  // Matches ComputeLoginBackoffSeconds()'s own kInitialSeconds (AuthBackoff.cpp)
  // -- a transient failure gets the same first-failure wait a genuine
  // credential rejection does, it just never escalates beyond it.
  static constexpr int kTransientLoginRetrySeconds = 30;
  // Local IP curl reports (CURLINFO_LOCAL_IP) for the most recent
  // successful Request() -- i.e. the interface this machine actually
  // reaches Dispatcharr through. OpenLiveTimeshiftStream() passes this to
  // start_buffer so the timeshift plugin's ffmpeg connection (which
  // otherwise looks like it comes from Dispatcharr's own container, since
  // it runs server-side) can be attributed to the real viewing device via
  // an X-Forwarded-For-style header instead of showing 127.0.0.1.
  std::mutex m_lastLocalIpMutex;
  std::string m_lastLocalIp;

  // Opaque pointer to a small heap-allocated struct (CurlShareState, defined
  // in the .cpp) holding a CURLSH* and the mutexes that guard it. Every
  // curl_easy_init() this client does (Request(), the recording-stream
  // helpers) is still a fresh easy handle per call/open recording -- unlike
  // ReadRecordingStreamImpl's single reused CURL*, a lone shared easy handle
  // isn't safe here, since Kodi's PVR API can call into this client from
  // multiple threads at once (see the class comment above). A CURLSH share
  // object is libcurl's own answer to exactly that: a cache safely shared
  // across separate, concurrently-used easy handles, as long as the
  // application supplies lock/unlock callbacks (libcurl doesn't lock it
  // internally) -- see GetCurlShare() and the constructor/destructor. It
  // shares DNS and TLS sessions only: connection sharing, the original
  // point below, was dropped on 2026-10-05 because it crashed inside libcurl
  // (see the constructor). History of why it was added: a companion session's real
  // measurements: a single "Record" press fires several Request() calls in
  // a row (create, then a timer/recordings refresh), and on WiFi each one
  // independently exposed to a fresh-connection latency spike produced a
  // visible (1.8s-10s observed) delay before Kodi's own "recording started"
  // notification appeared, versus a low latency under calm conditions.
  void* m_curlShareState =
      nullptr; // DNS and TLS-session sharing only, never the connection cache (see the constructor)

  // Second CURLSH, used only by ProbeSegmentByteSize() when called from
  // RefreshInProgressRecordingManifest()'s concurrent probe fan-out (up to
  // 16 threads at once, all against the same host). Confirmed live on
  // a current macOS (real system libcurl -- crash report
  // Kodi-2026-01-01-000000.ips) that sharing CURL_LOCK_DATA_CONNECT across
  // that specific burst crashes inside that libcurl build's own
  // connection-cache return/close path, not this addon's lock/unlock
  // callbacks (which were already correctly handling the *other* kind of
  // concurrent access this client always allowed -- occasional background-
  // thread calls alongside active playback -- crash-free through extensive
  // live testing). Shares DNS and TLS-session (far more mature in
  // libcurl's share interface than connection sharing, and still a real
  // win for a same-host burst, especially TLS handshake avoidance over
  // HTTPS) but never touches the connection cache at all, sidestepping the
  // crash mechanism entirely rather than working around one specific
  // libcurl build/version.
  void* m_probeCurlShareState = nullptr;

  // Caches the last successful CreateCatchupSession() result so Kodi 21's second call for the same Play reuses it
  // instead of creating a redundant Dispatcharr catch-up session, for at most kCatchupSessionCacheMaxAge
  // (CatchupSessionCache.h has why). Its own mutex rather than the auth ones: unrelated state, and
  // CreateCatchupSession() calls EnsureAuthenticated() (which takes those) between its two uses of this.
  std::mutex m_catchupSessionCacheMutex;
  dispatcharr::CatchupSessionCacheEntry m_catchupSessionCache;

  // What every open recorded stream shares, so the registry can hold both kinds and a call can tell which it was given.
  // Each state object owns its own locks: two streams must not wait on each other's reads, and a stream that Close
  // removed stays valid for a read still running on it (the registry hands out shared_ptr).
  struct RecordedStreamBase
  {
    enum class Kind
    {
      kCompleted,
      kInProgress
    };
    explicit RecordedStreamBase(Kind k) : kind(k)
    {
    }
    virtual ~RecordedStreamBase() = default;
    RecordedStreamBase(const RecordedStreamBase&) = delete;
    RecordedStreamBase& operator=(const RecordedStreamBase&) = delete;
    const Kind kind;
  };

  struct RecordingStreamState : RecordedStreamBase
  {
    RecordingStreamState() : RecordedStreamBase(Kind::kCompleted)
    {
    }
    // Frees `curl` if a stream is ever dropped without CloseRecordingStreamImpl() (no path does that today).
    ~RecordingStreamState() override;
    // Held for a whole read, seek and Close. The completed path had no lock of its own and relied on Kodi never
    // calling it from two threads; with several streams open, Close of one id can race a read on it.
    std::mutex ioMutex;
    bool open = false;
    std::string url; // final URL after following any redirect
    int64_t length = -1;
    int64_t position = 0;
    // Persistent libcurl easy handle, reused across every ReadRecordingStreamImpl()
    // call for the current open recording so HTTP keep-alive actually applies
    // across sequential range reads -- a fresh curl_easy_init()/cleanup() per
    // read meant a brand-new TCP connection (and TLS handshake, over HTTPS)
    // for every single demuxer read, which is negligible on a low-latency LAN
    // but confirmed (via a companion session's real WiFi measurements: a single
    // bulk connection vs. many small reads with a fresh connection each,
    // both against the same host) to starve playback on a
    // higher-latency/jittery link even with plenty of raw bandwidth for the
    // recording's bitrate. Created lazily on the first read, cleaned up in
    // CloseRecordedStream(). Stored as void* rather than CURL* so this
    // header doesn't need <curl/curl.h>; CURL is itself just an opaque alias
    // for void in curl.h, so the cast back in the .cpp is exact.
    void* curl = nullptr;
    // Set when a ranged read came back as a plain 200 -- the server (or a proxy
    // in front of it) ignores Range, so the bytes cannot be trusted at any offset
    // past 0. Every later read then ends the stream (EOF) without another request,
    // see ServerIgnoredRangeRequest().
    bool rangeIgnored = false;
    // Consecutive reads that failed for a reason that will not clear, see RecordPermanentReadFailure().
    PermanentReadFailureTracker permanentReadFailures;
  };
  // Counts a read of a completed recording that failed for a reason that will not clear: -1 until the run has
  // lasted long enough (RecordPermanentReadFailure()), then 0 (end of stream) from then on. The caller holds ioMutex.
  int FailRecordingReadPermanently(RecordingStreamState& st, long httpCode);

  struct LiveTimeshiftSegmentInfo
  {
    std::string filename;
    int64_t sequence = 0;   // HLS media-sequence-derived, stable across refetches
    int64_t byteOffset = 0; // in this stream's own fixed-origin address space
    int64_t byteSize = 0;
    int64_t timeOffsetMs = 0; // ditto, fixed-origin
  };

  // Only one live-timeshift stream open at a time, unlike recorded streams (see m_recordedStreams).
  struct LiveTimeshiftStreamState
  {
    bool open = false;
    std::string channelUuid;
    // Generated fresh by OpenLiveTimeshiftStream() and sent as start_buffer's
    // viewer_id -- lets the plugin reference-count viewers of a shared
    // buffer (registers on start, deregisters on the matching
    // StopTimeshiftBuffer() at Close), so it can tell whether *this* viewer
    // was the last one before actually tearing anything down, instead of
    // either killing a buffer other viewers still need (the original
    // concurrent-viewer bug) or never proactively tearing one down at all
    // (which starves a provider's concurrent-stream limit -- see
    // docs/TIMESHIFT.md's "Concurrent viewers" section for both).
    std::string viewerId;
    // Per-buffer token the plugin's own file server requires on every
    // request (see plugin.py's _check_access_token) -- captured once from
    // StartTimeshiftBuffer()'s response (CallTimeshiftPluginAction()'s own
    // comment has the full mechanism) and reused for every later segment
    // fetch, since it doesn't change for the life of the buffer.
    std::string accessToken;
    std::string segmentBaseUrl; // "http://host:port/<uuid>/" -- filename appended per-request
    int fileServerPort = 0;     // the port in segmentBaseUrl, for the message when it cannot be reached
    // Ordered by sequence, append-only for the life of this open stream --
    // byteOffset/timeOffsetMs are this stream's OWN fixed-origin addressing,
    // deliberately NOT the plugin response's own (relative-to-that-fetch)
    // offsets: the plugin's rolling window means "byte 0" in a fresh fetch
    // shifts to newer content over time, which would silently invalidate
    // any position already handed to Kodi's demuxer. See
    // RefreshLiveManifest()'s merge logic and get_live_manifest's own
    // docstring in plugin.py for why sequence is the stable join key.
    std::vector<LiveTimeshiftSegmentInfo> segments;
    // The lowest sequence the plugin's latest manifest still lists (-1 until
    // the first one arrives) -- everything in `segments` below it has been
    // rolled off server-side. See dispatcharr::FirstAvailableLiveSegmentIndex()
    // (LiveEdgeMargin.h) for what depends on it and why.
    int64_t oldestAvailableSequence = -1;
    int64_t totalBytes = 0;
    int64_t totalDurationMs = 0;
    int64_t position = 0;
    // Real UTC wall-clock moment this session's local byte 0/PTS 0
    // corresponds to -- set once, right when OpenLiveTimeshiftStream()'s
    // own trim-to-live-edge-margin rebases the kept segments to local 0
    // (see that trim's own comment for why local 0 isn't the server-side
    // buffer's true beginning), and never touched again for the life of
    // this open stream. Approximate to within the few seconds the kept
    // margin segments span -- good enough for GetStreamTimes()'s startTime,
    // which only needs to be non-zero and roughly right, not
    // sub-segment-precise; see LiveTimeshiftStreamTimes::startTime's
    // own comment for what actually depends on it being non-zero at all.
    time_t wallClockAnchor = 0;
    // When the last refresh was attempted, whether or not it succeeded: the 500 ms throttle's clock.
    std::chrono::steady_clock::time_point lastManifestFetch{};
    // Set by SeekLiveTimeshiftStream() on every call. ReadLiveTimeshiftStream()
    // uses this to tell "this read is likely one of ffmpeg's own internal
    // seek probes" apart from "normal sequential playback that's caught up
    // to live" when deciding how long to wait for the tail to grow -- see
    // its own comment for why that distinction matters.
    std::chrono::steady_clock::time_point lastSeekTime{};
    // Position where a short (likely-probe) catch-up wait last gave up, so
    // a later read landing at that exact same position -- meaning it's not
    // a fresh probe candidate anymore, ffmpeg is genuinely stuck waiting
    // there -- escalates to the full segment-duration budget instead of
    // repeating the short one indefinitely. See ReadLiveTimeshiftStream()'s
    // own comment.
    int64_t lastShortGiveUpPosition = -1;
    // Where the current wait at the live tail began (see TailWaitEpisode, CatchUpUtil.h).
    dispatcharr::TailWaitEpisode tailWait;
    // Last time SendTimeshiftHeartbeat() was actually called for this
    // viewer, not the last manifest/segment fetch -- ReadLiveTimeshiftStream()
    // uses this to send one on an interval (kHeartbeatInterval, local to
    // that function) instead of on every single read.
    std::chrono::steady_clock::time_point lastHeartbeatSent{};
    // When MaybeSendLiveTimeshiftKeepAlive() next owes the file server a request: pushed an interval out by every
    // segment read and answered keep-alive, so a viewer that is playing never sends one.
    std::chrono::steady_clock::time_point nextKeepAliveAt{};
    // When a keep-alive last ended, and when one last got an answer: the live tail wait's evidence that the buffer is
    // alive while the plugin's actions go unanswered (DecideTailWaitFileServerCheck()).
    std::chrono::steady_clock::time_point lastKeepAliveAttemptAt{};
    std::chrono::steady_clock::time_point lastKeepAliveAnsweredAt{};
    // The file server's manifest route, once start_buffer's answer or a manifest has named it (never, with a plugin
    // older than 0.8.19), and when it may be tried again after a failed attempt (ShouldTryManifestRoute(),
    // TimeshiftFileServerKeepAlive.h).
    std::string manifestRouteName;
    std::chrono::steady_clock::time_point manifestRouteRetryAt{};
    // The manifest route's last answer that RefreshLiveManifest() applied, byte for byte: an identical answer is not
    // parsed again (IsUnchangedManifestRouteAnswer()). Empty until one is, and after an answer from the action.
    std::string lastAppliedRouteBody;
    // That answer's ETag (timeshift_buffer 0.8.21), sent as If-None-Match so an unchanged answer comes back as a 304
    // with no body (ClassifyManifestRouteResponse()). Set and cleared with lastAppliedRouteBody; empty with an older
    // plugin, which sends none.
    std::string lastAppliedRouteEtag;
    uint64_t unchangedManifestPolls = 0; // UnchangedLiveManifestPolls()
    // The segment base URL at which the manifest route last answered, so OpenLiveTimeshiftStream() does not probe a
    // file server that has just answered there (ShouldProbeTimeshiftFileServerOnOpen()).
    std::string routeAnsweredBaseUrl;
    void* curl = nullptr; // persistent handle, same rationale as RecordingStreamState::curl
    // Set once a manifest says the plugin's ffmpeg has exited (`ended`): the buffer is
    // frozen, so a read at the tail ends the stream instead of waiting, while a read
    // behind the tail still plays -- see IsAtEndedTail(). Sticky, unlike `fatal`, it never
    // blocks reading what is already known.
    bool ended = false;
    bool endedLogged = false; // the end-of-buffer message is logged once, not on every read
    // Set once RefreshLiveManifest() reports the plugin's own `fatal` flag
    // during a *steady-state* refresh (not the cold-start one OpenLiveTimeshiftStream()
    // already handles) -- confirmed this buffer will never produce another
    // segment, most commonly the underlying ffmpeg process having died or
    // lost its upstream connection sometime after playback was already
    // under way. Before this existed, ReadLiveTimeshiftStream()'s catch-up
    // loop had no way to tell that apart from an ordinary "just waiting for
    // the next segment" gap, so it retried forever, every single Read()
    // call, silently returning 0 with nothing worse than a debug log line --
    // to a user, playback just froze indefinitely with no explanation.
    // Checked up front so a confirmed-dead buffer short-circuits
    // immediately, without paying for another doomed network round trip.
    // A fatal stream answers every read with 0, the only answer that ends a PVR channel in Kodi: its
    // NextPVRStream() asks the player to retry a read error (-1) forever unless the stream is at EOF, which is
    // what the -1 this used to answer did (docs/CLOSED_ITEMS.md, "A live stream marked fatal leaves Kodi
    // buffering instead of ending").
    bool fatal = false;
    // The viewer has been told the stream is dead (once per stream; the file-server notice counts).
    bool fatalNotified = false;
    // This Open() session's own running count of segment-body fetches that
    // have failed (anything but a usable 200/206, a 404 included since
    // 2026-10-29) in a row -- reset to 0 by a successful read. See
    // dispatcharr::ShouldGiveUpAfterSegmentFetchFailure()'s own comment
    // (SegmentFetchFailure.h) for the real, live-confirmed request-storm
    // bug this bounds: without a cap, a segment fetch failing for a reason
    // RefreshLiveManifest() itself can't positively confirm as fatal (a
    // stale access_token against a buffer that silently restarted with a
    // fresh one is the known case; see that header's own comment) retried
    // forever with no backoff.
    int consecutiveSegmentFetchFailures = 0;
    // When the current streak of those failures began (value-initialized when there is none), so a give-up needs the
    // streak to have lasted -- see dispatcharr::ShouldGiveUpAfterSegmentFetchFailure().
    std::chrono::steady_clock::time_point firstSegmentFetchFailureAt{};
  };
  LiveTimeshiftStreamState m_liveTimeshiftStream;

  // Locking for the live-timeshift state above (docs/CLOSED_ITEMS.md, "No locking around live-timeshift /
  // in-progress stream state"). Kodi may call GetStreamTimes()/the length getters (which refresh the manifest)
  // on a different thread from Read/Seek/Open/Close, so:
  //   - m_liveStateMutex guards every field of m_liveTimeshiftStream and m_liveSession. It is held only for
  //     short reads and writes of that state, never across a network call, a sleep, or a call into another
  //     function that locks it (it is not recursive).
  //   - m_liveRefreshMutex makes RefreshLiveManifest() one-at-a-time: a refresh that finds one already running
  //     returns at once unless forced, in which case it waits its turn. Without it two refreshes merged the same
  //     new segments twice.
  //   - m_liveCurlMutex is held while the persistent segment-fetch handle (`curl`) is in use or being freed, so
  //     Close cannot free it under a transfer.
  //   - m_liveSession changes on every open and close. Anything that drops m_liveStateMutex around a network
  //     call remembers the session first and discards its result if it moved, so a result for a closed stream
  //     never lands in the next one.
  // Lock order, outermost first: m_liveCurlMutex or m_liveRefreshMutex, then m_liveStateMutex.
  mutable std::mutex m_liveStateMutex;
  std::mutex m_liveRefreshMutex;
  std::mutex m_liveCurlMutex;
  uint64_t m_liveSession = 0;
  // OpenLiveTimeshiftStream()'s fresh start: the live state cleared and a new session, so a thread still working on the
  // old one finds it gone. Takes m_liveStateMutex. Never with a segment handle open (it is created on the first read).
  void ResetLiveTimeshiftState();
  // An open that fails after its start_buffer: deregisters the viewer (StopTimeshiftBuffer()), so the buffer and the
  // provider slot it holds do not run on until the plugin's reaper notices, then ResetLiveTimeshiftState().
  void AbandonLiveTimeshiftOpen(const std::string& channelUuid, const std::string& viewerId);

  // Fetches the plugin's get_live_manifest action and merges any segments
  // not already known into m_liveTimeshiftStream, extending its fixed-origin
  // address space -- called on open, and again whenever a read/seek/length
  // call needs to know about content newer than what's already known. Not
  // merely a cache refresh: an unconditional replace would shift byte 0 out
  // from under a position already handed to Kodi's demuxer. `force` bypasses
  // the small throttle (see the .cpp) that keeps a tight demux-read loop
  // from re-fetching the manifest on every single call. `fatalOut`, if
  // non-null, is set true when the plugin reports the buffer will never
  // succeed (ffmpeg already exited -- see plugin.py's own
  // BufferFailedError) rather than just "not ready yet". The cold-start
  // retry loop in OpenLiveTimeshiftStream() stops retrying on it instead of
  // waiting out its full budget against something that can't recover on its
  // own; the steady-state callers (the read path's tail wait, the
  // segment-failure handler, PollLiveManifest()) mark the stream fatal.
  // `coldStart` (OpenLiveTimeshiftStream()'s own wait for the first segment) uses the configured request timeout
  // instead of the short bound steady-state refreshes get: Open is allowed to take a full timeout, and with the
  // short bound an API that merely answers slowly (6 s per request) could never start a stream -- live check,
  // docs/CLOSED_ITEMS.md's "The unresponsive-server timeout changes".
  // `pluginAnsweredNotReadyOut`, if non-null, is set true when the plugin itself answered "not ready" without `fatal`
  // (its ffmpeg is alive and has not produced a segment yet), as opposed to a transport or HTTP failure: only that
  // earns the cold-start loop the longer wait (ColdStartTryLimit()).
  // `httpStatusOut`, if non-null, gets the get_live_manifest request's HTTP status, 0 when it got no response. When
  // authentication fails first it gets EnsureAuthenticated()'s status instead (the token lapses during a long outage);
  // -1 when nothing is known (the throttle, or the login backoff turning the call away).
  // Once start_buffer's answer or a manifest has named the plugin's manifest route (timeshift_buffer 0.8.19), the same
  // answer comes from the file server instead, and the action is asked only when the route does not answer
  // (FetchLiveManifestRoute()).
  bool RefreshLiveManifest(bool force, std::string& error, bool* fatalOut = nullptr, bool coldStart = false,
                           bool* pluginAnsweredNotReadyOut = nullptr, long* httpStatusOut = nullptr);
  // One GET of the manifest route at `url`, with If-None-Match: `ifNoneMatch` when that is not empty: true with the
  // body and ETag (empty when none came) of a 200 answer, which the caller checks is the plugin's
  // (WrapManifestRouteAnswer()), or with `notModifiedOut` set for a 304 to that ETag; false for anything else
  // (ClassifyManifestRouteResponse()), logged at debug level with `logUrl` (token redacted).
  bool FetchLiveManifestRoute(const std::string& url, const std::string& logUrl, const std::string& ifNoneMatch,
                              std::string& bodyOut, std::string& etagOut, bool& notModifiedOut);
  // The get_live_manifest action itself: authentication, then the plugin run/ request, with the cold start's longer
  // bound when `coldStart`.
  bool RequestLiveManifestAction(const std::string& channelUuid, const std::string& viewerId,
                                 const std::string& accessToken, bool coldStart, nlohmann::json& responseOut,
                                 std::string& error, long* httpStatusOut);
  // The throttled refresh behind GetLiveTimeshiftStreamLength() and GetLiveTimeshiftStreamTimes(), which marks the
  // stream fatal when the plugin answers `fatal` (see the .cpp).
  void PollLiveManifest();

  // Shared give-up-or-retry handling for ReadLiveTimeshiftStream()'s
  // segment-body fetch, called after a failure (a transport-level curl
  // error, a 404 for a recycled segment, or another status that is not
  // 200/206) the caller has
  // already logged its own failure-specific detail for. See
  // dispatcharr::ShouldGiveUpAfterSegmentFetchFailure()'s own comment
  // (SegmentFetchFailure.h) for the full incident and design -- this owns
  // the RefreshLiveManifest() call and the bounded-retry-vs-fatal
  // decision, returning the value ReadLiveTimeshiftStream() itself should
  // return (kRetrySegmentFetch to try again, after its delay; 0 once given up and
  // m_liveTimeshiftStream.fatal is set).
  int HandleLiveTimeshiftSegmentFetchFailure();
  // Tells the viewer once that the live stream is dead, after a read answered 0 for a fatal stream.
  void NotifyLiveStreamFatalOnce();
  // One pass of ReadLiveTimeshiftStream(); returns kRetrySegmentFetch when a segment fetch failed and the
  // caller should try again.
  int ReadLiveTimeshiftStreamOnce(uint8_t* buffer, unsigned int size);
  static constexpr int kRetrySegmentFetch = -2;

  struct InProgressRecordingSegmentInfo
  {
    std::string url;        // absolute, already resolved against the playlist's own baseDir
    int64_t byteOffset = 0; // in this stream's own fixed-origin address space
    int64_t byteSize = 0;
    int64_t timeOffsetMs = 0; // ditto, fixed-origin
  };

  struct InProgressRecordingStreamState : RecordedStreamBase
  {
    InProgressRecordingStreamState() : RecordedStreamBase(Kind::kInProgress)
    {
    }
    // Frees `curl` and the cached segment (a failed open's half-built state included).
    ~InProgressRecordingStreamState() override;
    // The same rules as the live-timeshift state's (see the block at m_liveStateMutex), one set per stream.
    // stateMutex guards every other field here. curlMutex is held for a whole segment fetch and the copy out of
    // `cachedSegmentBytes` that follows it, so Close, which takes it before clearing the state, never frees the handle
    // or the cached bytes under a read. refreshMutex serialises manifest refreshes. Order: refresh, then curl, then
    // state; the shared segment cache's own mutex (m_inProgressSegmentCacheMutex) and the shared manifest snapshots'
    // (m_inProgressManifestSnapshotsMutex) are leaves below all of them, never held together.
    mutable std::mutex stateMutex;
    std::mutex refreshMutex;
    std::mutex curlMutex;
    bool open = false;
    int recordingId = -1;
    // Real UTC wall-clock start time of the underlying recording -- see
    // RecordedStreamTimes::startTime's own comment (GetRecordedStreamTimes()).
    time_t startTime = 0;
    // Append-only for the life of this open stream: Dispatcharr's own HLS
    // output for a recording, unlike the live-timeshift plugin's rolling
    // buffer, never evicts old segments (a recording is meant to be kept
    // in full), so there's no rolling-window/sequence-number complication
    // to handle here -- "already have N segments, only look at any past
    // that" is enough.
    std::vector<InProgressRecordingSegmentInfo> segments;
    int64_t totalBytes = 0;
    int64_t totalDurationMs = 0;
    int64_t position = 0;
    // Set once Dispatcharr reports this recording as no longer in
    // progress (checked on every manifest refresh) -- lets
    // ReadInProgressRecordingStreamImpl() treat "caught up to the known tail"
    // as genuine EOF instead of polling for more that will never come.
    bool finished = false;
    // When `finished` was first held back for want of an #EXT-X-ENDLIST --
    // see dispatcharr::GateFinishedOnEndList().
    std::optional<std::chrono::steady_clock::time_point> endListWaitingSince;
    // When the last refresh was attempted, whether or not it succeeded: the throttle's clock (500 ms near the tail,
    // longer well behind it, see dispatcharr::ChooseInProgressRefreshInterval()).
    std::chrono::steady_clock::time_point lastManifestFetch{};
    // When a segment read last came back 404: the refresh that follows keeps the short interval, see
    // dispatcharr::ChooseInProgressRefreshInterval().
    std::chrono::steady_clock::time_point lastSegmentNotFoundTime{};
    // Whether the last refresh that reached the merge left listed segments unmerged, see
    // dispatcharr::ChooseInProgressRefreshInterval().
    bool segmentsPendingMerge = false;
    // When the last lookup-and-playlist fetch this stream used began, its own or one shared by another stream of the
    // recording (m_inProgressManifestSnapshots) -- see dispatcharr::CanReuseSharedInProgressManifest().
    std::chrono::steady_clock::time_point lastAppliedManifestStartedAt{};
    // The leading unmerged segment that could not be sized, and for how long -- see
    // UnprobeableSegment.h.
    dispatcharr::UnprobeableSegmentTracker unprobeableSegment;
    // Same seek-probe-vs-real-catch-up distinction as
    // LiveTimeshiftStreamState -- see ReadLiveTimeshiftStream()'s comment
    // for why this matters; the same generic Kodi/ffmpeg seek-probing
    // behaviour applies here too, since this uses the same native-demuxer
    // mechanism.
    std::chrono::steady_clock::time_point lastSeekTime{};
    int64_t lastShortGiveUpPosition = -1;
    void* curl = nullptr; // persistent handle, same rationale as RecordingStreamState::curl
    // Whole-segment cache for ReadInProgressRecordingStreamImpl() -- required,
    // not just an optimisation: unlike the completed-recording `/file/`
    // endpoint, Dispatcharr's in-progress-recording HLS segment endpoint
    // ignores the Range header entirely and always serves the full segment
    // body from its own byte 0 regardless of what was requested (confirmed
    // live -- see ContentLengthHeaderCallback()'s own comment, CurlCallbacks.h,
    // for the same finding against a ranged-GET probe). A per-read ranged GET against that
    // endpoint would therefore silently hand back the segment's own leading
    // bytes on every read past the first, corrupting the reconstructed
    // stream from the second read of each segment onward -- confirmed live
    // by a companion session as continuous H.264 decode errors and growing
    // audio desync from the very start of playback. Fetching each segment's
    // full body exactly once and serving every read against it from memory
    // sidesteps the server's lack of Range support entirely, the same way
    // the HEAD-based size probe does for sizing. cachedSegmentByteOffset is
    // that segment's own byteOffset (its address in this stream's
    // fixed-origin space), -1 when nothing is cached; only ever holds the
    // one segment current reads are landing in, evicted (replaced) the
    // moment position moves to a different segment.
    std::vector<uint8_t> cachedSegmentBytes;
    int64_t cachedSegmentByteOffset = -1;
    // When MaybeSendInProgressHlsKeepAlive() next owes the server a request
    // to keep this recording's HLS directory alive -- see
    // HlsViewerKeepAlive.h for why a paused viewer needs one. Pushed out
    // by every request that itself lands on a `.ts` URL (segment fetches,
    // size probes), so a playing stream never sends any. Zero means due.
    std::chrono::steady_clock::time_point nextHlsKeepAliveAt{};
    // Set once a keep-alive came back 404/3xx (the directory is already
    // gone), so a paused viewer doesn't keep asking every retry interval
    // for something that can't come back.
    bool hlsKeepAliveGone = false;
    // The server has positively confirmed this recording's HLS content is
    // permanently gone (deleted outright, or finished with its directory
    // already removed) -- see dispatcharr::IsInProgressContentGone().
    // Sticky, unlike `finished`: nothing that is gone comes back, so every
    // later refresh returns immediately without touching the network and a
    // read needing a segment it doesn't already hold reports EOF instead
    // of asking a server that will only answer 404.
    bool contentGone = false;
    // Consecutive segment reads that failed for a reason that will not clear, see RecordPermanentReadFailure().
    PermanentReadFailureTracker permanentReadFailures;
  };

  // Every open recorded stream, completed or in progress, by the id Kodi was given. Opening never closes another entry.
  dispatcharr::RecordedStreamRegistry<RecordedStreamBase> m_recordedStreams;

  // The per-kind halves of the public Read/Seek/Length/Close/Times calls above.
  int ReadRecordingStreamImpl(RecordingStreamState& st, uint8_t* buffer, unsigned int size);
  int64_t SeekRecordingStreamImpl(RecordingStreamState& st, int64_t position, int whence);
  void CloseRecordingStreamImpl(RecordingStreamState& st);
  int ReadInProgressRecordingStreamImpl(InProgressRecordingStreamState& st, uint8_t* buffer, unsigned int size);
  int64_t SeekInProgressRecordingStreamImpl(InProgressRecordingStreamState& st, int64_t position, int whence);
  int64_t GetInProgressRecordingStreamLengthImpl(InProgressRecordingStreamState& st);
  int64_t GetInProgressRecordingStreamDurationMsImpl(InProgressRecordingStreamState& st);
  void CloseInProgressRecordingStreamImpl(InProgressRecordingStreamState& st);

  // Cross-open cache of already-probed segments for an in-progress
  // recording, keyed by recordingId. Dispatcharr's in-progress HLS output
  // is append-only (see InProgressRecordingStreamState::segments' own
  // comment) -- a segment probed on one open is still valid, at the same
  // byte offset, on the next -- so without this, reopening the same
  // still-recording (e.g. after a channel switch, or resuming after
  // pausing playback in the Kodi UI) would otherwise re-probe every single
  // already-known segment from scratch every time -- on top of the cost
  // every *first* open already pays for a recording that's been running a
  // while, which was confirmed live (a ~2h-in recording took 29.4s to
  // open, entirely spent probing 1,800 already-elapsed segments one at a
  // time). A finished recording's entry is kept for a short while rather
  // than cleared at once: Kodi 22's stream-details probe opens a
  // just-finished recording through this path while its HLS folder is still
  // there -- see dispatcharr::ShouldPruneInProgressSegmentCacheEntry(). It
  // is erased once its HLS folder is confirmed gone.
  struct InProgressRecordingSegmentCache
  {
    std::vector<InProgressRecordingSegmentInfo> segments;
    int64_t totalBytes = 0;
    int64_t totalDurationMs = 0;
    // Whether the stream that last touched this entry saw the recording
    // finished: such an entry is pruned much sooner.
    bool finished = false;
    // Set every time this entry is touched -- backs the opportunistic
    // TTL-based prune RefreshInProgressRecordingManifest() runs alongside
    // its own normal cache-touch. Real, confirmed leak this fixes (found
    // via code reading): the "finished" cleanup (then an erase, now the
    // shorter finished TTL) only ever runs if this exact recording's stream
    // is reopened again after it finishes
    // -- a recording watched partway while in progress, then abandoned
    // (channel changed, never tuned back in) before it naturally
    // completes, otherwise leaked its entry for the rest of this
    // DispatcharrClient instance's lifetime (a completed recording is
    // watched through OpenRecordingStream() instead, which never looks
    // at this map at all).
    std::chrono::steady_clock::time_point lastUpdated{};
  };
  std::map<int, InProgressRecordingSegmentCache> m_inProgressSegmentCache;
  std::mutex m_inProgressSegmentCacheMutex;

  // The newest successful lookup and playlist fetch of each in-progress recording, published by the stream that made
  // it so another open stream of the same recording can use it instead of fetching again -- see
  // dispatcharr::CanReuseSharedInProgressManifest() for when it may. Only a refresh that got this far successfully
  // publishes one; a failed fetch is never shared, so each stream still decides `finished` and `contentGone` from its
  // own failures. Kept only while it can still be used: dropped when the recording finishes, when one of its streams
  // closes, and when older than the throttle interval at the next publish.
  struct InProgressManifestSnapshot
  {
    std::chrono::steady_clock::time_point startedAt{};
    bool lookupOk = false;
    bool recordingInProgress = false;
    std::string playlistText;
  };
  std::map<int, std::shared_ptr<const InProgressManifestSnapshot>> m_inProgressManifestSnapshots;
  // A leaf, like m_inProgressSegmentCacheMutex; the two are never held together.
  std::mutex m_inProgressManifestSnapshotsMutex;

  // Fetches the recording's current HLS playlist (FetchRawInProgressPlaylist)
  // and merges any segments not already known into
  // `st`, extending its fixed-origin address space,
  // probing each newly-discovered segment's byte size with a tiny HEAD
  // request (HLS playlists carry durations via #EXTINF, never byte sizes) --
  // same pattern as RefreshLiveManifest(), adapted for a plain HLS text
  // response instead of the timeshift plugin's own JSON manifest action.
  // `force` bypasses the small throttle that keeps a tight demux-read loop
  // from re-fetching on every single call. `coldStartRetryableOut`, if
  // given, is set true when a failed refresh is worth waiting out rather
  // than giving up on -- see dispatcharr::ShouldRetryInProgressColdStart()
  // (RecordingVisibility.h); only OpenInProgressRecordingStream()'s
  // cold-start loop reads it.
  // `coldStart` is set by OpenInProgressRecordingStream()'s own loop: an open keeps the configured timeout even when
  // it was seeded with segments from a previous open of the same recording (dispatcharr::IsInProgressSteadyState()).
  // With two streams of one recording open, one may use the lookup and playlist the other has just fetched
  // (m_inProgressManifestSnapshots), and the sizes it has just probed (m_inProgressSegmentCache).
  // `probeDeadline` is the open's own wall-clock budget: no new batch of segment probes starts past it (see
  // dispatcharr::ShouldProbeNextBatch()). A steady-state refresh bounds its own probing to one short bound.
  bool RefreshInProgressRecordingManifest(
      InProgressRecordingStreamState& st, bool force, std::string& error, bool* coldStartRetryableOut = nullptr,
      bool coldStart = false,
      std::chrono::steady_clock::time_point probeDeadline = std::chrono::steady_clock::time_point::max());

  // Sends the periodic HEAD on the newest known segment that keeps
  // Dispatcharr from removing a finished recording's HLS directory out from
  // under a viewer that is paused with segments still unread -- see
  // HlsViewerKeepAlive.h for the full story, including why it deliberately
  // stops once the reader has caught up to the tail. Cheap no-op unless one
  // is actually due; called from RefreshInProgressRecordingManifest(),
  // which GetRecordedStreamTimes()'s polling keeps reaching through a pause.
  void MaybeSendInProgressHlsKeepAlive(InProgressRecordingStreamState& st);
  // Keeps the live timeshift buffer, and this viewer on it, alive through the plugin's file server while nothing else
  // reaches it: a pause, or a wait at the live edge (TimeshiftFileServerKeepAlive.h). Cheap no-op unless one is due;
  // takes m_liveStateMutex itself, so a caller holding it releases it first. Called from PollLiveManifest(), which
  // GetStreamTimes() keeps reaching through a pause, and from ReadLiveTimeshiftStreamOnce().
  void MaybeSendLiveTimeshiftKeepAlive();
  // The request itself, shared by that and the live tail wait. `forTailWait` asks for an answer now rather than on the
  // schedule (DecideTailWaitFileServerCheck()); true when the file server answered for this buffer, just now or within
  // the last interval. Takes m_liveStateMutex itself.
  bool SendLiveTimeshiftKeepAlive(bool forTailWait);

  // A tiny HEAD request to learn one segment's total byte size via
  // Content-Length -- HLS playlists carry each segment's duration
  // (#EXTINF) but never its size. Not a ranged GET: Dispatcharr's
  // in-progress-recording HLS segment endpoint ignores Range entirely and
  // always serves the full body with a 200 (see ContentLengthHeaderCallback's
  // own comment), so this reads Content-Length off a HEAD instead. Returns
  // -1 on any failure (network error, non-200, or no parseable
  // Content-Length); the caller skips a segment it can't size rather than
  // corrupting the cumulative offsets that follow.
  // `timeoutMsOverride` > 0 bounds the HEAD (a steady-state refresh, see dispatcharr::IsInProgressSteadyState(): up to
  // 16 of them run at once, and each would otherwise wait the whole connection timeout on a server that has stopped
  // answering).
  int64_t ProbeSegmentByteSize(const std::string& segmentUrl, long timeoutMsOverride = 0) const;

  // Client-side placeholder for a just-created one-time recording's title,
  // matched by the real Dispatcharr recording id (parsed from
  // CreateOneTimeRecording()'s own POST response) to whatever this addon
  // was called with. Dispatcharr only learns a recording's real title
  // asynchronously (custom_properties.program.title, populated a moment
  // after the recording actually starts, see GetRecordings()), but Kodi
  // already told AddOneTimeTimer() the correct EPG-derived title *before* this
  // client ever calls Dispatcharr -- CreateFromEpg() reads it from the EPG
  // tag the user clicked "Record" on. Caching that and using it in
  // GetRecordings() in place of the "Recording <id>" fallback means the
  // correct title shows immediately, without needing to wait for
  // Dispatcharr's enrichment or a later refresh to catch up at all, for
  // the common EPG-matched case.
  //
  // Keyed by recordingId, not channelId (changed 2026-09-26, a 32nd-pass
  // audit, fixing a real, confirmed bug flagged but not fixed by an
  // earlier, 25th-pass audit, not itself independently reproduced): the
  // start-time-clamping case above (Dispatcharr silently clamps an
  // already-airing recording's own stored start_time to the moment it
  // actually began, not the EPG programme's own start time this addon
  // sent) is why this was never matched on start time either, but
  // matching by channel ALONE went further than that clamp required --
  // it let ANY other untitled recording on the same channel (an old
  // completed "Custom Recording" that never gets a title from Dispatcharr
  // at all, or an unrelated future scheduled timer) borrow this one's
  // in-flight title for the rest of the cache entry's TTL, not just the
  // specific recording this addon actually just created. See
  // dispatcharr::FindPendingTitleForRecording()'s own comment
  // (PendingTitleLookup.h) for the real corruption path that opened.
  // Entries expire after a few minutes regardless
  // (dispatcharr::kPendingTitleTtl, pruned on every add and on every
  // untitled recording parsed) since Dispatcharr's own enrichment should
  // have long since caught up by then, and to avoid an unbounded cache.
  struct PendingTitle
  {
    int recordingId = 0;
    std::string title;
    std::chrono::steady_clock::time_point insertedAt;
  };
  std::mutex m_pendingTitlesMutex;
  std::vector<PendingTitle> m_pendingTitles;

  // Serializes SetDvrOffsetMinutes()'s own GET-merge-PATCH -- fix for a
  // real, confirmed regression found via a project-wide review (a
  // 21st-pass audit), not itself independently reproduced: a settings
  // dialog save that changes BOTH recording_pre_offset_minutes and
  // recording_post_offset_minutes in one go delivers two
  // OnAddonSettingChanged() notifications back to back (confirmed
  // against Kodi's own source: CAddonDll::SaveSettings()'s own
  // TransferSettings() re-delivers every changed setting synchronously,
  // in settings.xml order), each spawning its own detached
  // SetDvrOffsetMinutes() call. Before this addon's own nullable-pointer
  // fix (see MergeDvrOffsetMinutes()'s own comment, JsonFieldUtil.h),
  // both concurrent calls pushed the *same* two values (both read from
  // Kodi's own already-saved local settings), so the race was harmless
  // regardless of interleaving. That fix made each call push only the
  // one offset it's actually responsible for, relying on its own fresh
  // GET to preserve the other -- but two such calls running concurrently
  // can each GET the row *before* either one's PATCH lands, so the
  // second PATCH's own "preserve the other key" merge is built from a
  // value that's already stale by the time it's sent, silently losing
  // the first call's own edit. Without serializing the two, a single
  // settings-dialog save that changes both offsets at once can leave
  // Dispatcharr with only one of the two edits actually applied, while
  // Kodi's own local settings show both as changed successfully.
  //
  // Also guards CreateSeriesRule()/DeleteSeriesRule() (added 2026-09-26,
  // a 27th-pass audit) -- see either one's own comment: Dispatcharr
  // stores its own series-rule list inside this exact same shared
  // dvr_settings row, reached through a different, non-merging write
  // path than the padding PATCH above, so the two need to be serialized
  // from this addon's own side to avoid one undoing the other.
  std::mutex m_dvrSettingsMutex;
};

} // namespace dispatcharr
