#include "DispatcharrClient.h"

#include "ApiKeyRecovery.h"
#include "AuthBackoff.h"
#include "CatchUpUtil.h"
#include "CatchupSessionCache.h"
#include "CatchupSessionRequest.h"
#include "ChannelAccess.h"
#include "ChannelParser.h"
#include "CurlCallbacks.h"
#include "DateTimeFormat.h"
#include "EpgTagUtil.h"
#include "HlsViewerKeepAlive.h"
#include "InProgressSegmentCache.h"
#include "UnprobeableSegment.h"
#include "BoundedParallel.h"
#include "JsonFieldUtil.h"
#include "JsonResponse.h"
#include "LiveEdgeMargin.h"
#include "LiveManifestParser.h"
#include "M3u8SegmentParser.h"
#include "PendingTitleLookup.h"
#include "PluginRunResult.h"
#include "PluginUrlUtil.h"
#include "RecordingHttpUtil.h"
#include "RecordingParser.h"
#include "RecordingVisibility.h"
#include "RedirectPolicy.h"
#include "SegmentAppendOffsets.h"
#include "SegmentFetchFailure.h"
#include "SegmentLookup.h"
#include "Staleness.h"
#include "StreamPropertyUtil.h"
#include "StreamSeek.h"
#include "StreamWarmUp.h"
#include "StringUtil.h"
#include "TimeUtil.h"
#include "TimerRequestBuilder.h"
#include "TimerRuleParser.h"
#include "TimeZoneUtil.h"
#include "TimeshiftFileServerKeepAlive.h"

#include <curl/curl.h>
#include <kodi/General.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <random>
#include <new>
#include <thread>

using json = nlohmann::json;

namespace dispatcharr
{

namespace
{

// ---------------------------------------------------------------------
// Every path below exists in Dispatcharr 0.34.1's URL configuration
// (apps/*/api_urls.py, core/api_urls.py, dispatcharr/urls.py; checked
// 2026-11-29). Dispatcharr
// moves fast: check a drifted one against http://<your-server>:9191/api/swagger/
// and docs/API_NOTES.md.
// ---------------------------------------------------------------------
constexpr const char* kTokenPath = "/api/accounts/token/";
constexpr const char* kTokenRefreshPath = "/api/accounts/token/refresh/";
constexpr const char* kChannelsPath = "/api/channels/channels/";
// Confirmed against a live instance's own OpenAPI schema (GET /api/schema/).
// The old primary guess, /api/channels/channel-groups/, doesn't exist at all
// -- Dispatcharr's SPA catches unmatched routes and serves index.html for it,
// which returned HTTP 200 but wasn't JSON, so it always failed to parse.
constexpr const char* kChannelGroupsPath = "/api/channels/groups/";
constexpr const char* kEpgOutputPath = "/output/epg";
// Both confirmed against a live instance's own OpenAPI schema -- see the
// endpoint/payload notes in DispatcharrClient.h.
constexpr const char* kRecordingsPath = "/api/channels/recordings/";
constexpr const char* kSeriesRulesPath = "/api/channels/series-rules/";
// Confirmed against the live router: apps/epg/api_urls.py registers this
// viewset as "epgdata" (not "epg-data" or "epg/data/"), a real REST route
// with a path-addressable id -- unlike series rules, which have none.
constexpr const char* kEpgDataPath = "/api/epg/epgdata/";
constexpr const char* kEpgProgramSearchPath = "/api/epg/programs/search/";
constexpr const char* kRecurringRulesPath = "/api/channels/recurring-rules/";
constexpr const char* kCoreSettingsPath = "/api/core/settings/";
constexpr const char* kVersionPath = "/api/core/version/";
constexpr const char* kTimezonesPath = "/api/core/timezones/";
constexpr const char* kCurrentUserPath = "/api/accounts/users/me/";
// Confirmed against a live instance: every CoreSettings "group" (system
// timezone, DVR padding/comskip/path-templates, proxy tuning, ...) is one
// row in this generic key/value table, addressed by its own numeric id
// (not by key directly) -- GetDvrOffsetMinutes()/SetDvrOffsetMinutes()
// find the row with this key by listing and filtering, not by assuming a
// fixed id (that id is a plain auto-increment DB primary key and isn't
// guaranteed the same across different Dispatcharr installs).
constexpr const char* kDvrSettingsKey = "dvr_settings";
constexpr const char* kSystemSettingsKey = "system_settings";
constexpr const char* kLogosPath = "/api/channels/logos/";
// Confirmed against a live instance: creates a session-bound catch-up
// (archived programme) playback URL that stays valid via a sliding idle
// window for as long as it's actively used, rather than embedding a
// short-lived JWT directly in the stream URL.
constexpr const char* kCatchupSessionsPath = "/api/catchup/sessions/";
constexpr const char* kApiKeyGeneratePath = "/api/accounts/api-keys/generate/";
// GET on this same route returns the caller's own current key without
// touching it (APIKeyViewSet.list(), apps/accounts/api_views.py) --
// unlike POST .../generate/ above, which always replaces it.
constexpr const char* kApiKeyListPath = "/api/accounts/api-keys/";
// Fixed to this addon's own companion Dispatcharr plugin (see
// dispatcharr-plugin/timeshift_buffer/ in this repo) -- "timeshift_buffer"
// is that plugin's directory name, which Dispatcharr's loader uses
// verbatim as its registry key. Confirmed against Dispatcharr's own source
// (apps/plugins/api_urls.py) that the generic run endpoint takes the
// plugin key as a URL segment, not a request body field.
constexpr const char* kTimeshiftPluginRunPath = "/api/plugins/plugins/timeshift_buffer/run/";
// Same mechanism, this addon's other companion plugin (see
// dispatcharr-plugin/recording_edl/ in this repo).
constexpr const char* kRecordingEdlPluginRunPath = "/api/plugins/plugins/recording_edl/run/";

// Stream tuning shared by the live-timeshift and in-progress recording paths, which handle the same situations the
// same way. One definition each, so the two paths cannot drift apart.
// The shortest gap between two manifest/playlist refreshes that were not forced (dispatcharr::ShouldThrottleRefresh());
// an in-progress recording read well behind its tail waits longer (dispatcharr::ChooseInProgressRefreshInterval()).
constexpr std::chrono::milliseconds kMinRefreshInterval{500};
// The pause between polls while a reader waits at the tail for more data.
constexpr int kCatchUpSleepMs = 250;
// How soon after a seek a read at the tail counts as Kodi's seek probe (dispatcharr::IsLikelySeekProbe()).
constexpr std::chrono::milliseconds kSeekProbeWindow{800};
// How long a recording read (finished or in progress) retries a transient failure inside one call
// (dispatcharr::IsTransientReadFailure()).
constexpr std::chrono::milliseconds kTransientReadBudget{20000};

// Unique-enough per-Open()-session id for the plugin's viewer reference
// counting (see LiveTimeshiftStreamState::viewerId's own comment) -- only
// needs to not collide between viewers concurrently watching the same
// channel, not to be cryptographically unguessable, so a random 64-bit
// value hex-encoded is plenty.
std::string GenerateViewerId()
{
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  std::uniform_int_distribution<uint64_t> dist;
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(dist(rng)));
  return std::string(buf);
}

// Backs DispatcharrClient::m_curlShareState and m_probeCurlShareState. A
// CURLSH DNS and TLS-session cache shared across every easy handle this
// client creates, so short-lived per-call handles (Request(), the
// recording-stream probe) skip repeat lookups and TLS handshakes; the
// connection cache is not shared (see the constructor), so each such call
// still opens its own connection. A lone shared easy handle isn't safe here
// since Kodi's PVR API can call into this client from multiple threads at once.
// libcurl doesn't lock a share object internally; these mutexes back the
// lock/unlock callbacks below, which is the standard, documented pattern
// for using one across threads (CURLSHOPT_LOCKFUNC/UNLOCKFUNC).
constexpr int kCurlShareLockCount = 8; // headroom above CURL_LOCK_DATA_LAST

struct CurlShareState
{
  CURLSH* handle = nullptr;
  std::array<std::mutex, kCurlShareLockCount> locks;
};

void CurlShareLock(CURL*, curl_lock_data data, curl_lock_access, void* userptr)
{
  auto* state = static_cast<CurlShareState*>(userptr);
  int index = static_cast<int>(data);
  if (index >= 0 && index < kCurlShareLockCount)
    state->locks[index].lock();
}

void CurlShareUnlock(CURL*, curl_lock_data data, void* userptr)
{
  auto* state = static_cast<CurlShareState*>(userptr);
  int index = static_cast<int>(data);
  if (index >= 0 && index < kCurlShareLockCount)
    state->locks[index].unlock();
}

CurlShareState* MakeCurlShareState(bool shareConnections)
{
  auto* state = new CurlShareState();
  state->handle = curl_share_init();
  if (state->handle)
  {
    curl_share_setopt(state->handle, CURLSHOPT_LOCKFUNC, CurlShareLock);
    curl_share_setopt(state->handle, CURLSHOPT_UNLOCKFUNC, CurlShareUnlock);
    curl_share_setopt(state->handle, CURLSHOPT_USERDATA, state);
    if (shareConnections)
      curl_share_setopt(state->handle, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
    curl_share_setopt(state->handle, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
    curl_share_setopt(state->handle, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
  }
  return state;
}

void FreeCurlShareState(CurlShareState* state)
{
  if (state)
  {
    if (state->handle)
      curl_share_cleanup(state->handle);
    delete state;
  }
}

// An easy handle and a header list freed on every way out of a function, so an early return cannot leak either.
// An easy handle keeps its own connection cache (the shared ones hold none, see the constructor), so its lifetime is
// how long its connection stays open: a call that goes on to wait, retry or re-login after its transfer calls reset()
// where it used to call curl_easy_cleanup(), so the connection still closes there and not at the end of the scope.
class CurlEasyHandle
{
public:
  CurlEasyHandle() : m_handle(curl_easy_init())
  {
  }
  ~CurlEasyHandle()
  {
    if (m_handle)
      curl_easy_cleanup(m_handle);
  }
  CurlEasyHandle(const CurlEasyHandle&) = delete;
  CurlEasyHandle& operator=(const CurlEasyHandle&) = delete;
  CURL* get() const
  {
    return m_handle;
  }
  explicit operator bool() const
  {
    return m_handle != nullptr;
  }
  void reset()
  {
    if (m_handle)
      curl_easy_cleanup(m_handle);
    m_handle = nullptr;
  }

private:
  CURL* m_handle;
};

class CurlHeaderList
{
public:
  CurlHeaderList() = default;
  explicit CurlHeaderList(void* list) : m_list(static_cast<curl_slist*>(list))
  {
  }
  ~CurlHeaderList()
  {
    curl_slist_free_all(m_list);
  }
  CurlHeaderList(const CurlHeaderList&) = delete;
  CurlHeaderList& operator=(const CurlHeaderList&) = delete;
  // A failed append leaves the list as it was (curl_slist_append() returns nullptr then, without freeing it).
  void Append(const char* header)
  {
    if (curl_slist* grown = curl_slist_append(m_list, header))
      m_list = grown;
  }
  curl_slist* get() const
  {
    return m_list;
  }

private:
  curl_slist* m_list = nullptr;
};

} // namespace

DispatcharrClient::DispatcharrClient(Config config) : m_config(std::move(config))
{
  // The connection cache is NOT shared (found by the thirteenth hardening sweep, 2026-10-05): sharing
  // CURL_LOCK_DATA_CONNECT across threads crashes inside libcurl's own connection-cache code. It was
  // reproduced on the stock Ubuntu 24.04 libcurl 8.5.0 (a SEGV in curl_easy_perform) both through the
  // real DispatcharrClient driven by 16 threads against a local fake server (4 of 5 runs; 0 of 6 with
  // this flag off) and by a 30-line plain-C program with no addon code (5 of 5 at 8 threads, none at 3, 4
  // and 6), so it is the same libcurl defect the probe share below sidesteps on macOS, not a macOS
  // peculiarity, and the addon can have 5 to 7 transfers in flight at once (the channel/EPG thread, the
  // recording refresh, the realtime reconnect refresh, the stream-read thread with its heartbeat and
  // manifest refreshes, GetStreamTimes() polling, the detached padding and AddTimer threads, and Kodi's
  // own timer calls). DNS and TLS-session sharing stay, and a persistent read handle keeps its own
  // keep-alive connection; what is lost is reusing one short request's connection for the next.
  m_curlShareState = MakeCurlShareState(/*shareConnections=*/false);
  // A second, separate share for ProbeSegmentByteSize(), kept as it was: confirmed live on a current macOS (real system
  // libcurl, crash report Kodi-2026-01-01-000000.ips) that sharing CURL_LOCK_DATA_CONNECT across
  // ProbeSegmentByteSize()'s concurrent probe burst (up to 16 threads at once, all against the same host, all calling
  // curl_easy_cleanup() within milliseconds of each other) crashes inside
  // that libcurl build's own connection-cache return/close path
  // (Curl_conncache_return_conn) -- a real bug in that specific libcurl,
  // not a gap in this addon's own lock/unlock callbacks (which are
  // correctly implemented and had already been running the *other*,
  // non-bursty concurrent access this client always allowed -- background
  // refresh threads alongside active playback -- crash-free through
  // extensive live testing). DNS and TLS-session sharing are far more
  // mature/battle-tested in libcurl's share interface than connection
  // sharing, so this second share keeps those (still meaningfully faster
  // for a same-host probe burst, especially the TLS handshake avoidance
  // over HTTPS) while never touching the connection cache at all --
  // sidestepping the crash mechanism entirely rather than working around
  // a specific libcurl version/platform.
  m_probeCurlShareState = MakeCurlShareState(/*shareConnections=*/false);
}

DispatcharrClient::~DispatcharrClient()
{
  // The warm-up connection first: its worker thread uses the curl share freed below.
  ReleaseWarmHold();
  // The persistent stream handles first: a handle still attached to a share when the share is cleaned up leaves
  // curl_share_cleanup() failing with CURLSHE_IN_USE, so both the handle and the share leaked. Only freed here, no
  // network (the stop request of a live Close is the caller's to make, and ~PVRDispatcharr() aborts what is in flight).
  for (const auto& stream : m_recordedStreams.TakeAll())
  {
    if (stream->kind == RecordedStreamBase::Kind::kInProgress)
      CloseInProgressRecordingStreamImpl(static_cast<InProgressRecordingStreamState&>(*stream));
    else
      CloseRecordingStreamImpl(static_cast<RecordingStreamState&>(*stream));
  }
  {
    std::lock_guard<std::mutex> curlLock(m_liveCurlMutex);
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    if (m_liveTimeshiftStream.curl)
      curl_easy_cleanup(static_cast<CURL*>(m_liveTimeshiftStream.curl));
    m_liveTimeshiftStream.curl = nullptr;
  }
  FreeCurlShareState(static_cast<CurlShareState*>(m_curlShareState));
  FreeCurlShareState(static_cast<CurlShareState*>(m_probeCurlShareState));
}

void* DispatcharrClient::GetCurlShare() const
{
  auto* state = static_cast<CurlShareState*>(m_curlShareState);
  return state ? state->handle : nullptr;
}

void* DispatcharrClient::GetProbeCurlShare() const
{
  auto* state = static_cast<CurlShareState*>(m_probeCurlShareState);
  return state ? state->handle : nullptr;
}

std::string DispatcharrClient::BaseUrl() const
{
  std::string scheme = m_config.useHttps ? "https://" : "http://";
  return scheme + FormatHostForUrl(m_config.host) + ":" + std::to_string(m_config.port);
}

bool DispatcharrClient::IsOnConfiguredServer(const std::string& url) const
{
  return IsSameOrigin(url, BaseUrl());
}

int DispatcharrClient::PerformWithSafeRedirects(void* curlPtr, const std::string& startUrl,
                                                const std::function<void()>& onRedirect, bool switchPostToGet)
{
  CURL* curl = static_cast<CURL*>(curlPtr);
  // Followed here rather than by CURLOPT_FOLLOWLOCATION so that each hop can be
  // checked against dispatcharr::IsSafeRedirectTarget() first: this is only
  // used for requests carrying credentials (an X-API-Key header, a bearer
  // token, a login body), which libcurl would otherwise send to whatever host
  // and scheme a redirect named -- see that function's own comment.
  constexpr int kMaxRedirects = 5;
  std::string current = startUrl;
  for (int hop = 0;; ++hop)
  {
    curl_easy_setopt(curl, CURLOPT_URL, current.c_str());
    const CURLcode res = curl_easy_perform(curl);
    if (res != CURLE_OK)
      return static_cast<int>(res);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    // Which statuses are redirects, when the chain is too long, when a POST is repeated as a GET, and the order in
    // which an absent Location, an unsafe target and the hop limit are decided: dispatcharr::DecideRedirectStep()
    // (RedirectPolicy.h, tested).
    char* location = nullptr;
    curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &location);
    const bool hasLocation = location && *location;
    std::string next = hasLocation ? std::string(location) : std::string();
    const RedirectStep step = DecideRedirectStep(code, hop, kMaxRedirects, switchPostToGet, hasLocation,
                                                 hasLocation && IsSafeRedirectTarget(current, next));
    if (step == RedirectStep::kReturnResponse)
      return static_cast<int>(res);
    if (step == RedirectStep::kRefuseUnsafe)
    {
      // Not followed: the caller sees the 3xx itself, which every call site
      // already treats as a failure. Only hosts are logged -- a redirect's
      // query string can carry a token.
      const UrlOrigin from = ParseUrlOrigin(current);
      const UrlOrigin to = ParseUrlOrigin(next);
      kodi::Log(ADDON_LOG_WARNING,
                "pvr.dispatcharr-unofficial: refused to follow a redirect (HTTP %ld) from %s://%s to %s://%s -- "
                "credentials only follow a redirect to the same host, never to another host or from https to http",
                code, from.scheme.c_str(), from.host.c_str(), to.valid ? to.scheme.c_str() : "?",
                to.valid ? to.host.c_str() : "(not an absolute http(s) URL)");
      return static_cast<int>(res);
    }
    if (step == RedirectStep::kFailTooMany)
      return static_cast<int>(CURLE_TOO_MANY_REDIRECTS);
    if (step == RedirectStep::kFollowAsGet)
      curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    if (onRedirect)
      onRedirect();
    current = std::move(next);
  }
}

bool DispatcharrClient::Request(const std::string& method, const std::string& path, const json& body, json& responseOut,
                                std::string& error, bool withAuth, int retryOnAuthFailure, long* httpStatusOut,
                                long timeoutMsOverride, json* errorBodyOut, bool* droppedTooDeepOut)
{
  // Serialized before curl_easy_init(), and through TrySerializeJsonBody()
  // rather than a plain body.dump() -- see that function's own comment
  // (JsonFieldUtil.h) for the real std::terminate crash path a plain
  // dump() left open here.
  std::string bodyStr;
  if (!body.is_null() && !TrySerializeJsonBody(body, bodyStr, error))
    return false;

  CurlEasyHandle curlHandle;
  if (!curlHandle)
  {
    error = "Failed to initialise libcurl";
    return false;
  }
  CURL* curl = curlHandle.get();

  std::string url = BaseUrl() + path;
  std::string responseBody;

  CurlHeaderList headers;
  headers.Append("Content-Type: application/json");
  headers.Append("Accept: application/json");
  std::string authHeader;
  // The token this request is about to be sent with, kept so a 401 below can
  // tell "the token I used was rejected" from "another thread already
  // replaced it" -- see InvalidateAccessTokenIfCurrent().
  std::string usedToken;
  if (withAuth)
  {
    // Copy under the lock rather than reading m_accessToken directly here
    // -- this can run concurrently with Login()/RefreshAccessToken()
    // writing it from another thread (see m_authStateMutex's own comment).
    {
      std::lock_guard<std::mutex> lock(m_authStateMutex);
      usedToken = m_accessToken;
    }
    if (!usedToken.empty())
    {
      authHeader = "Authorization: Bearer " + usedToken;
      headers.Append(authHeader.c_str());
    }
  }

  BoundedStringSink responseSink{&responseBody, kMaxJsonResponseBytes};
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.get());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, BoundedWriteCallback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseSink);
  ApplyStandardCurlOptions(curl, GetCurlShare());
  // A shorter limit for a call whose answer is not worth the configured timeout (see ShortRequestTimeoutMs() and
  // friends): against a server that accepts connections and never answers, the configured timeout is what
  // Stop, a tail-wait refresh and the startup version check each waited out in full.
  if (timeoutMsOverride > 0)
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeoutMsOverride);

  if (method == "POST")
  {
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, bodyStr.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(bodyStr.size()));
  }
  else if (method == "PATCH" || method == "DELETE" || method == "PUT")
  {
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    if (!bodyStr.empty())
    {
      curl_easy_setopt(curl, CURLOPT_POSTFIELDS, bodyStr.c_str());
      curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(bodyStr.size()));
    }
  }
  // else GET: nothing extra to set

  CURLcode res = static_cast<CURLcode>(PerformWithSafeRedirects(
      curl, url, [&responseBody]() { responseBody.clear(); }, /*switchPostToGet=*/method == "POST"));
  long httpCode = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
  // Set for every exit path below, including a transport failure -- 0
  // (curl_easy_getinfo()'s own value when no response was ever received)
  // is itself a meaningful signal to a caller like Login() that
  // distinguishes "no response at all" from any real HTTP status.
  if (httpStatusOut)
    *httpStatusOut = httpCode;
  if (res == CURLE_OK)
  {
    char* localIp = nullptr;
    if (curl_easy_getinfo(curl, CURLINFO_LOCAL_IP, &localIp) == CURLE_OK && localIp && *localIp)
    {
      std::lock_guard<std::mutex> lock(m_lastLocalIpMutex);
      m_lastLocalIp = localIp;
    }
  }
  // A timeout in which the connection was never established is a host that drops packets instead of refusing them,
  // which LinkHealth counts as the link being down; one on an established connection is just a slow answer.
  bool connectNeverCompleted = false;
#if LIBCURL_VERSION_NUM >= 0x073d00
  curl_off_t connectTimeUs = 0;
  if (res == CURLE_OPERATION_TIMEDOUT && curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME_T, &connectTimeUs) == CURLE_OK)
    connectNeverCompleted = connectTimeUs == 0;
#endif
  curlHandle.reset();
  NotifyLinkAttempt(res, httpCode, withAuth, connectNeverCompleted);

  if (res != CURLE_OK)
  {
    error = DescribeBoundedFetchFailure(responseSink, kApiResponseFetchText, curl_easy_strerror(res));
    return false;
  }

  if (httpCode == 401 && withAuth && retryOnAuthFailure > 0)
  {
    // Through EnsureAuthenticated(), not RefreshAccessToken()/Login() called
    // directly (changed 2026-09-30, docs/OPEN_ITEMS.md): the direct calls
    // never touched m_consecutiveLoginFailures or the transient cooldown, so
    // a token Dispatcharr revoked server-side (a password change) while the
    // local ~4-minute expiry hint still looked valid sent every call in that
    // window through its own refresh-then-Login with no backoff at all --
    // exactly the login rate-limiter trip AuthBackoff.h exists to prevent,
    // just time-boxed. Invalidating the hint first makes EnsureAuthenticated()
    // actually refresh instead of reporting the rejected token as good, and
    // doing it only if the token is still the one this request was rejected
    // with means threads that all got a 401 together share one refresh
    // instead of each forcing another.
    InvalidateAccessTokenIfCurrent(usedToken);
    std::string refreshError;
    if (EnsureAuthenticated(refreshError, timeoutMsOverride))
      return Request(method, path, body, responseOut, error, withAuth, retryOnAuthFailure - 1, httpStatusOut,
                     timeoutMsOverride, errorBodyOut, droppedTooDeepOut);
    // The request was never retried, so nothing is known about its answer: -1, not the first attempt's 401, which a
    // caller could read as the server refusing the resource for good when the re-login only hit an outage or a
    // backoff (docs/CLOSED_ITEMS.md, "A 401 whose re-authentication fails is reported to the caller as a 401").
    if (httpStatusOut)
      *httpStatusOut = -1;
    error = "Authentication failed: " + refreshError;
    return false;
  }

  if (httpCode < 200 || httpCode >= 300)
  {
    error = "Dispatcharr returned HTTP " + std::to_string(httpCode) + ": " +
            dispatcharr::SanitizeServerErrorBody(responseBody);
    if (errorBodyOut)
    {
      std::string ignoredParseError;
      if (responseBody.empty() || !dispatcharr::ParseJsonResponseBody(responseBody, *errorBodyOut, ignoredParseError))
        *errorBodyOut = json();
    }
    return false;
  }

  if (responseBody.empty())
  {
    responseOut = json::object();
    return true;
  }

  bool droppedTooDeep = false;
  if (!dispatcharr::ParseJsonResponseBody(responseBody, responseOut, error, &droppedTooDeep))
    return false;
  if (droppedTooDeep)
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: Dispatcharr's answer to %s nests deeper than %zu levels; the deeper part "
              "was left out",
              path.c_str(), dispatcharr::kMaxJsonNestingDepth);
  if (droppedTooDeepOut)
    *droppedTooDeepOut = droppedTooDeep;
  return true;
}

bool DispatcharrClient::RequestPluginRun(const char* path, const json& body, json& responseOut, std::string& error,
                                         long* httpStatusOut, long timeoutMsOverride)
{
  long httpStatus = -1;
  json errorBody;
  const bool ok = Request("POST", path, body, responseOut, error, /*withAuth=*/true, /*retryOnAuthFailure=*/1,
                          &httpStatus, timeoutMsOverride, &errorBody);
  if (!ok && httpStatus >= 400 && dispatcharr::IsPluginRunErrorEnvelope(errorBody))
  {
    responseOut = std::move(errorBody);
    error.clear();
    if (httpStatusOut)
      *httpStatusOut = 200;
    return true;
  }
  if (httpStatusOut)
    *httpStatusOut = httpStatus;
  return ok;
}

bool DispatcharrClient::Login(std::string& error, long* httpStatusOut, long timeoutMsOverride)
{
  // The caller holds m_authFlowMutex; m_authStateMutex is taken only for the write below, never across the
  // network call, so a thread that merely reads the cached token is not held up behind a login.
  json body = {{"username", m_config.username}, {"password", m_config.password}};
  json response;
  if (!Request("POST", kTokenPath, body, response, error, /*withAuth=*/false, /*retry=*/0, httpStatusOut,
               timeoutMsOverride))
    return false;

  std::string accessToken;
  if (!ReadNonEmptyStringField(response, "access", accessToken))
  {
    error = "Login response did not contain an access token";
    return false;
  }

  // Any string replaces the refresh token held, even an empty one (the next renewal then goes straight to a password
  // login, rather than trying a refresh token from an earlier login); anything else keeps it.
  const auto refreshIt = response.find("refresh");
  const bool hasRefresh = refreshIt != response.end() && refreshIt->is_string();
  const std::string refreshToken = hasRefresh ? refreshIt->get<std::string>() : std::string();
  StoreTokens(std::move(accessToken), hasRefresh ? &refreshToken : nullptr);
  return true;
}

void DispatcharrClient::StoreTokens(std::string accessToken, const std::string* refreshToken)
{
  std::lock_guard<std::mutex> stateLock(m_authStateMutex);
  m_accessToken = std::move(accessToken);
  if (refreshToken)
    m_refreshToken = *refreshToken;
  // Dispatcharr 0.34.1 sets ACCESS_TOKEN_LIFETIME to 30 minutes (SimpleJWT's
  // own default is 5), so the 4-minute hint below is deliberately
  // conservative; we don't decode the JWT to read its real `exp`, we just re-authenticate
  // reactively on the next 401 (see Request()). This timestamp is kept only
  // as an optimisation hint, not a hard guarantee.
  m_accessTokenExpiry = std::chrono::steady_clock::now() + std::chrono::minutes(4);
}

bool DispatcharrClient::RefreshAccessToken(std::string& error, long* httpStatusOut, long timeoutMsOverride)
{
  // The caller holds m_authFlowMutex (see Login()).
  std::string refreshToken;
  {
    std::lock_guard<std::mutex> stateLock(m_authStateMutex);
    refreshToken = m_refreshToken;
  }
  if (refreshToken.empty())
  {
    error = "No refresh token available";
    return false;
  }
  json body = {{"refresh", refreshToken}};
  json response;
  if (!Request("POST", kTokenRefreshPath, body, response, error, /*withAuth=*/false, /*retry=*/0, httpStatusOut,
               timeoutMsOverride))
    return false;

  std::string accessToken;
  if (!ReadNonEmptyStringField(response, "access", accessToken))
  {
    error = "Refresh response did not contain an access token";
    return false;
  }
  // Present only when SimpleJWT rotates refresh tokens (Dispatcharr 0.33.0 ships ROTATE_REFRESH_TOKENS off, with
  // BLACKLIST_AFTER_ROTATION on): keeping the old one then makes every second refresh a 401 and a password login.
  std::string rotatedRefreshToken;
  const bool rotated = ReadNonEmptyStringField(response, "refresh", rotatedRefreshToken);
  StoreTokens(std::move(accessToken), rotated ? &rotatedRefreshToken : nullptr);
  return true;
}

void DispatcharrClient::InvalidateAccessTokenIfCurrent(const std::string& rejectedToken)
{
  std::lock_guard<std::mutex> lock(m_authStateMutex);
  if (m_accessToken == rejectedToken)
    m_accessTokenExpiry = std::chrono::steady_clock::time_point{};
}

void DispatcharrClient::InvalidateAccessToken()
{
  std::lock_guard<std::mutex> lock(m_authStateMutex);
  m_accessTokenExpiry = std::chrono::steady_clock::time_point{};
}

bool DispatcharrClient::EnsureAuthenticated(std::string& error, long timeoutMsOverride, long* httpStatusOut)
{
  if (httpStatusOut)
    *httpStatusOut = -1;
  // Fast path: a still-valid cached token needs only the short state lock, so a thread that has a token is
  // never held up behind another thread's login or refresh (docs/CLOSED_ITEMS.md, "m_authMutex held across a
  // network round trip": ReadLiveTimeshiftStream()'s refresh used to wait out a whole login this way).
  {
    std::lock_guard<std::mutex> stateLock(m_authStateMutex);
    if (!m_accessToken.empty() && std::chrono::steady_clock::now() < m_accessTokenExpiry)
      return true;
  }
  // The state after an install. Sent, it was a rejected login that counted toward Dispatcharr's login throttle.
  if (m_config.username.empty())
  {
    error = "no Dispatcharr username is set in the addon's settings";
    return false;
  }

  // Only a thread that needs a new token waits here, one at a time, across the network calls below. After
  // getting the lock it looks again: whoever held it may have just authenticated, or failed and set a backoff
  // that now answers for this call too.
  //
  // A caller with a short bound waits for the lock only that long, and the wait comes out of the same bound
  // (RemainingAuthBudgetMs(), AuthBackoff.h): the thread holding the lock may be in a login that takes the full
  // connection timeout, and a stream's stop or a catch-up session on Kodi's main thread once waited all of it first
  // (docs/CLOSED_ITEMS.md, "A short-bounded call waits out another thread's full-timeout login or token refresh").
  // Giving up on the wait says nothing about the server, so it arms no cooldown and reports no connection state.
  const bool callerHasShortBound = timeoutMsOverride > 0 && timeoutMsOverride < m_config.timeoutSeconds * 1000L;
  std::unique_lock<std::timed_mutex> flowLock(m_authFlowMutex, std::defer_lock);
  long attemptTimeoutMs = timeoutMsOverride;
  if (callerHasShortBound)
  {
    const auto waitStart = std::chrono::steady_clock::now();
    if (!flowLock.try_lock_for(std::chrono::milliseconds(timeoutMsOverride)))
    {
      // No response (0): the sign-in holding the lock has had this caller's whole bound and still has no answer, and
      // that is the newest thing known about the server. The live give-up reads 0 as the whole server out of reach;
      // anything else has it blame the file server's port in an outage (docs/CLOSED_ITEMS.md, "A whole-server outage
      // ends live playback with a notice that blames the file server's port"). Not the last attempt's status: when
      // the attempt in flight is the first since a success, that is -1 ("nothing known"), and the notice named the
      // port in the branch's live check.
      if (httpStatusOut)
        *httpStatusOut = 0;
      error = "Gave up waiting for another sign-in to Dispatcharr to finish";
      return false;
    }
    const long waitedMs = static_cast<long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - waitStart).count());
    attemptTimeoutMs = RemainingAuthBudgetMs(timeoutMsOverride, waitedMs);
  }
  else
  {
    flowLock.lock();
  }
  std::unique_lock<std::mutex> stateLock(m_authStateMutex);
  auto now = std::chrono::steady_clock::now();

  // Which gate turns this call away, and in what order: dispatcharr::DecideAuthGate() (AuthBackoff.h, tested). The
  // order is load-bearing; the two comments below say why each gate exists.
  //
  // Back off after repeated Login() failures instead of retrying it on
  // every single call -- see AuthBackoff.h's own comment for the real
  // incident (wrong/role-incompatible credentials tripping Dispatcharr's
  // own login rate-limiter) this closes.
  // Short, fixed, non-escalating cooldown for a transient failure (added
  // 2026-09-27, a 46th-pass audit, fixing a real, confirmed regression
  // found via a project-wide review, not itself independently reproduced
  // -- see m_transientLoginFailedAt's own comment, DispatcharrClient.h,
  // for the full account): without this, a transport failure/5xx got no
  // backoff at all once the fix below stopped it from counting toward
  // the real one, so EVERY EnsureAuthenticated() call from EVERY thread
  // re-attempted a full blocking Login() (holding the auth mutex for its
  // entire duration) during an extended outage.
  //
  // Checked *before* the refresh-token attempt too, not just before
  // Login() (fixed 2026-09-27, a 47th-pass audit, fixing a real,
  // confirmed gap the 46th-pass fix above itself left open, found via a
  // project-wide review, not itself independently reproduced): a refresh
  // token, once obtained, was then never cleared on a failed refresh (a
  // rejected one is cleared now, see kRejected below), so once this addon had
  // logged in successfully even once, every later EnsureAuthenticated()
  // call tried RefreshAccessToken() -- which held the same auth mutex
  // for its own full blocking HTTP call -- completely bypassing both
  // gates below. That made a mid-session outage (as opposed to one right
  // at addon startup, before any login has ever succeeded) actually the
  // *more* common way to hit the exact thundering-herd/serialization
  // storm these gates exist to prevent, not a narrow corner case of it.
  switch (DecideAuthGate(
      !m_accessToken.empty() && now < m_accessTokenExpiry, m_consecutiveLoginFailures > 0 && now < m_loginBackoffUntil,
      dispatcharr::IsTransientCooldownBlocking(
          !dispatcharr::IsRetryDue(m_transientLoginFailedAt, now, std::chrono::seconds(kTransientLoginRetrySeconds)),
          m_transientLoginArmedByShortAttempt, callerHasShortBound)))
  {
  case AuthGate::kHaveToken:
    return true;
  case AuthGate::kLoginBackoff:
    error = m_lastLoginError;
    return false;
  case AuthGate::kTransientCooldown:
    if (httpStatusOut)
      *httpStatusOut = m_transientLoginFailedStatus;
    error = m_lastLoginError;
    return false;
  case AuthGate::kProceed:
    break;
  }
  if (callerHasShortBound && attemptTimeoutMs == 0)
  {
    if (httpStatusOut)
      *httpStatusOut =
          m_transientLoginFailedStatus; // the holder has just finished: what it learnt, as the gate reports
    error = "Gave up waiting for another sign-in to Dispatcharr to finish";
    return false;
  }

  const bool haveRefreshToken = !m_refreshToken.empty();
  // A short-bounded caller's budget covers the refresh, the probe after a 5xx and the login together, not each of them.
  const auto attemptStart = std::chrono::steady_clock::now();
  auto budgetLeftMs = [&]() -> long
  {
    if (!callerHasShortBound)
      return attemptTimeoutMs;
    const long spent = static_cast<long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - attemptStart).count());
    return RemainingAuthBudgetMs(attemptTimeoutMs, spent);
  };
  // Released across the network calls below (m_authFlowMutex alone keeps other authenticators out) and taken
  // again for each write to the shared state.
  stateLock.unlock();
  if (haveRefreshToken)
  {
    long refreshHttpStatus = 0;
    const bool refreshed = RefreshAccessToken(error, &refreshHttpStatus, attemptTimeoutMs);
    stateLock.lock();
    if (refreshed)
    {
      NotifyConnection(ConnectionReport::kConnected);
      // The server has just answered, so a call the cooldown still turns away must not report the earlier "no
      // response" (the live give-up would blame the whole server). The cooldown itself stays as it was.
      m_transientLoginFailedStatus = -1;
      // Reset here too, not just in Login()'s own success branch below
      // (fixed 2026-09-27, a 58th-pass audit, fixing a real, confirmed
      // gap found via a project-wide review, not itself independently
      // reproduced): without this, a stale, accumulated failure count
      // from an EARLIER, already-resolved Login() backoff episode
      // survives a successful refresh untouched, so the NEXT genuine
      // Login() failure -- whenever it happens, unrelated to the
      // earlier ones -- escalates ComputeLoginBackoffSeconds() from that
      // stale count instead of starting fresh, giving a longer backoff
      // than a first failure should get. Harmless in effect (only ever
      // makes the backoff longer than intended, never shorter or
      // skipped), but the intent is clearly "count resets once
      // authentication genuinely succeeds again", which this path is.
      m_consecutiveLoginFailures = 0;
      return true;
    }
    // A 5xx refresh: ask the server once more with the access token held, since a deleted user's refresh answers 500
    // while the server is up (ClassifyRefreshTokenFailure()). Not when a short-bounded caller has nothing left.
    long probeHttpStatus = 0;
    const long probeTimeoutMs = budgetLeftMs(); // once: a second read could tick to 0, which means no bound at all
    if (ShouldProbeAccessTokenAfterRefreshFailure(refreshHttpStatus) && (!callerHasShortBound || probeTimeoutMs > 0))
    {
      stateLock.unlock();
      json probeResponse;
      std::string probeError;
      Request("GET", kCurrentUserPath, json(), probeResponse, probeError, /*withAuth=*/true, /*retryOnAuthFailure=*/0,
              &probeHttpStatus, probeTimeoutMs);
      stateLock.lock();
    }
    // The three outcomes and why each is handled this way are documented at
    // dispatcharr::ClassifyRefreshTokenFailure() (AuthBackoff.h), where the
    // mapping is unit-tested.
    RefreshTokenFailure failure = ClassifyRefreshTokenFailure(refreshHttpStatus, probeHttpStatus);
    if (failure == RefreshTokenFailure::kHeldTokenRefused &&
        !ShouldLoginAfterHeldTokenRefused(m_lastHeldTokenLoginAt, std::chrono::steady_clock::now()))
      failure = RefreshTokenFailure::kTransient;
    switch (failure)
    {
    case RefreshTokenFailure::kRejected:
      // Clear the dead refresh token so it isn't retried forever; Login()
      // below gets this addon a fresh pair of tokens instead.
      m_refreshToken.clear();
      break;
    case RefreshTokenFailure::kHeldTokenRefused:
      // The refresh token is kept: if the login fails too, the next cycle refreshes and probes again rather than
      // logging in again (ShouldLoginAfterHeldTokenRefused()).
      m_lastHeldTokenLoginAt = std::chrono::steady_clock::now();
      break;
    case RefreshTokenFailure::kHeldTokenWorks:
      // The server took the held token a moment ago: go ahead with it rather than fail the call over the refresh.
      m_accessTokenExpiry = std::chrono::steady_clock::now() + kHeldTokenWorksHint;
      NotifyConnection(ConnectionReport::kConnected);
      m_transientLoginFailedStatus = -1;
      return true;
    case RefreshTokenFailure::kTransient:
      NotifyConnection(ReportForAuthFailure(refreshHttpStatus, callerHasShortBound));
      m_lastLoginError = error;
      m_transientLoginFailedAt = std::chrono::steady_clock::now();
      m_transientLoginArmedByShortAttempt = callerHasShortBound;
      m_transientLoginFailedStatus = refreshHttpStatus;
      if (httpStatusOut)
        *httpStatusOut = refreshHttpStatus;
      return false;
    case RefreshTokenFailure::kOther:
      break; // fall through to Login() below, same as always
    }
    stateLock.unlock();
  }

  // What is left of a short-bounded caller's budget after a refresh (and its probe), not the whole of it again.
  const long loginTimeoutMs = budgetLeftMs();
  if (callerHasShortBound && loginTimeoutMs == 0)
  {
    stateLock.lock();
    if (httpStatusOut)
      *httpStatusOut = -1;
    error = "No time left to sign in to Dispatcharr within this call's bound";
    return false;
  }
  long httpStatus = 0;
  const bool loggedIn = Login(error, &httpStatus, loginTimeoutMs);
  stateLock.lock();
  if (loggedIn)
  {
    NotifyConnection(ConnectionReport::kConnected);
    m_consecutiveLoginFailures = 0;
    m_transientLoginFailedAt = {};
    m_transientLoginArmedByShortAttempt = false;
    m_transientLoginFailedStatus = -1;
    return true;
  }

  // A fresh timestamp here, not the entry-time `now` above (fixed
  // 2026-09-27, a 46th-pass audit, fixing a real, confirmed bug found via
  // a project-wide review while fixing the transient-cooldown gap just
  // above -- almost reintroduced the exact same mistake in this same
  // pass): Login()'s own CURL timeout is `timeoutSeconds` (30s default),
  // the same order of magnitude as both kTransientLoginRetrySeconds and
  // ComputeLoginBackoffSeconds()'s own first-failure wait -- stamping
  // either backoff from the stale, pre-call `now` could shrink or
  // entirely swallow the intended wait for a Login() call that itself
  // took a while to time out, the same class of bug
  // EnsureChannelsLoaded()/EnsureEpgLoaded()'s own failure timestamps
  // just had fixed (PVRDispatcharr.cpp).
  auto failedAt = std::chrono::steady_clock::now();
  m_lastLoginError = error;
  if (httpStatusOut)
    *httpStatusOut = httpStatus;
  // What this failure proves to Kodi's connection state (ConnectionReport.h); the same status split as the backoff.
  NotifyConnection(ReportForAuthFailure(httpStatus, callerHasShortBound));
  // Only a genuine credential/authorization rejection extends the
  // backoff -- see dispatcharr::ShouldCountTowardLoginBackoff()'s own
  // comment (AuthBackoff.h) for the real, confirmed gap this closes: a
  // transport failure or 5xx (Dispatcharr itself unreachable, still
  // starting up, or briefly erroring) leaves the counter untouched
  // instead, so a genuine outage doesn't leave this addon refusing to
  // even attempt Login() again for up to kMaxSeconds after Dispatcharr
  // has already recovered. Falls through to the short transient cooldown
  // above instead, so this doesn't collapse right back to "no backoff at
  // all".
  if (ShouldCountTowardLoginBackoff(httpStatus))
  {
    ++m_consecutiveLoginFailures;
    m_loginBackoffUntil = failedAt + std::chrono::seconds(ComputeLoginBackoffSeconds(m_consecutiveLoginFailures));
  }
  else
  {
    m_transientLoginFailedAt = failedAt;
    m_transientLoginArmedByShortAttempt = callerHasShortBound;
    m_transientLoginFailedStatus = httpStatus;
  }
  return false;
}

bool DispatcharrClient::GetAccessToken(std::string& tokenOut, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  std::lock_guard<std::mutex> lock(m_authStateMutex);
  tokenOut = m_accessToken;
  return true;
}

const json* DispatcharrClient::FetchList(const char* path, const std::string& what, json& responseOut,
                                         std::string& error, std::initializer_list<const char*> keys,
                                         long* httpStatusOut)
{
  if (httpStatusOut)
    *httpStatusOut = 0;
  if (!EnsureAuthenticated(error))
    return nullptr;
  if (!Request("GET", path, json(), responseOut, error, true, 1, httpStatusOut))
    return nullptr;
  // Django REST Framework's default pagination wraps results in {count, next, previous, results:[...]}; a bare array
  // is accepted too, for an endpoint with pagination disabled. A page with a non-null "next" fails loudly rather than
  // being cached as the whole list (DispatcharrClient.h's API note once called the channel list "paginated"; 0.34.1
  // paginates it only when `page`/`page_size` is sent, which the addon never does, so this has not been seen live).
  // See dispatcharr::UnwrapListResponse() and IsTruncatedPaginatedResponse().
  return CheckedListResponse(responseOut, what, error, keys);
}

void DispatcharrClient::LogItemsWithoutId(const char* kind, size_t skipped, std::atomic<bool>& logged)
{
  // One warning per session for each kind: the lists are fetched again and again.
  if (skipped > 0)
    kodi::Log(logged.exchange(true) ? ADDON_LOG_DEBUG : ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: left out %zu %s item(s) with no usable id in Dispatcharr's answer", skipped,
              kind);
}

bool DispatcharrClient::GetChannels(std::vector<Channel>& out, std::string& error, long* httpStatusOut)
{
  json response;
  const json* list = FetchList(kChannelsPath, "/api/channels/channels/", response, error, {"results"}, httpStatusOut);
  if (!list)
    return false;

  // The field-mapping logic itself lives in dispatcharr::ParseChannelJson()
  // (ChannelParser.{h,cpp}) so it's unit-testable standalone -- see that
  // function's own comment.
  size_t skipped = 0;
  const bool ok = ParseItemsWithIds(
      *list, "channel list", [](const json& item) { return ParseChannelJson(item); }, out, skipped, error);
  LogItemsWithoutId("channel", skipped, m_loggedChannelsWithoutId);
  return ok;
}

bool DispatcharrClient::GetChannelGroups(std::vector<ChannelGroup>& out, std::string& error)
{
  // No fallback route: the old guess, /api/channels/channel-groups/, is not an API at all (see kChannelGroupsPath), so
  // retrying it in an outage only waited out a second timeout, appended a JSON parse error to a real 403 or 500, and
  // sent the access token to the web app (docs/CLOSED_ITEMS.md, "GetChannelGroups() falls back to a route that does not
  // exist").
  json response;
  const json* list = FetchList(kChannelGroupsPath, "channel-groups", response, error);
  if (!list)
    return false;

  out.clear();
  for (const auto& item : *list)
    out.push_back(ParseChannelGroupJson(item));
  return true;
}

bool DispatcharrClient::GetXmlTvGuide(std::string& xmlOut, std::string& error, long* httpStatusOut, int prevDays,
                                      bool* responseUnusableOut)
{
  if (httpStatusOut)
    *httpStatusOut = 0;
  if (responseUnusableOut)
    *responseUnusableOut = false;
  // Deliberately does NOT call EnsureAuthenticated() (removed 2026-09-27,
  // a 48th-pass audit, fixing a real, confirmed bug found via a
  // project-wide review, confirmed against Dispatcharr's own real
  // current upstream source, not itself independently reproduced): this
  // request never sends an Authorization header at all (see below), and
  // confirmed against Dispatcharr's own real current upstream source
  // that `/output/epg` (`apps/output/views.py`'s `epg_endpoint()`) is a
  // plain Django view gated only by its own "M3U / EPG Endpoints"
  // network-access policy, not a login requirement -- so login being
  // currently backed off (up to 30 minutes for the credential backoff,
  // or the shorter transient cooldowns) used to needlessly block a guide
  // refresh this call has no actual auth dependency on at all, and each
  // blocked attempt itself stamped `m_epgLastFailedAt`
  // (`EnsureEpgLoaded()`, `PVRDispatcharr.cpp`), further delaying the
  // *next* attempt for a reason unrelated to the guide fetch itself.
  // `EnsureEpgLoaded()`'s own retry gate already throttles how often this
  // is attempted regardless.
  //
  // /output/epg returns raw XML, not JSON -- issue Request() manually via
  // a small local curl call instead of the JSON-oriented Request() helper.
  CurlEasyHandle curlHandle;
  if (!curlHandle)
  {
    error = "Failed to initialise libcurl";
    return false;
  }
  CURL* curl = curlHandle.get();
  std::string url = BaseUrl() + kEpgOutputPath + BuildXmlTvQuery(prevDays);
  xmlOut.clear();
  BoundedStringSink xmlSink{&xmlOut, kMaxXmlTvResponseBytes};
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, BoundedWriteCallback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &xmlSink);
  // The standard options first -- including the transfer-progress callback that lets
  // AbortInFlightRequests() end this transfer at once (added 2026-10-03, see
  // docs/CLOSED_ITEMS.md's "Kodi's own threads waited on the guide fetch, and two
  // transfers could not be aborted at shutdown"): this is the largest single transfer the addon makes and it runs
  // on the background thread at every start, so a Kodi exit during a slow or stalled guide
  // download used to wait out the whole timeout below. Then the longer guide-sized
  // timeout, which overrides the standard one.
  ApplyStandardCurlOptions(curl, GetCurlShare());
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(m_config.timeoutSeconds * 4));
  // Followed by curl, unlike the authenticated requests (RedirectPolicy.h): this one carries no credentials. Still
  // bounded, and kept to HTTP(S): with no limit a redirect loop was followed until the timeout, and a redirect could
  // send the request to any scheme the linked curl speaks (FTP by default).
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
#if LIBCURL_VERSION_NUM >= 0x075500
  curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
  curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#endif
  CURLcode res = curl_easy_perform(curl);
  long httpCode = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
  curlHandle.reset();
  if (httpStatusOut && res == CURLE_OK)
    *httpStatusOut = httpCode;

  if (res != CURLE_OK)
  {
    if (responseUnusableOut)
      *responseUnusableOut = xmlSink.allocationFailed || xmlSink.exceeded;
    error = DescribeBoundedFetchFailure(xmlSink, kXmlTvGuideFetchText, curl_easy_strerror(res));
    return false;
  }
  if (httpCode < 200 || httpCode >= 300)
  {
    // A 403 specifically here (as opposed to every other endpoint this
    // client calls, all of which use Dispatcharr's own auth) means
    // Dispatcharr's own Network Access restriction, not a login/permission
    // problem -- confirmed against Dispatcharr's own real current upstream
    // source (a 24th-pass audit, cloned into a scratchpad, never
    // committed to this repo -- stronger than the API shape alone, not
    // the same standard as a live test): `/output/epg`
    // (`apps/output/views.py`'s `epg_endpoint()`) is the *one* endpoint
    // whose "M3U / EPG Endpoints" network-access setting defaults to
    // local-network-only CIDRs (`dispatcharr/utils.py`'s
    // `LOCAL_NETWORK_CIDRS`: 127/8, 10/8, 172.16/12, 192.168/16, ::1,
    // fc00::/7, fe80::/10) -- every other endpoint this addon calls
    // defaults to allow-all. A Kodi client reachable to Dispatcharr from
    // outside those ranges (Tailscale/CGNAT addresses, a dual-stack LAN
    // where Dispatcharr's own host setting resolves to a global IPv6
    // address, remote access) gets a working login/channels/playback but
    // a silently empty guide, with nothing in this addon's own log
    // pointing at the real cause otherwise.
    if (httpCode == 403)
      error = "Dispatcharr returned HTTP 403 for /output/epg -- this is usually Dispatcharr's own Network Access "
              "restriction, not a login/permission problem: check Settings -> Network Access -> \"M3U / EPG "
              "Endpoints\" on the Dispatcharr server (it defaults to local-network-only, unlike every other "
              "endpoint this addon uses)";
    else
      error = "Dispatcharr returned HTTP " + std::to_string(httpCode) + " for /output/epg";
    return false;
  }
  return true;
}

std::string DispatcharrClient::GetLiveStreamUrl(const Channel& channel) const
{
  // `|Connection=close` is a real Kodi/CCurlFile URL option (see
  // xbmc/filesystem/CurlFile.cpp's protocol option handling) that adds a
  // literal `Connection: close` request header. This was tried while
  // diagnosing a "channel N+1 never plays" failure, on the theory that Kodi
  // was reusing/pooling a still-closing connection to the same host -- it
  // didn't fix that (the real cause turned out to be an unreachable IPv6
  // route to the host in that environment), but it's harmless to leave
  // in place and does prevent connection reuse in general.
  return UrlForKodi(dispatcharr::BuildLiveStreamUrl(BaseUrl(), channel.uuid));
}

namespace
{
// What the warm-up transfer's callbacks need, kept free of DispatcharrClient's types: the hold's stop flag, the
// client-wide abort flag, and the place to announce the first bytes.
struct WarmUpContext
{
  CURL* curl = nullptr;
  const std::atomic<bool>* stop = nullptr;
  const std::atomic<bool>* abort = nullptr;
  bool gotData = false;
  std::chrono::steady_clock::time_point readyAt;
};

long WarmHeldMs(const WarmUpContext& ctx)
{
  return static_cast<long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - ctx.readyAt).count());
}

// Discards what the proxy sends (the connection has to be read or the proxy stalls its client). Returning 0 makes
// libcurl end the transfer, which closes the connection and so releases the client the proxy counted for it: that is
// how a stop, an abort or the end of the hold takes effect.
size_t WarmUpWriteCallback(char* /*ptr*/, size_t size, size_t nmemb, void* userdata)
{
  auto* ctx = static_cast<WarmUpContext*>(userdata);
  if (size * nmemb == 0 || ctx->stop->load() || ctx->abort->load())
    return 0;
  // Only a 200 is the channel's stream: a 503 or 404 carries a small error body that is not "the first bytes".
  long httpCode = 0;
  curl_easy_getinfo(ctx->curl, CURLINFO_RESPONSE_CODE, &httpCode);
  if (httpCode != 200)
    return size * nmemb;
  if (!ctx->gotData)
  {
    ctx->gotData = true;
    ctx->readyAt = std::chrono::steady_clock::now();
  }
  return dispatcharr::ShouldKeepWarmHold(false, WarmHeldMs(*ctx)) ? size * nmemb : 0;
}

// Called about once a second whether or not data flows, so a stalled stream still notices a stop or the end of the
// hold.
int WarmUpProgressCallback(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
  auto* ctx = static_cast<WarmUpContext*>(userdata);
  if (ctx->stop->load() || ctx->abort->load())
    return 1;
  return ctx->gotData && !dispatcharr::ShouldKeepWarmHold(false, WarmHeldMs(*ctx)) ? 1 : 0;
}
} // namespace

void DispatcharrClient::RunWarmHold(WarmHold& hold, const std::string& url, long budgetMs)
{
  const auto began = std::chrono::steady_clock::now();
  std::string lastError = "no answer";
  for (;;)
  {
    const long elapsedBefore = static_cast<long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
    long remainingMs = budgetMs - elapsedBefore;
    if (remainingMs < 1000)
      remainingMs = 1000;

    WarmUpContext ctx;
    ctx.stop = &hold.stop;
    ctx.abort = &m_abortRequests;
    CurlEasyHandle curlHandle;
    if (!curlHandle)
    {
      lastError = "Failed to initialise libcurl";
      break;
    }
    CURL* curl = curlHandle.get();
    ctx.curl = curl;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WarmUpWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    ApplyStandardCurlOptions(curl, GetCurlShare());
    // After the standard options, which install their own progress callback (the client-wide abort flag); this one
    // checks that flag too, and the hold's stop and end.
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, WarmUpProgressCallback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
    // The whole transfer, hold included: the last resort if the callbacks never run.
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, remainingMs + dispatcharr::kWarmHoldMs + 5000L);
    const CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curlHandle.reset();

    if (ctx.gotData)
    {
      kodi::Log(ADDON_LOG_DEBUG,
                "pvr.dispatcharr-unofficial: WarmLiveStream: attached for %ld ms after the first bytes",
                WarmHeldMs(ctx));
      lastError = "attached";
      break;
    }
    const long elapsedMs = static_cast<long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
    const bool transferFailed = res != CURLE_OK;
    lastError =
        "HTTP " + std::to_string(httpCode) + (transferFailed ? std::string(", ") + curl_easy_strerror(res) : "");
    if (hold.stop.load() || m_abortRequests.load() ||
        DecideWarmStreamStep(transferFailed, httpCode, elapsedMs, budgetMs) != WarmStreamStep::kRetry)
      break;
    // The proxy asks for a second (Retry-After: 1); a transport failure gets the same pause rather than a tight loop.
    for (int i = 0; i < 10 && !hold.stop.load() && !m_abortRequests.load(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  if (lastError != "attached")
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: WarmLiveStream: not attached (%s)", lastError.c_str());
  hold.finished = true;
}

bool DispatcharrClient::StartLiveStreamWarmUp(const std::string& streamUrl)
{
  const std::string url = StreamUrlWithoutKodiOptions(streamUrl);
  if (url.empty())
    return false;
  // Only a URL on the configured server: it came from GetLiveStreamUrl(), which builds it from the configured address,
  // but the request is one this addon makes itself, so it checks like the other requests the addon makes to a URL.
  if (!IsOnConfiguredServer(url))
    return false;

  const long budgetMs = WarmStreamBudgetMs(m_config.timeoutSeconds);
  auto hold = std::make_shared<WarmHold>();
  hold->worker = std::thread([this, hold, url, budgetMs] { RunWarmHold(*hold, url, budgetMs); });
  std::lock_guard<std::mutex> lock(m_warmHoldMutex);
  // The previous channel is being left; its connection must not keep a provider slot while this one starts.
  RetireWarmHoldLocked(std::move(m_warmHold));
  ReapWarmHoldsLocked();
  m_warmHold = std::move(hold);
  return true;
}

void DispatcharrClient::RetireWarmHoldLocked(std::shared_ptr<WarmHold> hold)
{
  if (!hold)
    return;
  hold->stop = true;
  m_retiredWarmHolds.push_back(std::move(hold));
}

void DispatcharrClient::ReapWarmHoldsLocked()
{
  for (auto it = m_retiredWarmHolds.begin(); it != m_retiredWarmHolds.end();)
  {
    if ((*it)->finished)
    {
      if ((*it)->worker.joinable())
        (*it)->worker.join();
      it = m_retiredWarmHolds.erase(it);
    }
    else
      ++it;
  }
}

void DispatcharrClient::ReleaseWarmHold()
{
  std::vector<std::shared_ptr<WarmHold>> holds;
  {
    std::lock_guard<std::mutex> lock(m_warmHoldMutex);
    RetireWarmHoldLocked(std::move(m_warmHold));
    holds.swap(m_retiredWarmHolds);
  }
  // Only the destructor reaches here with a reason to wait: each worker notices its stop flag within about a second.
  for (auto& hold : holds)
    if (hold->worker.joinable())
      hold->worker.join();
}

std::string DispatcharrClient::GetChannelLogoUrl(int logoId) const
{
  return UrlForKodi(BaseUrl() + kLogosPath + std::to_string(logoId) + "/cache/");
}

std::string DispatcharrClient::UrlForKodi(const std::string& url) const
{
  return dispatcharr::WithCertificateOption(url, BaseUrl(), m_config.verifySsl);
}

bool DispatcharrClient::CreateCatchupSession(const std::string& channelUuid, time_t programmeStart, int durationMinutes,
                                             std::string& playbackUrlOut, std::string& error)
{
  // Kodi 21 asks twice per catch-up Play with identical arguments (CatchupSessionCache.h); a cache hit skips
  // EnsureAuthenticated() and the network entirely, not just the POST.
  {
    std::lock_guard<std::mutex> lock(m_catchupSessionCacheMutex);
    const dispatcharr::CatchupSessionCacheEntry& cached = m_catchupSessionCache;
    if (dispatcharr::ShouldReuseCachedCatchupSession(
            cached.channelUuid, cached.programmeStart, cached.durationMinutes, cached.cachedAt, channelUuid,
            programmeStart, durationMinutes, std::chrono::steady_clock::now(), dispatcharr::kCatchupSessionCacheMaxAge))
    {
      kodi::Log(ADDON_LOG_DEBUG,
                "pvr.dispatcharr-unofficial: CreateCatchupSession: cache hit for channel=%s "
                "start=%lld duration=%d, skipping a redundant POST",
                channelUuid.c_str(), static_cast<long long>(programmeStart), durationMinutes);
      playbackUrlOut = cached.playbackUrl;
      return true;
    }
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: CreateCatchupSession: cache miss for channel=%s start=%lld "
              "duration=%d (cached: channel=%s start=%lld duration=%d)",
              channelUuid.c_str(), static_cast<long long>(programmeStart), durationMinutes, cached.channelUuid.c_str(),
              static_cast<long long>(cached.programmeStart), cached.durationMinutes);
  }

  // Kodi calls this on its main thread while it prepares playback (CApplicationPlay::ResolvePath() ->
  // CPVRPlaybackState::OnPreparePlayback(), and on Kodi 21 PlayEpgTag() before that), so a hung server froze the UI for
  // the whole configured timeout. The POST measured about 0.3 s against a real instance (docs/TEST_COVERAGE.md), so the
  // short bound (RequestTimeout.h) costs a slow-but-working server nothing.
  if (!EnsureAuthenticated(error, ShortRequestTimeoutMs()))
    return false;

  // Body assembly (including the API's own 480-minute duration cap) and the
  // relative playback_url join both live in CatchupSessionRequest.h, tested.
  json body = BuildCatchupSessionBody(channelUuid, programmeStart, durationMinutes);

  json response;
  if (!Request("POST", kCatchupSessionsPath, body, response, error, true, 1, nullptr, ShortRequestTimeoutMs()))
    return false;

  std::string playbackUrl = FieldOr<std::string>(response, "playback_url", "");
  if (playbackUrl.empty())
  {
    error = "Catch-up session response did not contain a playback_url";
    return false;
  }
  playbackUrl = ResolveCatchupPlaybackUrl(playbackUrl, BaseUrl());

  {
    std::lock_guard<std::mutex> lock(m_catchupSessionCacheMutex);
    m_catchupSessionCache.channelUuid = channelUuid;
    m_catchupSessionCache.programmeStart = programmeStart;
    m_catchupSessionCache.durationMinutes = durationMinutes;
    m_catchupSessionCache.playbackUrl = playbackUrl;
    m_catchupSessionCache.cachedAt = std::chrono::steady_clock::now();
  }

  playbackUrlOut = std::move(playbackUrl);
  return true;
}

bool DispatcharrClient::CallTimeshiftPluginAction(const std::string& action, const std::string& channelUuid,
                                                  std::string& error, const json& extraParams, bool* retryableOut)
{
  if (retryableOut)
    *retryableOut = false;
  if (!EnsureAuthenticated(error))
    return false;

  json params = {{"channel_uuid", channelUuid}};
  params.update(extraParams);
  json body = PluginActionBody(action, std::move(params));

  json response;
  // RequestPluginRun() turns any non-2xx (403 disabled-plugin/non-admin
  // account, 404 plugin-not-installed, 500 exception inside the plugin's
  // own run()) into a failure here, with the raw response body folded into
  // `error` (apps/plugins/api_views.py's PluginRunAPIView pairs each with
  // "success": false). What reaches the parsing below is the plugin's own
  // answer, wrapped in a top-level "result" key: a success, or its own
  // *logical* failure (e.g. hitting max_concurrent_buffers, or a buffer
  // that's genuinely gone -- see docs/TIMESHIFT.md's "concurrent-stream
  // limit" section) as {"status": "error", ...}. Before Dispatcharr 0.34
  // that failure came in a 200; 0.34 sends it as a 500 with the result
  // still attached, which RequestPluginRun() hands on the same way.
  if (!RequestPluginRun(kTimeshiftPluginRunPath, body, response, error))
    return false;

  json result;
  if (!UnwrapPluginRunResult(std::move(response), "timeshift_buffer", result, error))
  {
    // result is still populated even on a logical (inner status != "ok")
    // failure -- see UnwrapPluginRunResult()'s own comment -- so this
    // structured field is readable regardless of why the call failed.
    if (retryableOut)
      *retryableOut = FieldOr(result, "retryable", false);
    return false;
  }

  int httpPort = FieldOr(result, "http_port", 0);
  std::string playlistRoute = FieldOr<std::string>(result, "playlist_route", "");
  if (httpPort <= 0 || playlistRoute.empty())
  {
    error = "timeshift_buffer plugin response was missing http_port/playlist_route";
    return false;
  }
  // Checked before the access token below is stored (IsValidTimeshiftRoute()'s comment). Nothing reads the playlist
  // route since the addon stopped handing Kodi the plugin's playlist; it is still required and checked, so the same
  // answers are accepted as before.
  if (!IsValidTimeshiftPort(httpPort) || !IsValidTimeshiftRoute(playlistRoute))
  {
    error = "timeshift_buffer plugin response had an invalid http_port/playlist_route";
    return false;
  }

  // Surfaces the plugin's own "started new" vs "reattached to an
  // already-running buffer" distinction (see plugin.py's start_buffer),
  // which this addon otherwise has no visibility into -- useful for
  // confirming the buffer is genuinely shared per-channel across viewers
  // rather than per-device, not just assumed from reading the plugin's
  // own source.
  kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: CallTimeshiftPluginAction(%s): %s (already_running=%d)",
            action.c_str(), FieldOr<std::string>(result, "message", "").c_str(),
            FieldOr(result, "already_running", false) ? 1 : 0);

  // The plugin's own file server requires a per-buffer access token on
  // every request (see plugin.py's _check_access_token) -- issued here,
  // via this authenticated action call, not readable any other way.
  // token_urlsafe()'s output (Python's secrets module) is already
  // URL-safe base64 ([A-Za-z0-9_-], no padding), so it's safe to append
  // to a query string directly with no escaping needed. Stored on
  // m_liveTimeshiftStream so the read path's later segment fetches
  // (against segmentBaseUrl, set just below from this answer on
  // timeshift_buffer 0.8.19 and later, otherwise by RefreshLiveManifest())
  // can reuse it without needing every action's response to carry it.
  std::string accessToken = FieldOr<std::string>(result, "access_token", "");
  // timeshift_buffer 0.8.19 and later name the manifest route in this answer too, so the cold start's polls ("not
  // ready" until the first segment closes) go to the file server instead of through Dispatcharr's task queue, where
  // each one fed 0.34's per-action connection leak (ReadStartAnswerManifestRoute()). The first manifest sets the same
  // three values again; without them the cold start polls the action, as before.
  std::string routePrefix, routeName;
  const bool routeNamed = ReadStartAnswerManifestRoute(result, routePrefix, routeName);
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    if (!accessToken.empty())
      m_liveTimeshiftStream.accessToken = accessToken;
    if (routeNamed)
    {
      m_liveTimeshiftStream.segmentBaseUrl = BuildTimeshiftSegmentBaseUrl(m_config.host, httpPort, routePrefix);
      m_liveTimeshiftStream.fileServerPort = httpPort;
      m_liveTimeshiftStream.manifestRouteName = std::move(routeName);
    }
  }
  return true;
}

bool DispatcharrClient::StartTimeshiftBuffer(const std::string& channelUuid, std::string& error, bool* retryableOut)
{
  // Passed through so the plugin's ffmpeg connection (which otherwise
  // looks anonymous and container-local in Dispatcharr's own Stats screen,
  // since it runs server-side rather than from the viewer's own device --
  // confirmed live) can be attributed properly: username to the same
  // Dispatcharr account this addon is already configured with (no separate
  // plugin-side setting to keep in sync), client_ip to whichever local
  // interface this machine actually reaches Dispatcharr through (from
  // Request()'s own CURLINFO_LOCAL_IP, not a platform-specific "what's my
  // IP" lookup).
  json extraParams = {{"username", m_config.username}};
  {
    std::lock_guard<std::mutex> lock(m_lastLocalIpMutex);
    if (!m_lastLocalIp.empty())
      extraParams["client_ip"] = m_lastLocalIp;
  }
  // Lets the plugin reference-count viewers of a shared buffer -- see
  // LiveTimeshiftStreamState::viewerId's own comment and
  // StopTimeshiftBuffer()'s for the full mechanism this enables.
  std::string viewerId;
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    viewerId = m_liveTimeshiftStream.viewerId;
  }
  if (!viewerId.empty())
    extraParams["viewer_id"] = viewerId;
  // The major version of the Kodi this runs in. After Dispatcharr switches the channel to another stream, the plugin
  // holds the picture until it restarts the buffer's ffmpeg, which Kodi 22 needs to show a new video format but
  // Kodi 21, which cannot follow one, only pays for (docs/TIMESHIFT.md, "A stream switch that changes the video format
  // (0.8.18)"). An older plugin ignores the param.
  static const int kodiMajor = []()
  {
    kodi_version_t version{};
    kodi::KodiVersion(version);
    return version.major;
  }();
  if (kodiMajor > 0)
    extraParams["kodi_version"] = kodiMajor;
  return CallTimeshiftPluginAction("start_buffer", channelUuid, error, extraParams, retryableOut);
}

long DispatcharrClient::ShortRequestTimeoutMs() const
{
  // The bound for Stop, the live-edge and in-progress steady-state refreshes, the startup version check and the
  // authentication in front of them, among others (RequestTimeout.h has the full list, why these are short, and what
  // they follow).
  return dispatcharr::ShortRequestTimeoutMs(m_config.timeoutSeconds);
}

bool DispatcharrClient::StopTimeshiftBuffer(const std::string& channelUuid, const std::string& viewerId,
                                            const std::string& accessToken, std::string& error)
{
  // Nothing to wait for once the client is shutting down: AbortInFlightRequests() ends a request in flight at
  // once, and the reaper handles the buffer.
  if (m_abortRequests)
  {
    error = "shutting down";
    return false;
  }
  // Doesn't use CallTimeshiftPluginAction(): that helper requires
  // http_port/playlist_route in the response, which stop_buffer's own
  // {"status": "ok"} reply doesn't carry.
  if (!EnsureAuthenticated(error, ShortRequestTimeoutMs()))
    return false;

  json params = {{"channel_uuid", channelUuid}};
  if (!viewerId.empty())
    params["viewer_id"] = viewerId;
  // A stop that arrives after this viewer's buffer died and another start_buffer replaced it must not stop the
  // replacement: the plugin compares this with the buffer it holds now (timeshift_buffer 0.8.15; an older plugin
  // ignores it).
  if (!accessToken.empty())
    params["access_token"] = accessToken;

  json body = PluginActionBody("stop_buffer", std::move(params));
  json response;
  if (!RequestPluginRun(kTimeshiftPluginRunPath, body, response, error, nullptr, ShortRequestTimeoutMs()))
    return false;
  json result;
  return UnwrapPluginRunResult(std::move(response), "timeshift_buffer", result, error);
}

std::string DispatcharrClient::LiveTimeshiftAccessToken() const
{
  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  return m_liveTimeshiftStream.accessToken;
}

void DispatcharrClient::SendTimeshiftHeartbeat(const std::string& channelUuid, const std::string& viewerId,
                                               const std::string& bufferToken)
{
  // Deliberately does NOT go through EnsureAuthenticated()/Request(), and
  // deliberately does NOT use m_config.timeoutSeconds -- confirmed live
  // (1.0.5's first version of this function used both) that this is what
  // actually matters here: this call rides along on the exact same thread
  // Kodi's demuxer depends on for continuous reads
  // (ReadLiveTimeshiftStream()), so it must be bounded to a small, fixed
  // worst case regardless of network/auth conditions, not "at most a
  // couple of ordinary request timeouts, usually fine." EnsureAuthenticated()
  // can trigger a full synchronous token refresh or re-login on a cache
  // miss (each its own Request() call, each allowed up to
  // m_config.timeoutSeconds -- default 30s), and Request()'s own
  // withAuth/retryOnAuthFailure default retries a 401 via that same
  // refresh-or-login path again before retrying the original call --
  // stacking up to roughly 150s of possible blocking in the worst
  // realistic case (a transient network hiccup right as the access token
  // needed refreshing). That's long enough for Kodi's own player to give
  // up on a stalled input and never recover, even once the slow call
  // eventually completed -- reproduced live as a total, non-recovering
  // "buffering" stall on the very first 1.0.5 playback attempt. Fixed by
  // reading whatever access token is already cached (a mutex lock, not a
  // network call) and using a short, fixed timeout on this call's own
  // curl handle. If the cached token is empty or has since expired, this
  // heartbeat is simply skipped rather than triggering a refresh itself --
  // RefreshLiveManifest() (called far more often than this, every
  // read-loop iteration) keeps the token fresh via the normal path
  // whenever it asks the get_live_manifest action, so a skipped heartbeat
  // here just means the next one, ~10s later, tries again -- never worth
  // blocking a live read to guarantee any single heartbeat lands. (While
  // the plugin's manifest route answers, nothing refreshes the token and
  // this is not sent at all -- ShouldSendTimeshiftHeartbeatAction(); the
  // first action after that, a Stop or a fallback refresh, pays for one
  // refresh within its own short bound.)
  if (viewerId.empty())
    return;

  std::string token;
  {
    std::lock_guard<std::mutex> lock(m_authStateMutex);
    // Checking m_accessTokenExpiry too, not just emptiness -- a gap found
    // via a project-wide review, not itself independently reproduced: an
    // expired-but-still-present token was previously sent anyway, eating
    // an avoidable 401 round trip on this call's own short fixed timeout,
    // contradicting this function's own comment above ("this heartbeat is
    // simply skipped" when the cached token "has since expired").
    if (!m_accessToken.empty() && std::chrono::steady_clock::now() < m_accessTokenExpiry)
      token = m_accessToken;
  }
  if (token.empty())
    return;

  json params = {{"channel_uuid", channelUuid}, {"viewer_id", viewerId}};
  // The buffer's start token, as get_live_manifest and stop_buffer send it: without it a viewer whose buffer was reaped
  // and replaced by another viewer's start joined the replacement, and kept it running after that viewer stopped
  // (confirmed live, docs/CLOSED_ITEMS.md, "The live heartbeat carries no access token").
  if (!bufferToken.empty())
    params["access_token"] = bufferToken;
  json body = PluginActionBody("heartbeat", std::move(params));
  std::string bodyStr = body.dump();

  // Its own POST, not Request() with retryOnAuthFailure = 0: Request() reports every outcome to m_linkHealth, and a
  // heartbeat that runs out its short bound below says nothing about whether the server is reachable for ordinary
  // requests (it would count toward a "connection lost" notice), while its parsing and buffering of the answer buy
  // nothing here (2026-11-26).
  CurlEasyHandle curlHandle;
  if (!curlHandle)
    return;
  CURL* curl = curlHandle.get();

  CurlHeaderList headers;
  headers.Append("Content-Type: application/json");
  headers.Append("Accept: application/json");
  std::string authHeader = "Authorization: Bearer " + token;
  headers.Append(authHeader.c_str());

  // Bounded to a 1-byte FixedBufferSink, not an unbounded sink appending
  // to a std::string (fixed 2026-09-27, a 58th-pass
  // audit, fixing a real, confirmed gap found via a project-wide review,
  // not itself independently reproduced): the response body is never
  // read below -- only `res` (the transfer result) is checked -- so
  // there's nothing here for an unbounded accumulation to ever be used
  // for, only a risk to guard against. FixedBufferWriteCallback never
  // aborts the transfer, matching this function's own existing
  // fire-and-forget, best-effort tolerance for whatever the server sends
  // back.
  uint8_t responseBuffer[1];
  FixedBufferSink responseSink{responseBuffer, 1, 0};
  std::string url = BaseUrl() + kTimeshiftPluginRunPath;
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.get());
  curl_easy_setopt(curl, CURLOPT_POST, 1L);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDS, bodyStr.c_str());
  curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(bodyStr.size()));
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, FixedBufferWriteCallback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseSink);
  // Fixed and short, NOT m_config.timeoutSeconds -- see this function's own
  // comment. A heartbeat that can't complete quickly is exactly as useful
  // skipped as it is completed many seconds late.
  // The standard options (TLS verification, the share, NOSIGNAL and the shutdown abort
  // callback) first, then this call's own short timeout overriding the standard one.
  constexpr long kHeartbeatTimeoutMs = 2000;
  ApplyStandardCurlOptions(curl, GetCurlShare());
  curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, kHeartbeatTimeoutMs);

  CURLcode res = static_cast<CURLcode>(
      PerformWithSafeRedirects(curl, url, [&responseSink]() { responseSink.written = 0; }, /*switchPostToGet=*/true));
  if (res != CURLE_OK)
  {
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: SendTimeshiftHeartbeat: request failed: %s",
              curl_easy_strerror(res));
  }
}

bool DispatcharrClient::GetRecordings(std::vector<Recording>& out, std::string& error, long* httpStatusOut)
{
  json response;
  const json* list = FetchList(kRecordingsPath, "recordings", response, error, {"results"}, httpStatusOut);
  if (!list)
    return false;

  const time_t now = time(nullptr);
  size_t skipped = 0;
  const bool ok = ParseItemsWithIds(
      *list, "recordings", [this, now](const json& item) { return ParseRecordingJson(item, now); }, out, skipped,
      error);
  LogItemsWithoutId("recording", skipped, m_loggedRecordingsWithoutId);
  return ok;
}

bool DispatcharrClient::GetRecordingById(int id, Recording& out, std::string& error, long* httpStatusOut,
                                         long timeoutMsOverride, bool* authenticationNotCompletedOut)
{
  if (httpStatusOut)
    *httpStatusOut = 0;
  if (authenticationNotCompletedOut)
    *authenticationNotCompletedOut = false;
  if (!EnsureAuthenticated(error, timeoutMsOverride))
  {
    if (authenticationNotCompletedOut)
      *authenticationNotCompletedOut = true;
    return false;
  }

  json response;
  std::string path = std::string(kRecordingsPath) + std::to_string(id) + "/";
  if (!Request("GET", path, json(), response, error, /*withAuth=*/true, /*retryOnAuthFailure=*/1, httpStatusOut,
               timeoutMsOverride))
    return false;

  if (!IsRecordingResponseFor(response, id))
  {
    // A 2xx that is not this recording (an empty body, a list, another id) is not a lookup: see
    // IsRecordingResponseFor(). The HTTP status stays what the server sent, so a caller that
    // treats 404 specially still sees only a real 404 as "gone".
    error = "the server's answer for recording " + std::to_string(id) + " did not describe that recording";
    return false;
  }

  out = ParseRecordingJson(response, time(nullptr));
  return true;
}

Recording DispatcharrClient::ParseRecordingJson(const json& item, time_t now)
{
  // The field-mapping/status-override/title-fallback-chain logic itself
  // lives in dispatcharr::ParseRecordingFields() (RecordingParser.{h,cpp})
  // so it's unit-testable standalone -- see that function's own comment.
  // Only the PendingTitle-cache lookup below (member state behind
  // m_pendingTitlesMutex) and the final "Recording <id>" default stay
  // here, since neither is available to a free function.
  Recording r = dispatcharr::ParseRecordingFields(item, now);
  if (r.title.empty())
  {
    // See PendingTitle's comment on why this can be filled in before
    // Dispatcharr's own async enrichment has caught up, and why it's
    // matched by recording id.
    std::lock_guard<std::mutex> lock(m_pendingTitlesMutex);
    // The prune and by-recording-id lookup itself live in
    // dispatcharr::PruneExpiredPendingTitles()/FindPendingTitleForRecording()
    // (PendingTitleLookup.h) so both are unit-testable standalone -- see
    // each function's own comment, including why a match is deliberately
    // not erased here.
    PruneExpiredPendingTitles(m_pendingTitles, std::chrono::steady_clock::now(), kPendingTitleTtl);
    if (const PendingTitle* match = FindPendingTitleForRecording(m_pendingTitles, r.id))
      r.title = match->title;
  }
  if (r.title.empty())
  {
    r.title = "Recording " + std::to_string(r.id);
    r.titleIsPlaceholder = true;
  }
  return r;
}

bool DispatcharrClient::GetRecordingEdl(int recordingId, std::vector<RecordingEdlEntry>& out, std::string& error)
{
  out.clear();
  // Kodi asks for the EDL from CVideoPlayer::OpenVideoStream(), before the video opens, so the viewer watches a
  // spinner for as long as this waits, and a recording plays without its breaks if it fails. From Dispatcharr 0.34
  // every run/ is a Celery task on a pool the server shares with its own work, which can hold it for about 40 s: with
  // the configured timeout (30 s by default) the open waited all of that and then played without the EDL anyway
  // (docs/CLOSED_ITEMS.md). The EDL is best-effort, so it gets the short bound.
  if (!EnsureAuthenticated(error, ShortRequestTimeoutMs()))
    return false;

  json body = PluginActionBody("get_edl", {{"recording_id", recordingId}});

  json response;
  // Same response shape as CallTimeshiftPluginAction()'s own comment
  // describes: RequestPluginRun() turns any non-2xx (plugin not installed/
  // enabled, non-admin account, exception inside the plugin's own run())
  // into a failure here, except the plugin's own error result, which
  // UnwrapPluginRunResult() below reports.
  if (!RequestPluginRun(kRecordingEdlPluginRunPath, body, response, error, nullptr, ShortRequestTimeoutMs()))
    return false;

  json result;
  if (!UnwrapPluginRunResult(std::move(response), "recording_edl", result, error))
    return false;

  // The field-mapping/validity-filter logic itself lives in
  // dispatcharr::ParseRecordingEdlEntryJson() (RecordingParser.{h,cpp}) so
  // it's unit-testable standalone -- see that function's own comment.
  const json& entries = FieldRefOrNull(result, "entries");
  if (entries.is_array())
  {
    for (const auto& item : entries)
    {
      RecordingEdlEntry entry;
      if (ParseRecordingEdlEntryJson(item, entry))
        out.push_back(entry);
    }
  }
  return true;
}

bool DispatcharrClient::GenerateApiKey(std::string& keyOut, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;

  json response;
  if (!Request("POST", kApiKeyGeneratePath, json(), response, error))
    return false;

  std::string key = FieldOr<std::string>(response, "key", "");
  if (key.empty())
  {
    error = "API key generation response did not contain a key";
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(m_apiKeyMutex);
    m_config.apiKey = key;
  }
  keyOut = std::move(key);
  return true;
}

bool DispatcharrClient::FetchCurrentApiKey(ServerApiKeyLookup& lookupOut, std::string& error)
{
  // Not being able to log in at all is a failure to *find out*, never
  // evidence the account has no key -- kTransientError, so nothing gets
  // generated on the back of it.
  lookupOut = ServerApiKeyLookup{};
  if (!EnsureAuthenticated(error))
    return false;

  json response;
  long httpStatus = 0;
  if (!Request("GET", kApiKeyListPath, json(), response, error, /*withAuth=*/true, /*retryOnAuthFailure=*/1,
               &httpStatus))
  {
    lookupOut = ClassifyApiKeyLookupFailure(httpStatus);
    return false;
  }
  lookupOut = ParseApiKeyListResponse(response);
  return true;
}

bool DispatcharrClient::ObtainApiKey(std::string& keyOut, std::string& error)
{
  // Held across the lookup AND any generate that follows -- see
  // m_apiKeyRecoveryMutex's own comment.
  std::lock_guard<std::mutex> recoveryLock(m_apiKeyRecoveryMutex);

  ServerApiKeyLookup lookup;
  std::string lookupError;
  FetchCurrentApiKey(lookup, lookupError);

  switch (DecideApiKeyRecovery(lookup))
  {
  case ApiKeyRecoveryAction::kUseServerKey:
  {
    bool changed;
    {
      std::lock_guard<std::mutex> lock(m_apiKeyMutex);
      changed = m_config.apiKey != lookup.key;
      m_config.apiKey = lookup.key;
    }
    // Debug, not info: with several clients on one account this can fire
    // on every 401 recovery. Never logs the key itself.
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: %s",
              changed ? "adopted the account's existing API key (nothing regenerated)"
                      : "the account's current API key matches the one already held (nothing regenerated)");
    keyOut = std::move(lookup.key);
    return true;
  }
  case ApiKeyRecoveryAction::kGenerate:
    // Info: this is the one event that revokes the key for every other
    // client of the account, so it should be visible in the log when it
    // happens -- unlike before, it now only happens when there is no key.
    kodi::Log(ADDON_LOG_INFO,
              "pvr.dispatcharr-unofficial: the account has no API key yet (or this Dispatcharr can't report "
              "it) -- generating one");
    if (!GenerateApiKey(keyOut, error))
      return false;
    {
      // Two clients that both found the account keyless at the same moment
      // each generate one and Dispatcharr keeps only the last, so the key
      // just generated may already be dead. Re-read the account's actual key
      // and switch to it if it differs -- see ReconcileGeneratedApiKey()
      // (ApiKeyRecovery.h) for what this does and doesn't close. Best
      // effort: any failure to re-read just keeps the generated key.
      ServerApiKeyLookup verification;
      std::string verifyError;
      FetchCurrentApiKey(verification, verifyError);
      if (ReconcileGeneratedApiKey(keyOut, verification) == GeneratedKeyReconcileAction::kAdoptServerKey)
      {
        {
          std::lock_guard<std::mutex> lock(m_apiKeyMutex);
          m_config.apiKey = verification.key;
        }
        keyOut = std::move(verification.key);
        kodi::Log(ADDON_LOG_INFO,
                  "pvr.dispatcharr-unofficial: another client generated an API key at the same moment -- using "
                  "the account's current key instead of the one just generated");
      }
    }
    return true;
  case ApiKeyRecoveryAction::kFail:
    error = "could not read the account's current API key (" + lookupError +
            ") -- not generating a new one blind, since that would revoke the current one for every other "
            "client of this account";
    kodi::Log(ADDON_LOG_WARNING, "pvr.dispatcharr-unofficial: %s", error.c_str());
    return false;
  }
  error = "unexpected API key recovery decision";
  return false;
}

std::string DispatcharrClient::ApiKeyToSend(const std::string& heldKey) const
{
  std::lock_guard<std::mutex> lock(m_apiKeyMutex);
  return m_refusedApiKey.KeyToSend(heldKey, std::chrono::steady_clock::now());
}

bool DispatcharrClient::RecoverFromRefusedApiKey(const std::string& sentKey, const std::string& heldKey)
{
  std::string recoveredKey, error;
  const bool recovered = ObtainApiKey(recoveredKey, error);
  if (dispatcharr::ShouldRetryWithRecoveredApiKey(recovered, heldKey, recoveredKey))
    return true;
  if (!sentKey.empty())
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: Dispatcharr refused the API key and no other key could be had -- not "
              "sending it again for %lld s, so it cannot trip Dispatcharr's failed-key limit for every client at "
              "this address",
              static_cast<long long>(dispatcharr::kRefusedApiKeyCooldown.count()));
  std::lock_guard<std::mutex> lock(m_apiKeyMutex);
  const auto now = std::chrono::steady_clock::now();
  m_refusedApiKey.NoteRefused(sentKey, now);
  if (!recovered)
    m_refusedApiKey.NoteLookupFailed(heldKey, now);
  return false;
}

bool DispatcharrClient::RecoverWithheldApiKey(const std::string& sentKey, const std::string& heldKey, long httpCode)
{
  if (!dispatcharr::IsWithheldKeyRefusal(sentKey, heldKey, httpCode))
    return false;
  {
    std::lock_guard<std::mutex> lock(m_apiKeyMutex);
    if (!m_refusedApiKey.TakeRecoveryTurn(heldKey, std::chrono::steady_clock::now()))
      return false;
  }
  std::string recoveredKey, error;
  const bool recovered = ObtainApiKey(recoveredKey, error);
  {
    std::lock_guard<std::mutex> lock(m_apiKeyMutex);
    if (recovered)
      m_refusedApiKey.NoteLookupAnswered(heldKey);
    else
      m_refusedApiKey.NoteLookupFailed(heldKey, std::chrono::steady_clock::now());
  }
  return dispatcharr::ShouldRetryWithRecoveredApiKey(recovered, heldKey, recoveredKey);
}

bool DispatcharrClient::IsRefusalAwaitingApiKey(const std::string& heldKey, long httpCode) const
{
  if (httpCode != 401 && httpCode != 403)
    return false;
  std::lock_guard<std::mutex> lock(m_apiKeyMutex);
  // Another thread may have found the new key while this request was being refused for want of one.
  if (!m_config.apiKey.empty() && m_config.apiKey != heldKey)
    return true;
  return m_refusedApiKey.IsLookupUnanswered(heldKey, std::chrono::steady_clock::now());
}

void DispatcharrClient::NoteApiKeyRefused(const std::string& sentKey) const
{
  std::lock_guard<std::mutex> lock(m_apiKeyMutex);
  m_refusedApiKey.NoteRefusedWithoutRecovery(sentKey, std::chrono::steady_clock::now());
}

bool DispatcharrClient::DeleteRecording(int recordingId, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  json response;
  std::string path = std::string(kRecordingsPath) + std::to_string(recordingId) + "/";
  long httpStatus = 0;
  if (Request("DELETE", path, json(), response, error, /*withAuth=*/true, /*retryOnAuthFailure=*/1, &httpStatus))
    return true;
  // A 404 means the recording is already gone (added 2026-09-27, a
  // 48th-pass audit, fixing a real, confirmed bug found via a
  // project-wide review, not itself independently reproduced) -- exactly
  // the end state this call was trying to reach in the first place,
  // whether it was already deleted by another Kodi install sharing this
  // account, or Dispatcharr's own automatic cleanup. Confirmed against
  // Kodi's own real current SDK source that this matters, not just a
  // cosmetic nicety: AsyncRecordingAction::Run() (PVRGUIActionsRecordings.cpp)
  // surfaces any non-PVR_ERROR_NO_ERROR return here as a "backend error"
  // notification to the user, for something that's already true.
  return httpStatus == 404;
}

bool DispatcharrClient::StopRecording(int recordingId, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  json response;
  std::string path = std::string(kRecordingsPath) + std::to_string(recordingId) + "/stop/";
  long httpStatus = 0;
  if (Request("POST", path, json(), response, error, /*withAuth=*/true, /*retryOnAuthFailure=*/1, &httpStatus))
    return true;
  // A 404 means the recording is already gone (added 2026-09-27, a
  // 49th-pass audit, fixing a real, confirmed bug found via a
  // project-wide review, not itself independently reproduced -- see
  // DeleteRecording()'s own comment above for the identical reasoning
  // and the real Kodi-side consequence this avoids): stopping something
  // that no longer exists has already reached the state this call was
  // trying to reach.
  return httpStatus == 404;
}

bool DispatcharrClient::RenameRecording(int recordingId, const std::string& newTitle, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  json body = {{"title", newTitle}};
  json response;
  std::string path = std::string(kRecordingsPath) + std::to_string(recordingId) + "/update-metadata/";
  return Request("POST", path, body, response, error);
}

bool DispatcharrClient::ExtendRecording(int recordingId, int extraMinutes, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  json body = {{"extra_minutes", extraMinutes}};
  json response;
  std::string path = std::string(kRecordingsPath) + std::to_string(recordingId) + "/extend/";
  return Request("POST", path, body, response, error);
}

bool DispatcharrClient::GetTimerRules(std::vector<TimerRule>& out, std::string& error, long* httpStatusOut)
{
  // Confirmed against a live instance: the response is {"rules": [...]}, not a bare array and not the usual DRF
  // {"results": [...]} wrapper, so "rules" is looked for first, "results" second. The truncation guard is harmless here
  // in practice (no DRF pagination on this endpoint, confirmed live) but every list goes through it.
  json response;
  const json* list = FetchList(kSeriesRulesPath, "series-rules", response, error, {"rules", "results"}, httpStatusOut);
  if (!list)
    return false;

  // The field-mapping logic itself lives in dispatcharr::ParseTimerRuleJson()
  // (TimerRuleParser.{h,cpp}) so it's unit-testable standalone -- see that
  // function's own comment.
  out.clear();
  for (const auto& item : *list)
    out.push_back(ParseTimerRuleJson(item));
  return true;
}

bool DispatcharrClient::CreateOneTimeRecording(int channelId, time_t start, time_t end, const std::string& title,
                                               bool isEpgBased, std::string& error, int* createdRecordingIdOut)
{
  if (createdRecordingIdOut)
    *createdRecordingIdOut = 0;
  if (!EnsureAuthenticated(error))
    return false;

  // channel/start_time/end_time are all a MANUAL (non-EPG) recording needs (confirmed against a real recording).
  //
  // An EPG-based one also sends custom_properties.program, which is what makes Dispatcharr apply its pre/post padding
  // (RecordingSerializer.validate() only does so when `program` is a dict; added 2026-09-29, see
  // dispatcharr::BuildOneTimeRecordingCreateBody()'s comment). Left holding only the window, the title then depends on
  // the server matching one guide programme against 80% of the PADDED recording window, which a short programme, a
  // large padding or a recording spanning two programmes fails: confirmed live 2026-10-13, such a recording starts with
  // no title, no description and a timestamp for a file name. So the programme is looked up and sent the way
  // Dispatcharr's own guide sends it (id, title, sub_title, description, tvg_id); the id keeps the server's poster and
  // episode lookups working, which a bare title would not. The lookup is best effort: an older Dispatcharr without the
  // search endpoint, or any failure, leaves the window-only body, i.e. the server's own enrichment, as before. So it
  // gets the short bound: Kodi waits in AddTimer() for it.
  json programFields;
  if (isEpgBased && start > 0)
  {
    json lookup;
    std::string lookupError;
    if (Request("GET", std::string(kEpgProgramSearchPath) + dispatcharr::BuildProgramLookupQuery(channelId, start),
                json(), lookup, lookupError, /*withAuth=*/true, /*retryOnAuthFailure=*/1, /*httpStatusOut=*/nullptr,
                ShortRequestTimeoutMs()))
    {
      programFields = dispatcharr::ParseProgramLookupResponse(lookup, start, end);
    }
    if (programFields.is_null())
    {
      kodi::Log(ADDON_LOG_DEBUG,
                "pvr.dispatcharr-unofficial: CreateOneTimeRecording: no guide programme found for channel %d at %lld "
                "(%s); leaving the title to Dispatcharr",
                channelId, static_cast<long long>(start), lookupError.empty() ? "no match" : lookupError.c_str());
    }
  }
  json body =
      dispatcharr::BuildOneTimeRecordingCreateBody(channelId, start, end, time(nullptr), isEpgBased, programFields);
  json response;
  if (!Request("POST", kRecordingsPath, body, response, error))
    return false;

  // See PendingTitle's comment: cache the title Kodi already gave us (from
  // the EPG tag the "Record" button was pressed on) so GetRecordings() can
  // show it immediately instead of "Recording <id>" while Dispatcharr's own
  // async enrichment catches up. Only useful for the EPG-matched case --
  // title is empty for a fully manual time range with nothing airing.
  // Keyed by the real recording id this response carries (RecordingSerializer
  // uses fields="__all__", which always includes it) -- not channelId, see
  // PendingTitle's own comment for the real bug that fixes.
  int recordingId = FieldOr<int>(response, "id", 0);
  if (createdRecordingIdOut)
    *createdRecordingIdOut = recordingId;
  if (!title.empty() && recordingId > 0)
  {
    std::lock_guard<std::mutex> lock(m_pendingTitlesMutex);
    const auto now = std::chrono::steady_clock::now();
    AddPendingTitle(m_pendingTitles, PendingTitle{recordingId, title, now}, now, kPendingTitleTtl);
  }
  return true;
}

bool DispatcharrClient::UpdateOneTimeRecording(int recordingId, time_t start, time_t end, int channelId,
                                               std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;

  // Both fields always included -- confirmed live that a PATCH omitting
  // them crashed server-side on the version tested then (see this method's
  // own header comment). The
  // body itself lives in dispatcharr::BuildOneTimeRecordingPatchBody()
  // (TimerRequestBuilder.h) so that invariant is unit-tested.
  json body = dispatcharr::BuildOneTimeRecordingPatchBody(start, end, channelId);
  json response;
  return Request("PATCH", std::string(kRecordingsPath) + std::to_string(recordingId) + "/", body, response, error);
}

bool DispatcharrClient::ResolveSeriesRuleTvgId(int epgDataId, const std::string& fallbackTvgId, std::string& tvgIdOut,
                                               std::string& error)
{
  tvgIdOut = fallbackTvgId;
  if (epgDataId <= 0)
    return true;

  // The full bound here, unlike the lookup below: the rule's own POST needs the same sign-in right after.
  if (!EnsureAuthenticated(error))
    return false;

  json response;
  long httpStatus = 0;
  std::string lookupError;
  std::string path = std::string(kEpgDataPath) + std::to_string(epgDataId) + "/";
  if (!Request("GET", path, json(), response, lookupError, /*withAuth=*/true, /*retryOnAuthFailure=*/1, &httpStatus,
               ShortRequestTimeoutMs()))
  {
    if (httpStatus == 0)
    {
      error = "could not look up the channel's guide data: " + lookupError;
      return false;
    }
    kodi::Log(
        ADDON_LOG_WARNING,
        "pvr.dispatcharr-unofficial: the lookup of guide data %d for a series rule failed, using the channel's own "
        "tvg_id: %s",
        epgDataId, lookupError.c_str());
    return true;
  }
  std::string resolvedTvgId = FieldOr<std::string>(response, "tvg_id", "");
  if (!resolvedTvgId.empty())
    tvgIdOut = std::move(resolvedTvgId);
  return true;
}

bool DispatcharrClient::EvaluateSeriesRules(const std::string& tvgId, long timeoutMsOverride)
{
  std::string error;
  if (!EnsureAuthenticated(error))
    return false;
  json body = tvgId.empty() ? json::object() : json{{"tvg_id", tvgId}};
  json response;
  long httpStatus = 0;
  if (!Request("POST", std::string(kSeriesRulesPath) + "evaluate/", body, response, error, /*withAuth=*/true,
               /*retryOnAuthFailure=*/1, &httpStatus, timeoutMsOverride))
    return httpStatus != 0;
  return !dispatcharr::WasSeriesEvaluationSkipped(response);
}

bool DispatcharrClient::CreateSeriesRule(int channelId, const std::string& tvgId, const std::string& titlePattern,
                                         bool recordNewOnly, const std::string& titleMode,
                                         const std::string& description, const std::string& descriptionMode,
                                         bool untaggedIsNew, int epgSourceId, std::string& error,
                                         bool* evaluationPendingOut)
{
  if (evaluationPendingOut)
    *evaluationPendingOut = false;
  if (!EnsureAuthenticated(error))
    return false;

  // Serializes this whole POST (and the evaluate/ call right after it)
  // against SetDvrOffsetMinutes()'s own GET-merge-PATCH on the shared
  // dvr_settings row -- fix for a real, confirmed race found via a
  // project-wide review (a 27th-pass audit), confirmed against
  // Dispatcharr's own real current upstream source, not itself
  // independently reproduced: Dispatcharr stores its own series-rule
  // list inside that exact same dvr_settings value (`CoreSettings.
  // get_dvr_series_rules()`/`set_dvr_series_rules()`), but reaches it
  // through a genuinely different write path than this addon's own
  // padding PATCH -- `SeriesRulesAPIView`'s own POST/DELETE go through
  // `CoreSettings.set_dvr_series_rules()` to `_update_group()` (a server-side
  // read-merge-save of just the `series_rules` key, confirmed against
  // its own source), never going through the generic CoreSettings PATCH
  // endpoint `SetDvrOffsetMinutes()` itself uses. If this addon's own
  // padding push is mid-flight (past its own GET, not yet at its own
  // PATCH) at the exact moment this call lands its series-rule create
  // server-side, the padding push's own stale, pre-create copy of
  // `series_rules` still gets PATCHed back at the whole-value-replace
  // generic endpoint, silently undoing the create that just happened in
  // between. This only closes the addon-internal half of that race (the
  // same account's own web UI, or a second Kodi install, can still race
  // this from outside -- the endpoint has no ETag/If-Match support to
  // close that half from any client).
  std::lock_guard<std::mutex> lock(m_dvrSettingsMutex);

  // Confirmed against the live SeriesRuleRequest schema: "title" and
  // "channel_id" (not "title_pattern"/"channel"). tvg_id is genuinely
  // optional ("omit to match across all channels") so it's only sent when
  // non-empty rather than risking an empty string being read as an
  // explicit "match only channels with a blank tvg_id" filter. "mode"
  // defaults server-side to "all" (every matching episode, including
  // reruns); only sent explicitly when "new" (first-run only) is wanted.
  // channel_id is genuinely optional too, the same as tvg_id just above
  // -- confirmed against Dispatcharr's own real current upstream source
  // (an 18th-pass audit cloned it into a scratchpad, never committed to
  // this repo): its own serializer schema documents "Optional channel to
  // pin recordings to (defaults to lowest-numbered channel for the
  // EPG)", and its own validation rejects any non-empty value that isn't
  // a real channel id with a 400 ("channel_id does not exist"). This
  // addon's own "no pinned channel" convention is channelId <= 0 (see
  // PVR_CHANNEL_INVALID_UID's own use throughout this file/PVRDispatcharr.cpp)
  // -- a real, confirmed bug fixed here (found via a project-wide
  // review): sending that sentinel literally as channel_id (e.g. -1)
  // instead of omitting the key entirely always tripped that same 400,
  // so editing (or, in principle, creating) a channel-less series rule
  // -- reachable in practice via Dispatcharr's own "Record series" Guide
  // button, which creates one without a pinned channel -- failed
  // outright. The body itself lives in
  // dispatcharr::BuildSeriesRuleRequestBody() (TimerRequestBuilder.h) so
  // it's unit-testable standalone -- see that function's own comment.
  json body = dispatcharr::BuildSeriesRuleRequestBody(channelId, tvgId, titlePattern, recordNewOnly, titleMode,
                                                      description, descriptionMode, untaggedIsNew, epgSourceId);
  json response;
  if (!Request("POST", kSeriesRulesPath, body, response, error))
    return false;

  // Ask Dispatcharr to evaluate the new rule immediately so upcoming
  // recordings show up right away rather than waiting for its own
  // background scheduler. The short bound, since Kodi waits for this; the
  // server goes on evaluating after it. Non-fatal: the rule was still created.
  const bool evaluated = EvaluateSeriesRules(tvgId, ShortRequestTimeoutMs());
  if (evaluationPendingOut)
    *evaluationPendingOut = !evaluated;
  return true;
}

bool DispatcharrClient::DeleteSeriesRule(const std::string& title, const std::string& tvgId, int epgSourceId,
                                         std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  // Same race protection as CreateSeriesRule()'s own comment -- see
  // there for the full account.
  std::lock_guard<std::mutex> lock(m_dvrSettingsMutex);
  // Confirmed against the live schema: series rules are deleted by
  // title + tvg_id query params, not a path id -- there is no
  // /api/channels/series-rules/{id}/ route. The query-string assembly
  // itself lives in dispatcharr::BuildSeriesRuleDeleteQuery()
  // (TimerRequestBuilder.h) so it's unit-testable standalone.
  std::string path = std::string(kSeriesRulesPath) + dispatcharr::BuildSeriesRuleDeleteQuery(title, tvgId, epgSourceId);
  json response;
  return Request("DELETE", path, json(), response, error);
}

bool DispatcharrClient::GetRecurringRules(std::vector<RecurringRule>& out, std::string& error, long* httpStatusOut)
{
  json response;
  const json* list = FetchList(kRecurringRulesPath, "recurring-rules", response, error, {"results"}, httpStatusOut);
  if (!list)
    return false;

  // The field-mapping logic itself lives in dispatcharr::ParseRecurringRuleJson()
  // (TimerRuleParser.{h,cpp}) so it's unit-testable standalone -- see that
  // function's own comment.
  out.clear();
  for (const auto& item : *list)
    out.push_back(ParseRecurringRuleJson(item));
  return true;
}

bool DispatcharrClient::CreateRecurringRule(int channelId, const std::string& name, const std::vector<int>& daysOfWeek,
                                            int startTimeOfDaySeconds, int endTimeOfDaySeconds, time_t startDate,
                                            time_t endDate, bool enabled, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;

  // Confirmed against the live RecurringRecordingRuleSerializer: channel is
  // a plain FK id (no uuid field on this model, unlike Channel itself),
  // days_of_week a non-empty list of ints 0-6, start_time/end_time plain
  // "HH:MM:SS" with no timezone suffix, and start_date/end_date are both
  // required despite the model declaring them nullable -- confirmed by its
  // validate() raising "Start date is required"/"End date is required"
  // when either is omitted, so both are always sent here.
  json body = {
      {"channel", channelId},
      {"name", name},
      {"days_of_week", daysOfWeek},
      {"start_time", TimeOfDayString(startTimeOfDaySeconds)},
      {"end_time", TimeOfDayString(endTimeOfDaySeconds)},
      {"start_date", DateStringFromTime(startDate)},
      {"end_date", DateStringFromTime(endDate)},
      {"enabled", enabled},
  };
  json response;
  return Request("POST", kRecurringRulesPath, body, response, error);
}

bool DispatcharrClient::UpdateRecurringRule(int ruleId, const dispatcharr::RecurringRuleEditPatch& patch,
                                            std::string& error, long* httpStatusOut)
{
  if (httpStatusOut)
    *httpStatusOut = 0;
  if (!EnsureAuthenticated(error))
    return false;

  // Only what changed, and no end_date unless the patch gives an open-ended rule
  // one -- see this method's own header comment and
  // dispatcharr::BuildRecurringRuleUpdateBody() (TimerRequestBuilder.h), which
  // keeps those invariants unit-tested rather than resting on a future edit not
  // breaking them.
  json body = dispatcharr::BuildRecurringRuleUpdateBody(patch);
  json response;
  return Request("PATCH", std::string(kRecurringRulesPath) + std::to_string(ruleId) + "/", body, response, error,
                 /*withAuth=*/true, /*retryOnAuthFailure=*/1, httpStatusOut);
}

bool DispatcharrClient::GetRecurringRuleById(int ruleId, RecurringRule& out, std::string& error, long* httpStatusOut)
{
  if (httpStatusOut)
    *httpStatusOut = 0;
  if (!EnsureAuthenticated(error))
    return false;

  json response;
  if (!Request("GET", std::string(kRecurringRulesPath) + std::to_string(ruleId) + "/", json(), response, error,
               /*withAuth=*/true, /*retryOnAuthFailure=*/1, httpStatusOut))
    return false;
  if (!response.is_object())
  {
    error = "Unexpected recurring-rule response shape";
    return false;
  }
  out = ParseRecurringRuleJson(response);
  return true;
}

bool DispatcharrClient::DeleteRecurringRule(int ruleId, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  json response;
  long httpStatus = 0;
  if (Request("DELETE", std::string(kRecurringRulesPath) + std::to_string(ruleId) + "/", json(), response, error,
              /*withAuth=*/true, /*retryOnAuthFailure=*/1, &httpStatus))
    return true;
  // A 404 means the rule is already gone (added 2026-09-27, a 49th-pass
  // audit, fixing a real, confirmed bug found via a project-wide review,
  // not itself independently reproduced) -- see DeleteRecording()'s own
  // comment above for the identical reasoning.
  return httpStatus == 404;
}

bool DispatcharrClient::ExtendRecurringRuleEndDate(int ruleId, time_t newEndDate, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  json body = {{"end_date", DateStringFromTime(newEndDate)}};
  json response;
  return Request("PATCH", std::string(kRecurringRulesPath) + std::to_string(ruleId) + "/", body, response, error);
}

struct DispatcharrClient::ReusedJsonAnswer
{
  json value;
  bool droppedTooDeep = false;
};

std::shared_ptr<const DispatcharrClient::ReusedJsonAnswer>
DispatcharrClient::GetReusableAnswer(const char* path, ReusableJson& memo, std::string& error, bool reuseRecentAnswer)
{
  std::uint64_t ticket = 0;
  {
    std::lock_guard<std::mutex> lock(m_reusableAnswersMutex);
    if (reuseRecentAnswer)
    {
      if (auto recent = memo.Get(std::chrono::steady_clock::now()))
        return std::move(*recent);
    }
    ticket = memo.Ticket();
  }
  auto answer = std::make_shared<ReusedJsonAnswer>();
  if (!Request("GET", path, json(), answer->value, error, true, 1, nullptr, 0, nullptr, &answer->droppedTooDeep))
    return nullptr;
  std::shared_ptr<const ReusedJsonAnswer> shared = std::move(answer);
  std::lock_guard<std::mutex> lock(m_reusableAnswersMutex);
  memo.Store(shared, std::chrono::steady_clock::now(), ticket);
  return shared;
}

bool DispatcharrClient::FindCoreSettingsRow(const std::string& key, int& idOut, json& valueOut, std::string& error,
                                            bool* valueWasObjectOut, bool reuseRecentAnswer,
                                            bool* answerDroppedTooDeepOut)
{
  if (!EnsureAuthenticated(error))
    return false;

  const auto answer = GetReusableAnswer(kCoreSettingsPath, m_coreSettingsAnswer, error, reuseRecentAnswer);
  if (!answer)
    return false;
  if (answerDroppedTooDeepOut)
    *answerDroppedTooDeepOut = answer->droppedTooDeep;
  const json& response = answer->value;

  // Confirmed against a live instance: a bare array. The same check as FetchList()'s (which this cannot use: the answer
  // may be a reused one, see GetReusableAnswer()); the truncation guard is harmless here in practice.
  const json* list = CheckedListResponse(response, "/api/core/settings/", error);
  if (!list)
    return false;

  // The per-row matching itself lives in dispatcharr::FindSettingsRowByKey()
  // (JsonFieldUtil.h) so it's unit-testable standalone -- see that
  // function's own comment, including why valueWasObjectOut matters
  // beyond this function's own read-only callers.
  SettingsRowMatch match = FindSettingsRowByKey(*list, key);
  if (!match.found)
  {
    error = "Dispatcharr has no " + key + " row in /api/core/settings/";
    return false;
  }
  if (match.id == 0)
  {
    error = "Dispatcharr's " + key + " row in /api/core/settings/ has no id";
    return false;
  }
  idOut = match.id;
  valueOut = match.value;
  if (valueWasObjectOut)
    *valueWasObjectOut = match.valueWasObject;
  return true;
}

bool DispatcharrClient::GetDvrOffsetMinutes(int& preMinutesOut, int& postMinutesOut, std::string& error)
{
  // Under the same mutex as the writes, so a read never lands between a push's own GET and its
  // PATCH and reports the value the PATCH is about to replace.
  std::lock_guard<std::mutex> lock(m_dvrSettingsMutex);
  int id = 0;
  json value;
  if (!FindCoreSettingsRow(kDvrSettingsKey, id, value, error))
    return false;
  preMinutesOut = FieldOr(value, "pre_offset_minutes", 0);
  postMinutesOut = FieldOr(value, "post_offset_minutes", 0);
  return true;
}

bool DispatcharrClient::SetDvrOffsetMinutes(const int* preMinutes, const int* postMinutes, std::string& error,
                                            const std::function<void(bool)>& onResult)
{
  // Serializes this whole GET-merge-PATCH against another concurrent
  // call -- see m_dvrSettingsMutex's own comment (DispatcharrClient.h)
  // for the real regression this fixes: a settings-dialog save that
  // changes both offsets at once fires two of these calls back to back,
  // and without this lock, each one's own "preserve the other key" merge
  // could be built from a value already stale by the time it's sent,
  // silently losing whichever edit's PATCH lands first. The caller's
  // result callback runs under the same lock, see the declaration.
  std::lock_guard<std::mutex> lock(m_dvrSettingsMutex);
  const bool ok = SetDvrOffsetMinutesLocked(preMinutes, postMinutes, error);
  if (onResult)
    onResult(ok);
  return ok;
}

bool DispatcharrClient::SetDvrOffsetMinutesChosen(
    const std::function<void(std::optional<int>& pre, std::optional<int>& post)>& choose, std::string& error,
    const std::function<void(bool)>& onResult)
{
  std::lock_guard<std::mutex> lock(m_dvrSettingsMutex);
  std::optional<int> pre, post;
  choose(pre, post);
  if (!pre && !post)
    return true;
  int preValue = pre.value_or(0), postValue = post.value_or(0);
  const bool ok = SetDvrOffsetMinutesLocked(pre ? &preValue : nullptr, post ? &postValue : nullptr, error);
  if (onResult)
    onResult(ok);
  return ok;
}

bool DispatcharrClient::SetDvrOffsetMinutesLocked(const int* preMinutes, const int* postMinutes, std::string& error)
{
  int id = 0;
  json value;
  bool valueWasObject = false;
  bool answerDroppedTooDeep = false;
  if (!FindCoreSettingsRow(kDvrSettingsKey, id, value, error, &valueWasObject, false, &answerDroppedTooDeep))
    return false;
  // The parse left out a part of the settings list nested too deep to copy safely (ParseJsonResponseBody()); if it was
  // in this row, the merge below would PATCH the value back without it, and a PATCH replaces the whole value.
  if (answerDroppedTooDeep)
  {
    error = "Dispatcharr's settings list nests deeper than the addon reads -- refusing to overwrite dvr_settings";
    return false;
  }
  // Fix for a real, confirmed gap: a dvr_settings row whose real "value"
  // wasn't a JSON object (however that happened server-side) used to be
  // silently treated as an empty {} here, which the merge below would
  // then PATCH straight back -- wiping every other key the real value
  // actually held, the same incident MergeDvrOffsetMinutes() below
  // exists to prevent, just reached via a different path (the value
  // being discarded before the merge function ever saw it, rather than
  // the merge itself dropping keys). Refuse rather than risk it.
  if (!valueWasObject)
  {
    error = "Dispatcharr's dvr_settings row has an unexpected (non-object) value -- refusing to overwrite it";
    return false;
  }

  // The merge itself lives in dispatcharr::MergeDvrOffsetMinutes()
  // (JsonFieldUtil.h) so it's unit-testable standalone -- see that
  // function's own comment.
  json body = {{"value", MergeDvrOffsetMinutes(value, preMinutes, postMinutes)}};
  json response;
  const bool ok = Request("PATCH", std::string(kCoreSettingsPath) + std::to_string(id) + "/", body, response, error);
  // Whatever it answered (a timeout may still have been applied), the stored settings answer may no longer be the
  // server's, and the padding sync must not read it back as current.
  std::lock_guard<std::mutex> lock(m_reusableAnswersMutex);
  m_coreSettingsAnswer.Forget();
  return ok;
}

bool DispatcharrClient::GetSystemTimeZone(std::string& timeZoneOut, std::string& error)
{
  int id = 0;
  json value;
  if (!FindCoreSettingsRow(kSystemSettingsKey, id, value, error))
    return false;
  timeZoneOut = FieldOr<std::string>(value, "time_zone", "");
  if (timeZoneOut.empty())
  {
    error = "system_settings row has no time_zone value";
    return false;
  }
  return true;
}

void DispatcharrClient::DeferAuthenticationAfterUnresponsiveServer(const std::string& reason)
{
  // The flow mutex first, as EnsureAuthenticated() takes them, so a login already in progress finishes (and
  // sets its own state) before this overwrites the cooldown.
  std::lock_guard<std::timed_mutex> flowLock(m_authFlowMutex);
  std::lock_guard<std::mutex> stateLock(m_authStateMutex);
  if (!m_accessToken.empty())
    return; // already authenticated: nothing to defer
  m_transientLoginFailedAt = std::chrono::steady_clock::now();
  m_transientLoginArmedByShortAttempt =
      false; // everyone waits: this exists to keep Kodi's own threads off a dead server
  m_transientLoginFailedStatus = 0;
  m_lastLoginError = reason;
}

bool DispatcharrClient::GetServerVersion(std::string& versionOut, std::string& error, long* httpStatusOut)
{
  json response;
  // withAuth=false: confirmed AllowAny live, and this needs to work even
  // when login itself has failed (Kodi's PVR info screen still asks for a
  // backend version regardless).
  // A short limit: this is the first request at startup, and against a server that accepts connections and never
  // answers it held Kodi's instance creation for a whole timeout (then the login for another one).
  if (!Request("GET", kVersionPath, json(), response, error, /*withAuth=*/false, /*retryOnAuthFailure=*/0,
               httpStatusOut, ShortRequestTimeoutMs()))
    return false;
  versionOut = FieldOr<std::string>(response, "version", "");
  if (versionOut.empty())
  {
    error = "version response has no version value";
    return false;
  }
  return true;
}

bool DispatcharrClient::GetSupportedTimezones(std::vector<std::string>& timezonesOut, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  json response;
  if (!Request("GET", kTimezonesPath, json(), response, error))
    return false;
  const json& list = FieldRefOrNull(response, "timezones");
  if (!list.is_array())
  {
    error = "Unexpected timezones response shape";
    return false;
  }
  timezonesOut.clear();
  for (const auto& item : list)
  {
    if (item.is_string())
      timezonesOut.push_back(item.get<std::string>());
  }
  return true;
}

bool DispatcharrClient::IsCurrentUserStreamer(bool& streamerOut, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  const auto answer = GetReusableAnswer(kCurrentUserPath, m_currentUserAnswer, error);
  if (!answer)
    return false;
  streamerOut = dispatcharr::IsStreamerAccount(answer->value);
  return true;
}

bool DispatcharrClient::IsCurrentUserAdmin(bool& isAdminOut, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  const auto answer = GetReusableAnswer(kCurrentUserPath, m_currentUserAnswer, error);
  if (!answer)
    return false;
  if (!dispatcharr::ParseAdminFromUserJson(answer->value, isAdminOut))
  {
    error = "user/me response has no numeric user_level value";
    return false;
  }
  return true;
}

bool DispatcharrClient::GetCurrentUserDvrAccess(DvrAccess& accessOut, bool& levelKnownOut, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  const auto answer = GetReusableAnswer(kCurrentUserPath, m_currentUserAnswer, error);
  if (!answer)
    return false;
  const json& response = answer->value;
  accessOut = DvrAccessFromAnsweredUserJson(response, levelKnownOut);
  return true;
}

bool DispatcharrClient::IsCatchupEnabledGlobally(bool& enabledOut, std::string& error)
{
  int id = 0;
  json value;
  if (!FindCoreSettingsRow(kSystemSettingsKey, id, value, error))
    return false;
  enabledOut = FieldOr(value, "catchup_enabled", true);
  return true;
}

bool DispatcharrClient::IsCatchupEnabledForCurrentUser(bool& enabledOut, std::string& error)
{
  if (!EnsureAuthenticated(error))
    return false;
  const auto answer = GetReusableAnswer(kCurrentUserPath, m_currentUserAnswer, error);
  if (!answer)
    return false;
  const json& response = answer->value;
  const json& customProperties = FieldRefOrNull(response, "custom_properties");
  enabledOut = FieldOr(customProperties, "catchup_enabled", true);
  return true;
}

void* DispatcharrClient::AppendApiKeyHeaderIfPresent(void* headers, const std::string& apiKey)
{
  if (apiKey.empty())
    return headers;
  std::string apiKeyHeader = "X-API-Key: " + apiKey;
  return curl_slist_append(static_cast<struct curl_slist*>(headers), apiKeyHeader.c_str());
}

namespace
{
int XferInfoCallback(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
  return TransferAbortResult(static_cast<const std::atomic<bool>*>(clientp));
}
} // namespace

DispatcharrClient::HeadResult DispatcharrClient::Head(const std::string& url, long timeoutMs, const std::string& apiKey)
{
  HeadResult result;
  CurlEasyHandle curl;
  if (!curl)
    return result;
  CurlHeaderList headers(AppendApiKeyHeaderIfPresent(nullptr, apiKey));
  curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
  if (headers.get())
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
  curl_easy_setopt(curl.get(), CURLOPT_NOBODY, 1L);
  ApplyStandardCurlOptions(curl.get(), GetCurlShare());
  // Both bounds: without the connect one, a port that never answers waits out the whole request bound only because
  // it happens to be the shorter one (the in-progress keep-alive had no connect bound until 2026-11-26).
  curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, timeoutMs);
  curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, timeoutMs);
  result.started = true;
  result.curlCode = static_cast<int>(curl_easy_perform(curl.get()));
  curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &result.httpCode);
  return result;
}

bool DispatcharrClient::ProbeTimeshiftFileServer(const std::string& url)
{
  // Headers only: a reachable file server answers 404 to the bare channel prefix and the body is of no interest.
  // The short bound, like the other calls a viewer is made to wait for (RequestTimeout.h): a port nothing answers on
  // must not cost the whole configured timeout.
  const HeadResult head = Head(url, ShortRequestTimeoutMs());
  if (!head.started)
    return true;
  const CURLcode res = static_cast<CURLcode>(head.curlCode);
  const long httpCode = head.httpCode;
  if (res == CURLE_ABORTED_BY_CALLBACK)
    return true;
  const bool reachable = IsTimeshiftFileServerReachable(res == CURLE_OK, httpCode);
  kodi::Log(reachable ? ADDON_LOG_DEBUG : ADDON_LOG_WARNING,
            "pvr.dispatcharr-unofficial: ProbeTimeshiftFileServer: curlResult=%d (%s) httpCode=%ld -> %s",
            static_cast<int>(res), curl_easy_strerror(res), httpCode, reachable ? "reachable" : "unreachable");
  return reachable;
}

void DispatcharrClient::ApplyStandardCurlOptions(void* curlPtr, void* share) const
{
  CURL* curl = static_cast<CURL*>(curlPtr);
  curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, m_config.verifySsl ? 1L : 0L);
  curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, m_config.verifySsl ? 2L : 0L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(m_config.timeoutSeconds));
  curl_easy_setopt(curl, CURLOPT_SHARE, static_cast<CURLSH*>(share));
  // A libcurl built without its threaded resolver times out a name lookup
  // with SIGALRM, which is unsafe outside the main thread -- and this addon
  // calls curl from its own refresh threads and Kodi's read threads alike.
  // A no-op for a threaded-resolver build.
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  // Abortable while the instance is shutting down -- see AbortInFlightRequests().
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &XferInfoCallback);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &m_abortRequests);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
}

bool DispatcharrClient::FetchRawInProgressPlaylist(const std::string& playlistUrl, std::string& playlistText,
                                                   std::string& error, bool* wasNotFoundOut, long* httpStatusOut,
                                                   long timeoutMsOverride)
{
  if (wasNotFoundOut)
    *wasNotFoundOut = false;
  if (httpStatusOut)
    *httpStatusOut = 0;
  // Two attempts: the playlist fetch itself can self-heal on a 401, same
  // pattern as OpenRecordingStream().
  for (int attempt = 0; attempt < 2; ++attempt)
  {
    CurlEasyHandle curlHandle;
    if (!curlHandle)
    {
      error = "Failed to initialise libcurl";
      return false;
    }
    CURL* curl = curlHandle.get();

    const std::string heldKey = GetApiKey();
    const std::string sentKey = ApiKeyToSend(heldKey);
    CurlHeaderList headers(AppendApiKeyHeaderIfPresent(nullptr, sentKey));

    playlistText.clear();
    BoundedStringSink playlistSink{&playlistText, kMaxPlaylistResponseBytes};
    curl_easy_setopt(curl, CURLOPT_URL, playlistUrl.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, BoundedWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &playlistSink);
    ApplyStandardCurlOptions(curl, GetCurlShare());
    if (timeoutMsOverride > 0)
      curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeoutMsOverride);

    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curlHandle.reset();

    if (res != CURLE_OK)
    {
      error = DescribeBoundedFetchFailure(playlistSink, kInProgressPlaylistFetchText, curl_easy_strerror(res));
      return false;
    }
    if (httpStatusOut)
      *httpStatusOut = httpCode;

    if ((httpCode == 401 && attempt == 0 && RecoverFromRefusedApiKey(sentKey, heldKey)) ||
        RecoverWithheldApiKey(sentKey, heldKey, httpCode))
      continue;

    if (httpCode < 200 || httpCode >= 300)
    {
      // A 3xx here (curl doesn't follow it, no CURLOPT_FOLLOWLOCATION set
      // on this handle) means the same thing as a 404 does for this
      // specific request: Dispatcharr's own HLS directory is gone. See
      // this function's own header comment for why a natural completion
      // takes this path instead of a 404.
      if (wasNotFoundOut)
        *wasNotFoundOut = (httpCode == 404) || (httpCode >= 300 && httpCode < 400);
      error = "Dispatcharr returned HTTP " + std::to_string(httpCode) + " fetching in-progress playlist";
      return false;
    }
    return true;
  }
  return false;
}

namespace
{
// A generous per-segment ceiling for a single in-progress-recording HLS
// segment's probed byte size (added 2026-09-27, a 53rd-pass audit,
// fixing a real, confirmed crash risk found via a project-wide review,
// not reproduced live -- escalates docs/OPEN_ITEMS.md's own 52nd-pass
// entry on this same unbounded value, found to be a real crash, not just
// a theoretical overflow-when-summed risk): this value flows straight
// into ReadInProgressRecordingStreamImpl()'s own single-segment fetch for a
// single segment, unsummed -- so a single absurd Content-Length response
// (this addon's own configured Dispatcharr server misbehaving, or a
// proxy in front of it) risked an unbounded allocation there, uncaught
// by anything on this call path all the way up through Kodi's own
// ADDON_ReadRecordedStream dev-kit wrapper (confirmed against Kodi's own
// real current SDK source, PVR.h -- a plain, try/catch-free passthrough),
// aborting the whole Kodi process from what looks like an ordinary
// playback read. (Updated 2026-09-27, a 56th-pass audit: at the time
// this ceiling was first added, that fetch really was a plain
// `body.reserve(static_cast<size_t>(segByteSize))` into an unbounded
// std::string -- a 55th-pass audit later replaced that mechanism
// entirely with a FixedBufferSink bounded to this same ceiling, so this
// comment no longer describes the current code; see that fetch's own
// comment for the current mechanism. The risk this ceiling itself
// exists to bound is unchanged either way.) Deliberately much smaller
// than LiveManifestParser's own
// 1 TiB byteSize ceiling (a different file, different producer, and
// mainly guarding against a cumulative-sum overflow rather than a single
// allocation) -- no real HLS TS segment (a few seconds of live TV)
// is ever legitimately anywhere near even this size at any realistic
// bitrate. Corrected 2026-09-27, a 55th-pass audit: this comment's own
// prior wording claimed a real segment is "confirmed well under 50MB
// even at 100 Mbps" -- Dispatcharr's own DVR ffmpeg command uses
// `-hls_time 4` with `-c copy` (confirmed against its real current
// upstream source), and 4s at 100 Mbps is already ~48MB before even
// accounting for `-c copy` cutting at the next keyframe, not exactly at
// 4s -- not actually "well under" at all, and nothing in this project's
// own docs supports "confirmed" at that specific bitrate (the only real
// bitrate documented elsewhere is ~14 Mbps, GetStreamReadChunkSize()'s
// own comment). 64 MiB is still a generous multiple of any bitrate this
// project has actually confirmed live, just not for the reason
// originally claimed.
//
// Lowered from an original 512 MiB to 64 MiB (fixed 2026-09-27, a
// 54th-pass audit, fixing a real, confirmed residual risk the original
// ceiling itself still left open, found via a project-wide review,
// confirmed against this project's own docs/BUILDING.md, not itself
// independently reproduced): this project's own primary real target
// platform, CoreELEC on an ODROID N2+, runs a 32-bit armhf userland
// despite the SoC itself being 64-bit (confirmed: the finished `.so` is
// `ELF 32-bit LSB shared object, ARM, EABI5`) -- a roughly 3GB, often
// heavily fragmented 32-bit virtual address space, where the fetch
// buffer's own single contiguous allocation (corrected 2026-09-27, a
// 58th-pass audit, fixing a real, confirmed incompleteness in a
// 56th-pass audit's own "reserve()"-to-"allocation" wording fix, found
// via a project-wide review, not itself independently reproduced: that
// pass fixed one nearby "reserve() call" reference but missed this one)
// could still throw even at 512 MiB, the exact crash this ceiling
// exists to prevent, just needing a smaller trigger value than an
// unbounded one did -- worth noting since a 56th-pass audit's own fix
// means up to two such buffers (the outgoing and incoming segment) can
// be live at once transiently, not just one (see
// ReadInProgressRecordingStreamImpl()'s own comment). 64 MiB remains a very
// generous multiple of any real segment's own actual size.
// Halved on a 32-bit address space, where a 64 MiB zero-filled buffer (two can be live at once) is the
// allocation that fails first -- the other three response ceilings are lowered there too, see
// CurlCallbacks.h (2026-10-04 third hardening sweep).
constexpr int64_t kMaxProbedSegmentByteSize = kIs64BitAddressSpace ? 67108864 : 33554432; // 64 / 32 MiB
} // namespace

int64_t DispatcharrClient::ProbeSegmentByteSize(const std::string& segmentUrl, long timeoutMsOverride) const
{
  // A playlist is server-supplied text. RebaseRecordingSegmentUrl() already points the
  // recording's own segment path at the configured address; a URL that is still not on it
  // names some other place (another host, another port) and is never sent the X-API-Key.
  // It is not requested at all: the segment counts as one that cannot be sized, which the
  // unprobeable-segment handling turns into a logged, zero-byte placeholder.
  if (!IsOnConfiguredServer(segmentUrl))
  {
    // Once per client at warning level: the probe is retried every refresh until the
    // unprobeable-segment handling gives up on the segment, and a line each time is a flood.
    kodi::Log(m_loggedForeignSegment.exchange(true) ? ADDON_LOG_DEBUG : ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: not requesting a recording segment that the playlist places outside the "
              "configured server (the API key is only ever sent there)");
    return -1;
  }
  CurlEasyHandle curlHandle;
  if (!curlHandle)
    return -1;
  CURL* curl = curlHandle.get();

  const std::string sentKey = ApiKeyToSend(GetApiKey());
  CurlHeaderList headers(AppendApiKeyHeaderIfPresent(nullptr, sentKey));

  int64_t totalLength = -1;
  curl_easy_setopt(curl, CURLOPT_URL, segmentUrl.c_str());
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.get());
  curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, ContentLengthHeaderCallback);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &totalLength);
  // GetProbeCurlShare(), not GetCurlShare() -- this is the one call site
  // invoked concurrently in a tight same-host burst. Both shares are now
  // connection-cache-free (see the constructor); the separate one is kept
  // as it was when only this burst needed that.
  ApplyStandardCurlOptions(curl, GetProbeCurlShare());
  if (timeoutMsOverride > 0)
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeoutMsOverride);

  CURLcode res = curl_easy_perform(curl);
  long httpCode = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
  curlHandle.reset();

  if (httpCode == 401)
    NoteApiKeyRefused(sentKey); // no recovery of its own; see MaybeSendInProgressHlsKeepAlive()'s same check
  if (res != CURLE_OK || httpCode != 200)
    return -1;
  // Clamped, not just left to the caller's own `probedSizes[k] <= 0` failed-probe
  // check -- that check only screens out a non-positive value, and a
  // genuinely huge-but-positive one is exactly what kMaxProbedSegmentByteSize's
  // own comment above documents the real risk of. Never touches the -1
  // sentinel (already returned above, well before this point).
  if (totalLength > kMaxProbedSegmentByteSize)
    return kMaxProbedSegmentByteSize;
  return totalLength;
}

void DispatcharrClient::MaybeSendInProgressHlsKeepAlive(InProgressRecordingStreamState& st)
{
  auto now = std::chrono::steady_clock::now();
  std::string segmentUrl;
  int64_t unreadBytes;
  {
    // Decided and claimed under the state lock; the request itself runs without it (see st.stateMutex).
    std::lock_guard<std::mutex> stateLock(st.stateMutex);
    const auto& stream = st;
    // No segment known yet means nothing to point the request at, and also
    // nothing unread to protect.
    if (!stream.open || stream.segments.empty())
      return;
    if (!ShouldSendHlsViewerKeepAlive(stream.finished || stream.hlsKeepAliveGone, stream.position, stream.totalBytes,
                                      stream.nextHlsKeepAliveAt, now))
      return;

    // Copied out, not held by reference across the blocking request below --
    // same reasoning as ReadInProgressRecordingStreamImpl()'s own copy of a
    // segment's fields.
    segmentUrl = stream.segments.back().url;
    // Never to another origin; see ProbeSegmentByteSize().
    if (!IsOnConfiguredServer(segmentUrl))
      return;
    unreadBytes = stream.totalBytes - stream.position;
    // Claimed before the request, so a second thread arriving meanwhile does not send one too (and so a handle
    // that cannot be created retries shortly); the outcome below replaces it.
    st.nextHlsKeepAliveAt = NextHlsKeepAliveDueAt(now, HlsKeepAliveOutcome::kRetryLater);
  }

  // HEAD, like ProbeSegmentByteSize()'s own probe of the same URL space --
  // see HlsViewerKeepAlive.h for why that's enough to refresh the
  // server's viewer key without downloading a segment.
  // The stream has segments (checked above), so this is steady state: see ShortRequestTimeoutMs().
  const std::string sentKey = ApiKeyToSend(GetApiKey());
  const HeadResult head = Head(segmentUrl, ShortRequestTimeoutMs(), sentKey);
  if (!head.started)
    return;
  const CURLcode res = static_cast<CURLcode>(head.curlCode);
  const long httpCode = head.httpCode;
  // No recovery of its own: a refusal here starts the key's cooldown, so a paused viewer's keep-alive cannot keep
  // adding refusals to Dispatcharr's failed-key limit once a cooldown has run out.
  if (httpCode == 401)
    NoteApiKeyRefused(sentKey);

  HlsKeepAliveOutcome outcome = ClassifyHlsKeepAliveResponse(res == CURLE_OK, httpCode);
  // Scheduled from when the request finished, not from `now` above -- the
  // server's own key lapses a fixed TTL after it handled the request, so
  // measuring from before a slow round trip would schedule the next one
  // too late by however long this one took.
  {
    std::lock_guard<std::mutex> stateLock(st.stateMutex);
    if (st.open)
    {
      st.nextHlsKeepAliveAt = NextHlsKeepAliveDueAt(std::chrono::steady_clock::now(), outcome);
      if (outcome == HlsKeepAliveOutcome::kGone)
        st.hlsKeepAliveGone = true;
    }
  }

  kodi::Log(outcome == HlsKeepAliveOutcome::kGone ? ADDON_LOG_WARNING : ADDON_LOG_DEBUG,
            "pvr.dispatcharr-unofficial: MaybeSendInProgressHlsKeepAlive: HEAD on the newest known segment "
            "(%lld unread byte(s)) -> curlResult=%d httpCode=%ld (%s)",
            static_cast<long long>(unreadBytes), static_cast<int>(res), httpCode,
            outcome == HlsKeepAliveOutcome::kRefreshed
                ? "refreshed"
                : (outcome == HlsKeepAliveOutcome::kGone
                       ? "the server has already removed this recording's HLS directory, no further keep-alives"
                       : "will retry shortly"));
}

bool DispatcharrClient::RefreshInProgressRecordingManifest(InProgressRecordingStreamState& st, bool force,
                                                           std::string& error, bool* coldStartRetryableOut,
                                                           bool coldStart,
                                                           std::chrono::steady_clock::time_point probeDeadline)
{
  if (coldStartRetryableOut)
    *coldStartRetryableOut = false;

  // One refresh at a time, exactly as in RefreshLiveManifest() (see st.refreshMutex): two overlapping
  // refreshes both appended the same new segments to the recording's byte stream -- reproduced live with a
  // second thread forcing refreshes, a segment listed twice.
  std::unique_lock<std::mutex> refreshLock(st.refreshMutex, std::defer_lock);
  if (force)
    refreshLock.lock();
  else if (!refreshLock.try_lock())
    return true;

  // Held for the state reads and writes below, released around every network call (see
  // st.stateMutex), and the stream is re-checked after each re-lock.
  std::unique_lock<std::mutex> stateLock(st.stateMutex);
  if (!st.open)
  {
    error = "no in-progress recording stream is open";
    return false;
  }

  // Nothing left to ask once the server has confirmed this recording's
  // content gone: every request would only be answered with another 404
  // (found live: ~7.8/sec for as long as Kodi kept the stream open, ~100s).
  // Checked before anything else, including the throttle, which would still
  // let one request through every 500 ms.
  if (st.contentGone)
  {
    error = "this recording's HLS content is gone on the server";
    return false;
  }

  // Before the throttle below, not after: a paused viewer reaches this
  // function through GetRecordedStreamTimes()'s own polling, which is the only
  // thing still calling into this addon during a pause -- see
  // HlsViewerKeepAlive.h. It keeps its own schedule, so running it ahead
  // of the throttle costs nothing on a call where none is due.
  stateLock.unlock();
  MaybeSendInProgressHlsKeepAlive(st);
  stateLock.lock();
  if (!st.open)
  {
    error = "no in-progress recording stream is open";
    return false;
  }
  const int recordingId = st.recordingId;
  // A stream's state object is never reused for another open, so "still the same stream" is just "not closed since".
  auto stillSameStream = [&]() { return st.open; };

  // Throttle for the same reason as RefreshLiveManifest(): a tight
  // catch-up-loop/demux-read cycle can call this far more often than the
  // recording could possibly have grown. Unlike the live tail, a reader can be
  // hours behind this one, where a refresh learns nothing its next read needs
  // (dispatcharr::ChooseInProgressRefreshInterval()).
  auto now = std::chrono::steady_clock::now();
  const auto refreshInterval = ChooseInProgressRefreshInterval(st.position, st.totalBytes, st.totalDurationMs,
                                                               std::max(st.lastSeekTime, st.lastSegmentNotFoundTime),
                                                               st.segmentsPendingMerge, now, kMinRefreshInterval);
  if (ShouldThrottleRefresh(force, st.lastManifestFetch, now, refreshInterval))
    return true;
  // On the attempt, as in RefreshLiveManifest(): a 5xx or 429 on the lookup or the playlist would otherwise let every
  // poll through while the server is failing. contentGone above still ends a recording that is gone for good.
  st.lastManifestFetch = now;

  // Another open stream of this recording may have fetched its lookup and playlist a moment ago (Kodi 22 can hold two
  // open): use those instead of asking the server again -- see dispatcharr::CanReuseSharedInProgressManifest().
  std::shared_ptr<const InProgressManifestSnapshot> shared;
  {
    std::lock_guard<std::mutex> snapshotsLock(m_inProgressManifestSnapshotsMutex);
    auto snapshotIt = m_inProgressManifestSnapshots.find(recordingId);
    if (snapshotIt != m_inProgressManifestSnapshots.end() &&
        CanReuseSharedInProgressManifest(snapshotIt->second->startedAt, st.lastAppliedManifestStartedAt, now,
                                         kMinRefreshInterval))
      shared = snapshotIt->second;
  }

  // Timing breakdown for diagnosing "seek to live took ~10s"-type reports:
  // this one call does up to three separate HTTP round trips (a
  // GetRecordingById() lookup to re-check this one recording's isInProgress
  // flag, the playlist fetch, and one HEAD probe per newly-discovered
  // segment; the first two are skipped when another stream's snapshot is
  // reused), any of which could plausibly
  // dominate depending on network conditions -- log each piece rather
  // than guessing which one matters.
  auto refreshStart = std::chrono::steady_clock::now();

  // Fresh in-progress check every call, not just at open -- this is what
  // lets ReadInProgressRecordingStreamImpl() eventually stop waiting for a
  // recording that's actually finished, and CanPauseStream()/
  // IsRealTimeStream() reflect current reality rather than whatever was
  // true when the stream was opened. Deliberately BEFORE the playlist
  // fetch below, not after -- a real, confirmed bug this ordering fixes
  // (found via code reading): probing thousands of already-elapsed
  // segments on a cold open was
  // confirmed live to take ~29s (see the probe loop's own comment below),
  // more than enough window for the recording to finish server-side
  // *after* this cycle's own playlist snapshot was taken but *before*
  // this status check used to run. ResolveInProgressFinished() would
  // then correctly compute finished=true from that now-stale snapshot --
  // every segment actually present in it did probe successfully, so
  // allProbesSucceeded is also true, there being no failed probe for a
  // segment nobody yet knew existed -- stranding whatever Dispatcharr
  // wrote after the snapshot as far as THIS read is concerned:
  // ReadInProgressRecordingStreamImpl() itself never calls this function
  // again once finished is true (see its own EOF short-circuit) --
  // although GetInProgressRecordingStreamLengthImpl()/DurationMsImpl() do keep
  // calling this unconditionally regardless of `finished` for as long as
  // Kodi keeps polling them, so a late segment isn't necessarily lost
  // forever, just too late for a read that's already hit EOF and likely
  // already had its demuxer torn down by Kodi in response. Checking
  // status first
  // instead means the worst case shifts to the opposite, safer
  // direction: if the recording finishes in the moment between this
  // check and the playlist fetch just below, this cycle simply reports
  // finished=false for one extra cycle rather than losing data -- the
  // same erring-toward-not-finished margin ResolveInProgressFinished()
  // already documents for a failed lookup.
  auto getRecordingsStart = std::chrono::steady_clock::now();
  Recording rec;
  bool lookupOk = false;
  double getRecordingsSec = 0.0;
  double fetchPlaylistSec = 0.0;
  std::string playlistText;
  std::string baseDir = BaseUrl() + kRecordingsPath + std::to_string(recordingId) + "/hls/";
  // A stream that already has segments is in steady state: its requests get the short bound, a cold start the
  // configured timeout (ShortRequestTimeoutMs()).
  const bool steadyState = dispatcharr::IsInProgressSteadyState(coldStart, !st.segments.empty());
  const long requestTimeoutMs = steadyState ? ShortRequestTimeoutMs() : 0;
  if (shared)
  {
    lookupOk = shared->lookupOk;
    rec.isInProgress = shared->recordingInProgress;
  }
  else
  {
    std::string recordingsError;
    long lookupHttpStatus = 0;
    stateLock.unlock();
    bool lookupAuthenticationNotCompleted = false;
    lookupOk = GetRecordingById(recordingId, rec, recordingsError, &lookupHttpStatus, requestTimeoutMs,
                                &lookupAuthenticationNotCompleted);
    getRecordingsSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - getRecordingsStart).count();
    // No answer at all to the lookup, for a stream that is already playing: the server is very likely unreachable,
    // and the playlist fetch would only wait out another bound before failing the same way (a refresh was three
    // timeouts long). Not for a cold start, whose loop treats a failed refresh as retryable and whose playlist may
    // answer when the lookup did not.
    if (dispatcharr::ShouldSkipPlaylistAfterUnansweredLookup(steadyState, lookupOk, lookupHttpStatus,
                                                             lookupAuthenticationNotCompleted))
    {
      stateLock.lock();
      error = "Dispatcharr did not answer the recording lookup: " + recordingsError;
      return false;
    }

    std::string playlistUrl = baseDir + "index.m3u8";

    auto playlistFetchStart = std::chrono::steady_clock::now();
    bool playlistWasNotFound = false;
    long playlistHttpStatus = 0;
    const bool playlistFetched = FetchRawInProgressPlaylist(playlistUrl, playlistText, error, &playlistWasNotFound,
                                                            &playlistHttpStatus, requestTimeoutMs);
    stateLock.lock();
    if (!stillSameStream())
    {
      error = "the in-progress recording stream was closed while its playlist was being fetched";
      return false;
    }
    if (!playlistFetched)
    {
      // A definitive 404 OR 3xx here (Dispatcharr has genuinely removed this
      // recording's HLS directory, per docs/RECORDINGS.md's own documented
      // concat-plus-viewer-wait-grace removal -- see FetchRawInProgressPlaylist()'s
      // own header comment for why a *naturally*-completed recording, as
      // opposed to a user Stop, takes the 3xx path specifically), combined
      // with the server's own isInProgress already confirming this recording
      // is done, is a real "this recording is finished and gone" signal in
      // its own right -- worth recomputing `finished` from even though
      // there's no fresh playlist this cycle, rather than the previous
      // behavior of returning early with `finished` untouched. Real,
      // confirmed-by-code-reading gap this closes: without it, a recording
      // whose final pre-removal refresh cycle left `finished` false (its own
      // probe batch had a failure, deliberately holding `finished` at false
      // for a retry -- see ResolveInProgressFinished()'s own comment) never
      // became `finished` again, since every later refresh hit exactly this
      // early return forever. ReadInProgressRecordingStreamImpl() then looped
      // its full catch-up budget and returned 0 on every read indefinitely
      // instead of EOF -- confirmed by code reading to be the *only* path to
      // `finished` for a naturally-completed recording before the 3xx case
      // was added here, since a natural completion's own final "completed"/
      // "interrupted" status write (apps/channels/tasks.py) happens strictly
      // after the HLS directory is already removed, at which point this
      // addon's own next FetchRawInProgressPlaylist() call already sees the
      // redirect, not a 404 (Dispatcharr's `hls()` view never 404s a `.m3u8`
      // request as long as the final file exists, only a `.ts` one).
      //
      // Deliberately requires lookupOk too, not just the playlist 404/3xx --
      // a non-404/non-3xx playlist failure (network blip, 5xx), or
      // GetRecordingById() itself failing, still returns early with
      // `finished` untouched, the existing, safer "unknown means don't
      // assume finished" margin ResolveInProgressFinished() already applies
      // to a failed lookup. That left one case open, closed just below: a
      // recording *deleted* entirely mid-playback also 404s on
      // GetRecordingById() itself (lookupOk false, not just the playlist),
      // so this same stuck-forever symptom happened there.
      if (playlistWasNotFound)
        st.finished = ResolveInProgressFinished(lookupOk, rec.isInProgress, st.finished, /*allProbesSucceeded=*/true);
      // The gap the paragraph above documents as still open -- a recording
      // *deleted* outright, where the lookup itself 404s too -- is closed
      // here: both endpoints agreeing the recording doesn't exist is a
      // definitive "gone", unlike a lookup that merely failed. See
      // dispatcharr::IsInProgressContentGone() for the exact conditions.
      if (IsInProgressContentGone(!st.segments.empty(), playlistWasNotFound, lookupOk, lookupHttpStatus,
                                  rec.isInProgress))
      {
        kodi::Log(ADDON_LOG_INFO,
                  "pvr.dispatcharr-unofficial: in-progress recording %d is gone on the server (%s) -- ending "
                  "playback instead of polling it",
                  st.recordingId, lookupOk ? "finished, and its HLS directory has been removed" : "deleted");
        st.contentGone = true;
        st.finished = true;
        // Its cross-open segment cache entry is dead weight now: with the
        // HLS folder gone, nothing opens the recording through this path
        // again, so it is not kept like a finished one (see below).
        std::lock_guard<std::mutex> cacheLock(m_inProgressSegmentCacheMutex);
        m_inProgressSegmentCache.erase(st.recordingId);
      }
      // A young recording has no HLS directory yet -- the caller's cold-start
      // loop can wait that out. Decided from the same lookup, taken before
      // the playlist fetch, that decides `finished` above.
      if (coldStartRetryableOut)
        *coldStartRetryableOut = ShouldRetryInProgressColdStart(playlistHttpStatus, lookupOk, rec.isInProgress);
      return false;
    }
    fetchPlaylistSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - playlistFetchStart).count();
  }
  const std::string& playlist = shared ? shared->playlistText : playlistText;
  const auto manifestStartedAt = shared ? shared->startedAt : getRecordingsStart;

  // Append-only merge: segments before the count we already know about are
  // skipped (no rolling-window eviction for a recording -- see
  // InProgressRecordingStreamState's own comment), everything past it is
  // new. #EXTINF: precedes each segment URI line with its duration; HLS
  // never carries byte size, so each newly-discovered segment needs a
  // HEAD probe for that -- done in a separate pass below (parse
  // first, probe second) so the probes, which don't depend on each other,
  // can run concurrently instead of one at a time: a cold open of a
  // recording that's been running a while has thousands of already-elapsed
  // segments to size on its very first refresh, and probing them fully
  // serially was confirmed live to take ~29s for a recording ~2h in (1,800
  // probes at a low latency each -- each probe itself was already fast, it was
  // purely the lack of concurrency).
  //
  // The parse itself (including the non-finite #EXTINF-duration UB guard)
  // lives in dispatcharr::ParseNewM3u8SegmentEntries() (M3u8SegmentParser.{h,cpp})
  // so it's unit-testable standalone -- see that function's own comment.
  size_t alreadyKnown = st.segments.size();
  std::vector<M3u8SegmentEntry> pending = ParseNewM3u8SegmentEntries(playlist, baseDir, alreadyKnown);
  // Segment URLs are absolute and name whatever address Dispatcharr thought it was
  // reached on; behind a reverse proxy that is not what this addon can reach. Use
  // the configured address -- see dispatcharr::RebaseRecordingSegmentUrl().
  {
    const std::string segmentPathPrefix = std::string(kRecordingsPath) + std::to_string(st.recordingId) + "/hls/";
    const std::string configuredBase = BaseUrl();
    for (auto& entry : pending)
      entry.url = RebaseRecordingSegmentUrl(entry.url, configuredBase, segmentPathPrefix);
  }

  // Bounded fan-out: kMaxConcurrentProbes threads in flight at a time, each
  // doing the same HEAD-based probe as before. Every thread writes only its
  // own index of probedSizes, so no locking is needed here -- the merge
  // below, which needs playlist order to keep byte/time offsets correctly
  // cumulative, happens afterward on this thread once every probe in a
  // batch has finished.
  auto probeStart = std::chrono::steady_clock::now();
  // Segments another open stream of the recording has already sized are taken from the cross-open cache instead of
  // probed again -- see dispatcharr::SegmentSizesKnownToCache().
  std::vector<int64_t> probedSizes;
  {
    std::lock_guard<std::mutex> cacheLock(m_inProgressSegmentCacheMutex);
    auto cacheIt = m_inProgressSegmentCache.find(recordingId);
    probedSizes = cacheIt != m_inProgressSegmentCache.end()
                      ? SegmentSizesKnownToCache(cacheIt->second.segments, pending, alreadyKnown)
                      : std::vector<int64_t>(pending.size(), -1);
  }
  // A leading segment that failed on the previous refresh is probed alone: nothing
  // behind it can be merged until it answers, and re-probing the whole tail every
  // refresh (only to discard the sizes) is what flooded the server -- see
  // UnprobeableSegment.h.
  const bool probeOnlyLeading =
      !pending.empty() && ShouldProbeOnlyLeadingSegment(st.unprobeableSegment, pending[0].url);
  const size_t probeCount = probeOnlyLeading ? 1 : pending.size();
  const size_t sizedFromCache =
      static_cast<size_t>(std::count_if(probedSizes.begin(), probedSizes.end(), [](int64_t size) { return size > 0; }));
  const std::vector<size_t> toProbe = SegmentsToProbe(probedSizes, probeCount);
  stateLock.unlock(); // the probes are network calls
  constexpr size_t kMaxConcurrentProbes = 16;
  // No further batch after a failed probe or past the deadline: see dispatcharr::ShouldProbeNextBatch(). A steady-state
  // refresh runs inside one of Kodi's stream calls (a read, the length, the times), so it gets one short bound of
  // probing: a cold open its budget cut short against a slow server left the rest of the backlog to the next refresh,
  // which sized it all in one call (48 s of 4 s HEADs after a 52 s open, found by the branch's review). The first batch
  // always runs, so a long backlog still merges, a batch or two per refresh.
  const auto batchDeadline =
      steadyState ? std::min(probeDeadline, probeStart + std::chrono::milliseconds(ShortRequestTimeoutMs()))
                  : probeDeadline;
  std::atomic<bool> anyProbeFailed{false};
  const size_t probesRun = RunInBoundedBatches(
      toProbe.size(), kMaxConcurrentProbes,
      [this, &pending, &probedSizes, &toProbe, &anyProbeFailed, requestTimeoutMs](size_t k)
      {
        probedSizes[toProbe[k]] = ProbeSegmentByteSize(pending[toProbe[k]].url, requestTimeoutMs);
        if (probedSizes[toProbe[k]] <= 0)
          anyProbeFailed = true;
      },
      ThreadSpawner(), [&anyProbeFailed, batchDeadline]()
      { return ShouldProbeNextBatch(anyProbeFailed.load(), std::chrono::steady_clock::now(), batchDeadline); });
  const size_t probedPrefix = ProbedPrefixLength(toProbe, probesRun, probeCount);
  if (probesRun < toProbe.size())
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: in-progress recording %d: probed %zu of %zu new segments, stopping (%s)",
              recordingId, probesRun, toProbe.size(),
              anyProbeFailed.load() ? "a probe failed"
                                    : (steadyState ? "the refresh's time is up" : "the open's time is up"));
  double probeSegmentsSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - probeStart).count();
  stateLock.lock();
  if (!stillSameStream())
  {
    error = "the in-progress recording stream was closed while its segments were being sized";
    return false;
  }

  // A segment that can't be sized (transient network hiccup, or recycled
  // mid-probe) can't just be skipped in place -- cumulative byte/time
  // offsets need complete, in-order knowledge of every earlier segment's
  // own size, so a gap in the middle would corrupt every offset merged
  // after it. Real, confirmed incident this fixes: an earlier version
  // skipped a failed probe but still advanced past it, so `segments.size()`
  // (this function's own `alreadyKnown` above, on the *next* call) fell
  // behind how many playlist entries had actually been read -- the
  // following refresh then re-parsed starting one entry too early,
  // re-appending an already-merged segment as if new (a duplicate ~4s
  // chunk of MPEG-TS spliced into the stream) while the segment that
  // failed to probe was never retried and stayed a permanent gap. The
  // fix itself lives in dispatcharr::CountLeadingProbedSegments()
  // (M3u8SegmentParser.{h,cpp}, called here through CountMergeableSegments(),
  // UnprobeableSegment.h) so it's unit-testable standalone -- see
  // that function's own comment: only entries up to (not including) the
  // first failed probe are merged this round, so a failed probe (and
  // anything sequentially after it) is retried next time instead of
  // silently dropped.
  //
  // One failure mode the above cannot resolve by waiting: a leading segment that
  // never answers. After a bounded wait it is merged as a zero-byte placeholder so
  // playback continues past it -- see UnprobeableSegment.h.
  bool gaveUpOnLeadingSegment = false;
  if (!pending.empty())
  {
    gaveUpOnLeadingSegment =
        UpdateUnprobeableSegmentTracker(st.unprobeableSegment, pending[0].url, probedSizes[0] <= 0,
                                        std::chrono::steady_clock::now()) == UnprobeableSegmentAction::kGiveUp;
    if (gaveUpOnLeadingSegment)
    {
      probedSizes[0] = 0;
      kodi::Log(ADDON_LOG_WARNING,
                "pvr.dispatcharr-unofficial: in-progress recording %d: segment %s could not be sized for "
                "%lld seconds; continuing past it as an empty segment (a few seconds of picture will be missing)",
                st.recordingId, pending[0].url.c_str(), static_cast<long long>(kUnprobeableSegmentMinWait.count()));
    }
  }
  size_t mergedCount = CountMergeableSegments(probedSizes, gaveUpOnLeadingSegment);
  // Including entries this refresh never probed: see CountUnsizedAfterMerge().
  const size_t failedProbeCount = CountUnsizedAfterMerge(probedSizes, mergedCount);
  // The first segment that could not be sized, behind ones that could, is the leading one of the next refresh:
  // arm the tracker for it now, so that refresh probes it alone instead of the whole tail again.
  {
    const size_t armIndex = IndexToArmTrackerAfterMerge(probedSizes, mergedCount, gaveUpOnLeadingSegment, probedPrefix);
    if (armIndex < pending.size())
      UpdateUnprobeableSegmentTracker(st.unprobeableSegment, pending[armIndex].url,
                                      /*leadingFailed=*/true, std::chrono::steady_clock::now());
  }
  for (size_t i = 0; i < mergedCount; ++i)
  {
    InProgressRecordingSegmentInfo info;
    info.url = std::move(pending[i].url);
    info.byteSize = probedSizes[i];
    int64_t durationMs = static_cast<int64_t>(pending[i].durationSec * 1000 + 0.5);
    SegmentAppendOffsets offsets = AppendSegmentOffsets(probedSizes[i], durationMs, st.totalBytes, st.totalDurationMs);
    info.byteOffset = offsets.byteOffset;
    info.timeOffsetMs = offsets.timeOffsetMs;
    st.segments.push_back(std::move(info));
  }
  st.segmentsPendingMerge = mergedCount < pending.size();
  size_t newSegmentsProbed = mergedCount;
  size_t newSegmentsProbeFailed = failedProbeCount;
  // A probe is a HEAD on a `.ts` URL, which refreshes the server's viewer
  // key just as a keep-alive would -- see HlsViewerKeepAlive.h. Only a probe this
  // stream sent itself: a size taken from the cache sent nothing.
  if (!toProbe.empty() && toProbe.front() < mergedCount)
    st.nextHlsKeepAliveAt = NextHlsKeepAliveDueAt(std::chrono::steady_clock::now(), HlsKeepAliveOutcome::kRefreshed);

  // lookupOk/rec.isInProgress were captured *before* the playlist fetch
  // above -- see that fetch's own comment for why this ordering matters.
  // GetRecordingById() (a single-item GET, not the full list) -- this
  // used to call GetRecordings() and scan the entire result just to read
  // one id's isInProgress flag, O(every recording) on a call made up to
  // twice a second. The decision itself lives in
  // dispatcharr::ResolveInProgressFinished() (RecordingVisibility.h) so
  // it's unit-testable standalone -- see that function's own comment,
  // including the two real bugs it fixes: a failed lookup (a transient
  // network blip or auth hiccup, not GetRecordingById()'s own return
  // value trustworthy about anything) used to be treated identically to
  // a genuinely completed recording, ending playback of one that was
  // actually still being written; and passing failedProbeCount from this
  // same cycle's own probe batch (above) keeps `finished` from going
  // true in the exact cycle where the recording's final segment failed
  // its byte-size probe, which would otherwise strand that segment
  // permanently.
  const bool statusFinished =
      ResolveInProgressFinished(lookupOk, rec.isInProgress, st.finished, /*allProbesSucceeded=*/failedProbeCount == 0);
  // Not finished until the playlist says nothing more is coming: a user Stop
  // flips the status about three seconds before the final segment and the
  // ENDLIST tag appear -- see dispatcharr::GateFinishedOnEndList().
  st.finished =
      GateFinishedOnEndList(statusFinished, M3u8HasEndList(playlist), st.endListWaitingSince, now, kEndListGrace);
  if (statusFinished && !st.finished)
  {
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: in-progress recording %d no longer recording, but its playlist has no "
              "#EXT-X-ENDLIST yet -- waiting for the final segment",
              st.recordingId);
  }

  // Keep the cross-open cache (m_inProgressSegmentCache) in step, a
  // finished recording's entry included: Kodi 22's stream-details probe
  // opens it through this path once more (see m_inProgressSegmentCache's
  // comment), and the prune below drops it soon after its last use. Append
  // only what the entry lacks rather than recopying the whole vector: this
  // refresh runs roughly every 500ms during active playback of a long
  // recording, and st.segments is always exactly this entry's own prefix
  // (seeded from it verbatim on open, append-only since) plus whatever's new
  // here. Several streams of one recording share the entry, so the plan also
  // covers a stream that is behind another (it never shrinks the entry) and
  // one whose segments do not join the entry's end (it reseeds).
  if (newSegmentsProbed > 0 || st.finished)
  {
    std::lock_guard<std::mutex> cacheLock(m_inProgressSegmentCacheMutex);
    auto& cacheEntry = m_inProgressSegmentCache[st.recordingId];
    // The decision itself lives in dispatcharr::PlanInProgressSegmentCacheUpdateFor() (InProgressSegmentCache.h) so
    // it's unit-testable standalone -- see its comments, including the gaps the reseed fixes.
    const SegmentCachePlan plan =
        PlanInProgressSegmentCacheUpdateFor(cacheEntry.segments, st.segments, newSegmentsProbed);
    if (plan.action == SegmentCacheAction::kReseed)
      cacheEntry.segments = st.segments;
    else if (plan.action == SegmentCacheAction::kAppend)
      cacheEntry.segments.insert(cacheEntry.segments.end(), st.segments.begin() + plan.appendFrom, st.segments.end());
    if (plan.action != SegmentCacheAction::kNone)
    {
      // The totals describe the segments the entry now holds, which are exactly this stream's.
      cacheEntry.totalBytes = st.totalBytes;
      cacheEntry.totalDurationMs = st.totalDurationMs;
    }
    cacheEntry.finished = st.finished;
    cacheEntry.lastUpdated = now;

    // Opportunistic prune of entries not touched for a while -- see
    // InProgressRecordingSegmentCache::lastUpdated's own comment for the
    // leak this closes, and dispatcharr::ShouldPruneInProgressSegmentCacheEntry()
    // for how long each kind of entry is kept.
    for (auto it = m_inProgressSegmentCache.begin(); it != m_inProgressSegmentCache.end();)
    {
      if (ShouldPruneInProgressSegmentCacheEntry(it->second.lastUpdated, it->second.finished, now))
        it = m_inProgressSegmentCache.erase(it);
      else
        ++it;
    }
  }

  // No separate API-key check here any more: the playlist fetch above goes
  // through FetchRawInProgressPlaylist(), which sends the same key to the same
  // URL and regenerates it on a 401 itself, so getting this far already proves
  // the key good. The extra GET this used to make (a Range 0-0 probe of the
  // same playlist URL) doubled the playlist traffic of every refresh cycle --
  // several a second near the live edge -- for nothing.

  // Published only once this refresh has merged and updated the segment cache, so a stream that takes it finds the
  // new segments' sizes there too.
  st.lastAppliedManifestStartedAt = manifestStartedAt;
  {
    std::lock_guard<std::mutex> snapshotsLock(m_inProgressManifestSnapshotsMutex);
    const auto publishNow = std::chrono::steady_clock::now();
    if (st.finished)
    {
      m_inProgressManifestSnapshots.erase(recordingId);
    }
    else if (!shared && publishNow - manifestStartedAt < kMinRefreshInterval)
    {
      for (auto it = m_inProgressManifestSnapshots.begin(); it != m_inProgressManifestSnapshots.end();)
      {
        if (publishNow - it->second->startedAt >= kMinRefreshInterval)
          it = m_inProgressManifestSnapshots.erase(it);
        else
          ++it;
      }
      auto& slot = m_inProgressManifestSnapshots[recordingId];
      if (!slot || slot->startedAt < manifestStartedAt)
        slot = std::make_shared<const InProgressManifestSnapshot>(
            InProgressManifestSnapshot{manifestStartedAt, lookupOk, rec.isInProgress, std::move(playlistText)});
    }
  }

  double totalSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - refreshStart).count();
  kodi::Log(ADDON_LOG_DEBUG,
            "pvr.dispatcharr-unofficial: RefreshInProgressRecordingManifest: %.3fs total (%s, playlist fetch "
            "%.3fs, %zu new segment(s) merged, probes %.3fs [%zu failed, %zu sized by another stream], "
            "GetRecordingById %.3fs), totalBytes=%lld totalDurationMs=%lld finished=%d",
            totalSec, shared ? "lookup and playlist from another stream" : "own lookup and playlist", fetchPlaylistSec,
            newSegmentsProbed, probeSegmentsSec, newSegmentsProbeFailed, sizedFromCache, getRecordingsSec,
            static_cast<long long>(st.totalBytes), static_cast<long long>(st.totalDurationMs), st.finished ? 1 : 0);
  return true;
}

bool DispatcharrClient::OpenInProgressRecordingStream(int recordingId, int64_t& streamIdOut, std::string& error,
                                                      bool* finishedPlaylistGoneOut)
{
  streamIdOut = 0;
  if (finishedPlaylistGoneOut)
    *finishedPlaylistGoneOut = false;
  // Built on a private object and registered only once it has its first segment, so nothing else can reach a half-open
  // stream (a refresh from a GetRecordedStreamTimes() poll would otherwise find no segments yet, merge the whole
  // playlist, and the seed below would add the cached copies again -- every segment twice in the byte stream), and so
  // this open's cold start (up to ~50 s at the default timeout, ColdStartWallClockBudgetMs()) holds no lock another
  // open stream needs. Nothing is closed here: Kodi 22 keeps the previous stream open until it closes it itself.
  auto stream = std::make_shared<InProgressRecordingStreamState>();
  InProgressRecordingStreamState& st = *stream;
  // Reopening the same still-recording (channel switch and back, resuming after a pause, a second viewer) shouldn't
  // re-probe segments already sized on a previous open anyway -- see m_inProgressSegmentCache's own comment.
  {
    std::lock_guard<std::mutex> stateLock(st.stateMutex);
    std::lock_guard<std::mutex> cacheLock(m_inProgressSegmentCacheMutex);
    st.open = true;
    st.recordingId = recordingId;
    auto cacheIt = m_inProgressSegmentCache.find(recordingId);
    if (cacheIt != m_inProgressSegmentCache.end())
    {
      st.segments = cacheIt->second.segments;
      st.totalBytes = cacheIt->second.totalBytes;
      st.totalDurationMs = cacheIt->second.totalDurationMs;
    }
  }

  // Cold-start grace period, same reasoning as OpenLiveTimeshiftStream()'s:
  // Dispatcharr's own DVR ffmpeg needs a real few seconds to connect to
  // the live proxy and produce a full first HLS segment before there's
  // anything to report -- confirmed live this addon's own
  // ReadInProgressRecordingStreamImpl() catch-up loop wasn't a substitute for
  // this: Kodi's own CDVDDemuxFFmpeg::Open() format probe gave up after
  // ~38s with "error probing input format" rather than retrying patiently
  // the way this addon's own reads do, so Open() itself needs to already
  // have at least one real segment to hand it before returning. 45s, not
  // the 15s live-timeshift uses: confirmed live a 15s budget still wasn't
  // enough here and reading Dispatcharr's own DVR task source
  // (apps/channels/tasks.py) explains why -- it documents its own
  // `_first_segment_timeout = 15.0` for *just* the first-segment wait,
  // on top of whatever real time the recording task itself takes to get
  // scheduled and its own ffmpeg connected before that timer even starts.
  constexpr int kColdStartMaxAttempts = 90;
  bool haveSegment = false;
  const auto coldStartBegan = std::chrono::steady_clock::now();
  const std::chrono::milliseconds coldStartBudget{
      ColdStartWallClockBudgetMs(kColdStartMaxAttempts, kColdStartSleepMs, m_config.timeoutSeconds)};
  for (int attempt = 0; attempt < kColdStartMaxAttempts; ++attempt)
  {
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: OpenInProgressRecordingStream: cold-start attempt=%d",
              attempt);
    bool retryable = false;
    const bool refreshOk = RefreshInProgressRecordingManifest(st, /*force=*/true, error, &retryable,
                                                              /*coldStart=*/true, coldStartBegan + coldStartBudget);
    bool haveSegments = false, finished = false;
    {
      std::lock_guard<std::mutex> stateLock(st.stateMutex);
      haveSegments = !st.segments.empty();
      finished = st.finished;
    }
    // A recording opened within its first ~3s has no HLS directory yet and the
    // playlist answers 404 -- confirmed live to fail every time (6 of 6) when this
    // used to give up on the first failed refresh, even though the same budget
    // already waits patiently for a playlist that exists but has no segment in
    // it. The step taken for each outcome is dispatcharr::DecideInProgressColdStartStep()
    // (RecordingVisibility.h, tested); see dispatcharr::ShouldRetryInProgressColdStart()
    // for why only that one failure retries and anything else still fails fast.
    bool stopWaiting = false;
    switch (DecideInProgressColdStartStep(refreshOk, retryable, haveSegments, finished))
    {
    case InProgressColdStartStep::kReady:
      haveSegment = true;
      stopWaiting = true;
      break;
    case InProgressColdStartStep::kFinishedEmpty:
      stopWaiting = true; // finished with literally zero segments -- nothing to wait for
      break;
    case InProgressColdStartStep::kFail:
      return false;
    case InProgressColdStartStep::kFinishedPlaylistGone:
      if (finishedPlaylistGoneOut)
        *finishedPlaylistGoneOut = true;
      return false;
    case InProgressColdStartStep::kWait:
      if (!refreshOk)
        kodi::Log(ADDON_LOG_DEBUG,
                  "pvr.dispatcharr-unofficial: OpenInProgressRecordingStream: playlist not created yet for a "
                  "recording that is in progress (attempt=%d) -- waiting",
                  attempt);
      break;
    }
    if (stopWaiting)
      break;
    // See ColdStartWallClockBudgetMs(): a server that stopped answering makes every try take the whole timeout.
    if (!ShouldKeepRetryingTransientRead(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - coldStartBegan),
            coldStartBudget))
    {
      kodi::Log(ADDON_LOG_WARNING,
                "pvr.dispatcharr-unofficial: OpenInProgressRecordingStream: no segment after %d tries and %llds, "
                "giving up",
                attempt + 1, static_cast<long long>(coldStartBudget.count() / 1000));
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(kColdStartSleepMs));
  }
  bool finishedNow;
  {
    std::lock_guard<std::mutex> stateLock(st.stateMutex);
    finishedNow = st.finished;
  }
  if (!haveSegment && !finishedNow)
  {
    error = "recording hasn't produced any segments yet";
    return false;
  }
  // Unlike live-timeshift, always start at true byte 0: there's no
  // server-side buffer this addon starts/stops, no "live edge" concept to
  // land near -- Dispatcharr's own DVR task has been writing this
  // recording since it began regardless of whether anything's reading it,
  // so "play a recording" naturally means "from the start", matching
  // every other recording/VOD convention (and the existing
  // completed-recording behaviour).
  {
    std::lock_guard<std::mutex> stateLock(st.stateMutex);
    st.position = 0;
    // The first read's own segment GET follows immediately, so nothing is
    // owed for the first interval -- see HlsViewerKeepAlive.h. Without this,
    // the zero "due now" default would send a needless request on the very
    // first poll after every open.
    st.nextHlsKeepAliveAt = NextHlsKeepAliveDueAt(std::chrono::steady_clock::now(), HlsKeepAliveOutcome::kRefreshed);
  }
  streamIdOut = m_recordedStreams.Add(stream);
  return true;
}

int DispatcharrClient::ReadInProgressRecordingStreamImpl(InProgressRecordingStreamState& st, uint8_t* buffer,
                                                         unsigned int size)
{
  // Held for the state reads and writes below and released around every network call and sleep (see
  // st.stateMutex); after each re-lock the stream is checked to still be the one this call started on.
  std::unique_lock<std::mutex> stateLock(st.stateMutex);
  if (!st.open || size == 0)
    return 0;
  if (st.permanentReadFailures.ended)
    return 0;
  auto stillSameStream = [&]() { return st.open; };

  if (st.position >= st.totalBytes)
  {
    if (st.finished)
      return 0; // genuine EOF -- the recording is done and we're at its true end

    // Same seek-probe-vs-genuine-catch-up distinction as
    // ReadLiveTimeshiftStreamOnce() -- see its own comment for the full
    // reasoning (confirmed live there; the same generic Kodi/ffmpeg
    // seek-probing behaviour applies here, since this uses the same
    // native-demuxer mechanism).
    bool likelySeekProbe = IsLikelySeekProbe(st.position, st.lastShortGiveUpPosition, st.lastSeekTime,
                                             std::chrono::steady_clock::now(), kSeekProbeWindow);

    int64_t segmentDurationEstimateMs = EstimateSegmentDurationMs(st.totalDurationMs, st.segments);
    int catchUpAttempts = ComputeCatchUpAttempts(likelySeekProbe, segmentDurationEstimateMs, kCatchUpSleepMs);

    const int64_t catchUpBudgetMs = ComputeCatchUpWallClockBudgetMs(catchUpAttempts, kCatchUpSleepMs);
    auto catchUpStart = std::chrono::steady_clock::now();
    // One blocking wait, not the live tail's -1 slices. After a read that brings nothing, Kodi reads a recording again
    // only while its players still hold data (CInputStreamPVRRecording::NextPVRStream() answers NEXTSTREAM_NONE, where
    // a channel answers NEXTSTREAM_RETRY), so a -1 every second ended playback 7 to 9 s into a recorder stall that this
    // wait rides out (confirmed live, docs/CLOSED_ITEMS.md, "The in-progress tail wait hands back -1 every second").
    // The price is that a Stop with the reader parked here waits for the rest of this read.
    int attemptsUsed = 0;
    for (int attempt = 0; attempt < catchUpAttempts && st.position >= st.totalBytes; ++attempt)
    {
      attemptsUsed = attempt + 1;
      std::string refreshError;
      stateLock.unlock();
      RefreshInProgressRecordingManifest(st, /*force=*/true, refreshError);
      stateLock.lock();
      if (!stillSameStream())
        return -1;
      if (st.position < st.totalBytes)
        break;
      if (st.finished)
        break; // finished while we were polling -- stop waiting, report EOF below
      if (HasCatchUpBudgetElapsed(
              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - catchUpStart),
              catchUpBudgetMs))
        break; // the server is not answering promptly -- see kMaxCatchUpWallClockMs
      if (attempt + 1 < catchUpAttempts)
      {
        stateLock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(kCatchUpSleepMs));
        stateLock.lock();
        if (!stillSameStream())
          return -1;
      }
    }

    bool caughtUp = st.position < st.totalBytes;
    st.lastShortGiveUpPosition = ComputeShortGiveUpPosition(likelySeekProbe, caughtUp, st.position);

    double elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - catchUpStart).count();
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: ReadInProgressRecordingStream: catch-up loop used %d/%d attempts, "
              "%.3fs (likelySeekProbe=%d, segmentDurationEstimateMs=%lld), position=%lld totalBytes=%lld "
              "-> %s",
              attemptsUsed, catchUpAttempts, elapsedSec, likelySeekProbe ? 1 : 0,
              static_cast<long long>(segmentDurationEstimateMs), static_cast<long long>(st.position),
              static_cast<long long>(st.totalBytes), caughtUp ? "caught up" : "gave up");

    if (!caughtUp)
      return 0;
  }

  const InProgressRecordingSegmentInfo* seg = FindSegmentContainingPosition(st.position, st.segments);
  if (!seg)
    return 0; // shouldn't happen (no rolling eviction here), but nothing safely readable if it did

  // Copied out of `seg` immediately rather than kept as a live pointer
  // across the blocking curl_easy_perform() call(s) below -- same
  // reasoning as ReadLiveTimeshiftStreamOnce()'s own identical copy:
  // GetRecordedStreamTimes() may run on a different Kodi thread than this one and
  // call RefreshInProgressRecordingManifest(), which push_backs onto this
  // same segments vector. The state lock is released across the network
  // wait below (see st.stateMutex), so a pointer into the vector
  // would dangle once a reallocation happened meanwhile.
  int64_t segByteOffset = seg->byteOffset;
  int64_t segByteSize = seg->byteSize;
  std::string segUrl = seg->url;
  // Defense in depth: a segment only gets a size (and so bytes to read) after its probe, and the
  // probe refuses a URL off the configured server -- but the key must not depend on that one
  // check, so the read refuses it too rather than send the X-API-Key anywhere else.
  if (!IsOnConfiguredServer(segUrl))
  {
    // EOF, not -1: Kodi retries a -1 read at once, a busy loop for something that cannot succeed.
    kodi::Log(m_loggedForeignSegment.exchange(true) ? ADDON_LOG_DEBUG : ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: refusing to read an in-progress recording segment that is not on the "
              "configured server");
    return 0;
  }

  int64_t offsetInSegment = st.position - segByteOffset;

  // From here to the copy out of the cached bytes at the end, Close must not free the handle or the cache, so the
  // curl mutex is held (lock order: the curl mutex before the state mutex).
  const int64_t positionAtStart = st.position;
  stateLock.unlock();
  std::unique_lock<std::mutex> curlLock(st.curlMutex);
  stateLock.lock();
  if (!stillSameStream() || st.position != positionAtStart)
    return -1; // closed, or repositioned by a seek, since the segment was chosen -- Kodi retries the read

  // Fetch this segment's full body once and cache it, rather than issuing a
  // ranged GET per read -- see InProgressRecordingStreamState's own comment
  // on cachedSegmentBytes for why a ranged read against this specific
  // endpoint would silently return the wrong bytes, not just be wasteful.
  if (st.cachedSegmentByteOffset != segByteOffset)
  {
    // Whatever this segment was, the server has already confirmed there is
    // nothing left to fetch it from -- see contentGone's own comment. EOF
    // (not -1): Kodi retries a -1 read near-immediately rather than giving
    // up, which is the request storm this exists to end.
    if (st.contentGone)
      return 0;
    // `attempt` counts only the 401 key recovery below; a transient failure (server unreachable, a gateway error)
    // retries within a budget, inside this one call, instead of failing the read -- see
    // dispatcharr::IsTransientReadFailure() for why it is not handed back in slices (nor is the tail wait above).
    const auto readStart = std::chrono::steady_clock::now();
    int transientFailures = 0;
    for (int attempt = 0; attempt < 2;)
    {
      auto segmentFetchStart = std::chrono::steady_clock::now();
      CURL* curl = static_cast<CURL*>(st.curl);
      if (!curl)
      {
        curl = curl_easy_init();
        if (!curl)
          return -1;
        st.curl = curl;
      }

      const std::string heldKey = GetApiKey();
      const std::string sentKey = ApiKeyToSend(heldKey);
      CurlHeaderList headers(AppendApiKeyHeaderIfPresent(nullptr, sentKey));

      // Bounded to segByteSize via FixedBufferSink, not an unbounded sink appending
      // to a std::string (fixed 2026-09-27, a 55th-pass
      // audit, fixing a real, confirmed bug a 53rd-pass audit's earlier
      // ProbeSegmentByteSize() clamp introduced, found via a project-wide
      // review, not itself independently reproduced): docs/OPEN_ITEMS.md's
      // own 8th-pass entry on this read never clamping to seg->byteSize
      // already documented the failure mode -- a GET body larger than the
      // segment's own recorded byteSize silently misaligns every later
      // segment's offset -- but called it "plausible only in an
      // already-anomalous scenario". ProbeSegmentByteSize()'s own
      // kMaxProbedSegmentByteSize clamp (added two passes before this one)
      // made this deterministically reachable for any segment genuinely
      // larger than that ceiling, not just an anomalous probe/GET
      // disagreement: this addon's own cumulative byte-offset bookkeeping
      // (AppendSegmentOffsets()) always uses the *clamped* byteSize, but
      // an unbounded fetch here would still cache the segment's real,
      // larger body -- so as `position` advanced past the clamped
      // boundary while still reading this segment's own real tail, the
      // *next* read would wrongly resolve to a small offset inside the
      // *next* segment's own real file instead, splicing in wrong-offset
      // bytes with no error raised (the "Packet corrupt"/audio-desync
      // failure class this project has repeatedly investigated
      // elsewhere). Bounding the fetch itself to segByteSize instead
      // means an oversized segment's tail is cleanly (if lossily)
      // dropped -- this addon's own official byte accounting and what it
      // actually delivers now agree for this specific case (a real GET
      // body *larger* than segByteSize; a body genuinely *smaller* than
      // segByteSize is a separate, pre-existing, unrelated behavior --
      // see the empty-read check below), so the next read correctly
      // moves on to the next segment's own real start rather than a
      // wrong offset into it.
      //
      // Fetched into a LOCAL buffer, not directly into the shared
      // st.cachedSegmentBytes (fixed 2026-09-27,
      // a 56th-pass audit, fixing a real, confirmed cache-coherency
      // regression this same 55th-pass fix introduced, found via a
      // project-wide review, not itself independently reproduced): the
      // first version of this fix zeroed/resized the SHARED
      // cachedSegmentBytes before the fetch even started, unlike the
      // std::string local this replaced, which never touched shared
      // state until a fetch fully succeeded. That meant any of this
      // loop's several failure returns (a transport error, a non-200, a
      // 401 whose API key recovery itself failed, or exhausting both
      // attempts) left cachedSegmentByteOffset still pointing at the
      // PREVIOUS, still-valid segment while cachedSegmentBytes had
      // already been overwritten with zeros or a partial fetch of the
      // NEW one -- so the very next read landing back inside that
      // previous segment (a seek-back, or ffmpeg's own mpegts seek
      // bisection retrying after Kodi's negative read return) passed the
      // "already cached" check and silently served corrupted content,
      // with no error raised at all. Building the sink over a local
      // vector and only replacing cachedSegmentBytes/cachedSegmentByteOffset
      // together, once curl_easy_perform() and the status checks below
      // have all genuinely succeeded, restores the same
      // only-touch-shared-state-on-success invariant the original
      // std::string version already had, while keeping this fix's own
      // bounded-size safety property.
      std::vector<uint8_t> fetchedBytes;
      try
      {
        fetchedBytes.assign(static_cast<size_t>(segByteSize), 0);
      }
      catch (const std::bad_alloc&)
      {
        // This runs on Kodi's read thread, which has no handler: an escaped bad_alloc ended the
        // process. End the stream instead (EOF, not -1, which Kodi retries at once).
        kodi::Log(ADDON_LOG_ERROR,
                  "pvr.dispatcharr-unofficial: out of memory reading a %lld-byte in-progress recording segment",
                  static_cast<long long>(segByteSize));
        return 0;
      }
      FixedBufferSink sink{fetchedBytes.data(), static_cast<unsigned int>(segByteSize), 0};
      curl_easy_setopt(curl, CURLOPT_URL, segUrl.c_str());
      curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.get());
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, FixedBufferWriteCallback);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
      ApplyStandardCurlOptions(curl, GetCurlShare());

      stateLock.unlock();
      CURLcode res = curl_easy_perform(curl);
      long httpCode = 0;
      curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
      stateLock.lock();
      if (!stillSameStream())
        return -1;

      // Uncached until now: this is the ONE unlogged blocking network call
      // in the whole read path -- a seek landing on a segment ordinary
      // playback hasn't reached yet pays this full synchronous
      // curl_easy_perform() with no visibility at all before this was
      // added, which the catch-up-loop and manifest-refresh logging next
      // to it could never explain by itself (this fires regardless of
      // whether position was ever >= totalBytes, so it's not gated on
      // "likelySeekProbe" the way those are).
      double fetchSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - segmentFetchStart).count();
      kodi::Log(ADDON_LOG_DEBUG,
                "pvr.dispatcharr-unofficial: ReadInProgressRecordingStream: segment body fetch (attempt=%d) "
                "byteSize=%lld took %.3fs, curlResult=%d httpCode=%ld url=%s",
                attempt, static_cast<long long>(segByteSize), fetchSec, static_cast<int>(res), httpCode,
                segUrl.c_str());

      // The order of the checks is dispatcharr::ClassifyInProgressSegmentResponse()'s (RecordingHttpUtil.h, tested).
      if (dispatcharr::IsWithheldKeyRefusal(sentKey, heldKey, httpCode))
      {
        stateLock.unlock();
        const bool recovered = RecoverWithheldApiKey(sentKey, heldKey, httpCode);
        stateLock.lock();
        if (!stillSameStream())
          return -1;
        if (recovered)
          continue;
      }
      InProgressSegmentOutcome outcome =
          ClassifyInProgressSegmentResponse(res == CURLE_OK, httpCode, /*apiKeyAlreadyRefreshed=*/attempt > 0);
      if (outcome == InProgressSegmentOutcome::kRefreshApiKeyAndRetry)
      {
        stateLock.unlock();
        const bool regenerated = RecoverFromRefusedApiKey(sentKey, heldKey);
        stateLock.lock();
        if (!stillSameStream())
          return -1;
        if (regenerated)
        {
          ++attempt;
          continue;
        }
        outcome = ClassifyInProgressSegmentResponse(res == CURLE_OK, httpCode, /*apiKeyAlreadyRefreshed=*/true);
      }
      if (outcome == InProgressSegmentOutcome::kFailPermanently && IsRefusalAwaitingApiKey(heldKey, httpCode))
        outcome = InProgressSegmentOutcome::kRetryTransient;

      if (outcome == InProgressSegmentOutcome::kRetryTransient)
      {
        if (res != CURLE_OK)
        {
          // Same "reused connection went stale" handling as ReadRecordingStreamImpl().
          curl_easy_cleanup(curl);
          st.curl = nullptr;
        }
        ++transientFailures;
        const auto waited =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - readStart);
        if (!m_abortRequests && ShouldKeepRetryingTransientRead(waited, kTransientReadBudget))
        {
          stateLock.unlock();
          std::this_thread::sleep_for(std::chrono::milliseconds(SegmentFetchRetryDelayMs(transientFailures)));
          stateLock.lock();
          if (!stillSameStream())
            return -1;
          continue;
        }
        return -1;
      }
      if (outcome == InProgressSegmentOutcome::kSegmentNotFound ||
          outcome == InProgressSegmentOutcome::kFailPermanently)
      {
        // A segment the playlist listed 404s when the recording it belongs
        // to is gone (deleted, or finished with its HLS directory removed --
        // e.g. a viewer paused past the point Dispatcharr's own viewer-wait
        // gave up on it). A refresh asks the server directly and answers
        // definitively when it is gone; anything it can't explain still
        // fails the read the way it always did. Deliberately not forced:
        // every refresh attempt arms the 500 ms throttle, so Kodi's
        // near-immediate retries of the failed read don't multiply into a
        // lookup and a playlist fetch per retry on top of the segment fetch.
        // The gone case needs no retry here: one refresh that sees both the
        // lookup and the playlist missing confirms it.
        if (outcome == InProgressSegmentOutcome::kSegmentNotFound)
        {
          // Keeps the short interval however far behind the tail this read is: the gone check has to come before
          // RecordPermanentReadFailure() below ends the stream (dispatcharr::ChooseInProgressRefreshInterval()).
          st.lastSegmentNotFoundTime = std::chrono::steady_clock::now();
          std::string refreshError;
          stateLock.unlock();
          RefreshInProgressRecordingManifest(st, /*force=*/false, refreshError);
          stateLock.lock();
          if (!stillSameStream())
            return -1;
          if (st.contentGone)
            return 0;
        }
        // A status that will not clear (a 403 or 500 on the segment, a 404 the refresh could not explain): -1
        // until the run has lasted long enough, then end the stream, see RecordPermanentReadFailure().
        if (RecordPermanentReadFailure(st.permanentReadFailures, std::chrono::steady_clock::now()))
        {
          kodi::Log(ADDON_LOG_ERROR,
                    "pvr.dispatcharr-unofficial: in-progress recording %d: segment reads keep failing (last HTTP "
                    "status %ld); ending the stream instead of letting the player retry it endlessly",
                    st.recordingId, httpCode);
          kodi::QueueNotification(QUEUE_ERROR, "", "This recording can't be read from Dispatcharr any more.");
          return 0;
        }
        return -1;
      }

      // Trims off the zero-padding above -- sink.written is the real byte
      // count actually written (at most segByteSize, per FixedBufferWriteCallback's
      // own capacity clamp), which can be smaller than the buffer's own
      // pre-sized capacity if the real body turned out shorter. Committed
      // to shared state only here, together, now that the fetch has
      // genuinely succeeded -- see this loop's own comment above on why
      // that atomicity matters.
      fetchedBytes.resize(sink.written);
      st.cachedSegmentBytes = std::move(fetchedBytes);
      st.cachedSegmentByteOffset = segByteOffset;
      // A real `.ts` GET refreshes the server's viewer key on its own --
      // see HlsViewerKeepAlive.h.
      st.nextHlsKeepAliveAt = NextHlsKeepAliveDueAt(std::chrono::steady_clock::now(), HlsKeepAliveOutcome::kRefreshed);
      break;
    }
    if (st.cachedSegmentByteOffset != segByteOffset)
      return -1; // both attempts failed
  }

  // A seek (or a close) during the fetch above, while the state lock was released: `offsetInSegment` is from the old
  // position, and advancing the new one by what is copied out would hand the demuxer the wrong bytes. The segment is
  // cached now, so Kodi's retry of the read costs nothing.
  if (!stillSameStream() || st.position != positionAtStart)
    return -1;
  const auto& cached = st.cachedSegmentBytes;
  unsigned int wantSize = 0;
  if (!ComputeSegmentReadSize(offsetInSegment, static_cast<int64_t>(cached.size()), size, wantSize))
    return 0; // segment turned out smaller than the probed byteSize -- nothing left to give

  std::memcpy(buffer, cached.data() + offsetInSegment, wantSize);
  st.position += static_cast<int64_t>(wantSize);
  ResetPermanentReadFailures(st.permanentReadFailures);
  return static_cast<int>(wantSize);
}

int64_t DispatcharrClient::SeekInProgressRecordingStreamImpl(InProgressRecordingStreamState& st, int64_t position,
                                                             int whence)
{
  {
    std::lock_guard<std::mutex> stateLock(st.stateMutex);
    if (!st.open)
      return -1;
    st.lastSeekTime = std::chrono::steady_clock::now();
  }

  if (whence == SEEK_END)
  {
    // Before the state lock is taken: the refresh is a network call.
    std::string refreshError;
    RefreshInProgressRecordingManifest(st, /*force=*/true, refreshError);
  }

  std::lock_guard<std::mutex> stateLock(st.stateMutex);
  if (!st.open)
    return -1;

  int64_t newPos = ResolveSeekPosition(position, whence, st.position, st.totalBytes);
  if (newPos < 0)
  {
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: SeekInProgressRecordingStream(position=%lld, whence=%d) from "
              "current=%lld -> computed newPos=%lld < 0, failing",
              static_cast<long long>(position), whence, static_cast<long long>(st.position),
              static_cast<long long>(newPos));
    return -1;
  }

  // Same live-backoff SeekLiveTimeshiftStream() already applies (via the
  // same shared dispatcharr::ComputeLiveEdgeTailTarget(), just with a
  // margin of 1 segment here instead of that path's 3), and for the
  // identical reason: clamping a forward seek to exactly totalBytes (the
  // tip) leaves zero read-ahead margin, so playback resumes, immediately
  // re-catches-up to the (still-)tail within moments of real playback,
  // and has to wait through another chunk of Dispatcharr's own DVR
  // ffmpeg's ~4s HLS segment cadence a second time right after what
  // looked like a completed seek -- exactly the "skip ahead to live took
  // ~10s" symptom this was added to investigate. Backing off by one
  // segment's worth of bytes means at least that much is already
  // available to play immediately, the same margin SeekLiveTimeshiftStream()
  // already keeps.
  // Only while genuinely still in progress -- once finished, nothing more
  // will ever be appended, so there's no future catch-up to hold read-ahead
  // margin against; clamping short here would just permanently cut off the
  // last segment's worth of an otherwise-complete recording (e.g. a
  // SEEK_END landing short of the true end). Real bug, not yet reproduced
  // live (found via code reading): this used to apply unconditionally.
  int64_t tailTarget = ComputeLiveEdgeTailTarget(st.segments, st.totalBytes, 1);
  // Never behind the reader's own position on a forward seek -- see
  // dispatcharr::ClampSeekToTail().
  bool clampedToTail = !st.finished && newPos > tailTarget;
  if (clampedToTail)
    newPos = ClampSeekToTail(newPos, st.position, tailTarget);

  kodi::Log(ADDON_LOG_DEBUG,
            "pvr.dispatcharr-unofficial: SeekInProgressRecordingStream(position=%lld, whence=%d) from "
            "current=%lld, totalBytes=%lld -> newPos=%lld%s",
            static_cast<long long>(position), whence, static_cast<long long>(st.position),
            static_cast<long long>(st.totalBytes), static_cast<long long>(newPos),
            clampedToTail ? " (clamped to tail)" : "");

  st.position = newPos;
  return newPos;
}

int64_t DispatcharrClient::GetInProgressRecordingStreamLengthImpl(InProgressRecordingStreamState& st)
{
  {
    std::lock_guard<std::mutex> stateLock(st.stateMutex);
    if (!st.open)
      return -1;
  }
  std::string refreshError;
  RefreshInProgressRecordingManifest(st, /*force=*/false, refreshError);
  std::lock_guard<std::mutex> stateLock(st.stateMutex);
  return st.totalBytes;
}

int64_t DispatcharrClient::GetInProgressRecordingStreamDurationMsImpl(InProgressRecordingStreamState& st)
{
  {
    std::lock_guard<std::mutex> stateLock(st.stateMutex);
    if (!st.open)
      return 0;
  }
  std::string refreshError;
  RefreshInProgressRecordingManifest(st, /*force=*/false, refreshError);
  std::lock_guard<std::mutex> stateLock(st.stateMutex);
  return st.totalDurationMs;
}

void DispatcharrClient::CloseInProgressRecordingStreamImpl(InProgressRecordingStreamState& st)
{
  // The curl mutex first: a segment read still in flight finishes before its handle and cached bytes go.
  std::lock_guard<std::mutex> curlLock(st.curlMutex);
  std::lock_guard<std::mutex> stateLock(st.stateMutex);
  if (st.curl)
    curl_easy_cleanup(static_cast<CURL*>(st.curl));
  st.curl = nullptr;
  st.open = false;
  st.segments.clear();
  st.cachedSegmentBytes.clear();
  st.cachedSegmentBytes.shrink_to_fit();
  st.cachedSegmentByteOffset = -1;
  // Only of use to another stream for half a second, and nothing else would free it once the last one has closed.
  std::lock_guard<std::mutex> snapshotsLock(m_inProgressManifestSnapshotsMutex);
  m_inProgressManifestSnapshots.erase(st.recordingId);
}

DispatcharrClient::InProgressRecordingStreamState::~InProgressRecordingStreamState()
{
  // Normally already freed by CloseInProgressRecordingStreamImpl(); this covers a failed open's private object.
  if (curl)
    curl_easy_cleanup(static_cast<CURL*>(curl));
}

bool DispatcharrClient::IsLiveTimeshiftStreamOpen() const
{
  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  return m_liveTimeshiftStream.open;
}

bool DispatcharrClient::OpenRecordingStream(int recordingId, int64_t& streamIdOut, std::string& error,
                                            bool notifyViewer)
{
  streamIdOut = 0;
  std::string url = BaseUrl() + kRecordingsPath + std::to_string(recordingId) + "/file/";

  // Up to two attempts: Dispatcharr keeps only one active API key
  // account-wide, so another client regenerating that account's key (a
  // second Kodi install, a script) can silently invalidate this addon's
  // stored one between restarts. On a 401, re-read the account's current
  // key (ObtainApiKey() -- adopts the existing key, generating only when
  // the account has none) and retry once before failing outright -- see
  // GetApiKey()'s comment for why the caller still needs to re-persist
  // the result.
  for (int attempt = 0; attempt < 2; ++attempt)
  {
    CurlEasyHandle curlHandle;
    if (!curlHandle)
    {
      error = "Failed to initialise libcurl";
      return false;
    }
    CURL* curl = curlHandle.get();

    const std::string heldKey = GetApiKey();
    const std::string sentKey = ApiKeyToSend(heldKey);
    CurlHeaderList headers(AppendApiKeyHeaderIfPresent(nullptr, sentKey));

    // A tiny ranged GET rather than a HEAD request: confirmed the "in
    // progress -> redirect to HLS" behaviour on this endpoint, and it's
    // safer to assume that only applies to the method a real player
    // actually uses (GET) rather than trust it also applies to HEAD.
    //
    // Bounded to a 1-byte FixedBufferSink, not an unbounded sink appending
    // to a std::string (fixed 2026-09-27, a 57th-pass
    // audit, fixing a real, confirmed gap found via a project-wide
    // review, not itself independently reproduced): "0-0" only asks for
    // 1 byte, but nothing here actually enforced that on the read side --
    // if the server (or a proxy in front of it) ignored the Range header
    // and answered with the full recording body instead of a 206 partial
    // response, this discarded write buffer would silently accumulate
    // however much of an entire real recording file (up to many GB)
    // arrives before ApplyStandardCurlOptions()'s own CURLOPT_TIMEOUT
    // (this addon's configured timeoutSeconds, 30s default) eventually
    // aborts the transfer -- reworded 2026-09-27, a 58th-pass audit,
    // fixing this comment's own "with no bound at all" overstatement,
    // found via a project-wide review: the transfer itself was never
    // literally unbounded (the existing timeout still applied), but a
    // fast connection can buffer a great deal of memory well within 30
    // seconds, so the practical risk this fixes is unchanged. Dispatcharr's
    // own RecordingViewSet.file() does honor Range (confirmed against its
    // real current upstream source), so this needs a misbehaving proxy
    // in front of it to trigger -- but the fix costs nothing: this code
    // never wanted more than 1 byte anyway.
    uint8_t discardBuffer[1];
    FixedBufferSink discardSink{discardBuffer, 1, 0};
    int64_t totalLength = -1;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl, CURLOPT_RANGE, "0-0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, FixedBufferWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &discardSink);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, RecordingHeaderCallback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &totalLength);
    // A ranged GET of one byte answers with a Content-Length of 1, and a redirect or
    // an in-progress recording's playlist with a few KB, so a response that DECLARES
    // more than this is a server or proxy that dropped the Range header and is about
    // to send the whole recording. This probe's sink does not set abortWhenFull, so without
    // this the open waited for all of it until the 30 s timeout and then failed with
    // "Timeout was reached" for a large recording (found by the 2026-10-04
    // hardening sweep). libcurl checks the limit once the headers are in, so the
    // status code and Content-Type below are already known.
    constexpr curl_off_t kProbeMaxDeclaredBytes = 4 * 1024 * 1024;
    curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, kProbeMaxDeclaredBytes);
    ApplyStandardCurlOptions(curl, GetCurlShare());

    CURLcode res = static_cast<CURLcode>(PerformWithSafeRedirects(
        curl, url,
        [&discardSink, &totalLength]()
        {
          discardSink.written = 0;
          totalLength = -1;
        },
        /*switchPostToGet=*/false));
    // A response cut short for being larger than the probe wants is a response all
    // the same: its status and headers are what this reads. The length stays
    // unknown (-1) because a dropped Range means no Content-Range either.
    const bool sizeLimitExceeded = res == CURLE_FILESIZE_EXCEEDED;
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    char* effectiveUrl = nullptr;
    curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &effectiveUrl);
    char* contentTypeRaw = nullptr;
    curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &contentTypeRaw);
    std::string resolvedUrl = effectiveUrl ? effectiveUrl : url;
    std::string contentType = contentTypeRaw ? contentTypeRaw : "";
    curlHandle.reset();

    // The order of the checks is dispatcharr::ClassifyRecordingOpenResponse()'s (RecordingHttpUtil.h, tested).
    if (RecoverWithheldApiKey(sentKey, heldKey, httpCode))
      continue;
    RecordingOpenOutcome outcome = ClassifyRecordingOpenResponse(
        res == CURLE_OK, sizeLimitExceeded, httpCode, /*apiKeyAlreadyRefreshed=*/attempt > 0, contentType, resolvedUrl);
    if (outcome == RecordingOpenOutcome::kRefreshApiKeyAndRetry)
    {
      if (RecoverFromRefusedApiKey(sentKey, heldKey))
        continue;
      outcome = ClassifyRecordingOpenResponse(res == CURLE_OK, sizeLimitExceeded, httpCode,
                                              /*apiKeyAlreadyRefreshed=*/true, contentType, resolvedUrl);
    }

    if (outcome == RecordingOpenOutcome::kTransferFailed)
    {
      error = std::string("HTTP request failed: ") + curl_easy_strerror(res);
      return false;
    }
    if (outcome == RecordingOpenOutcome::kHttpFailure)
    {
      error = "Dispatcharr returned HTTP " + std::to_string(httpCode) + " opening recording stream";
      const std::string userMessage = notifyViewer ? DescribeRecordingOpenFailure(httpCode) : std::string();
      if (!userMessage.empty())
        kodi::QueueNotification(QUEUE_ERROR, "", userMessage);
      return false;
    }
    if (outcome == RecordingOpenOutcome::kInProgressRecording)
    {
      error = "This recording is still in progress; playback of in-progress "
              "recordings isn't supported yet, only completed ones";
      return false;
    }

    // Built here and registered only now that the open succeeded; nothing else could have reached it before.
    auto stream = std::make_shared<RecordingStreamState>();
    stream->open = true;
    stream->url = resolvedUrl;
    stream->length = totalLength;
    stream->position = 0;
    streamIdOut = m_recordedStreams.Add(std::move(stream));
    return true;
  }
  error = "Dispatcharr returned HTTP 401 opening recording stream even after refreshing the API key";
  return false;
}

int DispatcharrClient::FailRecordingReadPermanently(RecordingStreamState& st, long httpCode)
{
  if (!RecordPermanentReadFailure(st.permanentReadFailures, std::chrono::steady_clock::now()))
    return -1;
  kodi::Log(ADDON_LOG_ERROR,
            "pvr.dispatcharr-unofficial: ReadRecordingStream: reads of this recording keep failing (last HTTP status "
            "%ld); ending the stream instead of letting the player retry it endlessly",
            httpCode);
  kodi::QueueNotification(QUEUE_ERROR, "", "This recording can't be read from Dispatcharr any more.");
  return 0;
}

int DispatcharrClient::ReadRecordingStreamImpl(RecordingStreamState& st, uint8_t* buffer, unsigned int size)
{
  if (!st.open || size == 0)
    return 0;
  if (st.length >= 0 && st.position >= st.length)
    return 0; // EOF

  // Through dispatcharr::ComputeReadRangeEnd() (StreamSeek.h), not an
  // inline `position + size - 1` -- see that function's own comment for
  // the real signed-overflow gap this closes.
  int64_t rangeEnd = 0;
  if (!ComputeReadRangeEnd(st.position, size, rangeEnd))
    return -1;
  std::string range = std::to_string(st.position) + "-" + std::to_string(rangeEnd);

  // Already found to be a server that ignores Range -- see ServerIgnoredRangeRequest().
  if (st.rangeIgnored)
    return 0;
  if (st.permanentReadFailures.ended)
    return 0;

  // See OpenRecordingStream(): the API key can be invalidated mid-playback
  // by another install regenerating it, so retry once after a self-heal.
  // `attempt` counts only the 401 key recovery below; a transient failure retries within the budget instead, inside
  // this one call (see dispatcharr::IsTransientReadFailure() for why).
  const auto readStart = std::chrono::steady_clock::now();
  int transientFailures = 0;
  for (int attempt = 0; attempt < 2;)
  {
    // Reuse one persistent handle across every read (see RecordingStreamState's
    // comment) instead of curl_easy_init()/cleanup() per call, so libcurl's
    // connection cache lets HTTP keep-alive apply across sequential reads.
    CURL* curl = static_cast<CURL*>(st.curl);
    if (!curl)
    {
      curl = curl_easy_init();
      if (!curl)
        return -1;
      st.curl = curl;
    }

    const std::string heldKey = GetApiKey();
    const std::string sentKey = ApiKeyToSend(heldKey);
    CurlHeaderList headers(AppendApiKeyHeaderIfPresent(nullptr, sentKey));

    FixedBufferSink sink{buffer, size, 0, /*truncated=*/false, /*abortWhenFull=*/true};
    int64_t serverReportedTotal = -1;
    curl_easy_setopt(curl, CURLOPT_URL, st.url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, FixedBufferWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, RecordingHeaderCallback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &serverReportedTotal);
    ApplyStandardCurlOptions(curl, GetCurlShare());

    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    // The buffer filled and the transfer was ended on purpose (see FixedBufferSink::abortWhenFull): not a failure.
    if (res == CURLE_WRITE_ERROR && sink.truncated)
      res = CURLE_OK;

    // The order of the checks is dispatcharr::ClassifyRecordingReadResponse()'s (RecordingHttpUtil.h, tested).
    if (RecoverWithheldApiKey(sentKey, heldKey, httpCode))
      continue;
    RecordingReadOutcome outcome = ClassifyRecordingReadResponse(
        res == CURLE_OK, httpCode, /*apiKeyAlreadyRefreshed=*/attempt > 0, st.position, st.length, serverReportedTotal);
    if (outcome == RecordingReadOutcome::kRefreshApiKeyAndRetry)
    {
      if (RecoverFromRefusedApiKey(sentKey, heldKey))
      {
        ++attempt;
        continue;
      }
      // No new key to be had: judged as it would have been had the key already been refreshed.
      outcome = ClassifyRecordingReadResponse(res == CURLE_OK, httpCode, /*apiKeyAlreadyRefreshed=*/true, st.position,
                                              st.length, serverReportedTotal);
    }
    if (outcome == RecordingReadOutcome::kFailPermanently && IsRefusalAwaitingApiKey(heldKey, httpCode))
      outcome = RecordingReadOutcome::kRetryTransient;

    switch (outcome)
    {
    case RecordingReadOutcome::kRefreshApiKeyAndRetry: // not reachable: the call above passed `true`
    case RecordingReadOutcome::kFailPermanently:
      return FailRecordingReadPermanently(st, httpCode);
    case RecordingReadOutcome::kRetryTransient:
    {
      if (res != CURLE_OK)
      {
        // A transport-level failure, as opposed to a bad HTTP status, might
        // mean the reused connection went stale/dead -- e.g. the server or an
        // intervening proxy silently closed a keep-alive connection during a
        // long pause. Drop the handle so the next read opens a fresh
        // connection instead of retrying the same broken one indefinitely.
        curl_easy_cleanup(curl);
        st.curl = nullptr;
      }
      ++transientFailures;
      const auto waited =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - readStart);
      if (!m_abortRequests && ShouldKeepRetryingTransientRead(waited, kTransientReadBudget))
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(SegmentFetchRetryDelayMs(transientFailures)));
        continue;
      }
      return -1;
    }
    case RecordingReadOutcome::kRangeIgnored:
      // A plain 200 at a non-zero offset means the server ignored the Range header and sent
      // the file from its first byte: keeping those bytes would splice the wrong data into
      // playback. End the stream instead, once, with a message -- skipping to the offset
      // would mean downloading everything before it on every read.
      kodi::Log(ADDON_LOG_ERROR,
                "pvr.dispatcharr-unofficial: ReadRecordingStream: the server answered a ranged read at byte %lld "
                "with a plain 200 (it ignored the Range header -- a proxy in front of Dispatcharr that drops it?); "
                "stopping this recording rather than play the wrong bytes",
                static_cast<long long>(st.position));
      kodi::QueueNotification(QUEUE_ERROR, "",
                              "This recording can't be played: the server (or a proxy in front of it) doesn't "
                              "support partial downloads.");
      st.rangeIgnored = true;
      return 0;
    case RecordingReadOutcome::kFileChanged:
      // See dispatcharr::HasRecordingFileChanged() (RecordingHttpUtil.h): a real, confirmed risk (Dispatcharr's own
      // comskip "cut" mode can replace this exact file with a shorter one while a client is already reading it) this
      // addon's own analogous live-timeshift read path already guards against the same way. Fail loudly rather than
      // silently keep reading the new file's bytes at this stream's own now-stale offsets.
      kodi::Log(ADDON_LOG_ERROR,
                "pvr.dispatcharr-unofficial: ReadRecordingStream: recording's own file size "
                "(%lld, from Content-Range) disagrees with the length cached when the stream "
                "was opened (%lld) -- the file was likely replaced under this stream (e.g. "
                "comskip post-processing); giving up on this read rather than risk silent "
                "corruption",
                static_cast<long long>(serverReportedTotal), static_cast<long long>(st.length));
      return FailRecordingReadPermanently(st, httpCode);
    case RecordingReadOutcome::kOk:
      break;
    }

    st.position += static_cast<int64_t>(sink.written);
    ResetPermanentReadFailures(st.permanentReadFailures);
    return static_cast<int>(sink.written);
  }
  return -1;
}

int64_t DispatcharrClient::SeekRecordingStreamImpl(RecordingStreamState& st, int64_t position, int whence)
{
  if (!st.open)
    return -1;

  int64_t newPos = ResolveSeekPosition(position, whence, st.position, st.length);
  if (newPos < 0)
    return -1;

  st.position = newPos;
  return newPos;
}

void DispatcharrClient::CloseRecordingStreamImpl(RecordingStreamState& st)
{
  std::lock_guard<std::mutex> ioLock(st.ioMutex);
  if (st.curl)
    curl_easy_cleanup(static_cast<CURL*>(st.curl));
  st.curl = nullptr;
  st.open = false;
}

DispatcharrClient::RecordingStreamState::~RecordingStreamState()
{
  // Already freed by CloseRecordingStreamImpl() on every path that drops a stream today (CloseRecordedStream() and the
  // client's destructor; a failed open never registers one, and a read after Close finds `open` false); this is only
  // a backstop for a stream dropped without one.
  if (curl)
    curl_easy_cleanup(static_cast<CURL*>(curl));
}

int DispatcharrClient::ReadRecordedStream(int64_t streamId, uint8_t* buffer, unsigned int size)
{
  const std::shared_ptr<RecordedStreamBase> stream = m_recordedStreams.Find(streamId);
  if (!stream)
    return 0;
  if (stream->kind == RecordedStreamBase::Kind::kInProgress)
    return ReadInProgressRecordingStreamImpl(static_cast<InProgressRecordingStreamState&>(*stream), buffer, size);
  auto& st = static_cast<RecordingStreamState&>(*stream);
  std::lock_guard<std::mutex> ioLock(st.ioMutex);
  return ReadRecordingStreamImpl(st, buffer, size);
}

int64_t DispatcharrClient::SeekRecordedStream(int64_t streamId, int64_t position, int whence)
{
  const std::shared_ptr<RecordedStreamBase> stream = m_recordedStreams.Find(streamId);
  if (!stream)
    return -1;
  if (stream->kind == RecordedStreamBase::Kind::kInProgress)
    return SeekInProgressRecordingStreamImpl(static_cast<InProgressRecordingStreamState&>(*stream), position, whence);
  auto& st = static_cast<RecordingStreamState&>(*stream);
  std::lock_guard<std::mutex> ioLock(st.ioMutex);
  return SeekRecordingStreamImpl(st, position, whence);
}

int64_t DispatcharrClient::GetRecordedStreamLength(int64_t streamId)
{
  const std::shared_ptr<RecordedStreamBase> stream = m_recordedStreams.Find(streamId);
  if (!stream)
    return -1;
  if (stream->kind == RecordedStreamBase::Kind::kInProgress)
    return GetInProgressRecordingStreamLengthImpl(static_cast<InProgressRecordingStreamState&>(*stream));
  // Fixed when the stream was opened and never written again, so no ioMutex: a read in flight must not hold this up.
  return static_cast<RecordingStreamState&>(*stream).length;
}

void DispatcharrClient::CloseRecordedStream(int64_t streamId)
{
  // Out of the registry first, so no new call can find it; a call already running on it holds its own reference and
  // finishes before the Impl below frees the handle (it takes the same lock the call holds).
  const std::shared_ptr<RecordedStreamBase> stream = m_recordedStreams.Remove(streamId);
  if (!stream)
    return;
  if (stream->kind == RecordedStreamBase::Kind::kInProgress)
    CloseInProgressRecordingStreamImpl(static_cast<InProgressRecordingStreamState&>(*stream));
  else
    CloseRecordingStreamImpl(static_cast<RecordingStreamState&>(*stream));
}

DispatcharrClient::RecordedStreamLookup DispatcharrClient::GetRecordedStreamTimes(int64_t streamId,
                                                                                  RecordedStreamTimes& out)
{
  const std::shared_ptr<RecordedStreamBase> stream = m_recordedStreams.Find(streamId);
  if (!stream)
    return RecordedStreamLookup::kUnknownStream;
  if (stream->kind != RecordedStreamBase::Kind::kInProgress)
    return RecordedStreamLookup::kNoTimes;
  auto& st = static_cast<InProgressRecordingStreamState&>(*stream);
  out.durationMs = GetInProgressRecordingStreamDurationMsImpl(st);
  return RecordedStreamLookup::kOk;
}

bool DispatcharrClient::IsRecordedStreamRealTime(int64_t streamId, bool& realTimeOut) const
{
  const std::shared_ptr<RecordedStreamBase> stream = m_recordedStreams.Find(streamId);
  if (!stream)
    return false;
  realTimeOut = stream->kind == RecordedStreamBase::Kind::kInProgress;
  return true;
}

size_t DispatcharrClient::OpenRecordedStreamCount() const
{
  return m_recordedStreams.size();
}

bool DispatcharrClient::RefreshLiveManifest(bool force, std::string& error, bool* fatalOut, bool coldStart,
                                            bool* pluginAnsweredNotReadyOut, long* httpStatusOut)
{
  if (fatalOut)
    *fatalOut = false;
  if (pluginAnsweredNotReadyOut)
    *pluginAnsweredNotReadyOut = false;
  if (httpStatusOut)
    *httpStatusOut = -1;

  // One refresh at a time (see m_liveRefreshMutex). Two overlapping refreshes both merged the same new
  // segments, splicing a repeated chunk into the byte stream -- reproduced live with a second thread forcing
  // refreshes. A throttled call that finds one already running has nothing to add and returns at once; a forced
  // one (a reader waiting at the tail) waits its turn and fetches again.
  std::unique_lock<std::mutex> refreshLock(m_liveRefreshMutex, std::defer_lock);
  if (force)
    refreshLock.lock();
  else if (!refreshLock.try_lock())
    return true;

  uint64_t session = 0;
  std::string channelUuid, viewerId, accessToken, routeUrl, routeLogUrl, routeBaseUrl, routeIfNoneMatch;
  auto now = std::chrono::steady_clock::now();
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    if (!m_liveTimeshiftStream.open)
    {
      error = "no live timeshift stream is open";
      return false;
    }

    // Throttle: ReadLiveTimeshiftStream()'s catch-up-to-the-tail loop (and a tight demux-read loop calling
    // GetLiveTimeshiftStreamLength() between reads) can end up calling this far more often than the buffer
    // could possibly have grown -- segment_seconds is typically several real seconds, so refetching more than
    // a couple of times a second just adds load without finding anything new. The check itself lives in
    // dispatcharr::ShouldThrottleRefresh() (Staleness.h, shared with RefreshInProgressRecordingManifest()).
    if (ShouldThrottleRefresh(force, m_liveTimeshiftStream.lastManifestFetch, now, kMinRefreshInterval))
      return true;
    // Stamped on the attempt, not on success: a failed fetch (a 429, a timeout) used to leave it untouched, so every
    // GetStreamTimes() poll went to the server while it was failing -- measured live at three times the healthy rate
    // against a proxy answering 429 (docs/CLOSED_ITEMS.md, "A failed live-manifest refresh skips the 500 ms
    // throttle"). A reader waiting at the tail still forces its refreshes through.
    m_liveTimeshiftStream.lastManifestFetch = now;

    session = m_liveSession;
    channelUuid = m_liveTimeshiftStream.channelUuid;
    viewerId = m_liveTimeshiftStream.viewerId;
    accessToken = m_liveTimeshiftStream.accessToken;
    if (ShouldTryManifestRoute(!m_liveTimeshiftStream.manifestRouteName.empty() &&
                                   !m_liveTimeshiftStream.segmentBaseUrl.empty(),
                               m_liveTimeshiftStream.manifestRouteRetryAt, now))
    {
      routeUrl = BuildTimeshiftSegmentUrl(m_liveTimeshiftStream.segmentBaseUrl, m_liveTimeshiftStream.manifestRouteName,
                                          accessToken, viewerId, false);
      routeLogUrl = BuildTimeshiftSegmentUrl(m_liveTimeshiftStream.segmentBaseUrl,
                                             m_liveTimeshiftStream.manifestRouteName, accessToken, viewerId, true);
      routeBaseUrl = m_liveTimeshiftStream.segmentBaseUrl;
      routeIfNoneMatch = m_liveTimeshiftStream.lastAppliedRouteEtag;
    }
  }

  json response;
  // The manifest route first, when start_buffer's answer or a manifest has named one: the same answer, from the file
  // server, without a plugin action (TimeshiftFileServerKeepAlive.h, kManifestRouteRetryDelay, for why).
  std::string routeBody, routeEtag;
  bool routeNotModified = false;
  const bool routeAnswered = !routeUrl.empty() && FetchLiveManifestRoute(routeUrl, routeLogUrl, routeIfNoneMatch,
                                                                         routeBody, routeEtag, routeNotModified);
  bool routeUnchanged = false;
  if (routeAnswered)
  {
    // The plugin answers byte for byte the same until its playlist changes, so with 2 s segments about five polls in
    // six bring nothing new, and parsing and scanning a full default buffer's answer cost 3.6 ms each, under the state
    // lock for the scans (docs/CLOSED_ITEMS.md, "The addon re-parses an unchanged live manifest on every poll").
    // Applying the same answer again changes nothing (IsUnchangedManifestRouteAnswer(), LiveManifestParser.h, for
    // why), so it is not parsed. The compare is under the lock because the last applied answer lives in the state.
    // A 304 (timeshift_buffer 0.8.21) says the same without the body: it answers the ETag of the last applied answer,
    // read above under m_liveRefreshMutex, which no other refresh can have replaced since.
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    routeUnchanged =
        m_liveTimeshiftStream.open && m_liveSession == session &&
        (routeNotModified || IsUnchangedManifestRouteAnswer(routeBody, m_liveTimeshiftStream.lastAppliedRouteBody));
    if (routeUnchanged)
      ++m_liveTimeshiftStream.unchangedManifestPolls;
  }
  if (routeNotModified && !routeUnchanged)
  {
    error = "the live timeshift stream was closed while its manifest was being fetched";
    return false;
  }
  const bool fromRoute = routeUnchanged || (routeAnswered && WrapManifestRouteAnswer(true, 200, routeBody, response));
  if (routeAnswered && !fromRoute)
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: FetchLiveManifestRoute: %s -> a 200 that is not the plugin's answer, "
              "asking the get_live_manifest action instead",
              routeLogUrl.c_str());
  if (!routeUrl.empty())
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    if (m_liveTimeshiftStream.open && m_liveSession == session)
    {
      const auto done = std::chrono::steady_clock::now();
      if (fromRoute)
      {
        // The poll refreshed the buffer and this viewer on the file server, which is what a keep-alive is for.
        m_liveTimeshiftStream.nextKeepAliveAt = NextTimeshiftKeepAliveDueAt(done, /*answered=*/true);
        m_liveTimeshiftStream.lastKeepAliveAnsweredAt = done;
        // And it shows the file server answers at this address, which the open's own probe would ask again.
        m_liveTimeshiftStream.routeAnsweredBaseUrl = routeBaseUrl;
      }
      else
      {
        m_liveTimeshiftStream.manifestRouteRetryAt = done + kManifestRouteRetryDelay;
        // The open probes again, then: the file server's last word is now a failure, whatever answered earlier (a
        // cold start's "not ready", say).
        m_liveTimeshiftStream.routeAnsweredBaseUrl.clear();
      }
    }
  }
  if (fromRoute && httpStatusOut)
    *httpStatusOut = 200;
  if (routeUnchanged)
    return true;
  if (!fromRoute &&
      !RequestLiveManifestAction(channelUuid, viewerId, accessToken, coldStart, response, error, httpStatusOut))
    return false;

  json result;
  if (!UnwrapPluginRunResult(std::move(response), "timeshift_buffer", result, error))
  {
    // result is still populated (empty json() if the outer envelope itself
    // failed) -- FieldOr() on that safely yields false either way, matching
    // this function's own pre-set default.
    const bool fatal = FieldOr(result, "fatal", false);
    if (fatalOut)
      *fatalOut = fatal;
    // An inner {"status": "error"} without `fatal` is the plugin itself saying the playlist is not there yet, which
    // it only does while ffmpeg is alive; an envelope failure leaves `result` empty and is not that.
    if (pluginAnsweredNotReadyOut)
      *pluginAnsweredNotReadyOut = !fatal && FieldOr<std::string>(result, "status", "") == "error";
    return false;
  }

  int httpPort = FieldOr(result, "http_port", 0);
  std::string routePrefix = FieldOr<std::string>(result, "segment_route_prefix", "");
  if (httpPort <= 0 || routePrefix.empty() || !result.contains("segments") || !result["segments"].is_array())
  {
    error = "timeshift_buffer plugin manifest response was missing required fields";
    return false;
  }
  if (!IsValidTimeshiftPort(httpPort) || !IsValidTimeshiftRoute(routePrefix))
  {
    error = "timeshift_buffer plugin manifest response had an invalid http_port/segment_route_prefix";
    return false;
  }
  // Named by timeshift_buffer 0.8.19 and later; an older plugin's manifest leaves the action in use.
  std::string routeName = FieldOr<std::string>(result, "manifest_route_name", "");
  if (!IsValidManifestRouteName(routeName))
    routeName.clear();
  // The URL assembly itself lives in dispatcharr::BuildTimeshiftSegmentBaseUrl() (PluginUrlUtil.h) so it's
  // unit-testable standalone.
  std::string newSegmentBaseUrl = BuildTimeshiftSegmentBaseUrl(m_config.host, httpPort, routePrefix);

  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  if (!m_liveTimeshiftStream.open || m_liveSession != session)
  {
    error = "the live timeshift stream was closed while its manifest was being fetched";
    return false;
  }
  m_liveTimeshiftStream.segmentBaseUrl = std::move(newSegmentBaseUrl);
  m_liveTimeshiftStream.fileServerPort = httpPort;
  m_liveTimeshiftStream.manifestRouteName = std::move(routeName);

  // Segments come back ordered by sequence; only ones newer than what we already know get appended, each
  // extending OUR cumulative address space (not reusing the response's own relative offsets -- see this method's
  // header comment for why), and what the plugin's rolling buffer has let go of is dropped (see
  // dispatcharr::FirstAvailableLiveSegmentIndex(); the oldest available sequence only ever moves forward). The merge
  // itself is dispatcharr::MergeLiveManifestSegments() (LiveManifestParser.h). Under the state lock like every other
  // access to the list, so what counts as "already known" cannot change in between; nothing keeps an index or pointer
  // into it across an unlock (the read path copies a segment's fields out before it releases the lock).
  MergeLiveManifestSegments(result["segments"], m_liveTimeshiftStream.segments, m_liveTimeshiftStream.totalBytes,
                            m_liveTimeshiftStream.totalDurationMs, m_liveTimeshiftStream.oldestAvailableSequence);

  if (FieldOr(result, "ended", false))
    m_liveTimeshiftStream.ended = true;
  // Kept only once applied, so an answer that failed above (an error, a missing field) is parsed every time it comes.
  // An answer from the action is not the route's body, so the next route answer is parsed whatever it holds.
  if (fromRoute)
  {
    m_liveTimeshiftStream.lastAppliedRouteBody = std::move(routeBody);
    m_liveTimeshiftStream.lastAppliedRouteEtag = std::move(routeEtag);
  }
  else
  {
    m_liveTimeshiftStream.lastAppliedRouteBody.clear();
    m_liveTimeshiftStream.lastAppliedRouteEtag.clear();
  }
  return true;
}

bool DispatcharrClient::RequestLiveManifestAction(const std::string& channelUuid, const std::string& viewerId,
                                                  const std::string& accessToken, bool coldStart, json& responseOut,
                                                  std::string& error, long* httpStatusOut)
{
  const long requestTimeoutMs = coldStart ? 0 : ShortRequestTimeoutMs();
  if (!EnsureAuthenticated(error, requestTimeoutMs, httpStatusOut))
    return false;

  // viewer_id: of the plugin's actions, this is the only one a paused client still sends -- SendTimeshiftHeartbeat()
  // only ever fires from the read path, which a pause stops calling entirely, but PollLiveManifest() keeps running
  // from LengthLiveStream() and GetStreamTimes() (via GetLiveTimeshiftStreamLength()/GetLiveTimeshiftStreamTimes())
  // throughout. From plugin 0.8.19 that poll normally goes to the file server's manifest route instead, with this
  // action as the fallback, and the HEAD keep-alive reaches the file server too (MaybeSendLiveTimeshiftKeepAlive()).
  // Without the viewer_id a paused viewer's own per-viewer heartbeat went stale and got pruned by the plugin's reaper
  // (confirmed live, docs/OPEN_ITEMS.md). The manifest route carries the same two values in its query.
  json params = {{"channel_uuid", channelUuid}, {"viewer_id", viewerId}};
  // Sent so the plugin can positively detect that this buffer was replaced by a different viewer's start_buffer
  // after this one's own ffmpeg died (docs/OPEN_ITEMS.md): it answers fatal: true on a mismatch instead of
  // silently serving the new buffer's unrelated segments, whose sequence numbers this function's own
  // merge-by-sequence logic would otherwise just filter out as "not new" while every segment read 403s against
  // the stale token.
  if (!accessToken.empty())
    params["access_token"] = accessToken;
  json body = PluginActionBody("get_live_manifest", std::move(params));
  return RequestPluginRun(kTimeshiftPluginRunPath, body, responseOut, error, httpStatusOut, requestTimeoutMs);
}

bool DispatcharrClient::FetchLiveManifestRoute(const std::string& url, const std::string& logUrl,
                                               const std::string& ifNoneMatch, std::string& bodyOut,
                                               std::string& etagOut, bool& notModifiedOut)
{
  notModifiedOut = false;
  CurlEasyHandle curlHandle;
  CURL* curl = curlHandle.get();
  if (!curl)
    return false;
  std::string body, etag;
  BoundedStringSink sink{&body, kMaxJsonResponseBytes};
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, BoundedWriteCallback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, EtagHeaderCallback);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &etag);
  ApplyStandardCurlOptions(curl, GetCurlShare());
  // Only an ETag EtagHeaderCallback() kept (IsUsableEntityTag()) is ever stored, so this header cannot carry a line
  // break into the request.
  CurlHeaderList headers;
  if (!ifNoneMatch.empty())
  {
    headers.Append(("If-None-Match: " + ifNoneMatch).c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.get());
  }
  // Its own bound, no longer than the short one (kManifestRouteTimeout): the action after a failed attempt gets its
  // full bound on top.
  const long timeoutMs = std::min<long>(
      ShortRequestTimeoutMs(),
      static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(kManifestRouteTimeout).count()));
  curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeoutMs);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, timeoutMs);
  const CURLcode res = curl_easy_perform(curl);
  long httpCode = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
  switch (ClassifyManifestRouteResponse(res == CURLE_OK, httpCode, ifNoneMatch, etag))
  {
  case ManifestRouteOutcome::Answered:
    bodyOut = std::move(body);
    etagOut = std::move(etag);
    return true;
  case ManifestRouteOutcome::NotModified:
    notModifiedOut = true;
    return true;
  case ManifestRouteOutcome::Failed:
    break;
  }
  kodi::Log(ADDON_LOG_DEBUG,
            "pvr.dispatcharr-unofficial: FetchLiveManifestRoute: %s -> curlResult=%d httpCode=%ld, asking the "
            "get_live_manifest action instead",
            logUrl.c_str(), static_cast<int>(res), httpCode);
  return false;
}

void DispatcharrClient::ResetLiveTimeshiftState()
{
  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  m_liveTimeshiftStream = LiveTimeshiftStreamState();
  ++m_liveSession;
}

void DispatcharrClient::AbandonLiveTimeshiftOpen(const std::string& channelUuid, const std::string& viewerId)
{
  std::string stopError;
  StopTimeshiftBuffer(channelUuid, viewerId, LiveTimeshiftAccessToken(), stopError);
  ResetLiveTimeshiftState();
}

bool DispatcharrClient::OpenLiveTimeshiftStream(const std::string& channelUuid, std::string& error)
{
  // A defensive gap found via a project-wide review: if Open() were ever
  // called again while a stream was already open (no live reproduction;
  // Kodi's own calling convention is assumed, not verified, to always
  // Close() first), the previous m_liveTimeshiftStream.curl handle would
  // leak (only ever cleaned up in CloseLiveTimeshiftStream(), never here)
  // and the previous viewer_id would never be deregistered server-side
  // (self-healing via the plugin's own idle-timeout reaper eventually,
  // but not immediately). Unconditional -- CloseLiveTimeshiftStream()'s own
  // body already no-ops cheaply when nothing was open (skips
  // StopTimeshiftBuffer(), and curl_easy_cleanup()/the state reset are both
  // harmless against an already-default state). Recorded streams are the
  // opposite: Kodi 22 may keep several open, so their opens close nothing.
  CloseLiveTimeshiftStream();

  // This addon's own local bookkeeping always starts fresh on Open() --
  // the merge-by-sequence-number logic in RefreshLiveManifest() below
  // repopulates it from whatever the plugin's buffer currently holds,
  // which is the *server-side* buffer's history, not this addon's own.
  // (See the trim step further down: repopulating from everything the
  // buffer currently holds is an intermediate state, not the final local
  // address space this method leaves in place.)
  ResetLiveTimeshiftState();

  // Deliberately does NOT stop a buffer already running for this channel
  // before starting/reattaching -- see docs/TIMESHIFT.md's "Concurrent
  // viewers" section for the real, live-confirmed bug this used to cause:
  // a second viewer's Open() killed the first viewer's still-playing
  // buffer outright, and (via CloseLiveTimeshiftStream()'s own former
  // symmetric stop-on-close) the first viewer's eventual Close() then
  // killed the second viewer's fresh replacement too -- a cascading
  // failure that left *both* viewers broken, not just the first.
  //
  // This addon previously stopped-then-restarted the buffer on every
  // Open() specifically to fix a *different*, also real bug: seeking
  // after a Stop/reopen of the same channel used to silently fall back to
  // byte 0 instead of the requested target (see docs/TIMESHIFT.md's
  // "Fixed: seeking after a Stop/reopen didn't land on target"). Simply
  // no longer stopping the buffer here was **tried and confirmed live to
  // reintroduce that exact regression**: reattaching to a buffer that had
  // kept running (never restarted) since an earlier session, then seeking,
  // reproduced the identical failure signature (`CDVDDemuxFFmpeg::SeekTime`
  // landing on a garbage time near the MPEG-TS 33-bit PTS wraparound point)
  // from a plain -20s relative seek. Kodi's own demuxer genuinely can't
  // reliably seek backward into buffer content *this* demuxer instance
  // hasn't itself read forward through this session -- true regardless of
  // whether that content is part of one continuous, never-restarted
  // encoder run, which rules out "just don't restart the buffer" as a
  // complete fix on its own. The trim step below (discarding everything
  // except a small trailing window before this method returns) is what
  // actually restores correct seeking while still not touching the
  // server-side buffer -- see its own comment for the full reasoning and
  // what this means for the "join a running buffer and rewind into its
  // pre-join history" feature this was investigated alongside (not
  // achievable, confirmed by the same test).
  //
  // Buffer cleanup when a viewer stops watching is now the plugin's own
  // job via viewer reference counting, not something Open()/Close() force
  // by unconditionally stopping the buffer (see LiveTimeshiftStreamState::
  // viewerId's own comment and StopTimeshiftBuffer()'s for the mechanism).
  // A fresh viewer_id here registers this Open() as one of the buffer's
  // viewers; CloseLiveTimeshiftStream() deregisters it, and the plugin
  // only actually stops the buffer once no registered viewers remain --
  // safe with any number of concurrent viewers, and fast (no need to wait
  // out the plugin's own heartbeat idle-timeout, which stays only as a
  // backstop for a viewer that disappears without cleanly closing, e.g. a
  // crash). See docs/TIMESHIFT.md's "Concurrent viewers" section: an
  // earlier version of this fix relied on that idle-timeout alone for all
  // cleanup, which turned out to be a real problem of its own -- a
  // provider's own concurrent-stream limit stayed exhausted by an
  // orphaned buffer for up to that timeout's duration after its only real
  // viewer stopped, blocking a *different* channel from opening at all in
  // the meantime.
  const std::string viewerId = GenerateViewerId();
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    m_liveTimeshiftStream.viewerId = viewerId;
  }

  // Retries briefly on the plugin's own "retryable" signal (a buffer
  // mid-teardown or a racing start/attach, see StartTimeshiftBuffer()'s own
  // comment) instead of failing outright on the first attempt -- a real
  // gap found via a project-wide review: this window is normally brief
  // (bounded by the plugin's own _stop_ffmpeg()'s ~2s SIGTERM deadline
  // plus, before plugin 0.8.23, file removal), so a caller opening the same channel inside it
  // deserves a real chance to land just after teardown finishes, not an
  // immediate hard failure.
  // 20 x 500 ms: the plugin's teardown (SIGTERM grace, then before plugin 0.8.23, and still in its reaper, removing a
  // large buffer on slow storage) can outlast
  // the 3 s this used to wait, and a Close whose stop_buffer was cut off at ShortRequestTimeoutMs() leaves the buffer
  // mid-teardown for the quick same-channel reopen (fifteenth hardening sweep).
  constexpr int kStartBufferRetryableMaxAttempts = 20;
  constexpr int kStartBufferRetrySleepMs = 500;
  bool started = false;
  bool lastAttemptRetryable = false;
  for (int attempt = 0; attempt < kStartBufferRetryableMaxAttempts; ++attempt)
  {
    bool retryable = false;
    if (StartTimeshiftBuffer(channelUuid, error, &retryable))
    {
      started = true;
      break;
    }
    lastAttemptRetryable = retryable;
    if (!retryable)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(kStartBufferRetrySleepMs));
  }
  if (!started)
  {
    // Same reasoning as the `!manifestReady` cleanup further down: a
    // StartTimeshiftBuffer() call can fail here in a way that isn't
    // actually clean server-side -- a lost/timed-out response after the
    // plugin's own start_buffer already registered this viewer (see
    // CallTimeshiftPluginAction()'s own http_port/playlist_route
    // validation), or a non-retryable logical failure on a *reattach*
    // that still ran plugin-side. Without this, the viewer this method
    // registered via m_liveTimeshiftStream.viewerId above stays
    // registered server-side, and the buffer (and the provider slot it
    // holds) keeps running until the plugin's own idle-timeout reaper
    // eventually notices -- a real gap found via a project-wide review,
    // not itself independently reproduced. Harmless in the ordinary case
    // (nothing was ever actually registered): the plugin's own
    // stop_buffer just replies "no buffer was running".
    //
    // Skipped when the loop above ran out of attempts while every single
    // one came back "retryable" (`lastAttemptRetryable` still true here)
    // -- a real, confirmed gap found via a project-wide review, not
    // itself independently reproduced. That signal fires BEFORE any
    // registration attempt in the plugin's own start_buffer (see
    // StartTimeshiftBuffer()'s own comment: it means a buffer for this
    // channel is already mid-teardown elsewhere), so exhausting every
    // retry while it kept firing means, for certain, this viewer was
    // never registered anywhere -- nothing to clean up. Calling
    // stop_buffer anyway in that specific case risked tearing down a
    // *different*, unrelated buffer instance that a third caller had
    // legitimately restarted for this same channel in the meantime
    // (a buffer already reported mid-teardown is exactly the same
    // stale-teardown race already logged in docs/OPEN_ITEMS.md, just
    // reached via this path instead). Every other failure reason -- an
    // explicit non-retryable plugin refusal, or an ambiguous
    // transport-level failure where the response was simply lost --
    // still cleans up, since either could genuinely have left a
    // registration behind server-side.
    if (!lastAttemptRetryable)
      AbandonLiveTimeshiftOpen(channelUuid, viewerId);
    else
      ResetLiveTimeshiftState();
    return false;
  }

  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    m_liveTimeshiftStream.open = true;
    m_liveTimeshiftStream.channelUuid = channelUuid;
    // The open's own reads reach the file server at once; nothing is owed before an interval has passed.
    m_liveTimeshiftStream.nextKeepAliveAt =
        NextTimeshiftKeepAliveDueAt(std::chrono::steady_clock::now(), /*answered=*/true);
  }

  // Cold-start grace period: RefreshLiveManifest() can legitimately fail
  // here with "live playlist not found" for several real seconds after
  // StartTimeshiftBuffer() returns -- ffmpeg needs to connect to
  // Dispatcharr's live proxy and produce a full first segment
  // (segment_seconds, 2s by default) before there's anything to report.
  // Only a genuinely first-ever start of a channel's buffer (no earlier
  // viewer already has one running) hits this at all now that Open() no
  // longer force-restarts an existing buffer -- reattaching to one already
  // producing segments succeeds on this loop's very first attempt, same as
  // before this addon ever force-restarted anything. Kept from an earlier
  // version of this addon that *did* force-restart on every Open() (where
  // every single reopen paid this cold-start cost, and a failed attempt's
  // own since-removed restart-on-retry made a slow cold start actively
  // worse by repeatedly killing the previous attempt moments before it
  // would have finished) -- retry for a real cold start's worth of time
  // instead of failing on the first check.
  // fatal (as opposed to a plain retry-worthy failure) means the plugin
  // has confirmed ffmpeg already exited and this buffer will never
  // produce a segment on its own -- most commonly an upstream provider's
  // own concurrent-stream limit refusing the connection, confirmed live
  // via a genuine, dedicated test against the provider's own concurrent-stream cap. Breaking
  // out immediately here, instead of burning the full retry budget below
  // (~15s) against something that can't recover, is what actually fixes
  // the slow, unclear failure that test surfaced: without this, a
  // brand-new channel open that happens to be genuinely at the provider's
  // limit (not a race with something about to free up, which
  // CloseLiveTimeshiftStream()'s own synchronous stop already handles --
  // this is the "nothing is closing, the limit is just standing" case)
  // still took the full ~15s to fail instead of a couple hundred
  // milliseconds, with no indication in the error of why.
  constexpr int kColdStartMaxAttempts = 30;
  // 30 s in all, for a channel whose plugin keeps answering "not ready" (see ColdStartTryLimit()). timeshift_buffer's
  // _MAX_SEGMENT_SECONDS (20) is sized to close the first segment inside it: shorten this and lower that too.
  constexpr int kColdStartExtendedAttempts = 60;
  bool manifestReady = false;
  const auto coldStartBegan = std::chrono::steady_clock::now();
  const std::chrono::milliseconds coldStartBudget{
      ColdStartWallClockBudgetMs(kColdStartMaxAttempts, kColdStartSleepMs, m_config.timeoutSeconds)};
  const std::chrono::milliseconds coldStartExtendedBudget{
      ColdStartWallClockBudgetMs(kColdStartExtendedAttempts, kColdStartSleepMs, m_config.timeoutSeconds)};
  long sleptMs = 0;
  for (int attempt = 0;; ++attempt)
  {
    bool fatal = false;
    bool pluginAnsweredNotReady = false;
    if (RefreshLiveManifest(/*force=*/true, error, &fatal, /*coldStart=*/true, &pluginAnsweredNotReady))
    {
      manifestReady = true;
      break;
    }
    if (fatal)
      break;
    const int tryLimit = ColdStartTryLimit(pluginAnsweredNotReady, kColdStartMaxAttempts, kColdStartExtendedAttempts);
    const auto waited =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - coldStartBegan);
    bool routeAnsweredNotReady = false;
    if (pluginAnsweredNotReady)
    {
      // Set by the refresh above when the manifest route answered it, cleared when the route failed and the action did.
      std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
      routeAnsweredNotReady = !m_liveTimeshiftStream.routeAnsweredBaseUrl.empty();
    }
    const int sleepMs = LiveColdStartSleepMs(routeAnsweredNotReady, static_cast<long>(waited.count()));
    const bool outOfTries = IsColdStartAllowanceUsed(sleptMs, sleepMs, tryLimit);
    // A server that stopped answering makes every try take the whole timeout: see ColdStartWallClockBudgetMs().
    const bool outOfTime =
        !ShouldKeepRetryingTransientRead(waited, pluginAnsweredNotReady ? coldStartExtendedBudget : coldStartBudget);
    if (outOfTries || outOfTime)
    {
      // Logged for either reason: the give-up after the last try used to say nothing, so a "no live playlist" failure
      // left no line in the log to ask a user for.
      kodi::Log(ADDON_LOG_WARNING,
                "pvr.dispatcharr-unofficial: OpenLiveTimeshiftStream: no live playlist after %d tries and %llds, "
                "giving up: %s",
                attempt + 1, static_cast<long long>(waited.count() / 1000), error.c_str());
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
    sleptMs += sleepMs;
  }
  if (!manifestReady)
  {
    // Fix for a real, confirmed bug: this used to just reset local state
    // and return, leaving the viewer this method itself registered via
    // StartTimeshiftBuffer() above still registered server-side, and the
    // buffer (and the provider slot it holds) running until the plugin's
    // own idle-timeout reaper eventually noticed and tore it down --
    // several tens of seconds later, during which a *different* channel
    // open could fail on the provider's own concurrent-stream limit, the
    // exact failure CloseLiveTimeshiftStream()'s own synchronous stop
    // (see its comment) exists to prevent for the ordinary
    // switch-channels case. Deregistering here too closes that same gap
    // for a cold start that never actually succeeds. Harmless in the
    // `fatal` case above (the plugin has already torn the buffer down
    // itself and this just gets back a "no buffer was running" reply).
    AbandonLiveTimeshiftOpen(channelUuid, viewerId);
    return false;
  }

  // The buffer is running, but the segments are read from the plugin's file server on another port, which has to be
  // published by the container and match the plugin's `http_port` setting. When it is not reachable every segment read
  // fails until Kodi gives the stream up (a spinner for about 30 s, then the channel exits, with nothing saying why),
  // so ask once now and say so. Not when the manifest came from the file server's own manifest route at that same
  // address (timeshift_buffer 0.8.19 and later): it has just answered (ShouldProbeTimeshiftFileServerOnOpen()). When
  // the manifest came through Dispatcharr's own port instead (an older plugin, or the route failing), it still asks.
  {
    std::string probeUrl;
    int probePort = 0;
    bool probe = false;
    {
      std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
      probeUrl = m_liveTimeshiftStream.segmentBaseUrl;
      probePort = m_liveTimeshiftStream.fileServerPort;
      probe = ShouldProbeTimeshiftFileServerOnOpen(probeUrl, m_liveTimeshiftStream.routeAnsweredBaseUrl);
    }
    if (probe && !ProbeTimeshiftFileServer(probeUrl))
    {
      error = BuildTimeshiftFileServerUnreachableMessage(probePort);
      kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: OpenLiveTimeshiftStream: %s", error.c_str());
      kodi::QueueNotification(QUEUE_ERROR, "", error);
      // Same cleanup as a cold start that never produced a manifest: the viewer registered above must not keep the
      // buffer (and a provider slot) running until the plugin's reaper notices.
      AbandonLiveTimeshiftOpen(channelUuid, viewerId);
      return false;
    }
  }

  // Discard everything except the trailing kLiveEdgeMarginSegments worth of
  // segments from what the cold-start fetch above just returned, rebasing
  // the kept ones so the oldest of them becomes local byte 0 -- **confirmed
  // live** this is necessary even though the buffer above was never
  // stopped/restarted: reattaching to a channel whose buffer had been
  // running a while (this addon's own local state spanning everything the
  // plugin still had, tens of MB/several minutes) and then seeking into the
  // *older* part of that history reproduced the exact failure this addon's
  // Stop/reopen seeking fix (elsewhere in this file) was written to
  // prevent -- `CDVDDemuxFFmpeg::SeekTime` landing on a garbage time near
  // the MPEG-TS 33-bit PTS wraparound point (~26.5h) instead of anywhere
  // near the requested target, from a plain -20s relative seek, no
  // multi-minute rewind involved. Kodi's own demuxer, it turns out, still
  // can't reliably seek backward into buffer content *this* demuxer
  // instance hasn't itself read forward through this session, regardless of
  // whether that content is part of one continuous, never-restarted
  // encoder run -- continuity alone doesn't fix it, only trimming this
  // addon's own exposed address space down to what a genuinely fresh
  // session would have does. See docs/TIMESHIFT.md's "Concurrent viewers"
  // section for the full account, including why this also answers (in the
  // negative) whether a viewer can join an already-running buffer and
  // rewind into history from before they joined.
  // The trim itself lives in dispatcharr::TrimToTrailingLiveEdgeMargin()
  // (LiveEdgeMargin.h) so it's unit-testable standalone -- see that
  // function's own comment.
  constexpr size_t kLiveEdgeMarginSegments = 3;
  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  TrimToTrailingLiveEdgeMargin(m_liveTimeshiftStream.segments, m_liveTimeshiftStream.totalBytes,
                               m_liveTimeshiftStream.totalDurationMs, kLiveEdgeMarginSegments);

  // See LiveTimeshiftStreamState::wallClockAnchor's own comment -- this is
  // the real-world moment local byte 0/PTS 0 above now corresponds to,
  // approximated as "now" (the kept margin segments span at most a few
  // seconds, not worth tracking more precisely for what this feeds).
  m_liveTimeshiftStream.wallClockAnchor = std::time(nullptr);

  // Start near the live edge, not the earliest content still known about in
  // the (now-trimmed) address space above -- position defaults to 0, which
  // without this would replay from the start of that trimmed window every
  // time a channel is (re)opened, rather than resuming at "now" the way a
  // plain live feed does. The OSD's rewind range reaches back to this
  // session's own local byte 0 (the trim above, not the buffer's true
  // beginning) via GetStreamTimes()/SeekLiveStream(); this only changes
  // where playback starts.
  //
  // Deliberately a few segments *behind* totalBytes, not exactly at it:
  // ffmpeg only exposes a segment once it's fully closed (segment_seconds
  // apart, 2s by default), so sitting exactly at the tail means there's
  // nothing to read until the next segment closes -- confirmed live, this
  // produced a periodic "stream stalled"/rebuffer cycle in Kodi tracking
  // segment_seconds almost exactly, independent of channel bitrate (a
  // fresh/small buffer has ~zero margin regardless of which channel it
  // is, which is what actually explained the earlier channel-to-channel
  // difference -- not a throughput problem, as first suspected). A few
  // segments' cushion gives the demuxer's own read-ahead something to
  // draw on between segment arrivals, while staying clearly "live" to the
  // viewer -- comparable to the inherent latency any real live-TV/DVR
  // service already has. Falls back to the true tail (0 margin) if fewer
  // than that many segments exist yet, e.g. right after a cold
  // StartTimeshiftBuffer() -- nothing to back up from yet in that case.
  // (After the trim above, segments.size() here is always <=
  // kLiveEdgeMarginSegments, so this always lands on the trimmed window's
  // own start -- kept in this same "few segments behind the tail" shape
  // rather than simplified to a flat 0, since a genuinely cold buffer with
  // fewer than kLiveEdgeMarginSegments segments still needs the tail
  // fallback below.)
  // The formula itself lives in dispatcharr::ComputeLiveEdgeStartPosition()
  // (LiveEdgeMargin.h) so it's unit-testable standalone -- see that
  // function's own comment.
  m_liveTimeshiftStream.position = ComputeLiveEdgeStartPosition(
      m_liveTimeshiftStream.segments, m_liveTimeshiftStream.totalBytes, kLiveEdgeMarginSegments);
  return true;
}

int DispatcharrClient::HandleLiveTimeshiftSegmentFetchFailure()
{
  // See dispatcharr::ShouldGiveUpAfterSegmentFetchFailure()'s own comment
  // (SegmentFetchFailure.h) for why 4 -- a real transient blip (a one-off
  // 5xx from Dispatcharr's own reverse proxy) resolves within a handful of
  // attempts; anything that doesn't isn't going to resolve itself no
  // matter how many more times this addon asks.
  constexpr int kMaxConsecutiveSegmentFetchFailures = 4;
  // Called with no lock held (it refreshes the manifest and sleeps), like everything below that does a network
  // call -- see m_liveStateMutex.
  uint64_t session;
  int failures;
  std::chrono::steady_clock::time_point failureStreakStart;
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    session = m_liveSession;
    failures = ++m_liveTimeshiftStream.consecutiveSegmentFetchFailures;
    if (failures == 1)
      m_liveTimeshiftStream.firstSegmentFetchFailureAt = std::chrono::steady_clock::now();
    failureStreakStart = m_liveTimeshiftStream.firstSegmentFetchFailureAt;
  }

  std::string refreshError;
  bool refreshFatal = false;
  // The refresh's HTTP status, for the notice below: a file server that fails its probe while the API answers is a
  // port problem, and while the API does not answer either, the whole server is out of reach
  // (IsDispatcharrOutOfReach(), PluginUrlUtil.h).
  long refreshHttpStatus = -1;
  RefreshLiveManifest(/*force=*/true, refreshError, &refreshFatal, /*coldStart=*/false,
                      /*pluginAnsweredNotReadyOut=*/nullptr, &refreshHttpStatus);

  // The streak has to have lasted this long as well as reached the count: a server that is briefly unreachable
  // (a restart, a blip) fails four times in about two seconds, and playback resumes fine once it is back.
  constexpr std::chrono::milliseconds kMinSegmentFetchFailureStreak{30000};
  const auto failingFor =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - failureStreakStart);
  if (ShouldGiveUpAfterSegmentFetchFailure(failures, refreshFatal, kMaxConsecutiveSegmentFetchFailures, failingFor,
                                           kMinSegmentFetchFailureStreak))
  {
    kodi::Log(ADDON_LOG_ERROR,
              "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: giving up after %d consecutive segment fetch "
              "failure(s) (manifest refresh reported fatal=%s%s%s) -- marking stream fatal",
              failures, refreshFatal ? "true" : "false", refreshError.empty() ? "" : ": ", refreshError.c_str());
    std::string probeUrl;
    int probePort = 0;
    {
      std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
      if (m_liveSession == session)
      {
        m_liveTimeshiftStream.fatal = true;
        probeUrl = m_liveTimeshiftStream.segmentBaseUrl;
        probePort = m_liveTimeshiftStream.fileServerPort;
      }
    }
    // A file server that stopped answering mid-session (the container restarted without the port, a firewall rule)
    // looks the same to the viewer as any dead stream; name it when that is what it is, and say the server is out of
    // reach when its API did not answer either (BuildLiveFileServerLostMessage(), PluginUrlUtil.h).
    if (!probeUrl.empty() && !ProbeTimeshiftFileServer(probeUrl))
    {
      {
        std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
        if (m_liveSession == session)
          m_liveTimeshiftStream.fatalNotified = true;
      }
      kodi::QueueNotification(QUEUE_ERROR, "",
                              BuildLiveFileServerLostMessage(probePort, IsDispatcharrOutOfReach(refreshHttpStatus)));
    }
    return 0;
  }

  // Bounded retry with a growing delay, taken here so that Kodi's retry of a handed-back read (100 ms later on a live
  // channel) does not hammer the server, then another try -- see ReadLiveTimeshiftStream(). Returning 0 to Kodi here
  // instead was measured live to end playback: with nothing buffered ahead (at the live edge), a few zero-byte reads
  // in a row inside five or six seconds and Kodi treats the stream as ended, however long the outage really is.
  std::this_thread::sleep_for(std::chrono::milliseconds(SegmentFetchRetryDelayMs(failures)));
  return kRetrySegmentFetch;
}

void DispatcharrClient::NotifyLiveStreamFatalOnce()
{
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    if (!m_liveTimeshiftStream.open || !m_liveTimeshiftStream.fatal || m_liveTimeshiftStream.fatalNotified)
      return;
    m_liveTimeshiftStream.fatalNotified = true;
  }
  // Kodi ends the stream on this 0 and goes back to where the viewer started it; without a word the viewer cannot
  // tell a dead buffer from a channel that simply stopped.
  kodi::QueueNotification(QUEUE_ERROR, "",
                          "This channel's timeshift buffer can't be read from Dispatcharr any more. Play the channel "
                          "again to restart it.");
}

int DispatcharrClient::ReadLiveTimeshiftStream(uint8_t* buffer, unsigned int size)
{
  // A segment fetch that fails (the server unreachable, a gateway error) is never handed back to Kodi as a
  // zero-byte read: Kodi ends the stream after a few of those in quick succession when it has nothing buffered,
  // which turned a brief outage into a dead stream (docs/CLOSED_ITEMS.md, "A brief server outage ended playback for
  // good"). It is retried here for up to a slice and then handed back as -1, which Kodi retries, so that a Stop can
  // land between reads (DecideLiveSegmentRetryStep(), SegmentFetchFailure.h). The give-up rule in
  // HandleLiveTimeshiftSegmentFetchFailure() still ends a stream that stays dead.
  const auto start = std::chrono::steady_clock::now();
  for (;;)
  {
    const int result = ReadLiveTimeshiftStreamOnce(buffer, size);
    if (result != kRetrySegmentFetch)
    {
      if (result == 0)
        NotifyLiveStreamFatalOnce();
      return result;
    }
    const auto sinceStart =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    switch (DecideLiveSegmentRetryStep(m_abortRequests, sinceStart, std::chrono::milliseconds(kLiveTailWaitSliceMs)))
    {
    case LiveSegmentRetryStep::kTryAgain:
      continue;
    case LiveSegmentRetryStep::kHandBack:
      return -1;
    case LiveSegmentRetryStep::kStop:
      return 0;
    }
  }
}

int DispatcharrClient::ReadLiveTimeshiftStreamOnce(uint8_t* buffer, unsigned int size)
{
  // Held for the state reads and writes below and released around every network call and sleep (see
  // m_liveStateMutex); after each re-lock the stream is checked to still be the one this call started on.
  std::unique_lock<std::mutex> stateLock(m_liveStateMutex);
  if (!m_liveTimeshiftStream.open || size == 0)
    return 0;
  const uint64_t session = m_liveSession;
  auto stillSameStream = [&]() { return m_liveTimeshiftStream.open && m_liveSession == session; };
  // See LiveTimeshiftStreamState::fatal's own comment -- a confirmed-dead
  // buffer short-circuits here instead of paying for another doomed
  // network round trip on every single Read() call, and answers 0 so Kodi ends the stream.
  if (m_liveTimeshiftStream.fatal)
    return 0;

  // A position behind the oldest segment the plugin still has (a long pause,
  // or playback simply left far behind live, while its rolling buffer moved
  // on) can only be answered with a recycled file's unrelated content, which
  // the size cross-check below then rightly treats as fatal -- found live
  // (docs/OPEN_ITEMS.md): pausing for longer than twice the buffer length and
  // resuming ended the whole stream. Resume from the oldest segment that is
  // still real instead; MPEG-TS segments start on a keyframe, so the demuxer
  // picks up from there.
  {
    const int64_t firstAvailable = FirstAvailableLiveByteOffset();
    if (m_liveTimeshiftStream.position < firstAvailable)
    {
      kodi::Log(ADDON_LOG_INFO,
                "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: position %lld is behind the oldest segment the "
                "timeshift buffer still holds -- continuing from byte %lld",
                static_cast<long long>(m_liveTimeshiftStream.position), static_cast<long long>(firstAvailable));
      m_liveTimeshiftStream.position = firstAvailable;
    }
  }

  // Opportunistically refresh this viewer's own heartbeat on an interval
  // comfortably under idle_timeout_seconds' default (30s) -- see
  // SendTimeshiftHeartbeat()'s own comment for why. Piggybacked on
  // ordinary reads (this function is already called continuously for as
  // long as playback continues) rather than a dedicated thread, so the
  // occasional extra round trip lands on whichever read happens to cross
  // the interval -- SendTimeshiftHeartbeat() is itself responsible for
  // keeping that bounded to a small, fixed worst case (its own comment has
  // the full story, including a live-reproduced total playback stall in
  // 1.0.5 before it was bounded this way); this call site doesn't add any
  // timeout of its own on top.
  {
    constexpr auto kHeartbeatInterval = std::chrono::seconds(10);
    auto now = std::chrono::steady_clock::now();
    if (!m_liveTimeshiftStream.viewerId.empty() &&
        (m_liveTimeshiftStream.lastHeartbeatSent.time_since_epoch().count() == 0 ||
         now - m_liveTimeshiftStream.lastHeartbeatSent >= kHeartbeatInterval))
    {
      m_liveTimeshiftStream.lastHeartbeatSent = now;
      if (ShouldSendTimeshiftHeartbeatAction(!m_liveTimeshiftStream.manifestRouteName.empty(),
                                             m_liveTimeshiftStream.lastKeepAliveAnsweredAt, now, kHeartbeatInterval))
      {
        const std::string heartbeatChannel = m_liveTimeshiftStream.channelUuid;
        const std::string heartbeatViewer = m_liveTimeshiftStream.viewerId;
        const std::string heartbeatToken = m_liveTimeshiftStream.accessToken;
        stateLock.unlock();
        SendTimeshiftHeartbeat(heartbeatChannel, heartbeatViewer, heartbeatToken);
        stateLock.lock();
        if (!stillSameStream())
          return -1;
      }
    }
  }

  // A reader waiting at the live edge reads nothing from the file server, and the heartbeat just above is a plugin
  // action that a busy Dispatcharr task pool can hold back past the plugin's idle timeout
  // (TimeshiftFileServerKeepAlive.h). The wait hands every slice back to Kodi (-1), so this is reached at least once a
  // slice.
  if (ShouldSendTimeshiftKeepAlive(m_liveTimeshiftStream.fatal, m_liveTimeshiftStream.nextKeepAliveAt,
                                   std::chrono::steady_clock::now()))
  {
    stateLock.unlock();
    MaybeSendLiveTimeshiftKeepAlive();
    stateLock.lock();
    if (!stillSameStream())
      return -1;
  }

  // Caught up to the tail: give the buffer a bounded chance to grow rather
  // than reporting EOF immediately, which Kodi would read as "this live
  // stream just ended". A fixed 8 attempts * 250ms (2s total) here used to
  // be *far* short of the real gap between segments (confirmed live via
  // timing instrumentation: with the plugin's segment_seconds default of
  // 6s, this loop gave up almost every time, Kodi immediately retried the
  // read, landed right back in this same loop, and repeated -- 2-4 full
  // "gave up" cycles before a new segment actually existed was common,
  // turning what should be one ~6s wait into 12-16+ seconds. That's not
  // just wasted time during ordinary near-live playback (absorbed by
  // Kodi's own read-ahead cache most of the time, so not usually a visible
  // stall) -- it also directly padded out seek latency, since ffmpeg's own
  // internal seek probing routinely lands at/near the live edge for any
  // seek originating near "now", and each such probe paid this same cost.
  // Size the budget off the last known segment's own duration (with
  // margin) instead of a fixed guess, so it comfortably covers one real
  // gap between segments regardless of how segment_seconds is configured.
  if (IsAtEndedTail(m_liveTimeshiftStream.ended, m_liveTimeshiftStream.position, m_liveTimeshiftStream.totalBytes))
  {
    // ffmpeg has exited and this reader has caught up to everything it ever wrote: nothing
    // more is coming, so end rather than wait out the catch-up budget on every read.
    if (!m_liveTimeshiftStream.endedLogged)
    {
      m_liveTimeshiftStream.endedLogged = true;
      kodi::Log(ADDON_LOG_INFO,
                "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: the timeshift buffer's ffmpeg has exited and "
                "playback reached the end of what it recorded -- ending the stream");
    }
    return 0; // EOF: -1 is retried near-immediately by Kodi and never ends playback
  }
  bool gaveUpOnSeekProbe = false;
  if (m_liveTimeshiftStream.position >= m_liveTimeshiftStream.totalBytes)
  {
    // A read landing at the tail shortly after a seek is far more likely
    // to be one of ffmpeg's own internal probes (its generic mpegts seek
    // does a real multi-step search, confirmed live via SeekLiveTimeshiftStream
    // tracing -- several probes in quick succession, one of which commonly
    // overshoots right up to the current tail while estimating) than a
    // genuine "caught up to live, please wait" read. Blocking a probe for
    // a full segment interval was the single largest contributor to seek
    // latency measured live (a 4.2s wait out of one seek's total ~4.4s).
    // ffmpeg can usually just try an earlier candidate instead of getting
    // this exact byte -- so give it a quick "not there" rather than making
    // it wait, and reserve the full segment-duration budget below for
    // reads that aren't part of an active seek's own probing.
    // The time window alone isn't quite enough: normal decode reads that
    // happen to land at the tail right after a seek completes (not part of
    // its internal probing at all, just where playback settled) also fall
    // inside it and genuinely need the full wait -- confirmed live giving
    // those the short budget too caused visible playback pauses right
    // after a seek that landed near live. If we already gave up quickly at
    // this *exact* position, it's not a fresh probe candidate anymore --
    // escalate to the full budget rather than repeating the short one
    // indefinitely against the same stuck position.
    bool likelySeekProbe =
        IsLikelySeekProbe(m_liveTimeshiftStream.position, m_liveTimeshiftStream.lastShortGiveUpPosition,
                          m_liveTimeshiftStream.lastSeekTime, std::chrono::steady_clock::now(), kSeekProbeWindow);

    // Segment-duration estimate (averaged + floored) and the resulting
    // attempt budget (3x margin) are shared with
    // ReadInProgressRecordingStreamImpl() -- see EstimateSegmentDurationMs()'s
    // and ComputeCatchUpAttempts()'s own comments (CatchUpUtil.h)
    // for the full history of why each constant is what it is, including a
    // real crash this fixed. A separate server-side bug (see the
    // timeshift_buffer plugin's own history) was the dominant cause of the
    // *worst*, multi-second stalls on this particular path, but the margin
    // was measurably too tight even independent of that.
    int64_t segmentDurationEstimateMs =
        EstimateSegmentDurationMs(m_liveTimeshiftStream.totalDurationMs, m_liveTimeshiftStream.segments);
    int catchUpAttempts = ComputeCatchUpAttempts(likelySeekProbe, segmentDurationEstimateMs, kCatchUpSleepMs);

    const int64_t catchUpBudgetMs = ComputeCatchUpWallClockBudgetMs(catchUpAttempts, kCatchUpSleepMs);
    auto catchUpStart = std::chrono::steady_clock::now();
    // The wait is taken in slices of kLiveTailWaitSliceMs, each ending in a -1 that Kodi retries, so that a close
    // request can land between reads; the budget (catchUpAttempts * kCatchUpSleepMs) is counted from where this
    // episode at this position began, across the calls (TailWaitEpisode, CatchUpUtil.h).
    m_liveTimeshiftStream.tailWait.Enter(m_liveTimeshiftStream.position, catchUpStart);
    int attemptsUsed = 0;
    // Whether the buffer answered the last forced refresh, or failing that the file server: only then is a quiet
    // buffer a stall that Dispatcharr may heal (ComputeLiveTailWaitBudgetMs()), not an outage.
    bool lastRefreshAnswered = true;
    for (int attempt = 0;
         attempt < catchUpAttempts && m_liveTimeshiftStream.position >= m_liveTimeshiftStream.totalBytes; ++attempt)
    {
      attemptsUsed = attempt + 1;
      std::string refreshError;
      bool refreshFatal = false;
      // fatalOut wired up here too, not just OpenLiveTimeshiftStream()'s own
      // cold-start loop -- see LiveTimeshiftStreamState::fatal's own
      // comment for the bug this fixes (a buffer that dies mid-playback,
      // not just one that never started, retried forever with no
      // indication anything was actually wrong).
      stateLock.unlock();
      lastRefreshAnswered = RefreshLiveManifest(/*force=*/true, refreshError, &refreshFatal);
      stateLock.lock();
      if (!stillSameStream())
        return -1;
      if (refreshFatal)
      {
        m_liveTimeshiftStream.fatal = true;
        kodi::Log(ADDON_LOG_ERROR,
                  "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: timeshift buffer reported fatal "
                  "mid-playback, giving up: %s",
                  refreshError.c_str());
        break;
      }
      // Dispatcharr 0.34 runs the refresh in a task pool its own guide work can hold for minutes, and a refresh that
      // timed out there read as an outage, which ended playback at the live edge within seconds while the buffer was
      // alive. The file server runs outside that pool; its answer for this buffer's token makes the wait a stall
      // (DecideTailWaitFileServerCheck(), TimeshiftFileServerKeepAlive.h).
      if (!lastRefreshAnswered)
      {
        stateLock.unlock();
        lastRefreshAnswered = SendLiveTimeshiftKeepAlive(/*forTailWait=*/true);
        stateLock.lock();
        if (!stillSameStream())
          return -1;
      }
      if (m_liveTimeshiftStream.position < m_liveTimeshiftStream.totalBytes)
        break;
      if (m_liveTimeshiftStream.ended)
        break; // the refresh just learned ffmpeg is gone; waiting longer cannot help
      if (HasCatchUpBudgetElapsed(
              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - catchUpStart),
              catchUpBudgetMs))
        break; // the server is not answering promptly -- see kMaxCatchUpWallClockMs
      // This call has used its slice: hand control back to Kodi (the -1 below) rather than wait on.
      if (HasTailWaitSliceElapsed(
              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - catchUpStart)))
        break;
      // Don't sleep after the last attempt -- nothing left to wait for
      // before giving up, and for a likely seek probe (catchUpAttempts==1)
      // this is what makes the "not there yet" response fast instead of
      // paying a pointless 250ms before reporting it.
      if (attempt + 1 < catchUpAttempts)
      {
        const int sleepMs =
            ComputeTailWaitSleepMs(m_liveTimeshiftStream.tailWait.WaitedMs(std::chrono::steady_clock::now()),
                                   catchUpAttempts * kCatchUpSleepMs, kCatchUpSleepMs);
        stateLock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
        stateLock.lock();
        if (!stillSameStream())
          return -1;
      }
    }
    if (m_liveTimeshiftStream.fatal)
      return 0; // see LiveTimeshiftStreamState::fatal: only 0 ends a PVR channel in Kodi
    if (IsAtEndedTail(m_liveTimeshiftStream.ended, m_liveTimeshiftStream.position, m_liveTimeshiftStream.totalBytes))
      return 0; // learned during the loop above; EOF
    bool caughtUp = m_liveTimeshiftStream.position < m_liveTimeshiftStream.totalBytes;
    if (!caughtUp)
    {
      // Nothing yet. Either the whole budget is used (give up, as before) or this was only a slice of it: return -1,
      // which Kodi's demuxer retries at once after checking whether it has been asked to stop, and which does not
      // touch lastShortGiveUpPosition (this is not a give-up).
      const auto afterWait = std::chrono::steady_clock::now();
      const int64_t tailBudgetMs =
          ComputeLiveTailWaitBudgetMs(likelySeekProbe, catchUpAttempts * kCatchUpSleepMs, lastRefreshAnswered);
      if (DecideTailWaitOutcome(likelySeekProbe, m_liveTimeshiftStream.tailWait.WaitedMs(afterWait), tailBudgetMs) ==
          TailWaitOutcome::kRetry)
      {
        m_liveTimeshiftStream.tailWait.Touch(afterWait);
        kodi::Log(ADDON_LOG_DEBUG,
                  "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: waited %lldms of ~%dms at the live tail, "
                  "handing the read back (-1) so a stop can land",
                  static_cast<long long>(m_liveTimeshiftStream.tailWait.WaitedMs(afterWait)),
                  static_cast<int>(tailBudgetMs));
        return -1;
      }
    }
    m_liveTimeshiftStream.tailWait.Reset();
    m_liveTimeshiftStream.lastShortGiveUpPosition =
        ComputeShortGiveUpPosition(likelySeekProbe, caughtUp, m_liveTimeshiftStream.position);
    gaveUpOnSeekProbe = likelySeekProbe && !caughtUp;

    double elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - catchUpStart).count();
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: catch-up-to-tail loop used %d/%d "
              "attempts, %.3fs (budget %.1fs off ~%lldms/segment estimate), position=%lld "
              "totalBytes=%lld -> %s",
              attemptsUsed, catchUpAttempts, elapsedSec, catchUpAttempts * kCatchUpSleepMs / 1000.0,
              static_cast<long long>(segmentDurationEstimateMs), static_cast<long long>(m_liveTimeshiftStream.position),
              static_cast<long long>(m_liveTimeshiftStream.totalBytes), caughtUp ? "caught up" : "gave up");
  }
  if (m_liveTimeshiftStream.position >= m_liveTimeshiftStream.totalBytes)
    return dispatcharr::LiveTailGiveUpResult(gaveUpOnSeekProbe); // nothing new yet: see that function for 0 vs -1

  const LiveTimeshiftSegmentInfo* seg =
      FindSegmentContainingPosition(m_liveTimeshiftStream.position, m_liveTimeshiftStream.segments);
  if (!seg)
  {
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: position=%lld is a gap (totalBytes=%lld, "
              "segments=%zu, first seg byteOffset=%lld, last seg end=%lld)",
              static_cast<long long>(m_liveTimeshiftStream.position),
              static_cast<long long>(m_liveTimeshiftStream.totalBytes), m_liveTimeshiftStream.segments.size(),
              m_liveTimeshiftStream.segments.empty()
                  ? -1LL
                  : static_cast<long long>(m_liveTimeshiftStream.segments.front().byteOffset),
              m_liveTimeshiftStream.segments.empty()
                  ? -1LL
                  : static_cast<long long>(m_liveTimeshiftStream.segments.back().byteOffset +
                                           m_liveTimeshiftStream.segments.back().byteSize));
    // A refresh on another thread (GetStreamTimes() off the reader's thread) can prune the segment being read while
    // this read has its lock released for the heartbeat or the tail wait, after the clamp at the top. This used to
    // answer 0, which sets Kodi's end of file while the buffer is alive, so playback went on and then ended, with no
    // notice, at the next stall (docs/CLOSED_ITEMS.md, "A live read that lands in a gap answers 0 while the buffer is
    // alive"). It goes through the same bounded handler as a recycled segment: the retry's clamp continues from the
    // oldest segment left, and a gap that never fills ends through the handler's give-up rule, with a notice, rather
    // than as -1 retried forever.
    stateLock.unlock();
    return HandleLiveTimeshiftSegmentFetchFailure();
  }

  // Copied out of `seg` immediately rather than kept as a live pointer: the
  // state lock is released across the blocking curl_easy_perform() call below
  // (see m_liveStateMutex), and GetStreamTimes() may run on a different Kodi
  // thread and call RefreshLiveManifest(), whose push_back can reallocate this
  // vector's backing storage meanwhile and leave `seg` dangling.
  int64_t segByteOffset = seg->byteOffset;
  int64_t segByteSize = seg->byteSize;
  int64_t segSequence = seg->sequence;
  std::string segFilename = seg->filename;

  int64_t offsetInSegment = m_liveTimeshiftStream.position - segByteOffset;
  unsigned int wantSize = 0;
  if (!ComputeSegmentReadSize(offsetInSegment, segByteSize, size, wantSize))
  {
    kodi::Log(
        ADDON_LOG_DEBUG,
        "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: nothing to read at offset %lld of a %lld-byte segment",
        static_cast<long long>(offsetInSegment), static_cast<long long>(segByteSize));
    return 0;
  }

  int64_t rangeEnd = offsetInSegment + static_cast<int64_t>(wantSize) - 1;
  std::string range = std::to_string(offsetInSegment) + "-" + std::to_string(rangeEnd);
  // ?token=... is required by the plugin's own file server (see
  // StartTimeshiftBuffer()/CallTimeshiftPluginAction()'s own comment for
  // where accessToken comes from); &viewer_id=... keeps this viewer listed
  // while its reads work (BuildTimeshiftSegmentUrl(), PluginUrlUtil.h).
  std::string url = BuildTimeshiftSegmentUrl(m_liveTimeshiftStream.segmentBaseUrl, segFilename,
                                             m_liveTimeshiftStream.accessToken, m_liveTimeshiftStream.viewerId, false);
  // Logged in place of `url` below -- that token grants unauthenticated
  // read access to this buffer's segments on the plugin's own exposed
  // port for the buffer's whole lifetime (see _check_access_token in
  // timeshift_buffer/plugin.py), and this project routinely asks testers
  // to share kodi.log; a real gap found via a project-wide review, not
  // itself independently reproduced.
  std::string redactedUrl =
      BuildTimeshiftSegmentUrl(m_liveTimeshiftStream.segmentBaseUrl, segFilename, m_liveTimeshiftStream.accessToken,
                               m_liveTimeshiftStream.viewerId, true);

  // The persistent handle is in use from here to the end of the transfer, so Close waits on this mutex before
  // freeing it (lock order: the curl mutex before the state mutex).
  const int64_t positionAtFetch = m_liveTimeshiftStream.position;
  stateLock.unlock();
  std::unique_lock<std::mutex> curlLock(m_liveCurlMutex);
  stateLock.lock();
  if (!stillSameStream() || m_liveTimeshiftStream.position != positionAtFetch)
    return -1; // closed, or repositioned by a seek, since the segment was chosen -- Kodi retries the read
  CURL* curl = static_cast<CURL*>(m_liveTimeshiftStream.curl);
  if (!curl)
  {
    curl = curl_easy_init();
    if (!curl)
      return -1;
    m_liveTimeshiftStream.curl = curl;
  }

  FixedBufferSink sink{buffer, wantSize, 0};
  // Cross-checked against seg->byteSize below -- see that check's own
  // comment for why this matters (it's the addon's only independent way
  // to catch a manifest-reported byte_size that doesn't match the real
  // file, before that mismatch can silently misalign every later
  // segment's computed byteOffset for the rest of this session).
  int64_t serverReportedTotal = -1;
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, FixedBufferWriteCallback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, RecordingHeaderCallback);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &serverReportedTotal);
  // Through ApplyStandardCurlOptions(), like the in-progress recording's own segment fetch,
  // so AbortInFlightRequests() can end a fetch stuck on an unresponsive server --
  // CloseLiveTimeshiftStream() waits on the curl mutex this fetch holds (added 2026-10-03,
  // docs/CLOSED_ITEMS.md's "Kodi's own threads waited on the guide fetch, and two
  // transfers could not be aborted at shutdown").
  ApplyStandardCurlOptions(curl, GetCurlShare());

  auto segmentFetchStart = std::chrono::steady_clock::now();
  stateLock.unlock();
  CURLcode res = curl_easy_perform(curl);
  long httpCode = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
  stateLock.lock();

  // Same reasoning as ReadInProgressRecordingStreamImpl()'s own identical log
  // line: this was previously the ONE unlogged blocking network call in
  // this read path -- a reachability/firewall/wrong-port failure (see
  // docs/OPEN_ITEMS.md's own account of a real tester bug report) surfaced
  // to Kodi only as a generic downstream demuxer-probe error, with nothing
  // in this addon's own log pointing at why.
  double fetchSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - segmentFetchStart).count();
  kodi::Log(ADDON_LOG_DEBUG,
            "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: segment body fetch took %.3fs, "
            "curlResult=%d httpCode=%ld url=%s",
            fetchSec, static_cast<int>(res), httpCode, redactedUrl.c_str());

  // The order of the checks below is dispatcharr::ClassifyLiveSegmentResponse()'s (RecordingHttpUtil.h, tested).
  const LiveSegmentOutcome outcome =
      ClassifyLiveSegmentResponse(res == CURLE_OK, httpCode, offsetInSegment, serverReportedTotal, segByteSize);
  if (outcome == LiveSegmentOutcome::kTransportFailure)
  {
    // Unlike the debug-only line above, this is logged regardless of
    // debug_logging -- a real tester bug report (docs/OPEN_ITEMS.md) took
    // a multi-round diagnosis to trace an otherwise-silent failure here
    // (segment-server port unreachable) back to this exact call, with
    // kodi.log showing only Kodi-core's own generic downstream
    // "error probing input format" and nothing from this addon at all.
    kodi::Log(ADDON_LOG_ERROR,
              "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: segment body fetch failed: %s (url=%s)",
              curl_easy_strerror(res), redactedUrl.c_str());
    // Same "reused connection went stale" handling as ReadRecordingStreamImpl().
    curl_easy_cleanup(curl);
    m_liveTimeshiftStream.curl = nullptr;
    curlLock.unlock();
    stateLock.unlock();
    return HandleLiveTimeshiftSegmentFetchFailure();
  }
  if (outcome == LiveSegmentOutcome::kSegmentGone)
  {
    // The rolling buffer let go of this segment after the manifest this read went by -- an expected race (the same
    // one plugin.py's own do_GET tolerates). It used to answer 0, which sets Kodi's end of file while
    // the buffer is alive, so playback went on and then ended, with no notice, at the next stall instead of waiting
    // it out (docs/CLOSED_ITEMS.md, "A recycled live segment answered 0, so playback ended at the next stall"). The
    // bounded retry handler moves on instead: its forced refresh moves the oldest segment past this one, and the
    // retry's clamp at the top of this function continues from there. A 404 on a segment the manifest still lists
    // fails again and ends through the handler's give-up rule, with a notice, rather than as a silent loop.
    kodi::Log(ADDON_LOG_INFO,
              "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: segment %s (sequence %lld) is gone from the "
              "timeshift buffer (HTTP 404) -- refreshing the manifest to move past it",
              segFilename.c_str(), static_cast<long long>(segSequence));
    curlLock.unlock();
    stateLock.unlock();
    return HandleLiveTimeshiftSegmentFetchFailure();
  }
  // The same plain-200-at-a-non-zero-offset check as ReadRecordingStreamImpl(): the plugin's file
  // server always answers a Range GET with 206, so a 200 here is something in between ignoring
  // Range, and the bytes would be the segment's first ones spliced in at `offsetInSegment`. Not
  // retried -- nothing about a retry changes it -- so the stream ends as fatal.
  if (outcome == LiveSegmentOutcome::kRangeIgnored)
  {
    kodi::Log(ADDON_LOG_ERROR,
              "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: the segment server answered a ranged read at "
              "byte %lld of a segment with a plain 200 (it ignored the Range header -- a proxy in between that "
              "drops it?); marking the stream fatal rather than play the wrong bytes (url=%s)",
              static_cast<long long>(offsetInSegment), redactedUrl.c_str());
    m_liveTimeshiftStream.fatal = true;
    return 0;
  }
  if (outcome == LiveSegmentOutcome::kUnexpectedStatus)
  {
    // Real, confirmed bug this fixes (found live 2026-09-28, see
    // docs/OPEN_ITEMS.md): this used to just `return -1` unconditionally
    // here, forever, for any such status (401/403/5xx) -- see
    // HandleLiveTimeshiftSegmentFetchFailure()'s own comment for the full
    // incident this caused (an unbounded, zero-backoff request storm
    // against a dead buffer, confirmed live at ~7-8 requests/sec
    // sustained indefinitely).
    kodi::Log(ADDON_LOG_ERROR,
              "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: segment body fetch returned unexpected HTTP "
              "%ld (url=%s)",
              httpCode, redactedUrl.c_str());
    curlLock.unlock();
    stateLock.unlock();
    return HandleLiveTimeshiftSegmentFetchFailure();
  }

  // The plugin's own file server always answers a Range GET (which this is)
  // with 206 + "Content-Range: bytes X-Y/TOTAL" -- TOTAL is the segment
  // file's real, current size, independent of whatever byte_size the
  // manifest response reported for it earlier. Those two are supposed to
  // always agree (get_live_manifest's own byte_size comes from the exact
  // same stat() this plugin instance would report here) -- but this
  // addon's own cumulative address space treats a segment's byteSize as
  // permanently fixed once merged (ParseNewLiveManifestSegments()'s own
  // comment, LiveManifestParser.h: a known segment's size can't
  // legitimately change), so if
  // that assumption is ever actually wrong for any reason, every later
  // segment's computed byteOffset silently drifts out of alignment with
  // its real file for the rest of this session -- reads would keep
  // "succeeding" against the wrong bytes, with no error anywhere, until
  // whatever got spliced together stops looking like valid MPEG-TS to
  // Kodi's own demuxer. Catching the very first disagreement here, loudly
  // and immediately, turns that into a clean, diagnosable failure instead.
  if (outcome == LiveSegmentOutcome::kSizeMismatch)
  {
    kodi::Log(ADDON_LOG_ERROR,
              "pvr.dispatcharr-unofficial: ReadLiveTimeshiftStream: segment %s (sequence %lld) real size "
              "(%lld, from Content-Range) disagrees with the manifest-reported size this "
              "session cached (%lld) -- every later segment's computed offset may already be "
              "misaligned; giving up on this stream rather than risk silent corruption",
              segFilename.c_str(), static_cast<long long>(segSequence), static_cast<long long>(serverReportedTotal),
              static_cast<long long>(segByteSize));
    m_liveTimeshiftStream.fatal = true;
    return 0;
  }

  // A seek (or a close) that landed while the state lock was released for the transfer: the bytes in the caller's
  // buffer are from the old position, so handing them back and advancing the NEW position by their length would splice
  // the wrong bytes into the stream. Kodi retries the read.
  if (!stillSameStream() || m_liveTimeshiftStream.position != positionAtFetch)
    return -1;
  m_liveTimeshiftStream.consecutiveSegmentFetchFailures = 0;
  m_liveTimeshiftStream.firstSegmentFetchFailureAt = {};
  m_liveTimeshiftStream.nextKeepAliveAt =
      NextTimeshiftKeepAliveDueAt(std::chrono::steady_clock::now(), /*answered=*/true);
  m_liveTimeshiftStream.position += static_cast<int64_t>(sink.written);
  return static_cast<int>(sink.written);
}

int64_t DispatcharrClient::SeekLiveTimeshiftStream(int64_t position, int whence)
{
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    if (!m_liveTimeshiftStream.open)
      return -1;
    // See LiveTimeshiftStreamState::fatal's own comment.
    if (m_liveTimeshiftStream.fatal)
      return -1;

    m_liveTimeshiftStream.lastSeekTime = std::chrono::steady_clock::now();
  }

  if (whence == SEEK_END)
  {
    // "End" for a growing stream means the current known tail -- refresh
    // first so a seek-to-live lands as close to the real live edge as
    // possible rather than wherever we last happened to know about. Before
    // the state lock is taken: the refresh is a network call.
    std::string refreshError;
    RefreshLiveManifest(/*force=*/true, refreshError);
  }

  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  if (!m_liveTimeshiftStream.open || m_liveTimeshiftStream.fatal)
    return -1;

  int64_t newPos =
      ResolveSeekPosition(position, whence, m_liveTimeshiftStream.position, m_liveTimeshiftStream.totalBytes);
  bool clampedNegative = newPos < 0;
  if (clampedNegative)
  {
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: SeekLiveTimeshiftStream(position=%lld, whence=%d) from "
              "current=%lld -> computed newPos=%lld < 0, failing",
              static_cast<long long>(position), whence, static_cast<long long>(m_liveTimeshiftStream.position),
              static_cast<long long>(newPos));
    return -1;
  }
  // Clamp forward seeks to the known tail -- there's nothing to seek ahead
  // of yet for a genuinely live buffer. Deliberately backed off rather than
  // landing exactly on the absolute tail: confirmed live that landing
  // precisely at totalBytes leaves zero read-ahead margin, so playback
  // resumes, immediately re-catches-up to the (still-)tail within a couple
  // of seconds of real playback, and has to wait through a full
  // segment-production cycle a second time -- long enough (up to one whole
  // segment interval, ~5-7.5s in this instance) to exceed Kodi's own stall
  // tolerance and trigger a visible rebuffer right after what looked like
  // a completed seek. This backoff means at least that much is already
  // available to play immediately, the same "live edge minus a little"
  // margin real-world live players (HLS, DASH) keep for exactly this
  // reason -- imperceptibly behind true live, but enough to absorb normal
  // segment-to-segment timing jitter instead of stuttering on essentially
  // every seek-to-live.
  //
  // Backed off by kLiveEdgeSeekBackoffSegments trailing segments (not just
  // one) -- confirmed live (docs/TIMESHIFT.md's Packet-corrupt section)
  // that a live-edge seek can trigger a severe, cascading H.264
  // decode-error/audio-desync storm on some channels' streams, while an
  // otherwise-identical seek to a genuine mid-buffer point on the same
  // buffer does not. A direct A/B on the same buffer found zero
  // audio-sync-error lines from a mid-buffer seek vs. thousands from a
  // live-edge seek moments later, isolating the newest segment(s)
  // specifically (most plausibly still being written/finalized
  // server-side right when the demuxer resyncs into it) rather than a
  // general property of the stream. Backing off further reduces exposure
  // to that fragile window. 3 matches the margin OpenLiveTimeshiftStream()
  // already keeps for its own cold-start trim.
  // The backoff computation itself lives in
  // dispatcharr::ComputeLiveEdgeTailTarget() (LiveEdgeMargin.h, shared
  // with SeekInProgressRecordingStreamImpl()'s own margin-of-1 case) so it's
  // unit-testable standalone -- see that function's own comment.
  constexpr size_t kLiveEdgeSeekBackoffSegments = 3;
  int64_t tailTarget = ComputeLiveEdgeTailTarget(m_liveTimeshiftStream.segments, m_liveTimeshiftStream.totalBytes,
                                                 kLiveEdgeSeekBackoffSegments);
  // Never behind the reader's own position on a forward seek
  // (dispatcharr::ClampSeekToTail()), nor behind what the rolling buffer has
  // already dropped (see ReadLiveTimeshiftStreamOnce()'s own clamp for why) -- the
  // two together, in that order, are dispatcharr::ResolveLiveSeekTarget()
  // (LiveEdgeMargin.h, tested).
  const LiveSeekResolution resolved =
      ResolveLiveSeekTarget(newPos, m_liveTimeshiftStream.position, tailTarget, FirstAvailableLiveByteOffset());
  newPos = resolved.position;
  const bool clampedToTail = resolved.clampedToTail;
  const bool clampedToHead = resolved.clampedToHead;

  kodi::Log(ADDON_LOG_DEBUG,
            "pvr.dispatcharr-unofficial: SeekLiveTimeshiftStream(position=%lld, whence=%d) from "
            "current=%lld, totalBytes=%lld -> newPos=%lld%s",
            static_cast<long long>(position), whence, static_cast<long long>(m_liveTimeshiftStream.position),
            static_cast<long long>(m_liveTimeshiftStream.totalBytes), static_cast<long long>(newPos),
            clampedToTail ? " (clamped to tail)"
                          : (clampedToHead ? " (clamped to the oldest segment still held)" : ""));

  m_liveTimeshiftStream.position = newPos;
  return newPos;
}

int64_t DispatcharrClient::GetLiveTimeshiftStreamLength()
{
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    if (!m_liveTimeshiftStream.open)
      return -1;
    // See LiveTimeshiftStreamState::fatal's own comment -- totalBytes is
    // whatever it was when the buffer died, which is still the right answer
    // once nothing more is coming; no need to keep re-querying for it.
    if (m_liveTimeshiftStream.fatal)
      return m_liveTimeshiftStream.totalBytes;
  }
  PollLiveManifest();
  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  return m_liveTimeshiftStream.totalBytes;
}

bool DispatcharrClient::GetLiveTimeshiftStreamTimes(LiveTimeshiftStreamTimes& out)
{
  bool fatal = false;
  uint64_t session = 0;
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    if (!m_liveTimeshiftStream.open)
      return false;
    session = m_liveSession;
    // See LiveTimeshiftStreamState::fatal's own comment, and GetLiveTimeshiftStreamLength()'s identical short-circuit
    // just above -- both poll (LengthLiveStream() reaches Length, GetStreamTimes() reaches this one, possibly on
    // different Kodi threads), so without this a confirmed-dead buffer still paid for a doomed throttled network
    // round trip on every single call.
    fatal = m_liveTimeshiftStream.fatal;
  }
  if (!fatal)
    PollLiveManifest();
  // Everything read here, after the poll and under one lock, so begin and end describe the same manifest. False for a
  // stream closed while the poll ran, for one closed and opened again meanwhile (another session's state), and for an
  // open still in its cold start: OpenLiveTimeshiftStream() sets `open` before that wait and the anchor only after
  // it, and a zero start is the one thing Kodi's seek bar cannot take (LiveTimeshiftStreamTimes::startTime).
  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  const auto& stream = m_liveTimeshiftStream;
  if (!stream.open || m_liveSession != session || stream.wallClockAnchor == 0)
    return false;
  const LiveStreamTimesMs range =
      ComputeLiveStreamTimesMs(stream.segments, stream.oldestAvailableSequence, stream.totalDurationMs);
  out.startTime = stream.wallClockAnchor;
  out.beginMs = range.beginMs;
  out.endMs = range.endMs;
  return true;
}

void DispatcharrClient::PollLiveManifest()
{
  uint64_t session = 0;
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    session = m_liveSession;
  }
  // First, and on its own: the refresh below is a plugin action, which a busy task pool can hold for the whole short
  // request timeout, while the file server answers at once (TimeshiftFileServerKeepAlive.h).
  MaybeSendLiveTimeshiftKeepAlive();
  std::string refreshError;
  bool refreshFatal = false;
  RefreshLiveManifest(/*force=*/false, refreshError, &refreshFatal); // throttled, cheap to call often
  if (!refreshFatal)
    return;
  // These polls are all a paused viewer sends. Answered fatal (the buffer was reaped, or replaced by another viewer's
  // start), they used to be dropped, so the resume's first read still sent its overdue heartbeat and registered this
  // viewer on the replacement (confirmed live, docs/CLOSED_ITEMS.md, "The live heartbeat carries no access token").
  // Marked fatal here, the resume's first read answers 0 with the usual notice and sends no heartbeat.
  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  if (!m_liveTimeshiftStream.open || m_liveSession != session || m_liveTimeshiftStream.fatal)
    return;
  m_liveTimeshiftStream.fatal = true;
  kodi::Log(ADDON_LOG_ERROR,
            "pvr.dispatcharr-unofficial: timeshift buffer reported fatal while the stream was polled, giving up: %s",
            refreshError.c_str());
}

void DispatcharrClient::MaybeSendLiveTimeshiftKeepAlive()
{
  SendLiveTimeshiftKeepAlive(/*forTailWait=*/false);
}

bool DispatcharrClient::SendLiveTimeshiftKeepAlive(bool forTailWait)
{
  uint64_t session = 0;
  std::string url, logUrl;
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    if (!m_liveTimeshiftStream.open || m_liveTimeshiftStream.segmentBaseUrl.empty())
      return false;
    const auto now = std::chrono::steady_clock::now();
    if (forTailWait)
    {
      switch (DecideTailWaitFileServerCheck(m_liveTimeshiftStream.fatal, m_liveTimeshiftStream.lastKeepAliveAnsweredAt,
                                            m_liveTimeshiftStream.lastKeepAliveAttemptAt, now))
      {
      case TailWaitFileServerCheck::kKnownAlive:
        return true;
      case TailWaitFileServerCheck::kUnknown:
        return false;
      case TailWaitFileServerCheck::kProbe:
        break;
      }
    }
    else if (!ShouldSendTimeshiftKeepAlive(m_liveTimeshiftStream.fatal, m_liveTimeshiftStream.nextKeepAliveAt, now))
      return false;
    // Claimed before the request goes out: PollLiveManifest() reaches here from both LengthLiveStream() and
    // GetStreamTimes() (possibly on different Kodi threads), and the read thread through its own, so a second caller
    // in the meantime must find nothing due.
    m_liveTimeshiftStream.nextKeepAliveAt = NextTimeshiftKeepAliveDueAt(now, /*answered=*/false);
    m_liveTimeshiftStream.lastKeepAliveAttemptAt = now;
    session = m_liveSession;
    // The playlist, not a segment: it is there for as long as the buffer is, while a segment this viewer knows of can
    // already have rolled off. The plugin names it live.m3u8 under the same route as the segments.
    url = BuildTimeshiftSegmentUrl(m_liveTimeshiftStream.segmentBaseUrl, "live.m3u8", m_liveTimeshiftStream.accessToken,
                                   m_liveTimeshiftStream.viewerId, false);
    logUrl = BuildTimeshiftSegmentUrl(m_liveTimeshiftStream.segmentBaseUrl, "live.m3u8",
                                      m_liveTimeshiftStream.accessToken, m_liveTimeshiftStream.viewerId, true);
  }

  // Its own bound, no longer than the short one: this runs on the thread GetStreamTimes() or Kodi's demuxer read is
  // waiting on (kTimeshiftKeepAliveTimeout).
  const long timeoutMs = std::min<long>(
      ShortRequestTimeoutMs(),
      static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(kTimeshiftKeepAliveTimeout).count()));
  const HeadResult head = Head(url, timeoutMs);
  if (!head.started)
    return false;
  const CURLcode res = static_cast<CURLcode>(head.curlCode);
  const long httpCode = head.httpCode;
  const bool answered = IsTimeshiftKeepAliveAnswered(res == CURLE_OK, httpCode);
  kodi::Log(ADDON_LOG_DEBUG,
            "pvr.dispatcharr-unofficial: MaybeSendLiveTimeshiftKeepAlive: %s -> curlResult=%d httpCode=%ld%s",
            logUrl.c_str(), static_cast<int>(res), httpCode, answered ? "" : " (not refreshed, retrying sooner)");

  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  if (!m_liveTimeshiftStream.open || m_liveSession != session)
    return false;
  const auto done = std::chrono::steady_clock::now();
  m_liveTimeshiftStream.nextKeepAliveAt = NextTimeshiftKeepAliveDueAt(done, answered);
  // Stamped when it ended, so the retry delay of a failed one runs from there, as the periodic schedule's does.
  m_liveTimeshiftStream.lastKeepAliveAttemptAt = done;
  if (answered)
    m_liveTimeshiftStream.lastKeepAliveAnsweredAt = done;
  return answered;
}

int64_t DispatcharrClient::FirstAvailableLiveByteOffset() const
{
  const auto& stream = m_liveTimeshiftStream;
  const size_t index = FirstAvailableLiveSegmentIndex(stream.segments, stream.oldestAvailableSequence);
  return index < stream.segments.size() ? stream.segments[index].byteOffset : 0;
}

int64_t DispatcharrClient::LockedFirstAvailableLiveByteOffset() const
{
  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  return FirstAvailableLiveByteOffset();
}

uint64_t DispatcharrClient::UnchangedLiveManifestPolls() const
{
  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  return m_liveTimeshiftStream.unchangedManifestPolls;
}

void DispatcharrClient::CloseLiveTimeshiftStream()
{
  // Tells the plugin this viewer is done, via StopTimeshiftBuffer() --
  // NOT the unconditional "kill the buffer" it used to be. Two earlier
  // designs were both tried and confirmed live to be real bugs, not just
  // theoretical concerns (see docs/TIMESHIFT.md's "Concurrent viewers"
  // section for the full account of both):
  //
  // 1. Unconditionally stopping the buffer here (the original design):
  //    this Close() had no way to know whether *another* viewer was still
  //    actively reading the same buffer, so it could (and did) kill a
  //    second viewer's playback that had only just started.
  // 2. Not stopping anything at all here, relying purely on the plugin's
  //    own heartbeat-driven idle-timeout reaper to eventually notice no
  //    one's fetching anymore (2 minutes by default then, 30 s now): safe with multiple
  //    viewers, but left a since-abandoned buffer occupying one of a
  //    provider's own concurrent-stream slots for up to that timeout --
  //    confirmed live as a real problem, not just a slow cleanup: with a
  //    provider's small concurrent-stream limit already fully used by
  //    in-progress recordings and a live channel watched then stopped
  //    and immediately switched to a
  //    *different* channel, the new channel failed to start at all
  //    (Dispatcharr still showed the old channel's now-abandoned buffer
  //    as the active last stream) until that timeout finally elapsed.
  //
  // The fix: the plugin now reference-counts viewers per buffer
  // (registered by this viewer's own viewer_id at Open()/
  // StartTimeshiftBuffer() time -- see LiveTimeshiftStreamState::viewerId's
  // own comment). This call deregisters just this viewer; the plugin only
  // actually stops the underlying ffmpeg process once no registered
  // viewers remain, so it's safe to call unconditionally on every Close()
  // regardless of how many other viewers exist, and fast when this really
  // was the last one -- no need to wait out the idle-timeout reaper, which
  // remains only as a backstop for a viewer that disappears without
  // cleanly closing (a crash, a network drop).
  //
  // Deliberately SYNCHRONOUS, not a detached background thread (an earlier
  // version of this fix used one, matching how this call worked before
  // reference counting existed) -- confirmed live this was itself a real
  // bug: switching channels (Kodi calls this Close() then OpenLiveStream()
  // for the new channel, back to back, without waiting on anything of this
  // addon's own) raced a detached call here against the new channel's own
  // Open()/StartTimeshiftBuffer(). With a provider's own concurrent-stream
  // limit already fully used (by in-progress recordings and the channel
  // being switched away from), the new channel's own upstream connection attempt reached
  // Dispatcharr *before* this detached call had actually freed the old
  // channel's slot -- confirmed live: the old channel's stream visibly
  // went down in Dispatcharr's own status a few seconds *after* the new
  // channel had already failed to start and Kodi had already given up and
  // returned to the main menu, not before. `_stop_ffmpeg()` in plugin.py
  // (the thing that actually happens once this call determines no viewers
  // remain) already blocks until the ffmpeg process is confirmed dead
  // (SIGTERM, poll, escalate to SIGKILL after 2s) before its own HTTP
  // response returns -- so calling it synchronously here, and letting
  // Kodi's own sequential Close()-then-Open() calling convention do the
  // rest, is what actually guarantees the old slot is free before the new
  // channel's own Open() ever asks the provider for one. Kodi's calling
  // thread already blocks synchronously on comparable network I/O
  // elsewhere in this same class (every live-timeshift read/seek/manifest
  // call), so this isn't a new category of blocking for it, just this one
  // call site catching up to that same pattern.
  // Copied out so the stop request below (a network call) runs with no lock held.
  bool wasOpen;
  std::string channelUuid, viewerId, accessToken;
  {
    std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
    wasOpen = m_liveTimeshiftStream.open;
    channelUuid = m_liveTimeshiftStream.channelUuid;
    viewerId = m_liveTimeshiftStream.viewerId;
    accessToken = m_liveTimeshiftStream.accessToken;
    // Forgotten from here on: the stop request below can take its whole bound, and a manifest refresh or heartbeat
    // issued meanwhile that still named this viewer would register it again (the plugin re-adds a viewer a heartbeat
    // names, since 0.6.5), leaving it on a buffer with other viewers until the reaper prunes it.
    m_liveTimeshiftStream.viewerId.clear();
  }
  if (wasOpen && !channelUuid.empty())
  {
    std::string stopError;
    StopTimeshiftBuffer(channelUuid, viewerId, accessToken, stopError);
  }

  // The curl mutex first: a segment fetch still in flight finishes before its handle is freed.
  std::lock_guard<std::mutex> curlLock(m_liveCurlMutex);
  std::lock_guard<std::mutex> stateLock(m_liveStateMutex);
  if (m_liveTimeshiftStream.curl)
    curl_easy_cleanup(static_cast<CURL*>(m_liveTimeshiftStream.curl));
  m_liveTimeshiftStream = LiveTimeshiftStreamState();
  ++m_liveSession;
}

} // namespace dispatcharr
