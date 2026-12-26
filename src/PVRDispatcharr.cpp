#include "PVRDispatcharr.h"

#include "AuthBackoff.h"
#include "CatchupSessionRequest.h"
#include "ConnectionReport.h"
#include "ChannelAccess.h"
#include "ChannelGroupFilter.h"
#include "ChannelLineupChange.h"
#include "ChannelNumber.h"
#include "ChannelRenumbering.h"
#include "EpgProgramMatch.h"
#include "EdlDecision.h"
#include "EpgTagUtil.h"
#include "ExceptionGuard.h"
#include "GuideLoad.h"
#include "HostSetting.h"
#include "RealtimeUpdateParser.h"
#include "RecordingParser.h"
#include "RecordingDirectory.h"
#include "RecordingVisibility.h"
#include "RecurringRuleRenewal.h"
#include "RecurringRuleUtil.h"
#include "RecurringRuleWeekdays.h"
#include "RefreshEvents.h"
#include "SeriesRuleMatching.h"
#include "ServerOffsetCrossCheck.h"
#include "Staleness.h"
#include "StreamPropertyUtil.h"
#include "StreamWarmUp.h"
#include "SettingsDuringConstruction.h"
#include "StringUtil.h"
#include "TimeUtil.h"
#include "TimeZoneUtil.h"
#include "TimerRequestBuilder.h"
#include "TimerIdentity.h"
#include "WebSocketClient.h"

#include <kodi/AddonBase.h>
#include <kodi/Filesystem.h>
#include <kodi/General.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <new>
#include <ctime>
#include <exception>
#include <functional>
#include <thread>
#include <utility>

using namespace dispatcharr;

namespace
{

// Stores `value` in `field`, true when that changed it: OnAddonSettingChanged()'s test for a connection setting that
// really changed, since Kodi delivers same-value notifications too (see m_lastAppliedConfig's comment).
template <typename T> bool StoreIfChanged(T& field, T value)
{
  const bool changed = !(value == field);
  field = std::move(value);
  return changed;
}

// The handler of every PVR override's function-try-block: logs what escaped, then the override answers the failure
// value Kodi already handles (PVR_ERROR_FAILED, false, -1). Kodi's thunks catch nothing, so this is the last point in
// the addon's own code an exception can be stopped (ExceptionGuard.h); a thunk that allocates after the override has
// returned, such as the stream-property copy, is outside it. Never throws: a log line that cannot be written is
// dropped.
void LogEscapedException(const char* call) noexcept
{
  try
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: %s failed with an exception: %s", call,
              DescribeCurrentException());
  }
  catch (...)
  {
  }
}

// Shared by the destructor for each of the three background threads below:
// set the stop flag under its mutex, wake it, then join.
void StopWorkerThread(std::mutex& mutex, std::atomic<bool>& stopFlag, std::condition_variable& cv, std::thread& thread)
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stopFlag = true;
  }
  cv.notify_all();
  if (thread.joinable())
    thread.join();
}

// Runs one of the long-lived worker loops so that an exception cannot leave it: an exception out of a
// std::thread body is std::terminate, which takes the whole Kodi process down (found by the 2026-10-04
// second hardening sweep -- an unparseable API response used to be one; the body parse is guarded now,
// but each of these loops makes dozens of calls into code that can throw, bad_alloc included). On one
// the loop is logged, left, and entered again after a pause that watches the stop flag, so a persistent
// fault retries every 30 s instead of spinning and shutdown is never held up by the pause.
void RunGuardedWorker(const char* name, const std::atomic<bool>& stopFlag, const std::function<void()>& body)
{
  while (true)
  {
    try
    {
      body();
      return;
    }
    catch (const std::exception& e)
    {
      kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: the %s thread hit an exception and restarts: %s", name,
                e.what());
    }
    catch (...)
    {
      kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: the %s thread hit an unknown exception and restarts",
                name);
    }
    for (int i = 0; i < 30 && !stopFlag.load(); ++i)
      std::this_thread::sleep_for(std::chrono::seconds(1));
    if (stopFlag.load())
      return;
  }
}

// What m_apiKeyOwnerHost actually stores (added 2026-09-27, a 48th-pass
// audit, fixing a real, confirmed gap found via a project-wide review,
// not itself independently reproduced): the API-key owner comparison used
// to compare only host and username, so switching to a *different*
// Dispatcharr instance reachable on the same host but a different port
// or scheme (two containers on 127.0.0.1 at different ports, a staging
// instance) with the same username kept treating the old instance's key
// as already belonging to the new one -- an API key never expires on its
// own, unlike a host/username mismatch caught by the existing check, so
// this gap was worse in that respect: OpenRecordedStream() skipped
// regeneration entirely (ownership already marked verified), silently
// sending the *previous* server's key to the *new* one in `X-API-Key`
// until it self-healed via a 401. Folding port/scheme into the same
// stored identity closes this the same minimal way the host/username
// check itself already works, without the bigger "read the server's own
// current key" redesign OPEN_ITEMS.md's own related entry already
// defers.
std::string ComputeApiKeyOwnerServer(const Config& config)
{
  return (config.useHttps ? "https://" : "http://") + config.host + ":" + std::to_string(config.port);
}

// The connection the client really makes for the settings as typed (NormalizeHostSetting()). Only the client and the
// API key's owner stamp use it: m_lastAppliedConfig stays as typed, because Kodi's deliveries are compared with it and
// a corrected host, port or scheme there would read as a change, and so a restart, at every save.
Config EffectiveConfig(Config typed)
{
  const HostSetting address = NormalizeHostSetting(typed.host);
  typed.host = address.host;
  if (address.port > 0)
    typed.port = address.port;
  // Never the other way: http:// in the Host field does not turn off a "Use HTTPS" the user switched on.
  if (address.https)
    typed.useHttps = true;
  return typed;
}

// The fields of a rule an edit is diffed on, name as the server has it.
RecurringRuleFields EditableFieldsOf(const RecurringRule& rule)
{
  RecurringRuleFields f;
  f.channelId = rule.channelId;
  f.name = rule.name;
  f.daysOfWeek = rule.daysOfWeek;
  f.startTimeOfDaySeconds = rule.startTimeOfDaySeconds;
  f.endTimeOfDaySeconds = rule.endTimeOfDaySeconds;
  f.startDate = rule.startDate;
  f.enabled = rule.enabled;
  return f;
}

} // namespace

dispatcharr::Config PVRDispatcharr::LoadConfigFromSettings() const
{
  Config config;
  config.host = kodi::addon::GetSettingString("host", "127.0.0.1");
  config.port = kodi::addon::GetSettingInt("port", 9191);
  config.useHttps = kodi::addon::GetSettingBoolean("use_https", false);
  config.username = kodi::addon::GetSettingString("username", "");
  config.password = kodi::addon::GetSettingString("password", "");
  config.verifySsl = kodi::addon::GetSettingBoolean("verify_ssl", true);
  config.timeoutSeconds = kodi::addon::GetSettingInt("timeout", 30);
  config.apiKey = kodi::addon::GetSettingString("api_key", "");
  return config;
}

int PVRDispatcharr::EffectiveRecurringRuleUtcOffsetMinutes(time_t at) const
{
  std::string zone = kodi::addon::GetSettingString("recurring_rule_timezone", "manual");
  if (zone != "manual")
  {
    int computed = 0;
    if (dispatcharr::ComputeKnownZoneOffsetMinutes(zone, at, computed))
    {
      dispatcharr::ServerOffsetOverride serverOverride;
      {
        std::lock_guard<std::mutex> lock(m_serverOffsetMutex);
        // An override learnt for another zone is not this one's (UpdateServerOffsetCrossCheck() has not run for the
        // new setting yet).
        if (m_serverOffsetTracker.zone == zone)
          serverOverride = m_serverOffsetTracker.active;
      }
      int legacy = computed;
      if (serverOverride.mode == dispatcharr::ServerOffsetOverride::Mode::kLegacyZoneData)
        dispatcharr::ComputeKnownZoneOffsetMinutes(zone, at, legacy, /*applyZoneRuleChanges=*/false);
      return dispatcharr::ApplyServerOffsetOverride(serverOverride, computed, legacy);
    }
  }
  return m_recurringRuleUtcOffsetMinutes;
}

void PVRDispatcharr::UpdateServerOffsetCrossCheck(const std::vector<dispatcharr::Recording>& recordings,
                                                  const std::vector<RecurringRule>& recurringRules)
{
  const std::string zone = kodi::addon::GetSettingString("recurring_rule_timezone", "manual");
  dispatcharr::ServerOffsetJudgement judgement;
  if (zone != "manual")
  {
    std::map<int, int> ruleStartTimeOfDay;
    for (const RecurringRule& rule : recurringRules)
      ruleStartTimeOfDay[rule.id] = rule.startTimeOfDaySeconds;
    std::vector<dispatcharr::OccurrenceRef> occurrences;
    occurrences.reserve(recordings.size());
    for (const Recording& rec : recordings)
      occurrences.push_back({rec.recurringRuleId, rec.startTime});
    constexpr size_t kMaxSamples = 6;
    const auto samples = dispatcharr::SelectOffsetSamples(occurrences, ruleStartTimeOfDay, time(nullptr), kMaxSamples);
    judgement = dispatcharr::JudgeServerOffset(
        [&zone](time_t at, int& out) { return dispatcharr::ComputeKnownZoneOffsetMinutes(zone, at, out); },
        [&zone](time_t at, int& out)
        { return dispatcharr::ComputeKnownZoneOffsetMinutes(zone, at, out, /*applyZoneRuleChanges=*/false); }, samples);
  }
  dispatcharr::ServerOffsetChange change;
  dispatcharr::ServerOffsetOverride active;
  {
    std::lock_guard<std::mutex> lock(m_serverOffsetMutex);
    change = dispatcharr::UpdateServerOffsetTracker(m_serverOffsetTracker, zone, judgement);
    active = m_serverOffsetTracker.active;
  }
  using Change = dispatcharr::ServerOffsetChange;
  if (change == Change::kCleared)
    kodi::Log(ADDON_LOG_INFO,
              "pvr.dispatcharr-unofficial: no longer adjusting recurring-rule times for a difference between "
              "Dispatcharr's clock and the %s zone table",
              zone.c_str());
  else if (change == Change::kActivated || change == Change::kChanged)
  {
    using Mode = dispatcharr::ServerOffsetOverride::Mode;
    const std::string how =
        active.mode == Mode::kLegacyZoneData
            ? "the zone's rules as they were before 2026 (its time zone data is older than the table)"
            : "a " + dispatcharr::FormatUtcOffsetMinutes(active.tableOffsetMinutes + active.deltaMinutes) +
                  " offset where the table gives " + dispatcharr::FormatUtcOffsetMinutes(active.tableOffsetMinutes);
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: Dispatcharr schedules its recurring rules with %s, not what this addon's %s "
              "zone table gives; using what Dispatcharr applies",
              how.c_str(), zone.c_str());
    kodi::QueueNotification(QUEUE_WARNING, "",
                            "Dispatcharr's clock rules differ from this addon's table for its time zone; recurring "
                            "timers use the offset Dispatcharr actually applies.");
  }
}

bool PVRDispatcharr::SyncTimezoneFromDispatcharr(bool* zoneChangedOut)
{
  if (zoneChangedOut)
    *zoneChangedOut = false;
  // Same self-heal-on-every-startup reasoning as the constructor's own
  // recording_pre/post_offset_minutes padding sync (PVRDispatcharr.cpp's
  // own comment there). Dispatcharr's own configured IANA timezone name
  // is always surfaced as a read-only reference. When that zone is one
  // of the short list
  // dispatcharr::ComputeKnownZoneOffsetMinutes() knows the DST rules
  // for, recurring_rule_timezone is auto-selected to match it, the same
  // authoritative "Dispatcharr's real value wins" way the padding settings
  // already work -- not just a suggestion, since a stale manual
  // offset silently makes recurring timers fire at the wrong time. Note
  // this only picks the *zone*, not a numeric offset: the actual offset is
  // computed live wherever it's actually needed (see
  // EffectiveRecurringRuleUtcOffsetMinutes()), so it can never go stale
  // across a DST transition the way pre-computing it once here would --
  // that was a real gap in an earlier version of this sync. Any zone
  // outside the known list leaves recurring_rule_timezone at "manual" (the
  // default), falling back to the existing plain manual offset entry, or at
  // a listed zone the user picked for it --
  // this addon still can't derive an arbitrary zone's current offset
  // without bundling a real timezone database (see docs/RECURRING_RULES.md
  // for why that was deliberately ruled out).
  //
  // Returns whether the sync itself succeeded (a real answer was read
  // from Dispatcharr), regardless of which zone it resolved to -- callers
  // use this to decide whether it's still worth retrying later, not to
  // judge the zone choice itself.
  std::string timeZone, tzError;
  if (!m_client.GetSystemTimeZone(timeZone, tzError))
  {
    if (m_debugLogging)
    {
      kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: could not read Dispatcharr's system timezone: %s",
                tzError.c_str());
    }
    return false;
  }

  // The dropdown only knows a zone by its modern name, while Dispatcharr's web
  // UI can store an older spelling (Asia/Calcutta): select the canonical one,
  // or "manual" for a zone the table has no rules for, unless the user picked a
  // listed one for it by hand --
  // dispatcharr::DesiredRecurringRuleTimezoneSetting() (TimeZoneUtil.h, tested).
  bool known = false;
  const std::string desiredZoneSetting = dispatcharr::DesiredRecurringRuleTimezoneSetting(
      timeZone, time(nullptr), &known, kodi::addon::GetSettingString("recurring_rule_timezone", "manual"),
      kodi::addon::GetSettingString("dispatcharr_timezone_info", ""));
  const SettingWrite zoneWrite = WriteSettingChecked("recurring_rule_timezone", desiredZoneSetting, "manual");
  if (zoneWrite == SettingWrite::kBlocked)
    return false;
  if (zoneWrite != SettingWrite::kUnchanged)
  {
    // Only worth the extra authenticated request (GetSupportedTimezones()
    // -- see its own comment) when there's actually something to debug
    // and someone's turned debug logging on to see it: distinguishes "a
    // real IANA zone, this addon just has no DST rule for it" from "not
    // a recognized zone at all", which matters for telling a genuinely
    // unusual Dispatcharr misconfiguration apart from this addon's own,
    // deliberately narrow zone coverage (see kKnownTimeZones's comment).
    std::string zoneKindNote = known ? "known zone" : "unrecognized zone, falling back to manual offset entry";
    if (!known && m_debugLogging)
    {
      std::vector<std::string> supported;
      std::string tzListError;
      if (m_client.GetSupportedTimezones(supported, tzListError))
      {
        bool realZone = std::find(supported.begin(), supported.end(), timeZone) != supported.end();
        zoneKindNote = realZone ? "a real IANA zone, but this addon has no DST rule for it yet -- falling "
                                  "back to manual offset entry"
                                : "not a recognized IANA zone at all (per Dispatcharr's own timezone list) "
                                  "-- falling back to manual offset entry";
      }
    }
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: setting recurring_rule_timezone=%s (%s)",
              desiredZoneSetting.c_str(), zoneKindNote.c_str());
    // Read back rather than assumed (WriteSettingChecked()). Kodi's UpdateSettingInActiveDialog()
    // routes this write into the open settings dialog's own pending value
    // when that dialog is showing this addon, and drops it if the dialog is
    // then cancelled -- and since this returns true once Dispatcharr's answer
    // was read, the caller would latch m_timezoneSynced and never retry,
    // leaving every recurring rule scheduled with the wrong zone for the
    // session. Not synced yet, then: the background thread tries again, and
    // the write lands once no dialog is in the way.
    if (zoneWrite == SettingWrite::kDropped)
    {
      kodi::Log(ADDON_LOG_DEBUG,
                "pvr.dispatcharr-unofficial: recurring_rule_timezone write didn't land (settings dialog open?) -- "
                "will retry");
      return false;
    }
    if (zoneChangedOut)
      *zoneChangedOut = true;
  }
  // Last, once the zone setting stands: the decision above reads it as the zone that setting was synced against, so
  // written first, a zone write that did not land would leave the old server zone's selection looking like the user's
  // own pick on the retry. This one has to land too, since that decision and the notice below read it: dropped (the
  // settings dialog open, then cancelled) or blocked (m_settingsWritesHeld), it is tried again.
  const SettingWrite infoWrite = WriteSettingChecked("dispatcharr_timezone_info", timeZone, std::string());
  if (infoWrite == SettingWrite::kBlocked || infoWrite == SettingWrite::kDropped)
    return false;
  if (RecurringRuleOffsetUnset())
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: no clock rules for Dispatcharr's time zone (%s) and the manual offset is 0: "
              "recurring timers are treated as if the server were on UTC until the offset is set in the settings",
              timeZone.c_str());
  return true;
}

bool PVRDispatcharr::RecurringRuleOffsetUnset() const
{
  return dispatcharr::IsRecurringRuleOffsetUnset(kodi::addon::GetSettingString("dispatcharr_timezone_info", ""),
                                                 kodi::addon::GetSettingString("recurring_rule_timezone", "manual"),
                                                 kodi::addon::GetSettingInt("recurring_rule_utc_offset_minutes", 0));
}

void PVRDispatcharr::WarnIfRecurringRuleOffsetUnset()
{
  // When a recurring timer is saved, not at every start: most accounts on such a server have no recurring timers.
  if (!RecurringRuleOffsetUnset() || m_warnedRecurringRuleOffsetUnset.exchange(true))
    return;
  kodi::QueueNotification(QUEUE_WARNING, "",
                          "This recurring timer may record at the wrong time: set the manual timezone offset for "
                          "recurring timers in the addon's settings.");
}

// Defined with the other state files below.
static bool WriteStateFileAtomically(const std::string& path, const std::string& text);
static bool ReadStateFile(const std::string& path, std::string& text);
static bool SaveStateFile(const char* name, const std::string& text);

bool PVRDispatcharr::SyncDvrPaddingFromDispatcharr(ConstructionPadding* construction)
{
  // Dispatcharr's recording pre/post padding is genuinely global-only --
  // no per-timer override exists server-side (confirmed against its own
  // source) -- so rather than a Kodi per-timer margin UI, which would
  // misleadingly imply a per-timer effect Dispatcharr doesn't have, this
  // is surfaced as a plain settings-screen value that mirrors
  // Dispatcharr's real global setting directly. Synced FROM Dispatcharr
  // on startup -- and retried by the background thread until it has
  // worked once (RetryDeferredServerSyncs(); it used to be tried exactly
  // once, so a Dispatcharr that wasn't reachable yet at Kodi startup left
  // the displayed padding wrong for the whole session) -- so Kodi's
  // display doesn't stay stale relative to a change made another way
  // (Dispatcharr's own web UI, a different Kodi install sharing the
  // account). Same self-heal reasoning as the API key, just reading
  // instead of generating. Only actually rewrites Kodi's own persisted
  // setting if the value is genuinely different, so a normal restart with
  // nothing changed doesn't churn OnAddonSettingChanged() for no reason.
  //
  // Returns true once Kodi's own storage holds what Dispatcharr reports.
  // False when Dispatcharr couldn't be asked, or when a write didn't land:
  // a real server value above settings.xml's 1440-minute cap is rejected
  // by Kodi's own CSettingInt::CheckValidity() with nothing returned to
  // say so, and an addon-initiated SetSetting*() made while this addon's
  // settings dialog is open is discarded if that dialog is cancelled.
  int pre = 0, post = 0;
  std::string offsetError;
  uint64_t editSeqAtStart = 0;
  {
    std::lock_guard<std::mutex> lock(m_paddingPushMutex);
    editSeqAtStart = m_paddingPush.nextSeq;
  }
  // At construction, a side whose Kodi value moved since the constructor began was saved by the user meanwhile, and is
  // pushed by the constructor whether or not the server could be read.
  auto noteConstructionEdits = [construction]()
  {
    if (!construction)
      return;
    // Read the way the baseline was (an unreadable setting is -1, never an edit; see DecidePaddingSyncSide()).
    const int storedPre = kodi::addon::GetSettingInt("recording_pre_offset_minutes", -1);
    const int storedPost = kodi::addon::GetSettingInt("recording_post_offset_minutes", -1);
    if (storedPre >= 0 && storedPre != construction->preAtStart)
      construction->preEdit = storedPre;
    if (storedPost >= 0 && storedPost != construction->postAtStart)
      construction->postEdit = storedPost;
  };
  if (!m_client.GetDvrOffsetMinutes(pre, post, offsetError))
  {
    if (m_debugLogging)
    {
      kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: could not read Dispatcharr's DVR padding settings: %s",
                offsetError.c_str());
    }
    noteConstructionEdits();
    return false;
  }
  {
    // A padding edit made meanwhile (or one whose push is still queued or in flight) is newer than
    // what was just read; writing the server's value over Kodi's setting would revert it, and seed
    // the spurious-change guard below with the old value. Tried again next cycle.
    std::lock_guard<std::mutex> lock(m_paddingPushMutex);
    if (!dispatcharr::IsSafeToSyncPaddingFromServer(m_paddingPush, editSeqAtStart))
    {
      if (m_debugLogging)
      {
        kodi::Log(ADDON_LOG_DEBUG,
                  "pvr.dispatcharr-unofficial: DVR padding sync deferred, an edit is pending or was just made");
      }
      noteConstructionEdits();
      return false;
    }
  }

  // m_lastApplied* is set to the value BEFORE each write: Kodi re-delivers
  // settings to OnAddonSettingChanged() after one, and a delivery that finds
  // a value differing from m_lastApplied* pushes it to Dispatcharr -- here,
  // that would push Dispatcharr's own value straight back at it.
  //
  // A save landing between the read and the write here is still overwritten: at construction nothing else tells it
  // apart, and the window is one setting read long, not the request this used to be.
  for (const bool isPre : {true, false})
  {
    const char* id = isPre ? "recording_pre_offset_minutes" : "recording_post_offset_minutes";
    const int server = isPre ? pre : post;
    const int stored = kodi::addon::GetSettingInt(id, -1);
    std::optional<int> atStart;
    if (construction)
      atStart = isPre ? construction->preAtStart : construction->postAtStart;
    switch (dispatcharr::DecidePaddingSyncSide(server, stored, atStart))
    {
    case dispatcharr::PaddingSyncSide::kLeave:
      break;
    case dispatcharr::PaddingSyncSide::kWriteServer:
      // Held back: Kodi's value stays, so the check at the end reports this as not synced (SettingsWritesBlocked()).
      if (SettingsWritesBlocked())
        break;
      (isPre ? m_lastAppliedPreOffsetMinutes : m_lastAppliedPostOffsetMinutes) = server;
      kodi::addon::SetSettingInt(id, server);
      break;
    case dispatcharr::PaddingSyncSide::kUserEdit:
      (isPre ? construction->preEdit : construction->postEdit) = stored;
      break;
    }
  }
  // Seeds OnAddonSettingChanged()'s own spurious-renotification guard
  // (see m_lastAppliedPreOffsetMinutes's own comment) with what Kodi's
  // own setting storage actually now holds -- read back *after* the
  // write attempt above, not Dispatcharr's own server value directly.
  // Fix for a real, confirmed bug found via a project-wide review (a
  // 27th-pass audit), confirmed against Kodi's own real source: a real
  // server-side value above the settings.xml cap (Dispatcharr's own DVR
  // settings form sets no maximum at all) makes `SetSettingInt()` above a
  // silent no-op, and seeding m_lastApplied* from the server's own
  // out-of-range value left it disagreeing with what Kodi's storage
  // *actually* has -- so the very next re-delivery of every setting read
  // Kodi's real value as "changed" from the wrongly-seeded baseline and
  // PATCHed it back to Dispatcharr, silently destroying the user's real,
  // intentional server-side padding with no user action needed.
  const int storedPre = kodi::addon::GetSettingInt("recording_pre_offset_minutes", pre);
  const int storedPost = kodi::addon::GetSettingInt("recording_post_offset_minutes", post);
  m_lastAppliedPreOffsetMinutes = storedPre;
  m_lastAppliedPostOffsetMinutes = storedPost;
  // The check above was made before the writes, under a lock they cannot hold (Kodi re-delivers the settings from
  // inside SetSettingInt()). An edit that landed in between may have just been overwritten with the server's older
  // value, so this does not count as synced: the next cycle waits for that edit's push and reads the server again.
  {
    std::lock_guard<std::mutex> lock(m_paddingPushMutex);
    if (!dispatcharr::IsSafeToSyncPaddingFromServer(m_paddingPush, editSeqAtStart))
      return false;
  }
  return storedPre == pre && storedPost == post;
}

void PVRDispatcharr::StartPaddingPush(bool isPre, int value)
{
  // Numbered here, on the thread the edit arrives on, so the order is the
  // order the user made them in, not the order the pushes happen to finish
  // (see PendingPaddingPush).
  uint64_t editSeq = 0;
  {
    std::lock_guard<std::mutex> lock(m_paddingPushMutex);
    editSeq = dispatcharr::BeginPaddingEdit(m_paddingPush, isPre, value);
  }
  // Not blocking whatever thread Kodi delivers SetSetting() on for this
  // real network round-trip (unlike every other branch there, a plain
  // in-memory write). Tracked via TrackDetachedThread() rather than
  // .detach()'d outright so the destructor can still join it -- see
  // m_detachedThreads's own comment.
  //
  // A push that fails (a network blip, Dispatcharr unreachable at the
  // exact moment of the save) is kept as pending and retried by the
  // background thread (RetryDeferredServerSyncs()). Corrected
  // 2026-09-26 (a 21st-pass audit) that the next restart is NOT a
  // natural retry: the constructor's sync-from-Dispatcharr reads the
  // server's own real value and overwrites Kodi's local setting to match
  // it, so a push that never arrived was silently reverted in Kodi's UI.
  TrackDetachedThread(
      [this, isPre, value, editSeq]()
      {
        std::string offsetError;
        // The result is applied while the client still holds its DVR-settings mutex, so results
        // are applied in the order the requests reached the server -- see SetDvrOffsetMinutes().
        bool resultApplied = false;
        auto apply = [this, isPre, value, editSeq, &resultApplied](bool pushOk)
        {
          std::lock_guard<std::mutex> lock(m_paddingPushMutex);
          dispatcharr::ApplyDirectPaddingPushResult(m_paddingPush, isPre, value, editSeq, pushOk);
          resultApplied = true;
        };
        bool ok = false;
        try
        {
          ok = isPre ? m_client.SetDvrOffsetMinutes(&value, nullptr, offsetError, apply)
                     : m_client.SetDvrOffsetMinutes(nullptr, &value, offsetError, apply);
        }
        catch (...)
        {
          // An exception out of the request (an allocation failure, a system_error) skips the
          // result callback, which would leave this edit counted as in flight for good and defer
          // the startup padding sync forever (see PendingPaddingPush::inFlightEdits). Report it
          // as a failed push, so the edit is parked for the background retry, then let it go on.
          if (!resultApplied)
            apply(false);
          throw;
        }
        if (!ok)
          kodi::Log(ADDON_LOG_ERROR,
                    "pvr.dispatcharr-unofficial: failed to update Dispatcharr's DVR padding (will retry): %s",
                    offsetError.c_str());
      },
      /*runInlineIfThreadFails=*/true);
}

void PVRDispatcharr::HandOffPaddingEdit(bool isPre, const dispatcharr::Config& target)
{
  // A file in the addon's user directory, not a setting: this runs inside OnAddonSettingChanged(), where a setting
  // write deadlocks (see its connection branch's comment).
  std::lock_guard<std::mutex> lock(m_paddingHandoffMutex);
  m_paddingHandoff.host = target.host;
  m_paddingHandoff.port = target.port;
  m_paddingHandoff.useHttps = target.useHttps;
  m_paddingHandoff.username = target.username;
  (isPre ? m_paddingHandoff.pre : m_paddingHandoff.post) = true;
  if (SaveStateFile("padding_handoff.json", dispatcharr::SerializePaddingHandoff(m_paddingHandoff)))
  {
    kodi::Log(ADDON_LOG_INFO,
              "pvr.dispatcharr-unofficial: the DVR padding was changed together with a setting that restarts the "
              "addon; it will be saved to Dispatcharr once the addon has restarted");
  }
  else
  {
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: could not keep the DVR padding change for after the restart; the server's "
              "own padding will show then");
  }
}

// Whether `now` differs from `applied` in a setting OnAddonSettingChanged() answers ADDON_STATUS_NEED_RESTART for. The
// API key is left out: the constructor writes it itself, and a key the user enters is delivered after the padding.
static bool RestartSettingsDiffer(const dispatcharr::Config& applied, const dispatcharr::Config& now,
                                  bool appliedRealtime, bool nowRealtime)
{
  return applied.host != now.host || applied.port != now.port || applied.useHttps != now.useHttps ||
         applied.username != now.username || applied.password != now.password || applied.verifySsl != now.verifySsl ||
         applied.timeoutSeconds != now.timeoutSeconds || appliedRealtime != nowRealtime;
}

void PVRDispatcharr::OnRegistered(bool settingsSaveMissed)
{
  // The settings the constructor held back (m_settingsWritesHeld) are written on a thread of their own, started on the
  // way out (declared first, so it runs last, after the padding below is released and can be synced too). Not when a
  // save came in during construction: their re-delivery would bring in that save, and a restart it asks for, before
  // Kodi has finished loading the client, so RequestSettingsRedelivery() releases them when it is safe.
  struct ReleaseHeldWrites
  {
    PVRDispatcharr& self;
    bool release;
    ~ReleaseHeldWrites()
    {
      if (!release)
        return;
      try
      {
        self.ReleaseHeldSettingsWrites();
      }
      catch (...)
      {
      }
    }
  } releaseWrites{*this, !settingsSaveMissed};
  // However this ends, even by an exception, the background thread's padding sync is not held off for good.
  struct ReleaseHold
  {
    std::atomic<bool>& unsettled;
    ~ReleaseHold()
    {
      unsettled = false;
    }
  } release{m_constructionPaddingUnsettled};
  if (!m_constructionPaddingUnsettled)
    return;
  // Read before the lock: nothing holding it may call into Kodi's settings (see m_constructionPaddingMutex).
  //
  // The save that brought the padding may also have changed the server, the account or another setting the re-delivery
  // restarts this instance for (or a delivery since has already done so): then the padding is the next instance's to
  // push (docs/CLOSED_ITEMS.md, "Changing the server and the DVR padding in one save writes the padding to the server
  // being left").
  const dispatcharr::Config now = LoadConfigFromSettings();
  const bool nowRealtime = kodi::addon::GetSettingBoolean("enable_realtime_updates", m_constructionRealtimeUpdates);
  std::lock_guard<std::mutex> lock(m_constructionPaddingMutex);
  ConstructionPadding& construction = m_constructionPadding;
  if (!construction.preEdit && !construction.postEdit)
    return; // settled by a delivery
  if (!settingsSaveMissed)
  {
    // Nothing was saved: Kodi's settings dialog, still open, shows a value the user may yet cancel. Its save, if it
    // comes, is delivered as an edit against what was applied before.
    if (construction.preEdit)
      m_lastAppliedPreOffsetMinutes = construction.preAtStart;
    if (construction.postEdit)
      m_lastAppliedPostOffsetMinutes = construction.postAtStart;
  }
  else
  {
    const bool restartFollows = m_restartPending || RestartSettingsDiffer(m_constructionConfig, now,
                                                                          m_constructionRealtimeUpdates, nowRealtime);
    if (restartFollows)
      m_restartPending = true;
    for (const bool isPre : {true, false})
    {
      const std::optional<int>& edit = isPre ? construction.preEdit : construction.postEdit;
      if (!edit)
        continue;
      if (restartFollows)
      {
        HandOffPaddingEdit(isPre, now);
      }
      else
      {
        kodi::Log(ADDON_LOG_INFO,
                  "pvr.dispatcharr-unofficial: saving the DVR padding changed while the addon was starting");
        StartPaddingPush(isPre, *edit);
      }
    }
  }
  construction.preEdit.reset();
  construction.postEdit.reset();
}

void PVRDispatcharr::TakePaddingHandoff()
{
  const std::string path = kodi::addon::GetUserPath("padding_handoff.json");
  if (!kodi::vfs::FileExists(path, false))
    return;
  std::string text;
  ReadStateFile(path, text); // one that cannot be opened is taken (deleted) all the same
  // Taken once, whatever it holds: a failed push is retried in memory like any other edit, and a file left behind
  // would push the same edit again at every start, over a value changed on the server since.
  kodi::vfs::DeleteFile(path);
  kodi::vfs::DeleteFile(path + ".tmp"); // an unfinished save of an older one, which the next save would put in place
  dispatcharr::PaddingHandoff handoff;
  if (!dispatcharr::ParsePaddingHandoff(text, handoff) || !handoff.Any())
    return;
  if (!dispatcharr::PaddingHandoffAppliesTo(handoff, m_lastAppliedConfig.host, m_lastAppliedConfig.port,
                                            m_lastAppliedConfig.useHttps, m_lastAppliedConfig.username))
  {
    kodi::Log(ADDON_LOG_INFO, "pvr.dispatcharr-unofficial: dropping a DVR padding change kept for a server or account "
                              "that is no longer the one configured");
    return;
  }
  kodi::Log(ADDON_LOG_INFO,
            "pvr.dispatcharr-unofficial: saving the DVR padding changed together with a setting that restarted the "
            "addon");
  for (const bool isPre : {true, false})
  {
    if (!(isPre ? handoff.pre : handoff.post))
      continue;
    const int value =
        kodi::addon::GetSettingInt(isPre ? "recording_pre_offset_minutes" : "recording_post_offset_minutes", -1);
    if (value < 0)
      continue; // unreadable: the sync from the server fills it in
    (isPre ? m_lastAppliedPreOffsetMinutes : m_lastAppliedPostOffsetMinutes) = value;
    StartPaddingPush(isPre, value);
  }
}

bool PVRDispatcharr::SyncAdminStatusFromDispatcharr()
{
  // Gates recording_pre_offset_minutes/recording_post_offset_minutes (see
  // settings.xml's own comment there) via the read-only-reference
  // dispatcharr_is_admin setting, since Dispatcharr itself rejects a padding
  // write from a non-admin account (see IsCurrentUserAdmin()'s own comment
  // for how this was confirmed to be the exact same permission check).
  // Deliberately fails OPEN (leaves dispatcharr_is_admin at its default
  // `true`, i.e. not greyed out) when the check itself fails -- e.g.
  // Dispatcharr unreachable at startup -- rather than failing closed: a
  // false negative here just reproduces today's pre-this-feature behavior
  // (the save still fails server-side for a genuine non-admin), while a
  // false positive greying it out would strand a real admin looking at a
  // disabled field with no explanation. Retried by the background thread
  // until it has answered once (RetryDeferredServerSyncs()).
  bool isAdmin = true;
  std::string adminError;
  if (!m_client.IsCurrentUserAdmin(isAdmin, adminError))
  {
    if (m_debugLogging)
    {
      kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: could not check Dispatcharr admin status: %s",
                adminError.c_str());
    }
    return false;
  }

  // Checked again once the instance is registered (m_settingsWritesHeld) when blocked. Read back: a flag left at the
  // wrong value by a dropped write would never be written again once this reported success.
  switch (WriteSettingChecked("dispatcharr_is_admin", isAdmin, true))
  {
  case SettingWrite::kBlocked:
    return false;
  case SettingWrite::kDropped:
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: dispatcharr_is_admin write didn't land (settings dialog open?) -- will "
              "retry");
    return false;
  case SettingWrite::kUnchanged:
  case SettingWrite::kWritten:
    break;
  }

  // live_timeshift_mode's own dropdown can't be restricted the way the
  // padding settings above are -- confirmed against Kodi's own source
  // (xbmc/settings/lib/SettingDefinitions.h's IntegerSettingOption/
  // TranslatableIntegerSettingOption) that a single list/option control
  // has no per-option enable/disable concept at all, only the
  // whole-setting <dependencies> mechanism used elsewhere in this file
  // -- and disabling the *whole* dropdown would incorrectly block Off/
  // Local too, which need no admin account. So this is a one-time
  // warning instead of a UI restriction: without it, a non-admin account
  // with Server-side configured would just silently hard-fail every live
  // channel via OpenLiveStream() (see its own comment), with nothing but a
  // kodi.log line explaining why.
  if (m_liveTimeshiftMode == kLiveTimeshiftServer && !isAdmin)
  {
    kodi::QueueNotification(QUEUE_WARNING, "",
                            "Live TV pause/rewind is set to Server-side, but this Dispatcharr account "
                            "isn't an admin -- live channels will fail to play. Switch to Off or Local, "
                            "or use an admin account.");
  }
  return true;
}

bool PVRDispatcharr::SyncDvrAccessFromDispatcharr()
{
  // A view-only account (Dispatcharr's own default for a Standard user nobody
  // configured) is refused every create/update/delete/stop/rename the DVR actions
  // make, so GetCapabilities() stops advertising them -- Kodi then hides the Record
  // button, the Timers window and the delete/rename actions instead of offering
  // things that can only fail. Fails OPEN when the level can't be read, for the
  // same reason SyncAdminStatusFromDispatcharr() does: Dispatcharr's own check
  // stays authoritative either way, and a false "view-only" would strand a real
  // admin with no explanation. Retried by the background thread until it answers.
  //
  // A level learned only on a later retry (Dispatcharr unreachable at startup) still
  // reaches Kodi: the connection report is held until the level is known, and Kodi
  // re-reads GetCapabilities() when the state becomes CONNECTED (confirmed live
  // 2026-10-13: Record, Edit and Delete left the menus with no restart).
  //
  // An answer without a usable level settles it too, failing open (DvrAccessFromAnsweredUserJson()): retrying gets the
  // same answer, and the held report would leave Kodi showing the server as unreachable for the whole session.
  DvrAccess access = DvrAccess::kManage;
  bool levelKnown = true;
  std::string accessError;
  if (!m_client.GetCurrentUserDvrAccess(access, levelKnown, accessError))
  {
    if (m_debugLogging)
    {
      kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: could not read the account's DVR access level: %s",
                accessError.c_str());
    }
    return false;
  }
  if (!levelKnown)
  {
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: Dispatcharr's account details carry no user_level -- recording, deleting "
              "and renaming stay offered, and Dispatcharr's own permission checks decide");
  }
  const bool canManage = dispatcharr::CanManageDvr(access);
  m_dvrManageAllowed = canManage;
  if (!canManage)
  {
    kodi::Log(ADDON_LOG_INFO,
              "pvr.dispatcharr-unofficial: this account's DVR access is %s -- recording, deleting and renaming are "
              "not offered",
              access == DvrAccess::kNone ? "none" : "view-only");
  }
  return true;
}

bool PVRDispatcharr::SyncCatchupFlagsFromDispatcharr()
{
  // See m_catchupEnabledGlobally's own comment: both fail open, and both are
  // retried by the background thread until each has answered once.
  std::string catchupError;
  bool global = m_catchupEnabledGlobally;
  bool user = m_catchupEnabledForCurrentUser;
  const bool globalOk = m_client.IsCatchupEnabledGlobally(global, catchupError);
  if (!globalOk && m_debugLogging)
  {
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: could not check global catch-up setting: %s",
              catchupError.c_str());
  }
  const bool userOk = m_client.IsCatchupEnabledForCurrentUser(user, catchupError);
  if (!userOk && m_debugLogging)
  {
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: could not check per-user catch-up setting: %s",
              catchupError.c_str());
  }
  const bool changed = global != m_catchupEnabledGlobally || user != m_catchupEnabledForCurrentUser;
  m_catchupEnabledGlobally = global;
  m_catchupEnabledForCurrentUser = user;
  // A late answer of "off" must reach Kodi's own channel list: GetChannels()
  // is what sets each channel's has-archive flag from these.
  if (changed)
    TriggerChannelUpdate();
  return globalOk && userOk;
}

void PVRDispatcharr::RetryDeferredServerSyncs()
{
  // Called once per background-thread cycle. Each of these used to be tried
  // exactly once, at construction, so a Dispatcharr that wasn't reachable yet
  // at Kodi startup (the same startup-timing class of gap already fixed for
  // channels/EPG, the API key and the timezone) left it undone for the whole
  // session. Cheap once done: nothing is called after the first success.

  // A padding change that couldn't be pushed is retried, and takes priority
  // over syncing FROM the server: that sync reads Dispatcharr's own value and
  // overwrites Kodi's, so running it first would quietly revert the very edit
  // the user made while Dispatcharr was unreachable.
  bool anyPending = false;
  {
    std::lock_guard<std::mutex> lock(m_paddingPushMutex);
    anyPending = m_paddingPush.HasPending();
  }
  if (anyPending)
  {
    std::string error;
    int retriesBefore = 0;
    dispatcharr::PaddingRetryOutcome outcome = dispatcharr::PaddingRetryOutcome::kSent;
    std::optional<dispatcharr::PaddingEdit> sentPre, sentPost;
    // What to send is read again once the client's settings mutex is held: a direct push that
    // succeeded while this waited for it has cleared what was parked, and sending the value read
    // before would put an older one back on the server (see PendingPaddingEdits()).
    auto choose = [&](std::optional<int>& pre, std::optional<int>& post)
    {
      std::lock_guard<std::mutex> lock(m_paddingPushMutex);
      const auto pending = dispatcharr::PendingPaddingEdits(m_paddingPush);
      sentPre = pending.first;
      sentPost = pending.second;
      if (sentPre)
        pre = sentPre->value;
      if (sentPost)
        post = sentPost->value;
    };
    auto apply = [&](bool pushOk)
    {
      std::lock_guard<std::mutex> lock(m_paddingPushMutex);
      retriesBefore = m_paddingPush.retries;
      outcome = dispatcharr::ApplyPaddingRetryResult(m_paddingPush, sentPre, sentPost, pushOk, kMaxPaddingPushRetries);
    };
    m_client.SetDvrOffsetMinutesChosen(choose, error, apply);
    if (outcome == dispatcharr::PaddingRetryOutcome::kGaveUp)
    {
      kodi::Log(ADDON_LOG_ERROR,
                "pvr.dispatcharr-unofficial: giving up on updating Dispatcharr's DVR padding after %d retries: %s",
                retriesBefore + 1, error.c_str());
      kodi::QueueNotification(QUEUE_ERROR, "",
                              "Couldn't save the recording padding to Dispatcharr -- it will show Dispatcharr's own "
                              "value again after a restart.");
    }
  }
  // Not while a value the constructor found changed waits to be settled, nor once a restart is pending: either would
  // write the server's value over the user's (see m_constructionPaddingUnsettled, m_restartPending).
  else if (!m_dvrPaddingSynced && !m_constructionPaddingUnsettled && !m_restartPending)
  {
    m_dvrPaddingSynced = SyncDvrPaddingFromDispatcharr();
  }

  if (!m_adminStatusChecked)
    m_adminStatusChecked = SyncAdminStatusFromDispatcharr();
  if (!m_catchupFlagsChecked)
    m_catchupFlagsChecked = SyncCatchupFlagsFromDispatcharr();
  if (!m_dvrAccessChecked)
  {
    m_dvrAccessChecked = SyncDvrAccessFromDispatcharr();
    if (m_dvrAccessChecked)
      ScheduleConnectionReport();
  }

  ReassertApiKeySetting();
}

void PVRDispatcharr::WriteHeldApiKeySettings()
{
  // Before any other write: each one makes Kodi deliver every setting again, and an api_key still holding the old key
  // would then read as the user's edit, a restart that takes the old key back (OnAddonSettingChanged()).
  std::optional<std::string> storedWhenHeld;
  {
    std::lock_guard<std::mutex> apiKeyLock(m_lastAppliedApiKeyMutex);
    storedWhenHeld = m_apiKeyStoredWhenHeld;
  }
  if (storedWhenHeld)
  {
    const std::string current = m_client.GetApiKey();
    bool settled = true;
    switch (
        dispatcharr::DecideHeldApiKeyStoreAction(kodi::addon::GetSettingString("api_key"), current, *storedWhenHeld))
    {
    case dispatcharr::ApiKeyStoreAction::kNothingToDo:
      break;
    case dispatcharr::ApiKeyStoreAction::kRewrite:
      if (SettingsWritesBlocked())
        return;
      StoreApiKeySetting(current);
      // Kept until it lands: with the settings dialog open the write goes to the dialog, and with no key stored before,
      // the dropped-write record cannot stand in (an empty string reads as nothing to rewrite). Tried again next time.
      settled = kodi::addon::GetSettingString("api_key") == current;
      break;
    case dispatcharr::ApiKeyStoreAction::kStop:
      // The user entered a key meanwhile, and its delivery asked for the restart that brings it in. The stamps would
      // vouch for that key as this owner's.
      m_ownerStampsOwed = false;
      break;
    }
    if (!settled)
      return;
    std::lock_guard<std::mutex> apiKeyLock(m_lastAppliedApiKeyMutex);
    m_apiKeyStoredWhenHeld.reset();
  }
  // Only once the key they vouch for is stored (docs/CLOSED_ITEMS.md, "OpenRecordedStream() writes the API-key owner
  // stamps before the key they vouch for").
  if (m_ownerStampsOwed && !SettingsWritesBlocked())
  {
    bool keyStored = false;
    {
      std::lock_guard<std::mutex> apiKeyLock(m_lastAppliedApiKeyMutex);
      keyStored = m_apiKeyStoredAfterDroppedWrite.empty();
    }
    if (keyStored)
    {
      m_ownerStampsOwed = false;
      WriteApiKeyOwnerStampsIfChanged();
    }
  }
}

bool PVRDispatcharr::SettingsWritesBlocked() const
{
  return m_settingsWritesHeld || m_restartPending || m_shuttingDown;
}

// Read back because Kodi discards an addon-initiated SetSetting*() while this addon's settings dialog is open and then
// cancelled, and the call returns void either way.
PVRDispatcharr::SettingWrite PVRDispatcharr::WriteSettingChecked(const char* id, const std::string& value,
                                                                 const std::string& fallback)
{
  if (kodi::addon::GetSettingString(id, fallback) == value)
    return SettingWrite::kUnchanged;
  if (SettingsWritesBlocked())
    return SettingWrite::kBlocked;
  kodi::addon::SetSettingString(id, value);
  return kodi::addon::GetSettingString(id, fallback) == value ? SettingWrite::kWritten : SettingWrite::kDropped;
}

PVRDispatcharr::SettingWrite PVRDispatcharr::WriteSettingChecked(const char* id, bool value, bool fallback)
{
  if (kodi::addon::GetSettingBoolean(id, fallback) == value)
    return SettingWrite::kUnchanged;
  if (SettingsWritesBlocked())
    return SettingWrite::kBlocked;
  kodi::addon::SetSettingBoolean(id, value);
  return kodi::addon::GetSettingBoolean(id, fallback) == value ? SettingWrite::kWritten : SettingWrite::kDropped;
}

void PVRDispatcharr::RunSettingsSyncs()
{
  // One runner at a time (the background thread, and the thread that releases the held writes); the other skips rather
  // than waits, since the one running does the same work. Waiting would also put a second thread for the destructor to
  // join behind a write that may be stuck (below).
  std::unique_lock<std::mutex> lock(m_settingsSyncMutex, std::try_to_lock);
  if (!lock.owns_lock())
    return;
  // Each step stops once this instance is being replaced: the re-delivery of a write that answered NEED_RESTART runs
  // Kodi's restart job, which holds its PVR clients lock while it destroys this instance and joins this thread, and on
  // Kodi 22 a further write would wait for the GUI lock, held by a GUI thread waiting for that same clients lock: a
  // hang. The next instance does whatever is left.
  auto replaced = [this]() { return SettingsWritesBlocked(); };
  if (replaced())
    return;
  WriteHeldApiKeySettings();
  if (replaced())
    return;
  // See the background thread's comment on the zone retry (StartChannelEpgRefreshThread()).
  if (!m_timezoneSynced)
  {
    bool zoneChanged = false;
    m_timezoneSynced = SyncTimezoneFromDispatcharr(&zoneChanged);
    if (zoneChanged)
      InvalidateAndTriggerTimerUpdate();
  }
  if (replaced())
    return;
  RetryDeferredServerSyncs();
}

void PVRDispatcharr::ReleaseHeldSettingsWrites()
{
  if (m_settingsWritesHeld.exchange(false))
    TrackDetachedThread([this]() { RunSettingsSyncs(); });
}

PVRDispatcharr::PVRDispatcharr(const kodi::addon::IInstanceInfo& instance, bool holdSettingsWrites)
    : CInstancePVRClient(instance), m_lastAppliedConfig(LoadConfigFromSettings()),
      m_apiKeyOwnerHost(ComputeApiKeyOwnerServer(EffectiveConfig(m_lastAppliedConfig))),
      m_apiKeyOwnerUsername(m_lastAppliedConfig.username), m_constructionConfig(m_lastAppliedConfig),
      // The same snapshot, not a second read: a setting saved between two reads gave the client one config and the
      // change detection another. m_lastAppliedConfig is declared (so initialised) first.
      m_client(EffectiveConfig(m_lastAppliedConfig))
{
  // A constructor that throws gets no destructor call, and its members are then destroyed with whatever it had started
  // still running: a detached task (the startup login schedules a connection report) left joinable in
  // m_detachedThreads is std::terminate, and every worker holds `this`. So everything after the members is
  // Initialise(), and a failure there stops what it started before the exception goes on to CreateInstance()
  // (addon.cpp), which tells Kodi the instance could not be created.
  m_settingsWritesHeld = holdSettingsWrites;
  try
  {
    Initialise();
  }
  catch (...)
  {
    Shutdown();
    throw;
  }
}

void PVRDispatcharr::Initialise()
{
  // Before the first request, so the startup login is observed too.
  m_client.SetConnectionObserver([this](dispatcharr::ConnectionReport report) { OnConnectionObserved(report); });
  m_channelRefreshHours = kodi::addon::GetSettingInt("channel_refresh_hours", 12);
  m_epgRefreshHours = kodi::addon::GetSettingInt("epg_refresh_hours", 4);
  m_liveTimeshiftMode = kodi::addon::GetSettingInt("live_timeshift_mode", kLiveTimeshiftOff);
  m_enableCatchupFfmpegdirectSeek = kodi::addon::GetSettingBoolean("enable_catchup_ffmpegdirect_seek", false);
  m_seriesRuleTitleMode = kodi::addon::GetSettingInt("series_rule_title_mode", dispatcharr::kSeriesTitleModeExact);
  m_recordingRefreshMinutes = kodi::addon::GetSettingInt("recording_refresh_minutes", 5);
  m_recurringRuleUtcOffsetMinutes = kodi::addon::GetSettingInt("recurring_rule_utc_offset_minutes", 0);
  m_enableRealtimeUpdates = kodi::addon::GetSettingBoolean("enable_realtime_updates", false);
  m_constructionRealtimeUpdates = m_enableRealtimeUpdates;
  m_debugLogging = kodi::addon::GetSettingBoolean("debug_logging", false);
  // Before anything that can wait on the server: a padding save that lands from here on reaches no instance, and this
  // is what tells it apart from the server's value (SyncDvrPaddingFromDispatcharr()).
  ConstructionPadding constructionPadding;
  constructionPadding.preAtStart = kodi::addon::GetSettingInt("recording_pre_offset_minutes", -1);
  constructionPadding.postAtStart = kodi::addon::GetSettingInt("recording_post_offset_minutes", -1);
  LoadRecordingEpgLinks();
  LoadRecordingPlayStatesIfNeeded();
  LoadRecurringAdoptionState();
  {
    const Config effective = EffectiveConfig(m_constructionConfig);
    if (effective.host != m_constructionConfig.host)
      kodi::Log(ADDON_LOG_WARNING,
                "pvr.dispatcharr-unofficial: the Host setting should hold only a name or an IP address; connecting to "
                "%s, port %d, %s",
                effective.host.c_str(), effective.port, effective.useHttps ? "HTTPS" : "HTTP");
  }

  // Keep this the instance's first request, before any worker thread below starts: the addon never calls
  // curl_global_init(), and where it carries its own libcurl (Android's static one) this call initialises it, which a
  // libcurl before 7.84 does not do thread-safely (docs/CLOSED_ITEMS.md, "The addon never calls `curl_global_init`
  // itself").
  //
  // Public, no-auth endpoint (see GetServerVersion()'s own comment) --
  // fetched before login so GetBackendVersion() still has a real answer
  // even if authentication below fails outright. m_backendVersion keeps
  // its "unknown" default if this fails too (e.g. Dispatcharr unreachable
  // at startup).
  {
    std::string version, versionError;
    long versionStatus = -1;
    const bool gotVersion = m_client.GetServerVersion(version, versionError, &versionStatus);
    if (m_constructionConfig.username.empty())
    {
      // No login is attempted (EnsureAuthenticated()), so say what is missing; once per start, as this runs once. No
      // "access denied" to Kodi beside it: Kodi would show that as a second notice, and nothing was refused.
      kodi::QueueNotification(QUEUE_WARNING, "",
                              "Enter your Dispatcharr address, username and password in the addon's settings.");
    }
    if (gotVersion)
      m_backendVersion = version;
    else
    {
      if (m_debugLogging)
      {
        kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: could not read Dispatcharr's server version: %s",
                  versionError.c_str());
      }
      // No response at all (a refusal, or a server that accepts connections and never answers): the login below
      // would only wait out another full timeout before failing the same way, and every startup sync after it
      // is gated on that failure. Start the same cooldown a failed login starts, so the instance comes up at
      // once and the background thread's deferred syncs reconnect when the server answers (found by the
      // fourteenth hardening sweep: 10 s at a 5 s timeout, about 60 s at the default, against a hung server).
      if (versionStatus == 0)
      {
        m_client.DeferAuthenticationAfterUnresponsiveServer("Dispatcharr did not answer at startup: " + versionError);
        // No login is attempted now, so the login layer has nothing to report; this is the one observation of the
        // outage until the first retry (Kodi keeps its first "unreachable" out of the toasts, but logs it).
        OnConnectionObserved(dispatcharr::ConnectionReport::kUnreachable);
      }
    }
  }

  std::string error;
  // api_key_host/api_key_username (added 2026-09-27, a 45th-pass audit,
  // correcting a real, confirmed GUI-thread deadlock the previous,
  // 44th-pass version of this same fix introduced -- see
  // OnAddonSettingChanged()'s own comment on the host/username branch
  // for the full mechanism, confirmed against Kodi's own real current
  // source, not itself independently reproduced): which host/username
  // the currently-stored api_key was actually generated for. A stored
  // key surviving a host/username change untouched would otherwise let
  // recording playback keep authorizing as the *previous* account --
  // Dispatcharr's own ApiKeyAuthentication resolves a request's user
  // purely from the key itself (`User.objects.get(api_key=raw_key)`),
  // independent of whichever account this addon's own JWT login now
  // separately authenticates as for every other call -- but clearing
  // the stored key reactively, from inside the settings-change callback
  // itself, is exactly what caused the deadlock. Comparing here, at
  // construction (an ordinary, non-reentrant call path), and treating a
  // mismatch the same as "no key yet" achieves the same result safely:
  // the fresh instance a host/username change's own ADDON_STATUS_NEED_RESTART
  // already creates generates a new key scoped to whichever account is
  // now configured, the first time it constructs.
  //
  // Deliberately computed and stored *before* the EnsureAuthenticated()
  // check below, not inside its success branch (fixed 2026-09-27, a
  // 47th-pass audit, fixing a real, confirmed regression the 46th-pass
  // introduction of m_apiKeyOwnershipVerified itself had, found via a
  // project-wide review, not itself independently reproduced): this
  // comparison only reads local settings, no network call, so it
  // doesn't need login to have already succeeded -- but m_apiKeyOwnershipVerified
  // defaults to false, and if it were only ever set inside the success
  // branch, a transient initial-login failure (the same startup-timing
  // class of gap passes 43/44 already fixed elsewhere) left it false
  // even when the stored key genuinely already belonged to this account,
  // making OpenRecordedStream()'s own retry logic below needlessly
  // rotate a perfectly valid key on the very first recording open --
  // silently invalidating it for every other install/tool/script already
  // using that same account's key, exactly the disruption this whole
  // owner-tracking mechanism exists to avoid causing unnecessarily.
  std::string apiKeyHost = kodi::addon::GetSettingString("api_key_host", "");
  std::string apiKeyUsername = kodi::addon::GetSettingString("api_key_username", "");
  bool apiKeyBelongsToThisAccount = apiKeyHost == m_apiKeyOwnerHost && apiKeyUsername == m_apiKeyOwnerUsername;
  if (!apiKeyBelongsToThisAccount && apiKeyHost.empty() && apiKeyUsername.empty() && m_client.HasApiKey())
  {
    // One-time migration (added 2026-09-27, a 49th-pass audit, fixing a
    // real, confirmed bug found via a project-wide review, not itself
    // independently reproduced): api_key_host/api_key_username didn't
    // exist at all before this same pass added them, so every install
    // upgrading from a released version that predates this owner-tracking
    // mechanism (0.11.0 or earlier, confirmed against master's own current
    // addon.xml.in) already has a perfectly valid api_key but both stamps
    // reading as their empty GetSettingString() default -- indistinguishable
    // from a genuine mismatch by the plain comparison above. Without this,
    // every existing user's key would be silently rotated once on their
    // very first post-upgrade start, invalidating it for any other
    // install/tool/script already using that same account's key -- exactly
    // the disruption this whole mechanism exists to avoid causing
    // unnecessarily (see m_apiKeyOwnerHost's own comment, PVRDispatcharr.h).
    // Treat this specific combination as "already ours" instead, and stamp
    // the real values (once the instance is registered, see
    // m_settingsWritesHeld) so a *later* genuine host/username change is still correctly caught
    // as a mismatch by the next instance's own constructor, rather than
    // this bypass silently applying forever. The one gap this leaves: a
    // user who already changed host/username on the pre-migration version
    // before upgrading won't get the wrong-account protection for that
    // change -- but that protection didn't exist there either, so nothing
    // regresses.
    apiKeyBelongsToThisAccount = true;
    WriteApiKeyOwnerStampsIfChanged();
  }
  m_apiKeyOwnershipVerified = apiKeyBelongsToThisAccount;
  if (!m_client.EnsureAuthenticated(error))
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: initial login failed: %s", error.c_str());
  }
  else if (!m_client.HasApiKey() || !apiKeyBelongsToThisAccount)
  {
    // Recording playback needs an API key (see OpenRecordingStream()/
    // ReadRecordingStreamImpl()) -- a JWT would work too, but expires after
    // 30 minutes, which is shorter than most recordings. Obtain one once
    // and persist it so it isn't looked up again on every addon restart.
    // ObtainApiKey() adopts the account's EXISTING key and only generates
    // a new one when the account has none: Dispatcharr keeps one key per
    // account and generating overwrites it, so generating unconditionally
    // here (what this used to do) silently revoked the key for every other
    // client of the account -- other Kodi installs, scripts, MCP/
    // automation tools -- just by enabling this addon with an empty
    // api_key setting (a real report against 0.11.0, docs/OPEN_ITEMS.md).
    // Routed through PersistApiKeyIfChanged() (same as the two other
    // self-heal call sites, see its own comment) rather than a plain
    // SetSettingString() here too -- a real, confirmed bug otherwise: an
    // empty m_lastAppliedConfig.apiKey (the !HasApiKey() case, i.e.
    // keyBefore is "") never gets updated to
    // match the freshly generated key, so the very next settings-dialog
    // save re-delivers api_key's own spurious-renotification (see
    // m_lastAppliedConfig's own comment) as a genuine change and returns
    // ADDON_STATUS_NEED_RESTART for an unrelated setting save -- an
    // unneeded instance restart that can tear down playback. (The
    // owner-mismatch case has a real, non-empty keyBefore instead --
    // PersistApiKeyIfChanged()'s own comparison against keyAfter still
    // persists and updates m_lastAppliedConfig.apiKey correctly either
    // way, since the two will differ regardless of whether keyBefore
    // started empty or stale.)
    // Not for a Streamer account that holds no key: it can read neither channels nor recordings (ChannelAccess.h), so
    // a key would only be one more credential on the server, and generating one for an account that has none is a
    // write. A recording open still obtains one on demand if the server ever lets such an account play one. A stored
    // key that belongs to another account is still replaced, so it does not stay on disk after a switch of account.
    bool streamer = false;
    std::string roleError;
    if (!m_client.HasApiKey() && m_client.IsCurrentUserStreamer(streamer, roleError) && streamer)
    {
      kodi::Log(ADDON_LOG_INFO, "pvr.dispatcharr-unofficial: the account has the Streamer role -- not obtaining an "
                                "API key for it");
    }
    else
    {
      std::string keyBefore = m_client.GetApiKey();
      std::string key;
      if (m_client.ObtainApiKey(key, error))
      {
        PersistApiKeyIfChanged(keyBefore);
        // PersistApiKeyIfChanged() stops at an unchanged key, and the key is unchanged whenever only the address's form
        // changed (a hostname for an IP address on the same server): without this the stamps kept the old address, and
        // every later start found the same mismatch and looked the key up again (docs/CLOSED_ITEMS.md, "The owner
        // stamps are not rewritten when the address changes but the key does not").
        WriteApiKeyOwnerStampsIfChanged();
        m_apiKeyOwnershipVerified = true;
      }
      else
      {
        kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to obtain an API key: %s", error.c_str());
      }
    }
  }

  // See SyncDvrPaddingFromDispatcharr()'s own comment. When Dispatcharr can't
  // be asked yet, fall back to whatever Kodi's own settings storage currently
  // holds, so OnAddonSettingChanged()'s guard still has *some* baseline to
  // compare a later notification against instead of spuriously treating
  // every value as "changed" until the background thread's retry succeeds.
  //
  // A padding change saved together with a change of server was left by the previous instance for this one, and goes
  // to the server before anything is synced from it: the push in flight defers the sync below.
  TakePaddingHandoff();
  m_dvrPaddingSynced = SyncDvrPaddingFromDispatcharr(&constructionPadding);
  if (!m_dvrPaddingSynced)
  {
    m_lastAppliedPreOffsetMinutes = kodi::addon::GetSettingInt("recording_pre_offset_minutes", 0);
    m_lastAppliedPostOffsetMinutes = kodi::addon::GetSettingInt("recording_post_offset_minutes", 0);
  }
  // A value that changed in Kodi during construction is the user's, if a save brought it, and that save reached no
  // instance (docs/CLOSED_ITEMS.md, "A DVR padding edit saved while the instance is being constructed is still lost").
  // Kodi's re-delivery of it would find the guard above already seeded with it, so OnRegistered() pushes it once
  // CreateInstance() knows whether a save came in; until then the background thread leaves the padding alone.
  if (constructionPadding.preEdit || constructionPadding.postEdit)
  {
    if (constructionPadding.preEdit)
      m_lastAppliedPreOffsetMinutes = *constructionPadding.preEdit;
    if (constructionPadding.postEdit)
      m_lastAppliedPostOffsetMinutes = *constructionPadding.postEdit;
    std::lock_guard<std::mutex> lock(m_constructionPaddingMutex);
    m_constructionPadding = constructionPadding;
    m_constructionPaddingUnsettled = true;
  }

  // Extracted into its own method, SyncTimezoneFromDispatcharr() (fixed
  // 2026-09-27, a 47th-pass audit, fixing a real, confirmed gap found via
  // a project-wide review, not itself independently reproduced): this
  // used to run only here, once, at construction, with no retry on
  // failure -- the same startup-timing class of gap already fixed
  // elsewhere in this codebase (channels/EPG, the API key). If
  // Dispatcharr isn't reachable yet at Kodi startup, m_timezoneSynced
  // stays false and recurring_rule_timezone stays at its "manual"
  // default with a 0 offset, silently scheduling every recurring rule
  // created or edited in that whole session at the wrong real-world time
  // until a later restart happens to reach the server. The background
  // channel/EPG refresh thread now retries this once it succeeds, so a
  // transient startup failure only costs one refresh cycle, not the rest
  // of the session.
  m_timezoneSynced = SyncTimezoneFromDispatcharr();
  // Seeded *after* the sync above, from whatever it actually left the
  // setting at (added 2026-09-27, a 49th-pass audit, alongside
  // OnAddonSettingChanged()'s own new recurring_rule_timezone branch --
  // see m_lastAppliedRecurringRuleTimezone's own comment, PVRDispatcharr.h):
  // seeding from the pre-sync value instead would make the very first
  // unrelated settings-dialog save after startup look like a genuine
  // zone change against that stale baseline, spuriously triggering one
  // harmless-but-unneeded extra timer refresh -- the same
  // "PersistApiKeyIfChanged() updates its own tracker at the same time
  // it changes the setting" convention the API key self-heal above
  // already follows, just read back afterward here instead of updated
  // inline, since SyncTimezoneFromDispatcharr() itself has no reason to
  // know about this tracker.
  m_lastAppliedRecurringRuleTimezone = kodi::addon::GetSettingString("recurring_rule_timezone", "manual");

  // See SyncAdminStatusFromDispatcharr()'s own comment.
  m_adminStatusChecked = SyncAdminStatusFromDispatcharr();

  // See SyncCatchupFlagsFromDispatcharr()'s own comment.
  m_catchupFlagsChecked = SyncCatchupFlagsFromDispatcharr();

  // See SyncDvrAccessFromDispatcharr()'s own comment. Before Kodi's first
  // GetCapabilities() on the normal path, which is the point.
  m_dvrAccessChecked = SyncDvrAccessFromDispatcharr();
  // CONNECTED, if the login succeeded, was held until the access level was known (ConnectionReport.h).
  ScheduleConnectionReport();

  StartRecordingRefreshThread();
  StartChannelEpgRefreshThread();
  if (m_enableRealtimeUpdates)
    StartRealtimeUpdateThread();
}

bool PVRDispatcharr::SleepUnlessShuttingDown(std::chrono::seconds duration)
{
  std::unique_lock<std::mutex> lock(m_shutdownMutex);
  m_shutdownCv.wait_for(lock, duration, [this]() { return m_shuttingDown.load(); });
  return !m_shuttingDown.load();
}

void PVRDispatcharr::OnConnectionObserved(dispatcharr::ConnectionReport report)
{
  // The shutdown abort makes requests fail with no response, which says nothing about the server (and
  // TrackDetachedThread() would refuse the report anyway).
  if (m_shuttingDown)
    return;
  report = dispatcharr::ReportWhileChannelListRefused(report, m_channelListRefused);
  if (m_connectionLatch.Observe(report))
    ScheduleConnectionReport();
  // NoteChannelListRefused() on another thread may have set the flag, and recorded "access denied", between the read
  // above and this Observe(): recording it again puts it back on top, since the latch keeps the newest.
  if (report == dispatcharr::ConnectionReport::kConnected && m_channelListRefused &&
      m_connectionLatch.Observe(dispatcharr::ConnectionReport::kAccessDenied))
    ScheduleConnectionReport();
}

void PVRDispatcharr::NoteChannelListRefused()
{
  if (!m_channelListRefused.exchange(true))
  {
    bool streamer = false;
    std::string roleError;
    m_client.IsCurrentUserStreamer(streamer, roleError);
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: Dispatcharr refused this account the channel list (HTTP 403)%s -- telling "
              "Kodi access is denied",
              streamer ? ": the account has the Streamer role, which can't read channels" : "");
    if (!m_channelListRefusalNotified.exchange(true))
      kodi::QueueNotification(QUEUE_ERROR, "", dispatcharr::DescribeChannelListRefused(streamer));
  }
  OnConnectionObserved(dispatcharr::ConnectionReport::kAccessDenied);
}

void PVRDispatcharr::NoteChannelListReadable()
{
  if (m_channelListRefused.exchange(false))
    OnConnectionObserved(dispatcharr::ConnectionReport::kConnected);
}

void PVRDispatcharr::ScheduleConnectionReport()
{
  TrackDetachedThread([this]() { ReportConnectionToKodi(); });
}

void PVRDispatcharr::ResendConnectionReport()
{
  m_connectionLatch.RequestResend();
  ScheduleConnectionReport();
}

void PVRDispatcharr::RequestSettingsRedelivery()
{
  // Never on the thread in CreateInstance(): an addon-side write makes Kodi deliver every setting on the writing thread
  // (CAddonDll::SaveSettings() then TransferSettings()), and a connection setting that differs from what the
  // constructor read answers ADDON_STATUS_NEED_RESTART, which Kodi handles on that same thread with a modal OK dialog
  // before it queues the restart as a job (CAddonStatusHandler with sameThread; CPVRClients::RequestRestart() only
  // submits it, on Kodi 21 and 22).
  //
  // Nor straight after CreateInstance() returns: Kodi adds the client to its client map only once it has created every
  // enabled PVR client (CPVRClients::UpdateClients()), and a restart job that runs before then finds the client not
  // created and creates it again, a second instance of this addon beside the first. Nor while Kodi's PVR manager is
  // still loading channels, timers and recordings: on Kodi 22 a restart that stops it there leaves the client marked
  // known (CPVRManager::UpdateComponents() returns without clearing m_knownClients, and Process() returns before
  // ResetProperties()), so the next start loads nothing from the new instance. So this waits for Kodi's GUI info
  // thread, which the PVR manager starts only after that load and which asks every client for its backend properties
  // once when it starts (CPVRGUIInfo::UpdateBackendCache(), Kodi 21 and 22): those are the only callers of the
  // *Amount() methods, which set m_kodiAskedForBackendProperties. The load and that thread run whether or not the
  // client reached its server; only a client reporting PVR_CONNECTION_STATE_CONNECTING first is skipped, and this
  // addon never reports it.
  //
  // Each branch of OnAddonSettingChanged() compares with what it last applied, so settings the save did not change pass
  // through as no-ops. The value written does not matter: Kodi saves and re-delivers on every write, changed or not.
  // While this addon's settings dialog is open Kodi gives the write to the dialog instead and nothing is re-delivered;
  // the dialog's own save then delivers everything, and a cancelled dialog leaves the change for the next save.
  TrackDetachedThread(
      [this]()
      {
        const auto deadline = std::chrono::steady_clock::now() + dispatcharr::kSettingsRedeliveryMaxWait;
        while (!m_kodiAskedForBackendProperties.load())
        {
          if (std::chrono::steady_clock::now() >= deadline)
          {
            // Released without running them here: each write would bring in the save, and a restart it asks for, as
            // early as the wait was meant to avoid. The background thread's next cycle makes them.
            m_settingsWritesHeld = false;
            m_settingsSyncsWanted = true;
            kodi::Log(ADDON_LOG_WARNING,
                      "pvr.dispatcharr-unofficial: a settings save arrived while the PVR instance was being created, "
                      "and Kodi did not finish starting it in time to deliver the settings again -- save the settings "
                      "once more to apply them");
            return;
          }
          if (!SleepUnlessShuttingDown(std::chrono::seconds(1)))
            return;
        }
        // The constructor's held writes (m_settingsWritesHeld) were left for now, since each one makes Kodi deliver the
        // settings again too. When one of those deliveries already asked for a restart, nothing more is written (see
        // RunSettingsSyncs()).
        if (m_settingsWritesHeld.exchange(false))
          RunSettingsSyncs();
        // Not m_restartPending, which OnRegistered() also sets when it only expects the restart: the save that changed
        // a connection setting is delivered by this write. m_shuttingDown is checked here and not only in the wait
        // above: a destroy that starts during RunSettingsSyncs() aborts its requests, so it returns at once, and the
        // write would then run on a thread the destructor is joining, the kind of write that crashed Kodi 22 on a
        // change of server address (docs/CLOSED_ITEMS.md; glue scenario redelivery_destroy).
        if (m_restartRequested || m_shuttingDown)
          return;
        kodi::Log(ADDON_LOG_INFO,
                  "pvr.dispatcharr-unofficial: a settings save arrived while the PVR instance was being "
                  "created -- asking Kodi to deliver the settings again");
        kodi::addon::SetSettingString("settings_redelivery", "1");
      });
}

void PVRDispatcharr::ReportConnectionToKodi()
{
  // One reporter at a time, so a slow call cannot be overtaken by a later one; each loop pass delivers the newest
  // state, not the one this thread was started for.
  std::lock_guard<std::mutex> reportLock(m_connectionReportMutex);
  dispatcharr::ConnectionReport report = dispatcharr::ConnectionReport::kNone;
  bool resent = false;
  while (!m_shuttingDown && m_connectionLatch.TakePending(report, m_dvrAccessChecked, &resent))
  {
    PVR_CONNECTION_STATE state = PVR_CONNECTION_STATE_UNKNOWN;
    switch (report)
    {
    case dispatcharr::ConnectionReport::kConnected:
      state = PVR_CONNECTION_STATE_CONNECTED;
      break;
    case dispatcharr::ConnectionReport::kUnreachable:
      state = PVR_CONNECTION_STATE_SERVER_UNREACHABLE;
      break;
    case dispatcharr::ConnectionReport::kAccessDenied:
      state = PVR_CONNECTION_STATE_ACCESS_DENIED;
      break;
    case dispatcharr::ConnectionReport::kServerMismatch:
      state = PVR_CONNECTION_STATE_SERVER_MISMATCH;
      break;
    case dispatcharr::ConnectionReport::kDisconnected:
      state = PVR_CONNECTION_STATE_DISCONNECTED;
      break;
    case dispatcharr::ConnectionReport::kNone:
      continue;
    }
    std::string connection;
    GetConnectionString(connection);
    const char* stateName = state == PVR_CONNECTION_STATE_CONNECTED         ? "connected"
                            : state == PVR_CONNECTION_STATE_ACCESS_DENIED   ? "access denied"
                            : state == PVR_CONNECTION_STATE_DISCONNECTED    ? "lost"
                            : state == PVR_CONNECTION_STATE_SERVER_MISMATCH ? "not Dispatcharr (server mismatch)"
                                                                            : "unreachable";
    // A resend goes out every refresh interval and changes nothing when Kodi already has the state.
    if (!resent)
      kodi::Log(ADDON_LOG_INFO, "pvr.dispatcharr-unofficial: telling Kodi the connection is now %s", stateName);
    else if (m_debugLogging)
      kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: telling Kodi again the connection is %s", stateName);
    // An empty message makes Kodi use its own localized text for the state.
    ConnectionStateChange(connection, state, "");
  }
}

PVRDispatcharr::~PVRDispatcharr()
{
  Shutdown();
}

void PVRDispatcharr::Shutdown()
{
  {
    std::lock_guard<std::mutex> lock(m_shutdownMutex);
    m_shuttingDown = true;
  }
  m_shutdownCv.notify_all();

  // First: end every request in flight (and any later one) at once. Everything below
  // waits for threads that may be inside one, and the longest of those is a full request
  // timeout to an unresponsive Dispatcharr -- 30 s by default, user-configurable far
  // higher -- which a Kodi exit or an addon restart would otherwise sit through.
  m_client.AbortInFlightRequests();

  // Join every tracked detached thread (see m_detachedThreads's own comment)
  // before anything else -- each one captured `this`, so it must finish
  // before the rest of this destructor starts tearing that state down.
  // Moved out of the member under lock first rather than joining while
  // still holding m_detachedThreadsMutex, since join() can block (a padding push
  // is a network call; AddTimer's delayed refresh wakes at once, see
  // SleepUnlessShuttingDown()) and nothing else needs
  // that mutex once the instance is being destroyed anyway.
  JoinDetachedThreads();

  StopWorkerThread(m_recordingRefreshMutex, m_stopRecordingRefreshThread, m_recordingRefreshCv,
                   m_recordingRefreshThread);
  StopWorkerThread(m_channelEpgRefreshMutex, m_stopChannelEpgRefreshThread, m_channelEpgRefreshCv,
                   m_channelEpgRefreshThread);
  StopWorkerThread(m_realtimeUpdateMutex, m_stopRealtimeUpdateThread, m_realtimeUpdateCv, m_realtimeUpdateThread);
  // Again, now that no worker thread is left to schedule anything: TrackDetachedThread() refuses new tasks once
  // m_shuttingDown is set, so the list should be empty here, but a joinable std::thread still in it when the member is
  // destroyed would be std::terminate, so that is not left to the check alone.
  JoinDetachedThreads();
  SaveRecordingPlayStatesAtShutdown();
}

// Quitting Kodi during playback sets the position moments before this, so a file held just then gets a short wait.
void PVRDispatcharr::SaveRecordingPlayStatesAtShutdown()
try
{
  for (int attempt = 0; attempt < 5; attempt++)
  {
    if (attempt > 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    {
      std::lock_guard<std::mutex> lock(m_recordingPlayStatesMutex);
      if (!m_recordingPlayStatesDirty)
        return;
    }
    LoadRecordingPlayStatesIfNeeded();
    if (SaveRecordingPlayStatesIfDirty())
      return;
  }
}
catch (...)
{
  LogEscapedException(__func__);
}

void PVRDispatcharr::JoinDetachedThreads()
{
  std::vector<DetachedThreadEntry> detachedThreads;
  {
    std::lock_guard<std::mutex> lock(m_detachedThreadsMutex);
    detachedThreads = std::move(m_detachedThreads);
  }
  for (auto& entry : detachedThreads)
  {
    if (entry.thread.joinable())
      entry.thread.join();
  }
}

namespace
{
// Runs a background task, keeping an exception out of whatever thread it runs on.
void RunBackgroundTask(const std::function<void()>& work)
{
  try
  {
    work();
  }
  catch (const std::exception& e)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: a background task hit an exception: %s", e.what());
  }
  catch (...)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: a background task hit an unknown exception");
  }
}
} // namespace

void PVRDispatcharr::TrackDetachedThread(std::function<void()> work, bool runInlineIfThreadFails)
{
  auto done = std::make_shared<std::atomic<bool>>(false);
  auto shared = std::make_shared<std::function<void()>>(std::move(work));
  bool started = false;
  {
    std::lock_guard<std::mutex> lock(m_detachedThreadsMutex);
    // The destructor sets m_shuttingDown before it takes this mutex to drain the list, so a call that gets here after
    // the drain always sees it. Without this, a task scheduled from a worker thread the destructor had not stopped yet
    // (the channel/EPG thread's connection report, found by the 2026-10-18 audit) went into a list nobody joined
    // again: a joinable std::thread destroyed with the member is std::terminate, and the task held `this` meanwhile.
    // Dropped rather than run inline: every request fails once the shutdown abort has run, and what each caller would
    // have done (a connection report, a padding push, a refresh) is moot for an instance being destroyed.
    if (m_shuttingDown)
    {
      kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: shutting down, a background task was not started");
      return;
    }
    // Opportunistic prune: join and drop every earlier entry that's
    // already finished, so this list doesn't grow unbounded over a long
    // Kodi uptime with many timers added / many settings saves -- see this
    // member's own comment (PVRDispatcharr.h) for the leak this fixes.
    // Joined in a plain loop, then removed: a std::remove_if predicate may not modify the element
    // ([algorithms.requirements]), and the join used to happen inside one.
    for (DetachedThreadEntry& entry : m_detachedThreads)
    {
      if (entry.done->load() && entry.thread.joinable())
        entry.thread.join();
    }
    m_detachedThreads.erase(std::remove_if(m_detachedThreads.begin(), m_detachedThreads.end(),
                                           [](const DetachedThreadEntry& entry) { return !entry.thread.joinable(); }),
                            m_detachedThreads.end());
    // A thread that cannot be created throws std::system_error, and a push_back that ran out of
    // memory after the thread existed would destroy a joinable std::thread, which is
    // std::terminate -- found by the 2026-10-04 third hardening sweep, the same failure
    // RunInBoundedBatches() guards. So the room is reserved first, and the push_back after the
    // creation cannot throw.
    try
    {
      m_detachedThreads.reserve(m_detachedThreads.size() + 1);
      std::thread thread(
          [shared, done]()
          {
            RunBackgroundTask(*shared);
            done->store(true);
          });
      m_detachedThreads.push_back({std::move(thread), done});
      started = true;
    }
    catch (const std::exception& e)
    {
      kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: could not start a background task: %s", e.what());
    }
  }
  // Outside the lock: the task may take a while, and nothing else needs it held.
  if (!started && runInlineIfThreadFails)
    RunBackgroundTask(*shared);
}

ADDON_STATUS PVRDispatcharr::OnAddonSettingChanged(const std::string& settingName,
                                                   const kodi::addon::CSettingValue& settingValue)
{
  if (settingName == "live_timeshift_mode")
  {
    m_liveTimeshiftMode = settingValue.GetInt();
  }
  else if (settingName == "channel_refresh_hours")
  {
    m_channelRefreshHours = settingValue.GetInt();
  }
  else if (settingName == "epg_refresh_hours")
  {
    m_epgRefreshHours = settingValue.GetInt();
  }
  else if (settingName == "enable_catchup_ffmpegdirect_seek")
  {
    m_enableCatchupFfmpegdirectSeek = settingValue.GetBoolean();
  }
  else if (settingName == "series_rule_title_mode")
  {
    m_seriesRuleTitleMode = settingValue.GetInt();
  }
  else if (settingName == "recording_refresh_minutes")
  {
    int value = settingValue.GetInt();
    // Guarded the same way every other branch here is (see
    // m_lastAppliedPreOffsetMinutes's own comment) -- fix for a real,
    // confirmed bug found via a project-wide review (a 22nd-pass
    // audit), not itself independently reproduced: this was the one
    // settings branch left unguarded against Kodi's own re-notify-every-
    // setting-on-every-save behavior (confirmed against Kodi's real
    // source: CAddonDll::SaveSettings()'s own TransferSettings()
    // re-delivers every setting, not just the one the user actually
    // touched in the dialog). Without this, ANY settings-dialog save --
    // even of an unrelated setting -- or this addon's own
    // PersistApiKeyIfChanged() self-heal (itself a SetSetting* call,
    // which triggers the identical re-delivery) restarted the refresh
    // thread's own wait_for() with the *full* interval, postponing the
    // next recording/timer refresh and RenewRecurringRules() pass by a
    // full cycle -- frequent saves could delay it indefinitely.
    if (value == m_recordingRefreshMinutes.exchange(value))
      return ADDON_STATUS_OK;
    // Wake the thread immediately rather than leaving it asleep for up to
    // the *old* interval before it notices the new one -- a bare
    // notify_all() alone doesn't do this (wait_for()'s own deadline is
    // fixed at entry; its predicate never re-reads m_recordingRefreshMinutes
    // on a plain wake), so this flag is what StartRecordingRefreshThread()'s
    // own predicate actually checks -- see its own comment.
    {
      // Set under the mutex the waiter's predicate is checked under: a flag set and a
      // notify sent with no lock held can land between the waiter checking the predicate
      // and actually going to sleep, and the wake-up is lost. Safe to take here now that
      // the refresh thread no longer holds this mutex across its network calls.
      std::lock_guard<std::mutex> flagLock(m_recordingRefreshMutex);
      m_recordingRefreshIntervalChanged = true;
    }
    m_recordingRefreshCv.notify_all();
  }
  else if (settingName == "recurring_rule_utc_offset_minutes")
  {
    // Guarded the same way as m_recordingRefreshMinutes just above, and
    // for the same reason (fixed 2026-09-27, a 49th-pass audit, fixing a
    // real, confirmed gap found via a project-wide review, not itself
    // independently reproduced): without this, every settings-dialog
    // save re-delivers this value even when it's actually unchanged
    // (Kodi's own re-notify-every-setting-on-every-save behavior), which
    // would otherwise spuriously re-trigger the timer refresh below on
    // every unrelated save. A *genuine* change here needs the same
    // refresh SyncTimezoneFromDispatcharr()'s own mid-session zone change
    // gets (see its own comment, PVRDispatcharr.h): GetTimers()'s own
    // ComputeRecurringRuleDisplayTimes() and UpdateTimer()'s own
    // ComputeRecurringRuleFields() each apply whatever offset is in
    // effect at that specific moment, so a changed offset with no
    // refresh in between leaves Kodi's cached display times stale
    // relative to it -- the next edit (even a plain enable/disable
    // toggle) would round-trip through the stale cached time and shift
    // the rule by the full old/new offset difference, exactly the bug
    // already fixed for the auto-sync path.
    int value = settingValue.GetInt();
    if (value != m_recurringRuleUtcOffsetMinutes.exchange(value))
      InvalidateAndTriggerTimerUpdate();
  }
  else if (settingName == "recurring_rule_timezone")
  {
    // Same reasoning and same fix as recurring_rule_utc_offset_minutes
    // just above -- this setting has no dedicated C++ member of its own
    // (EffectiveRecurringRuleUtcOffsetMinutes() always reads it live), so
    // m_lastAppliedRecurringRuleTimezone exists purely to guard this one
    // branch against Kodi's own re-notify-every-setting quirk, the same
    // role m_lastAppliedConfig's own fields play for their branches.
    std::string value = settingValue.GetString();
    bool changed = value != m_lastAppliedRecurringRuleTimezone;
    m_lastAppliedRecurringRuleTimezone = std::move(value);
    if (changed)
      InvalidateAndTriggerTimerUpdate();
  }
  else if (settingName == "recording_pre_offset_minutes" || settingName == "recording_post_offset_minutes")
  {
    // Global-only on Dispatcharr's side (see DispatcharrClient::
    // SetDvrOffsetMinutes()'s own comment) -- but only the offset that
    // actually changed is pushed; the other is left for
    // SetDvrOffsetMinutes()'s own fresh fetch to preserve as-is (see
    // dispatcharr::MergeDvrOffsetMinutes()'s own comment for the real
    // bug this fixes, found via a project-wide review, a 20th-pass
    // audit: reading the *other* setting from Kodi's own local copy
    // here -- synced from Dispatcharr only once, at addon construction --
    // could silently revert a genuine server-side change to it made
    // since (Dispatcharr's own web UI, a second Kodi install), even
    // though SetDvrOffsetMinutes() had just re-fetched the real,
    // current value one call earlier).
    bool isPre = settingName == "recording_pre_offset_minutes";
    int value = settingValue.GetInt();
    std::atomic<int>& lastApplied = isPre ? m_lastAppliedPreOffsetMinutes : m_lastAppliedPostOffsetMinutes;
    // Guarded the same way as the connection settings/enable_realtime_updates
    // below (see m_lastAppliedPreOffsetMinutes's own comment for the real
    // bug this fixes: without it, every settings-dialog save re-pushed
    // this regardless of whether the padding actually changed).
    bool changed = value != lastApplied.exchange(value);
    // A value the constructor found changed and OnRegistered() has not settled yet: this delivery is the save that
    // brought it (Kodi delivers only what it has stored), or a newer one, so it settles that side as an edit. Under
    // the lock, so it and OnRegistered() settle a side once, in the order they number their edits.
    std::lock_guard<std::mutex> constructionLock(m_constructionPaddingMutex);
    std::optional<int>& constructionEdit = isPre ? m_constructionPadding.preEdit : m_constructionPadding.postEdit;
    if (constructionEdit)
    {
      constructionEdit.reset();
      changed = true;
      if (!m_constructionPadding.preEdit && !m_constructionPadding.postEdit)
        m_constructionPaddingUnsettled = false;
    }
    // After a change this instance answered ADDON_STATUS_NEED_RESTART for (one dialog save delivers the connection
    // settings and enable_realtime_updates first), the edit is the next instance's to push (see m_restartPending).
    if (changed && m_restartPending)
      HandOffPaddingEdit(isPre, m_lastAppliedConfig);
    else if (changed)
      StartPaddingPush(isPre, value);
  }
  else if (settingName == "debug_logging")
  {
    m_debugLogging = settingValue.GetBoolean();
  }
  else if (settingName == "enable_realtime_updates")
  {
    // Deliberately not applied live -- would mean dynamically starting or
    // stopping m_realtimeUpdateThread outside its normal
    // constructor/destructor lifecycle, real added complexity for a
    // setting that's already documented experimental. Restart picks it up
    // the same way every setting used to work before this method existed.
    //
    // Guarded against Kodi's spurious-renotification quirk the same way
    // as the connection settings just below -- see m_lastAppliedConfig's
    // own comment for why this guard exists at all (confirmed live, not
    // theoretical: without it, saving *any* setting restarted the
    // instance every time).
    bool value = settingValue.GetBoolean();
    bool changed = value != m_enableRealtimeUpdates;
    m_enableRealtimeUpdates = value;
    if (changed)
      m_restartPending = m_restartRequested = true;
    return changed ? ADDON_STATUS_NEED_RESTART : ADDON_STATUS_OK;
  }
  else if (settingName == "host" || settingName == "port" || settingName == "use_https" || settingName == "username" ||
           settingName == "password" || settingName == "verify_ssl" || settingName == "timeout" ||
           settingName == "api_key")
  {
    // Baked into DispatcharrClient's Config at construction (see
    // LoadConfigFromSettings()) -- changing the connection this addon
    // talks to, or re-authenticating against it, isn't something to
    // attempt on a live instance.
    //
    // See m_lastAppliedConfig's own comment: compared against that cached
    // snapshot rather than unconditionally restarting on every
    // notification, since Kodi can (and, confirmed live, reliably does)
    // deliver a same-named, same-value notification here that has nothing
    // to do with this setting actually changing.
    bool changed = false;
    if (settingName == "host")
      changed = StoreIfChanged(m_lastAppliedConfig.host, settingValue.GetString());
    else if (settingName == "port")
      changed = StoreIfChanged(m_lastAppliedConfig.port, settingValue.GetInt());
    else if (settingName == "use_https")
      changed = StoreIfChanged(m_lastAppliedConfig.useHttps, settingValue.GetBoolean());
    else if (settingName == "username")
      changed = StoreIfChanged(m_lastAppliedConfig.username, settingValue.GetString());
    else if (settingName == "password")
      changed = StoreIfChanged(m_lastAppliedConfig.password, settingValue.GetString());
    else if (settingName == "verify_ssl")
      changed = StoreIfChanged(m_lastAppliedConfig.verifySsl, settingValue.GetBoolean());
    else if (settingName == "timeout")
      changed = StoreIfChanged(m_lastAppliedConfig.timeoutSeconds, settingValue.GetInt());
    else if (settingName == "api_key")
    {
      std::string value = settingValue.GetString();
      std::lock_guard<std::mutex> apiKeyLock(m_lastAppliedApiKeyMutex);
      // Kodi re-delivering the key it still stored after our own write was swallowed by the settings dialog is
      // not an edit: restarting for it tore down playback for no real change, and taking it over would put back
      // a key the server has already replaced. The retry (ReassertApiKeySetting()) fixes the stored value.
      // Likewise what Kodi still stores while the write of a new key is held (m_apiKeyStoredWhenHeld), which may be
      // nothing at all.
      const dispatcharr::ApiKeyDelivery delivery =
          m_apiKeyStoredWhenHeld
              ? dispatcharr::ClassifyApiKeyDeliveryWhileHeld(value, m_lastAppliedConfig.apiKey, *m_apiKeyStoredWhenHeld)
              : dispatcharr::ClassifyApiKeyDelivery(value, m_lastAppliedConfig.apiKey, m_apiKeyStoredAfterDroppedWrite);
      switch (delivery)
      {
      case dispatcharr::ApiKeyDelivery::kUnchanged:
        changed = false;
        break;
      case dispatcharr::ApiKeyDelivery::kStaleRedelivery:
        changed = false;
        if (m_apiKeyStoredWhenHeld)
          kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: Kodi delivered the API key it stored before this "
                                     "instance's new one is written; keeping the new key");
        else
          kodi::Log(ADDON_LOG_INFO,
                    "pvr.dispatcharr-unofficial: Kodi re-delivered the previous API key (its stored copy was not "
                    "updated while the settings dialog was open); keeping the current key");
        break;
      case dispatcharr::ApiKeyDelivery::kChanged:
        changed = true;
        m_lastAppliedConfig.apiKey = std::move(value);
        m_apiKeyStoredAfterDroppedWrite.clear(); // an entered key wins over any outstanding write
        break;
      }
    }
    // A stored api_key surviving a host/username change untouched (so the
    // fresh instance this restart creates would otherwise keep using the
    // *previous* account/server's key for recording playback) is real and
    // still fixed -- see PVRDispatcharr()'s own constructor comment on
    // api_key_host/api_key_username -- but NOT handled here anymore.
    // Real, confirmed GUI-thread deadlock this used to cause (found via a
    // project-wide review, a 45th-pass audit, confirmed against Kodi's
    // own real current source, not itself independently reproduced): an
    // earlier version of this fix called `kodi::addon::SetSettingString(
    // "api_key", "")` directly in this branch. `CAddonDispatcharr::SetSetting()`
    // (addon.cpp) holds `m_instancesMutex` for its *entire* call into this
    // function -- and `SetSettingString()` (`Interface_Base::set_setting_string`)
    // unconditionally calls `CAddonDll::SaveSettings()`, which -- once the
    // settings dialog that triggered this change has already closed (it's
    // a modal `dialog->Open()` that returns only after Close(),
    // `CGUIDialogAddonSettings::ShowForSingleInstance()`) -- re-enters
    // `TransferSettings()` and re-delivers *every* setting again,
    // including `host`/`username` themselves, back into
    // `CAddonDispatcharr::SetSetting()` on the very same call stack. That
    // tries to re-lock the still-held `m_instancesMutex` on the same
    // thread -- undefined behavior for a plain (non-recursive)
    // `std::mutex`, and a real, permanent hang in practice on every
    // mainstream `std::mutex` implementation (glibc's default
    // `PTHREAD_MUTEX_NORMAL` explicitly documents self-relock as
    // deadlocking, not erroring). `OnAddonSettingChanged()` must never
    // call any `SetSetting*()` variant, directly or indirectly, since
    // Kodi's own settings-transfer machinery can invoke it from exactly
    // this non-reentrant context.
    if (changed)
      m_restartPending = m_restartRequested = true;
    return changed ? ADDON_STATUS_NEED_RESTART : ADDON_STATUS_OK;
  }
  return ADDON_STATUS_OK;
}

void PVRDispatcharr::StartRecordingRefreshThread()
{
  try
  {
    m_recordingRefreshThread = std::thread(
        [this]()
        {
          RunGuardedWorker("recording refresh", m_stopRecordingRefreshThread,
                           [this]()
                           {
                             // Held only while waiting, never across the refresh work below: that work makes
                             // network calls that can take a full request timeout each, and the destructor
                             // and the settings thread both need this mutex briefly to set a flag and wake
                             // this thread (docs/CLOSED_ITEMS.md, "Kodi shutdown / NEED_RESTART teardown can block
                             // for minutes" and "notify_all() without holding the condition variable's mutex").
                             std::unique_lock<std::mutex> lock(m_recordingRefreshMutex);
                             // Real, confirmed bug found via a project-wide review (a 44th-pass
                             // audit), not itself independently reproduced: this loop used to
                             // wait_for() *before* ever doing any real work, so the very first
                             // recurring-rule renewal/timer/recording refresh didn't happen
                             // until a full recording_refresh_minutes (default 5, up to 60 per
                             // settings.xml) had already elapsed since this thread started --
                             // unlike StartChannelEpgRefreshThread()'s own loop, which always
                             // did its first channels/EPG attempt immediately. firstIteration
                             // skips the wait exactly once, so the first pass through the loop
                             // runs the refresh work right away; every later iteration is
                             // completely unchanged from before, including the
                             // m_recordingRefreshIntervalChanged skip-without-refreshing
                             // semantics its own comment below documents.
                             bool firstIteration = true;
                             while (!m_stopRecordingRefreshThread)
                             {
                               if (!firstIteration)
                               {
                                 // The predicate also checks m_recordingRefreshIntervalChanged
                                 // (see its own comment) -- wait_for()'s own deadline is fixed
                                 // the moment it's entered, so a bare notify_all() alone would
                                 // just wake the thread and have it go right back to sleep
                                 // until that same stale deadline; this flag is what actually
                                 // lets a changed recording_refresh_minutes take effect on the
                                 // very next wake, not just at the end of whatever interval was
                                 // already in progress when it changed.
                                 m_recordingRefreshCv.wait_for(lock, std::chrono::minutes(m_recordingRefreshMinutes),
                                                               [this]() {
                                                                 return m_stopRecordingRefreshThread.load() ||
                                                                        m_recordingRefreshIntervalChanged.load();
                                                               });
                                 if (m_stopRecordingRefreshThread)
                                   break;
                                 if (m_recordingRefreshIntervalChanged.exchange(false))
                                   continue; // re-enter wait_for() immediately with the now-current interval
                               }
                               // The first pass runs at start, where the constructor has just reported.
                               const bool resendConnection = !firstIteration;
                               firstIteration = false;
                               lock.unlock();
                               // A report Kodi dropped while the client's calls were blocked (a PVR manager restart
                               // that left this instance running) reaches it here, a refresh interval later.
                               if (resendConnection)
                                 ResendConnectionReport();
                               RenewRecurringRules();
                               // Timers before recordings -- see HandleRealtimeUpdateMessage()'s
                               // own comment on why the order matters here, not just at
                               // AddTimer()'s already-established site.
                               InvalidateAndTriggerTimerAndRecordingUpdate();
                               lock.lock();
                             }
                           });
        });
  }
  catch (const std::exception& e)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: could not start the RecordingRefresh thread: %s", e.what());
  }
}

void PVRDispatcharr::RenewRecurringRules()
{
  std::vector<RecurringRule> rules;
  std::string error;
  if (!m_client.GetRecurringRules(rules, error))
    return;

  time_t now = time(nullptr);
  // Only the occurrence checks need the recordings: the renewal's, for a rule that is due, and the one-time adoption's
  // while it is pending. Otherwise Kodi's own GetRecordings() right after this cycle is the one fetch of them.
  const bool adoptionPending = !(m_recurringAdoption.known && m_recurringAdoption.done);
  const bool renewalDue =
      std::any_of(rules.begin(), rules.end(), [now](const RecurringRule& rule)
                  { return dispatcharr::IsRecurringRuleRenewalDue(rule, now, kRecurringRuleWindowDays); });
  std::vector<Recording> recordings;
  bool haveRecordings = false;
  if (adoptionPending || renewalDue)
  {
    haveRecordings = m_client.GetRecordings(recordings, error);
    now = time(nullptr);
  }

  // The one-time tagging of rules that predate ownership -- see ManagedRecurringRule.h.
  AdoptExistingRecurringRulesOnce(rules, recordings, haveRecordings, now);

  // The per-rule renewal decision itself lives in
  // dispatcharr::ShouldRenewRecurringRule() (RecurringRuleRenewal.{h,cpp})
  // so it's unit-testable standalone -- see that function's own comment. It renews
  // only rules the addon owns, and revives one of them that has run past its end date.
  for (const auto& rule : rules)
  {
    if (!ShouldRenewRecurringRule(rule, recordings, haveRecordings, now, kRecurringRuleWindowDays,
                                  kRecurringRuleRenewalSafetyMarginSeconds))
      continue; // not ours, disabled, still inside its window, or an active/imminent occurrence -- try again next cycle

    const bool revival = rule.endDate <= now;
    time_t newEndDate = now + static_cast<time_t>(kRecurringRuleWindowDays) * 86400;
    std::string extendError;
    if (!m_client.ExtendRecurringRuleEndDate(rule.id, newEndDate, extendError))
    {
      kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to renew recurring rule %d: %s", rule.id,
                extendError.c_str());
    }
    else if (revival)
    {
      kodi::Log(ADDON_LOG_INFO,
                "pvr.dispatcharr-unofficial: recurring rule %d had run past its end date; it is one of this addon's "
                "own, so it was revived with a new %d-day window",
                rule.id, kRecurringRuleWindowDays);
    }
    else if (m_debugLogging)
    {
      kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: renewed recurring rule %d end_date forward", rule.id);
    }
  }
}

void PVRDispatcharr::AdoptExistingRecurringRulesOnce(std::vector<RecurringRule>& rules,
                                                     const std::vector<Recording>& recordings, bool haveRecordings,
                                                     time_t now)
{
  if (m_recurringAdoption.known && m_recurringAdoption.done)
    return;

  if (!m_recurringAdoption.known)
  {
    m_recurringAdoption = dispatcharr::EvaluateInitialAdoption();
    SaveRecurringAdoptionState();
  }
  if (m_recurringAdoption.done)
    return;

  // Which pending rules to tag this cycle and which to leave alone (a recording
  // running or about to start) -- dispatcharr::PlanRecurringRuleAdoption(), tested.
  const dispatcharr::RecurringRuleAdoptionPlan plan = dispatcharr::PlanRecurringRuleAdoption(
      m_recurringAdoption.pending, rules, recordings, haveRecordings, now, kRecurringRuleRenewalSafetyMarginSeconds);
  std::vector<int> stillPending = plan.deferred;
  size_t tagged = 0;
  for (int id : plan.toTag)
  {
    // A rule this session has already failed to tag too many times in a row is left alone until
    // the next start (see kMaxAdoptionRetriesPerSession).
    const auto failed = m_adoptionFailures.find(id);
    if (failed != m_adoptionFailures.end() && failed->second >= dispatcharr::kMaxAdoptionRetriesPerSession)
    {
      stillPending.push_back(id);
      continue;
    }
    auto it = std::find_if(rules.begin(), rules.end(), [id](const RecurringRule& r) { return r.id == id; });
    RecurringRuleEditPatch patch;
    patch.name = AddManagedRuleMarker(it->name);
    // A rule with no end date cannot be saved without one -- see RecurringRuleEdit.h.
    time_t fallbackEnd = ComputeEndDateForOpenEndedRuleEdit(it->endDate, it->startDate, now, kRecurringRuleWindowDays);
    if (fallbackEnd > 0)
      patch.endDate = fallbackEnd;
    std::string patchError;
    long patchStatus = 0;
    if (m_client.UpdateRecurringRule(id, patch, patchError, &patchStatus))
    {
      it->name = *patch.name;
      ++tagged;
      m_adoptionFailures.erase(id);
    }
    else if (dispatcharr::ClassifyAdoptionPatchFailure(patchStatus) == dispatcharr::AdoptionFailureKind::kPermanent)
    {
      // Will fail the same way next time (a validation error, no permission, the rule gone):
      // skipped for good rather than retried every cycle with an ERROR line each time.
      kodi::Log(ADDON_LOG_ERROR,
                "pvr.dispatcharr-unofficial: not marking recurring rule %d as managed, the server refused it (HTTP "
                "%ld): %s -- this rule will not be renewed automatically",
                id, patchStatus, patchError.c_str());
      m_adoptionFailures.erase(id);
    }
    else
    {
      const int failures = ++m_adoptionFailures[id];
      if (failures >= dispatcharr::kMaxAdoptionRetriesPerSession)
      {
        // Stays pending in the saved state (the next start tries again) but is no longer
        // retried this session, so a server that errors on every PATCH is not hit each cycle.
        kodi::Log(
            ADDON_LOG_ERROR,
            "pvr.dispatcharr-unofficial: giving up marking recurring rule %d as managed for this session after %d "
            "failed attempts: %s",
            id, failures, patchError.c_str());
      }
      else
      {
        kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: could not mark recurring rule %d as managed: %s", id,
                  patchError.c_str());
      }
      stillPending.push_back(id);
    }
  }

  m_recurringAdoption.pending = stillPending;
  m_recurringAdoption.done = stillPending.empty();
  SaveRecurringAdoptionState();
  if (tagged > 0)
  {
    kodi::QueueNotification(QUEUE_INFO, "",
                            "Existing recurring rules were marked \"[Kodi]\" and will now be renewed automatically by "
                            "this addon.");
    InvalidateAndTriggerTimerUpdate();
  }
}

// Writes `text` to `path` so a reader never sees a half-written file: it goes to
// "<path>.tmp" first and is renamed over the target. The state files used to be
// written by truncating the real file and then writing it, so a power cut or a
// killed Kodi in between left a truncated file the loader then discards whole --
// for the guide links that loses programmes the guide has already dropped, which
// cannot be rebuilt (found by the 2026-10-04 hardening sweep). Where the rename
// over an existing file is refused (Windows), the old file is removed first and the
// rename retried; if that also fails the text is written straight to the target, so
// a save is never lost for want of a rename.
//
// A complete ".tmp" is never older than the target, which LoadRecordingPlayStates()
// relies on: nothing is written to the target while a ".tmp" cannot be replaced.
// The last complete copy on disk is never truncated: not a target for a ".tmp" that
// could not be written whole (a full disk), and not a ".tmp" that is the only one.
static bool WriteStateFileAtomically(const std::string& path, const std::string& text)
{
  const std::string tmpPath = path + ".tmp";
  // The only copy, after a save that failed in every way below, or a Kodi killed in one: not to be truncated.
  if (!kodi::vfs::FileExists(path, false) && kodi::vfs::FileExists(tmpPath, false) &&
      !kodi::vfs::RenameFile(tmpPath, path))
    return false;
  bool written = false;
  {
    kodi::vfs::CFile file;
    if (file.OpenFileForWrite(tmpPath, true))
    {
      written = file.Write(text.data(), text.size()) == static_cast<ssize_t>(text.size());
      file.Close();
      if (!written)
      {
        kodi::vfs::DeleteFile(tmpPath);
        return false;
      }
    }
    else if (kodi::vfs::FileExists(tmpPath, false) || kodi::vfs::FileExists(path, false))
      return false;
  }
  if (written)
  {
    if (kodi::vfs::RenameFile(tmpPath, path))
      return true;
    kodi::vfs::DeleteFile(path);
    if (kodi::vfs::RenameFile(tmpPath, path))
      return true;
  }
  kodi::vfs::CFile file;
  if (!file.OpenFileForWrite(path, true))
    return false;
  const bool direct = file.Write(text.data(), text.size()) == static_cast<ssize_t>(text.size());
  file.Close();
  if (direct)
    kodi::vfs::DeleteFile(tmpPath);
  return direct;
}

// The whole of a state file into `text`; false, with `text` empty, when it is absent or cannot be opened or read. Part
// of a file is never handed out: it would look like a damaged one.
static bool ReadStateFile(const std::string& path, std::string& text)
{
  text.clear();
  if (!kodi::vfs::FileExists(path, false))
    return false;
  kodi::vfs::CFile file;
  if (!file.OpenFile(path, 0))
    return false;
  char buffer[8192];
  ssize_t got;
  while ((got = file.Read(buffer, sizeof(buffer))) > 0)
    text.append(buffer, static_cast<std::size_t>(got));
  file.Close();
  if (got < 0)
    text.clear();
  return got >= 0;
}

// `name` in the addon's user directory (created first if it does not exist yet), through WriteStateFileAtomically().
static bool SaveStateFile(const char* name, const std::string& text)
{
  const std::string dir = kodi::addon::GetUserPath();
  if (!kodi::vfs::DirectoryExists(dir))
    kodi::vfs::CreateDirectory(dir);
  return WriteStateFileAtomically(kodi::addon::GetUserPath(name), text);
}

void PVRDispatcharr::LoadRecurringAdoptionState()
{
  std::string text;
  if (!ReadStateFile(kodi::addon::GetUserPath("recurring_rule_adoption.json"), text))
    return;
  dispatcharr::RecurringRuleAdoptionState loaded;
  if (dispatcharr::ParseAdoptionState(text, loaded))
    m_recurringAdoption = loaded;
}

void PVRDispatcharr::SaveRecurringAdoptionState()
{
  if (!SaveStateFile("recurring_rule_adoption.json", dispatcharr::SerializeAdoptionState(m_recurringAdoption)))
    kodi::Log(ADDON_LOG_WARNING, "pvr.dispatcharr-unofficial: could not save the recurring-rule marking state");
}

void PVRDispatcharr::StartChannelEpgRefreshThread()
{
  try
  {
    m_channelEpgRefreshThread = std::thread(
        [this]()
        {
          RunGuardedWorker(
              "channel and guide refresh", m_stopChannelEpgRefreshThread,
              [this]()
              {
                // Zero: at once.
                std::chrono::steady_clock::time_point settingsSyncsDueAt{};
                while (true)
                {
                  // Retried here once per cycle for as long as it hasn't
                  // succeeded yet (added 2026-09-27, a 47th-pass audit) -- see
                  // m_timezoneSynced's own comment (PVRDispatcharr.h) for the
                  // real, confirmed startup-timing gap this closes. Cheap once
                  // synced: SyncTimezoneFromDispatcharr() itself isn't called at
                  // all once this is true.
                  //
                  // A change detected *here* (as opposed to the constructor's own
                  // first call, which ignores this) now also triggers a timer
                  // refresh (added 2026-09-27, a 48th-pass audit, fixing a real,
                  // confirmed scheduling bug this retry itself made reachable,
                  // found via a project-wide review, not itself independently
                  // reproduced -- see SyncTimezoneFromDispatcharr()'s own
                  // zoneChangedOut comment, PVRDispatcharr.h, for the full
                  // mechanism): unlike the constructor's call, this one can run
                  // well after Kodi has already fetched and cached timers using
                  // the *old* offset, and nothing previously told Kodi to re-fetch
                  // them with the new one before an edit could read a stale
                  // cached time back and silently shift the rule.
                  //
                  // Done in RunSettingsSyncs(), with the other retried syncs, and not while the instance's settings
                  // writes are held (m_settingsWritesHeld): releasing them runs it straight away.
                  //
                  // At their own due time, not on every cycle: the thread is also woken for the guide or a second look
                  // at an empty list, seconds or a minute apart, and a padding edit that keeps failing would use up its
                  // tries (kMaxPaddingPushRetries) in one go. A system wake makes them due at once.
                  const bool settingsSyncsRan =
                      m_settingsSyncsWanted.exchange(false) || std::chrono::steady_clock::now() >= settingsSyncsDueAt;
                  if (settingsSyncsRan && !m_settingsWritesHeld)
                    RunSettingsSyncs();

                  // Checked (and, if stale, fetched) immediately on every wake,
                  // starting with the very first one -- this is what actually
                  // pre-warms the cache ahead of Kodi's own first GetChannels() call,
                  // rather than only reacting after channel_refresh_hours/
                  // epg_refresh_hours has already elapsed once.
                  if (EnsureChannelsLoaded())
                  {
                    // EnsureChannelsLoaded() itself now fires TriggerChannelGroupsUpdate()/
                    // TriggerChannelUpdate() on every successful commit, regardless
                    // of which thread caused it -- see its own comment.
                    if (m_debugLogging)
                      kodi::Log(ADDON_LOG_DEBUG,
                                "pvr.dispatcharr-unofficial: background thread refreshed channels/groups");
                  }
                  RefreshGuide();
                  RepeatDiscardedGuideAsks();

                  // See dispatcharr::ShouldUseShortChannelEpgRefreshWait()'s own
                  // comment (Staleness.h): a fixed 10-minute wait regardless of
                  // whether channels/EPG have EVER successfully loaded left a
                  // first-ever startup failure unretried for the full interval,
                  // even though the failure-retry gate inside
                  // EnsureChannelsLoaded()/EnsureEpgLoaded() themselves would
                  // otherwise allow a retry within a minute. Read under
                  // m_dataMutex -- same data-race reasoning as
                  // EnsureChannelsLoaded()'s own top-of-function comment.
                  std::chrono::steady_clock::duration wait = std::chrono::minutes(kChannelEpgRefreshCheckMinutes);
                  {
                    std::lock_guard<std::mutex> dataLock(m_dataMutex);
                    const bool neverLoaded =
                        dispatcharr::ShouldUseShortChannelEpgRefreshWait(m_channelsLoadedAt, m_epgLoadedAt);
                    // A guide fetch scheduled by a channel renumbering is due in minutes, not hours. So is the next
                    // channel load while the list is refused (ChannelAccess.h): Kodi is told "access denied" until one
                    // succeeds, and once channels had ever loaded the long wait kept that up to ten minutes after the
                    // account got its access back.
                    if (neverLoaded || dispatcharr::IsGuideRefetchPending(m_epgRefetchDueAt) || m_channelListRefused)
                      wait = std::chrono::minutes(kChannelEpgFailureRetryMinutes);
                    // Until a due time, not for a fixed while: a thread woken for something else in between would
                    // start the wait over. Never under a second, so one that is overdue (its request failed) cannot
                    // spin.
                    const auto now = std::chrono::steady_clock::now();
                    auto waitUntil = [&wait, now](std::chrono::steady_clock::time_point dueAt)
                    {
                      const std::chrono::steady_clock::duration left = dueAt - now;
                      wait = std::clamp<std::chrono::steady_clock::duration>(left, std::chrono::seconds(1), wait);
                    };
                    // Not `wait`: a guide refetch stays pending, with its one-minute cycles, for a whole outage.
                    if (settingsSyncsRan)
                      settingsSyncsDueAt = now + std::chrono::minutes(neverLoaded ? kChannelEpgFailureRetryMinutes
                                                                                  : kChannelEpgRefreshCheckMinutes);
                    waitUntil(settingsSyncsDueAt);
                    // The second look at an empty channel or group list, once its retry gate opens.
                    if (m_channelsFirstEmptyAt != std::chrono::steady_clock::time_point{})
                      waitUntil(m_channelsLastFailedAt + std::chrono::minutes(kChannelEpgFailureRetryMinutes));
                    if (m_groupsFirstEmptyAt != std::chrono::steady_clock::time_point{})
                      waitUntil(m_groupsLastFailedAt + std::chrono::minutes(kChannelEpgFailureRetryMinutes));
                    // A believed empty channel list, which may be a server still coming up.
                    if (m_channels.empty() && !dispatcharr::HasNeverLoadedSuccessfully(m_channelsLoadedAt))
                      waitUntil(
                          dispatcharr::EmptyLineupRecheckDueAt(m_channelsLoadedAt, m_channelsLastFailedAt,
                                                               std::chrono::minutes(kChannelEpgFailureRetryMinutes)));
                    if (!m_guideAsksDiscarded.empty())
                      waitUntil(dispatcharr::GuideRepeatDueAt(m_kodiCameForChannelsAt, m_kodiFinishedLoadingAt,
                                                              m_lastWholeGuideAskAt));
                  }
                  std::unique_lock<std::mutex> lock(m_channelEpgRefreshMutex);
                  // Also woken by RequestGuideFetchIfWanted(): a Kodi callback that found the
                  // guide stale, which this thread fetches on its behalf.
                  m_channelEpgRefreshCv.wait_for(
                      lock, wait,
                      [this]() { return m_stopChannelEpgRefreshThread.load() || m_channelEpgRefreshRequested.load(); });
                  if (m_stopChannelEpgRefreshThread)
                    break;
                  // Cleared before the next cycle's work, so a request made during that work
                  // still earns one more pass (a cheap one when nothing is left to do).
                  m_channelEpgRefreshRequested = false;
                }
              });
        });
  }
  catch (const std::exception& e)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: could not start the ChannelEpgRefresh thread: %s",
              e.what());
  }
}

void PVRDispatcharr::RefreshGuide()
{
  const auto allToldAt = std::exchange(m_allGuidesToldAt, {});
  dispatcharr::GuideMap heldBefore;
  if (EnsureEpgLoaded(heldBefore))
    TellKodiOfChangedGuides(heldBefore, allToldAt);
  else
    m_allGuidesToldAt = allToldAt;
}

void PVRDispatcharr::TellKodiOfChangedGuides(const dispatcharr::GuideMap& heldBefore,
                                             std::chrono::steady_clock::time_point allToldAt)
{
  const auto startedAt = std::chrono::steady_clock::now();
  const bool slept = m_tellAllGuides.exchange(false);
  const bool tellAll =
      slept || dispatcharr::ShouldTellAllGuides(allToldAt, startedAt, std::chrono::hours(m_epgRefreshHours));

  std::vector<std::pair<int, std::string>> keys;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    keys = dispatcharr::GuideKeysInLineupOrder(m_channels, m_ambiguousChannelNumbers);
  }
  const time_t now = time(nullptr);
  std::size_t told = 0;
  for (const auto& [uid, key] : keys)
  {
    {
      // Taken per channel: every channel switch and guide call waits on this mutex, and comparing a whole large guide
      // takes tens of milliseconds. A renumbering that clears the guide meanwhile only makes the rest look changed.
      std::lock_guard<std::mutex> lock(m_dataMutex);
      if (!tellAll && !m_guideAsksOwed.count(uid) &&
          !dispatcharr::ShouldTellChannelGuide(uid, key, m_guideKeysTold, heldBefore, m_epgByChannelNumber, now))
        continue;
      m_guideAsksOwed.insert(uid); // before the trigger, which Kodi may act on at once
      m_guideAsksDiscarded.erase(uid);
    }
    TriggerEpgUpdate(static_cast<unsigned int>(uid));
    ++told;
  }
  m_guideKeysTold = std::unordered_map<int, std::string>(keys.begin(), keys.end());
  m_allGuidesToldAt = tellAll ? startedAt : allToldAt;
  if (m_debugLogging)
    kodi::Log(
        ADDON_LOG_DEBUG,
        "pvr.dispatcharr-unofficial: background thread refreshed EPG; asked Kodi to update %zu of %zu channel(s)%s",
        told, keys.size(), tellAll ? " (all are due)" : "");
}

void PVRDispatcharr::NoteKodiCameForChannels()
{
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    if (std::exchange(m_kodiCameForChannels, true))
      return;
    // An ask made between Kodi's emptying of the queue and this call counts as discarded too: a second import of that
    // channel at worst. One made from here on is safe, also while a round is under way.
    m_guideAsksDiscarded = m_guideAsksOwed;
    m_kodiCameForChannelsAt = std::chrono::steady_clock::now();
    if (m_guideAsksDiscarded.empty())
      return;
  }
  WakeChannelEpgRefreshThread();
}

void PVRDispatcharr::NoteKodiAskedForBackendProperties()
{
  if (m_kodiAskedForBackendProperties.exchange(true))
    return;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_kodiFinishedLoadingAt = std::chrono::steady_clock::now();
    if (m_guideAsksDiscarded.empty())
      return;
  }
  WakeChannelEpgRefreshThread();
}

void PVRDispatcharr::WakeChannelEpgRefreshThread()
{
  {
    // Under the mutex the thread's wait predicate is checked under, so the wake-up cannot be lost between that check
    // and the thread going to sleep.
    std::lock_guard<std::mutex> lock(m_channelEpgRefreshMutex);
    m_channelEpgRefreshRequested = true;
  }
  m_channelEpgRefreshCv.notify_all();
}

void PVRDispatcharr::RepeatDiscardedGuideAsks()
{
  std::vector<int> uids;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    if (m_guideAsksDiscarded.empty() ||
        std::chrono::steady_clock::now() <
            dispatcharr::GuideRepeatDueAt(m_kodiCameForChannelsAt, m_kodiFinishedLoadingAt, m_lastWholeGuideAskAt))
      return;
    // Still owed until Kodi comes for them, so one lost again is told after the next load like any other.
    uids = dispatcharr::GuideAsksToRepeat(m_channels, m_guideAsksDiscarded, m_guideAsksOwed);
    m_guideAsksDiscarded.clear();
  }
  for (int uid : uids)
    TriggerEpgUpdate(static_cast<unsigned int>(uid));
  if (!uids.empty())
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: the guide loaded before Kodi's PVR manager started; asked Kodi again to "
              "update %zu channel(s)",
              uids.size());
}

void PVRDispatcharr::RequestGuideFetchIfWanted()
{
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    if (!dispatcharr::ShouldAttemptGuideFetch(m_epgLoadedAt, m_epgRefetchDueAt, m_epgLastFailedAt,
                                              m_epgDurableFailureCount, std::chrono::steady_clock::now(),
                                              std::chrono::hours(m_epgRefreshHours),
                                              std::chrono::minutes(kChannelEpgFailureRetryMinutes)))
      return;
  }
  WakeChannelEpgRefreshThread();
}

void PVRDispatcharr::HandleRefreshEvent(dispatcharr::RefreshEventKind kind)
{
  const auto now = std::chrono::steady_clock::now();
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    if (kind == dispatcharr::RefreshEventKind::kGuideParsed)
    {
      // Not at once: several sources often finish close together, and each fetch downloads the whole guide. The
      // background thread runs it when due and, while one is pending, checks every minute.
      m_epgRefetchDueAt = dispatcharr::ScheduleGuideRefetchForEvent(m_epgRefetchDueAt, now, m_epgLoadedAt);
    }
    else
    {
      // Aged to just-stale, never to the zero "never loaded" sentinel (see dispatcharr::MarkStaleForWake()): the list
      // in hand is still good to show while the background thread fetches the new one.
      m_channelsLoadedAt =
          dispatcharr::MarkStaleForWake(m_channelsLoadedAt, now, std::chrono::hours(m_channelRefreshHours));
      ++m_channelsGeneration;
    }
  }
  if (m_debugLogging)
    kodi::Log(ADDON_LOG_INFO, "pvr.dispatcharr-unofficial: realtime update: a Dispatcharr %s refresh finished; %s",
              kind == dispatcharr::RefreshEventKind::kGuideParsed ? "guide (EPG)" : "channel (M3U)",
              kind == dispatcharr::RefreshEventKind::kGuideParsed ? "fetching the guide again shortly"
                                                                  : "fetching the channel list again");
  WakeChannelEpgRefreshThread();
}

void PVRDispatcharr::HandleRealtimeUpdateMessage(const std::string& message)
{
  // The wire-shape/relevant-event-type parsing itself lives in
  // dispatcharr::ParseRelevantRealtimeUpdateEventType() (RealtimeUpdateParser.{h,cpp})
  // so it's unit-testable standalone -- see that function's own comment.
  // An EPG or M3U refresh that has just finished on the server is its own kind of event: it says Dispatcharr's guide or
  // channel list differs from the copy this addon holds, which would otherwise be noticed at the next polling window
  // (hours). See dispatcharr::ClassifyRefreshEvent() for what the real sequences look like.
  // One parse for both questions (ClassifyRealtimeUpdateMessage()): a realtime message used to be parsed twice.
  dispatcharr::RealtimeUpdateMessage classified = dispatcharr::ClassifyRealtimeUpdateMessage(message);
  if (classified.refresh != dispatcharr::RefreshEventKind::kNone)
  {
    HandleRefreshEvent(classified.refresh);
    return;
  }
  std::string eventType = std::move(classified.recordingEventType);
  if (eventType.empty())
    return;

  if (m_debugLogging)
    kodi::Log(ADDON_LOG_INFO, "pvr.dispatcharr-unofficial: realtime update received: %s", eventType.c_str());
  // Timers *before* recordings, matching AddTimer()'s own already-
  // established order (fixed 2026-09-27, a 41st-pass audit, fixing a
  // real latch bug found via a project-wide review, confirmed against
  // Kodi's own real current SDK source, not itself independently
  // reproduced): CPVRRecording::IsInProgress() (PVRRecording.cpp) only
  // ever re-checks GetRecordingTimer() while m_bInProgress is still true
  // -- once it finds no matching timer, it latches to false permanently,
  // never re-checking again no matter what changes afterward. A brand
  // new CPVRRecording starts with m_bInProgress = true (Reset()), so a
  // newly-started recording whose corresponding RECORDING-state timer
  // hasn't reached Kodi's own Timers list *yet* latches to "not in
  // progress" the moment anything calls IsInProgress() on it in that
  // gap -- and something does, ambiently, about once a second:
  // CPVRManager::Process()'s own main loop calls
  // TriggerRecordingsSizeInProgressUpdate() (which calls IsInProgress()
  // on every recording) on every iteration once any client declares
  // SetSupportsRecordingSize(true), which this addon does. Firing the
  // recordings update first (the order this code used before this fix)
  // left exactly that gap open between the two HTTP round-trips this
  // pair of Trigger*Update() calls schedules; firing timers first closes
  // it, at the (already-accepted-elsewhere -- see AddTimer()'s own
  // comment) small cost of the two updates not landing atomically.
  InvalidateAndTriggerTimerAndRecordingUpdate();
}

void PVRDispatcharr::StartRealtimeUpdateThread()
{
  try
  {
    m_realtimeUpdateThread = std::thread(
        [this]()
        {
          RunGuardedWorker(
              "realtime update", m_stopRealtimeUpdateThread,
              [this]()
              {
                constexpr int kMessageReadTimeoutSeconds = 5; // bounds how quickly a stop request is noticed
                int backoffSeconds = dispatcharr::kInitialReconnectBackoffSeconds;
                // True from the moment a session ends (or a connect attempt fails)
                // until the next successful connect: a recording finishing or a
                // timer edited elsewhere while nothing was listening is never
                // pushed again, so without a refresh on reconnect it waited for the
                // next periodic one (recording_refresh_minutes) to show up. Not
                // armed before the very first attempt -- Kodi has just loaded
                // timers and recordings itself then.
                bool resyncOnConnect = false;

                auto shouldStop = [this]()
                {
                  std::lock_guard<std::mutex> lock(m_realtimeUpdateMutex);
                  return m_stopRealtimeUpdateThread.load();
                };

                while (!shouldStop())
                {
                  // m_client's own (construction-time) connection settings, not a
                  // fresh LoadConfigFromSettings() read (fixed 2026-09-27, a
                  // 47th-pass audit -- see DispatcharrClient::GetConnectionSettings()'s
                  // own comment for the real, confirmed bug this fixes): a live
                  // settings read here could reconnect to a *different* host
                  // using the *previous* server's own JWT below, for however long
                  // Kodi's blocking NEED_RESTART dialog leaves this old instance
                  // still running after a host/username change.
                  std::string host;
                  int port = 0;
                  bool useHttps = false;
                  bool verifySsl = true;
                  int timeoutSeconds = 30;
                  m_client.GetConnectionSettings(host, port, useHttps, verifySsl, timeoutSeconds);
                  std::string token, error;
                  if (m_client.GetAccessToken(token, error))
                  {
                    WebSocketClient ws;
                    ws.SetStopCheck([&shouldStop]() { return shouldStop(); });
                    std::string pathAndQuery = "/ws/?token=" + token;
                    if (ws.Connect(host, port, useHttps, pathAndQuery, verifySsl, timeoutSeconds, error))
                    {
                      // Fix for a real, confirmed bug found via a project-wide
                      // review (a 26th-pass audit), not itself independently
                      // reproduced: a stale wake nudge left over from *before*
                      // this connection was established could otherwise tear
                      // down this brand-new, healthy session for no reason.
                      // Concretely: system suspend kills the previous session
                      // outright, so the outer loop's own reconnect-on-failure
                      // path (not OnSystemWake()'s nudge mechanism at all) can
                      // already have re-established a fresh connection here by
                      // the time Kodi actually delivers OnSystemWake() for that
                      // same resume -- the inner loop's own wake branch below has
                      // no way to tell "this connection predates the wake, still
                      // unproven" apart from "this connection postdates it, the
                      // flag is just stale," and without this reset it treated
                      // both the same, tearing down an already-fine session and
                      // paying a full reconnect (plus, since the resulting
                      // session then fails WasSessionHealthy()'s own 30s minimum,
                      // a doubled backoff wait) for nothing.
                      m_wakeRealtimeUpdateThread = false;
                      if (m_debugLogging)
                        kodi::Log(ADDON_LOG_INFO, "pvr.dispatcharr-unofficial: realtime updates: connected");
                      auto connectedAt = std::chrono::steady_clock::now();
                      if (resyncOnConnect)
                      {
                        resyncOnConnect = false;
                        kodi::Log(ADDON_LOG_DEBUG,
                                  "pvr.dispatcharr-unofficial: realtime updates reconnected -- refreshing timers and "
                                  "recordings for anything missed while disconnected");
                        // Timers before recordings -- see HandleRealtimeUpdateMessage()'s own comment.
                        InvalidateAndTriggerTimerAndRecordingUpdate();
                      }

                      while (!shouldStop())
                      {
                        std::string message;
                        int result = ws.ReceiveTextMessage(message, kMessageReadTimeoutSeconds, error);
                        if (result == 1)
                        {
                          HandleRealtimeUpdateMessage(message);
                          // A live message just proved this session survived
                          // whatever prompted a wake nudge -- consume it without
                          // acting on it (see the result==0 branch below for why
                          // it matters when nothing was actually proven).
                          m_wakeRealtimeUpdateThread = false;
                        }
                        else if (result < 0)
                        {
                          if (m_debugLogging)
                            kodi::Log(ADDON_LOG_INFO, "pvr.dispatcharr-unofficial: realtime updates: %s",
                                      error.c_str());
                          break; // reconnect
                        }
                        else if (m_wakeRealtimeUpdateThread.exchange(false))
                        {
                          // A system wake happened while this session was
                          // already connected, and nothing has arrived since to
                          // prove it's still actually alive (a plain read
                          // timeout tells us nothing either way). A real gap
                          // found via a project-wide review, not reproduced
                          // live: OnSystemWake() only ever cut short the OUTER
                          // reconnect wait below, never anything here -- so a
                          // session that looked "connected" going into suspend
                          // sat unchecked until TCP keepalive eventually noticed
                          // (added the prior pass specifically for a dead
                          // session, up to ~195s on Linux), completely bypassing
                          // the whole point of an immediate wake nudge for
                          // exactly the case a suspend/resume is most likely to
                          // produce. Force a reconnect right away instead of
                          // waiting that out.
                          if (m_debugLogging)
                            kodi::Log(
                                ADDON_LOG_INFO,
                                "pvr.dispatcharr-unofficial: realtime updates: forcing reconnect after system wake");
                          break; // reconnect
                        }
                        // result == 0 with no pending wake nudge: just a read
                        // timeout with nothing new -- loop and re-check
                        // shouldStop().
                      }
                      ws.Close();
                      resyncOnConnect = true;

                      // Only reset backoff to the floor once this session has
                      // proven itself healthy for a real minimum stretch, rather
                      // than the instant Connect() itself succeeded -- see
                      // dispatcharr::WasSessionHealthy()'s own comment
                      // (AuthBackoff.h) for the reconnect-storm this avoids.
                      if (dispatcharr::WasSessionHealthy(std::chrono::steady_clock::now() - connectedAt))
                        backoffSeconds = dispatcharr::kInitialReconnectBackoffSeconds;
                    }
                    else
                    {
                      resyncOnConnect = true;
                      if (m_debugLogging)
                      {
                        kodi::Log(ADDON_LOG_INFO, "pvr.dispatcharr-unofficial: realtime updates: connect failed: %s",
                                  error.c_str());
                      }
                    }
                  }
                  else
                  {
                    resyncOnConnect = true;
                    if (m_debugLogging)
                    {
                      kodi::Log(ADDON_LOG_INFO,
                                "pvr.dispatcharr-unofficial: realtime updates: could not get an access token: %s",
                                error.c_str());
                    }
                  }

                  if (shouldStop())
                    break;

                  std::unique_lock<std::mutex> lock(m_realtimeUpdateMutex);
                  // Also wakes on m_wakeRealtimeUpdateThread (see OnSystemWake()) --
                  // wait_for()'s return tells the two apart from a natural timeout:
                  // true means the predicate was satisfied early (stop or wake), false
                  // means the full backoffSeconds actually elapsed.
                  bool predicateSatisfied = m_realtimeUpdateCv.wait_for(
                      lock, std::chrono::seconds(backoffSeconds),
                      [this]() { return m_stopRealtimeUpdateThread.load() || m_wakeRealtimeUpdateThread.load(); });
                  if (m_stopRealtimeUpdateThread)
                    break;
                  // The decision itself lives in
                  // dispatcharr::ComputeNextReconnectBackoffSeconds() (AuthBackoff.h,
                  // alongside ComputeLoginBackoffSeconds()) so it's unit-testable
                  // standalone -- see that function's own comment.
                  bool wokenByNudge = predicateSatisfied && m_wakeRealtimeUpdateThread.exchange(false);
                  backoffSeconds = dispatcharr::ComputeNextReconnectBackoffSeconds(backoffSeconds, wokenByNudge);
                }
              });
        });
  }
  catch (const std::exception& e)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: could not start the RealtimeUpdate thread: %s", e.what());
  }
}

// ---------------------------------------------------------------------
// General
// ---------------------------------------------------------------------

PVR_ERROR PVRDispatcharr::GetCapabilities(kodi::addon::PVRCapabilities& capabilities)
try
{
  capabilities.SetSupportsTV(true);
  capabilities.SetSupportsRadio(true);
  capabilities.SetSupportsEPG(true);
  capabilities.SetSupportsChannelGroups(true);
  // Recording, deleting and renaming need DVR "manage" access; a view-only account
  // would be offered all of them and fail every time -- see
  // SyncDvrAccessFromDispatcharr(). Playback and the recordings list stay.
  const bool canManageDvr = m_dvrManageAllowed;
  capabilities.SetSupportsRecordings(true);
  capabilities.SetSupportsRecordingsDelete(canManageDvr);
  // Backed by Dispatcharr's real POST .../recordings/{id}/update-metadata/
  // (confirmed against its source, not its OpenAPI schema -- see
  // DispatcharrClient::RenameRecording()'s own comment). Works for both
  // completed and in-progress recordings alike, since it's a plain
  // custom_properties write independent of either playback path.
  capabilities.SetSupportsRecordingsRename(canManageDvr);
  // Sourced from custom_properties.bytes_written, already present in the
  // same GetRecordings() payload -- see Recording::bytesWritten's own
  // comment for why it reads 0 while a recording is still in progress.
  capabilities.SetSupportsRecordingSize(true);
  capabilities.SetSupportsTimers(canManageDvr);
  // Kept by the addon (RecordingPlayState.h), Dispatcharr has no place for them. Kodi then lists recordings
  // with these values, but still feeds what its own store has for the path into the setters when one is started.
  capabilities.SetSupportsRecordingPlayCount(true);
  capabilities.SetSupportsLastPlayedPosition(true);
  // Backed by this addon's companion recording_edl Dispatcharr plugin (see
  // GetRecordingEdl() below) -- safe to declare unconditionally the same
  // way SetHandlesInputStream() is: a recording with no comskip markers
  // (the common case) or with the plugin not installed just gets an empty
  // EDL back, not an error, so there's no reason to gate this on a
  // setting the way, say, enable_catchup_ffmpegdirect_seek gates a
  // genuinely optional dependency.
  capabilities.SetSupportsRecordingEdl(true);
  capabilities.SetSupportsDescrambleInfo(false);
  // For server-side timeshift's OpenLiveStream()/ReadLiveStream()/
  // SeekLiveStream() (see GetChannelStreamProperties()) and in-progress
  // recording playback's equivalents -- Kodi only actually calls these
  // when GetChannelStreamProperties()/GetRecordingStreamProperties() left
  // STREAMURL unset. Safe to declare unconditionally regardless of
  // live_timeshift_mode: with it set to Off, GetChannelStreamProperties()
  // sets STREAMURL instead, and Kodi simply never calls these for a live
  // channel in that case.
  capabilities.SetHandlesInputStream(true);
  // Kodi 22 closes the previous recorded stream before each open unless told otherwise, and answers pause, real-time
  // and times for a recording through the legacy per-addon calls. With this set it keeps the old stream open until it
  // closes it itself, and asks per stream id (IsRecordedStreamRealTime(), PauseRecordedStream(),
  // GetRecordedStreamTimes()). DispatcharrClient keys every recorded stream's state by that id.
  // StreamClosed() is deliberately not overridden: it is only called for addons that do not handle the input stream.
  capabilities.SetSupportsMultipleRecordedStreams(true);
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetBackendName(std::string& name)
try
{
  name = "Dispatcharr";
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetBackendVersion(std::string& version)
try
{
  // Real Dispatcharr server version, fetched once at startup -- see
  // m_backendVersion's own comment and GetServerVersion().
  version = m_backendVersion;
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetBackendHostname(std::string& hostname)
try
{
  // The host as configured, without the scheme, port or IPv6 brackets GetConnectionString() adds. Only returned to
  // Kodi's PVR information screen, never logged: a hostname can identify a deployment. The client's host, not the saved
  // setting: until a host change's restart, the instance is still talking to the old one (the 2026-11-14 sweep).
  std::string host;
  int port = 0;
  bool useHttps = false, verifySsl = true;
  int timeoutSeconds = 0;
  m_client.GetConnectionSettings(host, port, useHttps, verifySsl, timeoutSeconds);
  hostname = host;
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetConnectionString(std::string& connection)
try
{
  // FormatHostForUrl() brackets an IPv6 literal, so "[::1]:9191" reads as
  // host and port instead of "::1:9191". The address in use, as GetBackendHostname() above: Kodi's connection-state
  // notice and Event Log name it.
  std::string host;
  int port = 0;
  bool useHttps = false, verifySsl = true;
  int timeoutSeconds = 0;
  m_client.GetConnectionSettings(host, port, useHttps, verifySsl, timeoutSeconds);
  connection = dispatcharr::FormatHostForUrl(host) + ":" + std::to_string(port);
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::OnSystemWake()
try
{
  // See m_wakeRealtimeUpdateThread's own comment. A no-op if the thread
  // isn't running (enable_realtime_updates off) or isn't currently in its
  // reconnect wait (e.g. already mid-connect) -- the flag just gets
  // checked and cleared on that thread's own next wait_for() regardless.
  {
    // Under the mutex the realtime thread's wait predicate is checked under, so the wake-up
    // cannot be lost between that check and the thread going to sleep.
    std::lock_guard<std::mutex> flagLock(m_realtimeUpdateMutex);
    m_wakeRealtimeUpdateThread = true;
  }
  m_realtimeUpdateCv.notify_all();
  // Added 2026-09-27, a 42nd-pass audit, fixing a real, confirmed gap
  // found via a project-wide review, confirmed against Kodi's own real
  // current SDK source, not itself independently reproduced: this is
  // the one place in this whole ordering problem (see DeleteRecording()'s
  // own comment) an addon can actually get *ahead* of Kodi's own
  // resume-from-suspend ordering rather than just avoiding making it
  // worse. CPVRManager::OnWake() (PVRManager.cpp) calls
  // CPVRClients::OnSystemWake() -- which is what invokes this very
  // callback, synchronously, for every client, before OnWake() itself
  // goes on to call TriggerRecordingsUpdate() *before*
  // TriggerTimersUpdate() a few lines later. Kodi's own job queue
  // (CPVRManagerJobQueue::AppendJob()) is FIFO and only dedupes a job
  // against another already-pending job of the exact same type -- so a
  // pvr-update-timers-<id> job queued here, while this callback is still
  // running, is guaranteed to execute before whatever
  // TriggerRecordingsUpdate() queues moments later in the very same
  // OnWake() call, closing the same latch-bug window a suspend/resume
  // cycle would otherwise open (a recording that started, or had its
  // recording-vs-scheduled state otherwise change, while the device was
  // asleep).
  InvalidateAndTriggerTimerUpdate();
  // The channel list, the guide and the access token are all timed on
  // steady_clock, which doesn't advance while the device sleeps (see
  // dispatcharr::MarkStaleForWake()). Kodi's own CPVRManager::OnWake() asks
  // for channels and EPG again right after this returns, and without this the
  // addon would answer from whatever it fetched before the sleep -- for up to
  // channel_refresh_hours/epg_refresh_hours of awake time, and the guide's
  // dummy window is only ~3 days, so a long sleep could leave it entirely in
  // the past. The token has the same blind spot over a much shorter window,
  // and a WebSocket reconnect after wake has no reactive 401 to fix it. The
  // retried settings syncs' due time runs on the same clock.
  m_settingsSyncsWanted = true;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    const auto now = std::chrono::steady_clock::now();
    m_channelsLoadedAt =
        dispatcharr::MarkStaleForWake(m_channelsLoadedAt, now, std::chrono::hours(m_channelRefreshHours));
    ++m_channelsGeneration;
    // The guide too: a fetch already running across the suspend would otherwise commit as fresh and undo the ageing
    // below.
    ++m_epgGeneration;
    m_epgLoadedAt = dispatcharr::MarkStaleForWake(m_epgLoadedAt, now, std::chrono::hours(m_epgRefreshHours));
    // A device waking up may be on a different network than the one that got
    // the rejection, so a grown retry interval shouldn't carry across.
    m_epgLastFailedAt = {};
    m_epgDurableFailureCount = 0;
  }
  m_tellAllGuides = true;
  m_client.InvalidateAccessToken();
  // Kodi 22 blocks the client's calls between OnSystemSleep() and this call, and drops a connection report made in
  // that window (ConnectionReportLatch::RequestResend()). Kodi 21 does not block them there, so this changes nothing.
  ResendConnectionReport();
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

// ---------------------------------------------------------------------
// Data loading / caching
// ---------------------------------------------------------------------

bool PVRDispatcharr::EnsureChannelsLoaded(bool forceStale)
{
  auto now = std::chrono::steady_clock::now();
  {
    // Reading m_channelsLoadedAt under the same mutex that writes it
    // below (a real, confirmed data race otherwise -- this addon's own
    // background channel/EPG refresh thread and one of Kodi's own
    // calling threads for GetChannels()/GetChannelGroups()/etc. can both
    // call this concurrently; a plain std::chrono::time_point has no
    // synchronization of its own). The full gating decision (channels/EPG
    // staleness, a pending channel-groups-only retry, and the
    // channels-failure backoff) lives in dispatcharr::ShouldFetchChannels()
    // (Staleness.h) so it's unit-testable standalone -- see that
    // function's own comment, including the real bug fixed there (found
    // via a project-wide review): gating the channels-failure backoff
    // only when channels/EPG were stale left a groups-only retry free to
    // call GetChannels() completely unthrottled, since the function body
    // below always calls it first regardless of which trigger fired.
    std::lock_guard<std::mutex> lock(m_dataMutex);
    // A refused empty list is looked at again whatever its age: raising channel_refresh_hours meanwhile makes the held
    // one count as fresh again, and the look would never come.
    const bool secondLookDue = m_channelsFirstEmptyAt != std::chrono::steady_clock::time_point{};
    if (!dispatcharr::ShouldFetchChannels(
            m_channelsLoadedAt, m_channelsLastFailedAt, m_groupsLastFailedAt, now,
            dispatcharr::ChannelListMaxAge(!m_channels.empty(), std::chrono::hours(m_channelRefreshHours)),
            std::chrono::minutes(kChannelEpgFailureRetryMinutes), forceStale || secondLookDue))
      return false;
  }

  // See m_channelsFetchMutex's own comment. A caller that had to wait re-runs
  // the same gate afterwards -- with its own `forceStale` too, but the
  // first caller's commit just made the cache fresh, and `forceStale` only
  // bypasses the staleness check, not a retry backoff, so a forced caller
  // still refetches once after another caller's *forced* fetch; only the
  // unforced pair (the startup race) collapses into one fetch. `now` is
  // compared against the load time so "someone else just loaded it" can be
  // told from "nothing was due".
  std::unique_lock<std::mutex> fetchLock(m_channelsFetchMutex);
  uint64_t channelsGenerationAtStart = 0;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    channelsGenerationAtStart = m_channelsGeneration;
    if (m_channelsLoadedAt > now)
      return true;
    const bool secondLookDue = m_channelsFirstEmptyAt != std::chrono::steady_clock::time_point{};
    if (!dispatcharr::ShouldFetchChannels(
            m_channelsLoadedAt, m_channelsLastFailedAt, m_groupsLastFailedAt, now,
            dispatcharr::ChannelListMaxAge(!m_channels.empty(), std::chrono::hours(m_channelRefreshHours)),
            std::chrono::minutes(kChannelEpgFailureRetryMinutes), forceStale || secondLookDue))
      return false;
  }

  std::vector<Channel> channels;
  std::vector<ChannelGroup> groups;
  std::string error;
  long channelsStatus = 0;
  bool ok = m_client.GetChannels(channels, error, &channelsStatus);
  if (!ok)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to load channels: %s", error.c_str());
    if (dispatcharr::IsChannelListRefused(channelsStatus))
      NoteChannelListRefused();
    // A fresh timestamp here, not the entry-time `now` above (fixed
    // 2026-09-27, a 46th-pass audit, fixing a real, confirmed bug found
    // via a project-wide review, not itself independently reproduced):
    // GetChannels()'s own CURL timeout is `timeoutSeconds` (30s default),
    // comfortably able to exceed kChannelEpgFailureRetryMinutes (60s) on
    // its own for a slow/hanging failure (a genuine timeout, not just a
    // fast refused/RST) if `timeoutSeconds` is configured higher than
    // default -- and EnsureEpgLoaded()'s own XMLTV fetch (same failure-
    // timestamp pattern, its own comment) always can, at 4x this value.
    // Stamping the failure with the stale, pre-call `now` meant
    // IsRetryDue() saw the gate as already open the instant the failure
    // was even recorded, defeating the whole point of throttling a
    // repeated slow failure -- exactly the case that gate exists for,
    // not the fast-fail case it accidentally still worked for.
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_channelsLastFailedAt = std::chrono::steady_clock::now();
    // A server that went away between two empty answers is still coming up: the second one starts the clock again.
    m_channelsFirstEmptyAt = {};
    m_groupsFirstEmptyAt = {};
    return false;
  }

  NoteChannelListReadable();

  bool channelsRefused = false;
  bool secondLookOwed = false;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    const auto answeredAt = std::chrono::steady_clock::now();
    const bool neverLoaded = dispatcharr::HasNeverLoadedSuccessfully(m_channelsLoadedAt);
    if (dispatcharr::ShouldRefuseEmptyLineup(!m_channels.empty(), neverLoaded, channels.empty(), m_channelsFirstEmptyAt,
                                             answeredAt))
    {
      if (m_channelsFirstEmptyAt == std::chrono::steady_clock::time_point{})
      {
        m_channelsFirstEmptyAt = answeredAt;
        secondLookOwed = true;
        if (neverLoaded)
          kodi::Log(ADDON_LOG_WARNING,
                    "pvr.dispatcharr-unofficial: Dispatcharr's first channel list is empty; leaving Kodi the channels "
                    "it has and asking again in a minute");
        else
          kodi::Log(ADDON_LOG_WARNING,
                    "pvr.dispatcharr-unofficial: Dispatcharr sent an empty channel list; keeping the %zu channel(s) "
                    "already loaded and asking again in a minute",
                    m_channels.size());
      }
      // Handled as a failed fetch, for its retry gate, and aged so that the retry comes even when this fetch was a
      // forced one over a list that was not stale. A list that never loaded stays that, so Kodi is given an error.
      m_channelsLastFailedAt = answeredAt;
      m_channelsLoadedAt =
          dispatcharr::MarkStaleForWake(m_channelsLoadedAt, answeredAt, std::chrono::hours(m_channelRefreshHours));
      // The groups were not asked for, so nothing says that an empty answer to them still stands.
      m_groupsFirstEmptyAt = {};
      channelsRefused = true;
    }
    else
    {
      if (m_channelsFirstEmptyAt != std::chrono::steady_clock::time_point{} && channels.empty())
        kodi::Log(ADDON_LOG_WARNING,
                  "pvr.dispatcharr-unofficial: Dispatcharr's channel list is still empty; taking it as it is");
      m_channelsFirstEmptyAt = {};
    }
  }
  // This may be one of Kodi's threads, with the background one in its long wait: wake it, so that it waits for the
  // second look instead.
  if (secondLookOwed)
    WakeChannelEpgRefreshThread();
  if (channelsRefused)
    return false;

  // Groups are best-effort: a channel list is still useful without them.
  // A *failed* fetch must not wipe out the previously-known-good groups
  // list though -- a real, confirmed cache-poisoning bug found via a
  // project-wide review, the same class already fixed for
  // EnsureTimerRulesLoaded() (see its own comment): committing an empty
  // groups list on a transient failure, cached fresh for the next
  // channel_refresh_hours (12h by default), makes Kodi (which syncs
  // channel groups with the backend) remove every group until the next
  // successful refresh. Falls back to the previous m_groups, re-filtered
  // against the just-fetched channels (which did succeed) below, rather
  // than an empty list.
  //
  // Not asked for beside an empty channel list: every group would be filtered out below, and a believed empty list is
  // looked at every few minutes.
  std::string groupsError;
  bool groupsOk = channels.empty() || m_client.GetChannelGroups(groups, groupsError);
  if (!groupsOk)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to load channel groups: %s", groupsError.c_str());
    std::lock_guard<std::mutex> lock(m_dataMutex);
    groups = m_groups;
    m_groupsFirstEmptyAt = {}; // as for the channels above
  }
  else
  {
    // Only beside a channel list that has something in it: with no channels there are no groups to keep.
    std::lock_guard<std::mutex> lock(m_dataMutex);
    const auto answeredAt = std::chrono::steady_clock::now();
    // Beside an empty channel list the groups were not asked for, so with the channels just back this is a first answer
    // too, from a server that may have filled one table and not yet the other.
    if (m_channels.empty() && !channels.empty())
      m_groupsLoadedAt = {};
    const bool neverLoaded = dispatcharr::HasNeverLoadedSuccessfully(m_groupsLoadedAt);
    if (!channels.empty() && dispatcharr::ShouldRefuseEmptyLineup(!m_groups.empty(), neverLoaded, groups.empty(),
                                                                  m_groupsFirstEmptyAt, answeredAt))
    {
      if (m_groupsFirstEmptyAt == std::chrono::steady_clock::time_point{})
      {
        m_groupsFirstEmptyAt = answeredAt;
        secondLookOwed = true;
        if (neverLoaded)
          kodi::Log(ADDON_LOG_WARNING,
                    "pvr.dispatcharr-unofficial: Dispatcharr's first channel group list is empty; leaving Kodi the "
                    "groups it has and asking again in a minute");
        else
          kodi::Log(ADDON_LOG_WARNING,
                    "pvr.dispatcharr-unofficial: Dispatcharr sent an empty channel group list; keeping the %zu "
                    "group(s) already loaded and asking again in a minute",
                    m_groups.size());
      }
      groupsOk = false; // retried like a failed one
      groups = m_groups;
    }
    else
      m_groupsFirstEmptyAt = {};
  }

  // The filtering itself lives in dispatcharr::FilterChannelGroupsWithChannels()
  // (ChannelGroupFilter.h) so it's unit-testable standalone -- see that
  // function's own comment.
  groups = FilterChannelGroupsWithChannels(std::move(groups), channels);

  bool shouldTriggerKodiSync = false;
  std::string newlySharedNumbers;
  // A renumbering drops the guide; it is destroyed with this, outside m_dataMutex (see EnsureEpgLoaded()'s swap).
  decltype(m_epgByChannelNumber) droppedGuide;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    // Fix for a real, confirmed bug found via a project-wide review (a
    // 23rd-pass audit), confirmed against Dispatcharr's own real current
    // upstream source, not itself independently reproduced: this addon's
    // own channel and EPG refreshes run on completely independent timers,
    // with nothing telling the EPG side that a channel renumbering (e.g.
    // Dispatcharr's own "compact numbering" scheme closing a gap after a
    // channel is hidden) just happened -- see
    // dispatcharr::HaveChannelNumbersChanged()'s own comment
    // (ChannelRenumbering.h) for the full account. Comparing against
    // m_channels *before* it's overwritten below, naturally false on a
    // first load (m_channels starts empty, so there's no common id to
    // disagree on yet). Only resets m_epgLoadedAt, not m_epgLastFailedAt --
    // the failure backoff still applies if the forced re-fetch this
    // triggers happens to fail.
    //
    // Also clears m_epgByChannelNumber outright, not just the loaded-at
    // timestamp (added 2026-09-26, a 26th-pass audit, fixing a real,
    // confirmed residual gap in the fix above found via a project-wide
    // review, not itself independently reproduced): resetting
    // m_epgLoadedAt alone still leaves the *old*, now-mismatched-keyed
    // EPG data in place to keep serving until the forced re-fetch this
    // triggers actually succeeds -- if that re-fetch is itself delayed
    // or fails, a renumbered channel keeps showing its former
    // neighbor's guide in the meantime instead of just no guide.
    // Clearing outright is safe: confirmed against Kodi's own real
    // source that its own EPG update merges entries and keeps a
    // channel's existing (already-cached-by-Kodi) tags when this addon
    // returns none for it, rather than blanking the display -- so this
    // trades "definitely wrong" for "briefly nothing new", not for a
    // visibly empty guide.
    bool channelNumbersChanged = dispatcharr::HaveChannelNumbersChanged(m_channels, channels);
    // Decided here, against m_channels/m_groups before they're overwritten
    // below -- see HasChannelLineupChanged()'s own comment.
    //
    // Groups that load for the first time count as a change even when there are none: Kodi was given an error for them
    // until now, and would keep the ones in its database until the 24-hour fallback.
    bool lineupChanged = dispatcharr::HasChannelLineupChanged(m_channels, m_groups, channels, groups) ||
                         (groupsOk && dispatcharr::HasNeverLoadedSuccessfully(m_groupsLoadedAt));
    const bool channelsCameBack =
        m_channels.empty() && !channels.empty() && !dispatcharr::HasNeverLoadedSuccessfully(m_channelsLoadedAt);
    shouldTriggerKodiSync = dispatcharr::ShouldTriggerKodiChannelSync(lineupChanged, m_lastChannelSyncTriggerAt,
                                                                      std::chrono::steady_clock::now(),
                                                                      std::chrono::hours(kChannelSyncMaxSilenceHours));
    if (shouldTriggerKodiSync)
      m_lastChannelSyncTriggerAt = std::chrono::steady_clock::now();
    // Recomputed fresh from this fetch's own channel list every time, not
    // accumulated -- see m_ambiguousChannelNumbers's own comment
    // (PVRDispatcharr.h) for the real, live-confirmed bug this exists to
    // fix.
    auto sharedNumbers = dispatcharr::FindAmbiguousChannelNumbers(channels);
    if (sharedNumbers != m_ambiguousChannelNumbers)
      newlySharedNumbers = dispatcharr::DescribeSharedNumbers(sharedNumbers);
    m_ambiguousChannelNumbers = std::move(sharedNumbers);
    m_channels = std::move(channels);
    m_groups = std::move(groups);
    // The commit time, not the entry-time `now`: a caller that was waiting on
    // m_channelsFetchMutex tells "someone loaded this after I started" from
    // "nothing was due" by comparing against its own, earlier, entry time.
    m_channelsLoadedAt = std::chrono::steady_clock::now();
    // A fetch that began before something said the list was already out of date (an M3U refresh finished while it
    // ran: it may have read the lineup from before) keeps what it read but is not called fresh, so the refetch the
    // event asked for still happens.
    if (!dispatcharr::IsFetchStillCurrent(channelsGenerationAtStart, m_channelsGeneration))
      m_channelsLoadedAt = dispatcharr::MarkStaleForWake(m_channelsLoadedAt, m_channelsLoadedAt,
                                                         std::chrono::hours(m_channelRefreshHours));
    m_channelsLastFailedAt = {};
    // A fresh timestamp here, not the entry-time `now` above (fixed
    // 2026-09-27, a 47th-pass audit, fixing a real gap the 46th-pass
    // fix of this same stale-timestamp bug class missed in this exact
    // function, found via a project-wide review, not itself
    // independently reproduced): GetChannelGroups() runs its own
    // primary-then-fallback HTTP attempts in sequence, each with its own
    // `timeoutSeconds` CURL timeout, so a slow groups failure alone can
    // already exceed kChannelEpgFailureRetryMinutes (60s at default
    // settings) before the channels fetch's own time is even added --
    // the same "stamped failure defeats its own retry gate" bug
    // EnsureChannelsLoaded()'s/EnsureEpgLoaded()'s other failure sites
    // already had fixed.
    m_groupsLastFailedAt = groupsOk ? std::chrono::steady_clock::time_point{} : std::chrono::steady_clock::now();
    if (groupsOk)
      m_groupsLoadedAt = now;
    if (channelsCameBack)
    {
      // The guide lists only the channels the server had when it was asked, so one fetched beside an empty list has
      // nothing for these, and a guide without programmes may have been refused for a while, less and less often. Fetch
      // it now, and once more when the server's own guide cache has run out, as after a renumbering.
      const auto cameBackAt = std::chrono::steady_clock::now();
      m_epgLoadedAt = dispatcharr::MarkStaleForWake(m_epgLoadedAt, cameBackAt, std::chrono::hours(m_epgRefreshHours));
      m_epgLastFailedAt = {};
      m_epgDurableFailureCount = 0;
      m_epgRefetchDueAt = cameBackAt + dispatcharr::kGuideRefetchAfterRenumber;
      m_timersWantGuide = true;
    }
    if (channelNumbersChanged)
    {
      m_epgLoadedAt = {};
      droppedGuide.swap(m_epgByChannelNumber);
      ++m_epgGeneration;
      // Dispatcharr's own guide cache may still hold the pre-renumber numbers for a few minutes
      // (dispatcharr::kGuideRefetchAfterRenumber), so whatever guide is fetched next could be
      // keyed wrongly; fetch once more after that window has passed.
      m_epgRefetchDueAt = std::chrono::steady_clock::now() + dispatcharr::kGuideRefetchAfterRenumber;
    }
  }
  // Fix for a real, confirmed bug found via a project-wide review (a
  // 25th-pass audit), not itself independently reproduced: these two
  // triggers used to be called only from the background channel/EPG
  // refresh thread's own loop (StartChannelEpgRefreshThread()), never
  // from here -- but this function is also reachable directly on one of
  // Kodi's own calling threads (e.g. GetEPGForChannel()'s own
  // EnsureChannelsLoaded() call), whenever that thread happens to notice
  // stale channel data before the background thread's own next check
  // (up to kChannelEpgRefreshCheckMinutes later). A successful commit
  // reached that way updated this addon's own cache with no way for
  // Kodi to ever find out -- the stale channel lineup (added/removed/
  // renamed/renumbered channels) stayed visible in Kodi's own UI until a
  // later refresh the background thread happened to win instead,
  // routinely a full channel_refresh_hours (12h by default) away. Both
  // are fire-and-forget, safe to call from any thread (confirmed against
  // Kodi's real source: CPVRClient::cb_trigger_channel_update just
  // schedules a Kodi-manager-side update for its own next main-loop
  // iteration, no addon-side callback or lock involved) -- moved here so
  // every successful commit triggers regardless of which thread caused
  // it, rather than relying on the background thread's own duplicate
  // calls (removed from there as redundant).
  //
  // Now gated on an actual lineup change (or a 24h fallback), not every
  // commit -- see HasChannelLineupChanged()/ShouldTriggerKodiChannelSync()
  // (ChannelLineupChange.h, flagged from a 26th-pass audit): an unchanged
  // periodic refresh used to cost Kodi a full, pointless channel/group
  // resync each time.
  fetchLock.unlock();
  // After the commit above, which stamps the groups' retry gate.
  if (secondLookOwed)
    WakeChannelEpgRefreshThread();
  // Once per change, not per lookup: without it nothing said why these channels have no guide.
  if (!newlySharedNumbers.empty())
    kodi::Log(
        ADDON_LOG_WARNING,
        "pvr.dispatcharr-unofficial: more than one channel uses channel number %s; Dispatcharr's guide can't tell "
        "them apart, so those channels get no guide until each has its own number",
        newlySharedNumbers.c_str());
  if (shouldTriggerKodiSync)
  {
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: channel lineup changed (or fallback due) -- triggering Kodi resync");
    TriggerChannelGroupsUpdate();
    TriggerChannelUpdate();
  }
  else
  {
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: channel lineup unchanged -- skipping Kodi resync");
  }
  return true;
}

bool PVRDispatcharr::EnsureEpgLoaded(dispatcharr::GuideMap& heldBefore)
{
  heldBefore.clear();
  auto now = std::chrono::steady_clock::now();
  // The gate (stale or a refetch due, and the failure backoff run out -- see
  // m_channelsLastFailedAt's own comment for the per-channel-hammering fix the
  // backoff is) is dispatcharr::ShouldAttemptGuideFetch(), shared with
  // RequestGuideFetchIfWanted() so a Kodi callback wakes this fetch only when it
  // would actually run.
  auto fetchWanted = [this](std::chrono::steady_clock::time_point at)
  {
    return dispatcharr::ShouldAttemptGuideFetch(m_epgLoadedAt, m_epgRefetchDueAt, m_epgLastFailedAt,
                                                m_epgDurableFailureCount, at, std::chrono::hours(m_epgRefreshHours),
                                                std::chrono::minutes(kChannelEpgFailureRetryMinutes));
  };
  {
    // Same data-race fix as EnsureChannelsLoaded() above.
    std::lock_guard<std::mutex> lock(m_dataMutex);
    if (!fetchWanted(now))
      return false;
  }

  // See m_epgFetchMutex's own comment: a second caller that found the guide
  // stale at the same moment waits here, then finds the first one's result,
  // and returns true (a load newer than this call's own `now` exists) with
  // `heldBefore` empty, so its TellKodiOfChangedGuides() still runs and counts
  // every channel with a guide as changed. Only the background thread
  // calls this since 2026-10-03, so in practice nobody waits here; kept as the
  // guard it is, should a second caller ever be added.
  std::unique_lock<std::mutex> fetchLock(m_epgFetchMutex);
  std::chrono::steady_clock::time_point refetchDueAtSeen{};
  bool refetchServing = false;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    if (m_epgLoadedAt > now)
      return true;
    if (!fetchWanted(now))
      return false;
    // Remembered so the commit below clears exactly the follow-up this fetch is serving, and
    // not one a renumbering scheduled while the fetch was running.
    refetchDueAtSeen = m_epgRefetchDueAt;
    refetchServing = dispatcharr::IsGuideRefetchDue(refetchDueAtSeen, now);
  }

  // Fix for a real, confirmed bug found via a project-wide review (a
  // 26th-pass audit), confirmed against Dispatcharr's own real current
  // upstream source, not itself independently reproduced: this addon's
  // own channel and EPG refreshes run on completely independent timers
  // (channel_refresh_hours, default 12h, vs. epg_refresh_hours, default
  // 4h) -- at these defaults, the very next XMLTV refresh after a
  // server-side channel renumbering is far more likely to land *before*
  // the next channel refresh, not after. `HaveChannelNumbersChanged()`'s
  // own detection (EnsureChannelsLoaded()'s own comment,
  // ChannelRenumbering.h) only helps once the *channel* side notices a
  // renumbering first -- it can't help if the EPG side gets there first,
  // since m_channels (and this fetch's own m_epgByChannelNumber key
  // space) would still reflect the *old* numbers when the *new* XMLTV
  // (already keyed by Dispatcharr's own new numbers) gets parsed and
  // committed, silently pairing each renumbered channel with its former
  // neighbor's guide for however long the channel side stays stale
  // (routinely most of a 12h window). Forcing a channel refresh here,
  // immediately before the XMLTV fetch below (not the other way around --
  // committing the XMLTV first, then discovering a renumbering, would
  // just throw the freshly-committed EPG away and force a second,
  // redundant XMLTV fetch), keeps the two in lockstep: bypasses only the
  // channels-side staleness check (`forceStale`), not its own
  // failure backoff (`dispatcharr::ShouldFetchChannels()`'s own comment,
  // Staleness.h), and a failed forced fetch here doesn't block the XMLTV
  // fetch below at all -- its return value is deliberately ignored. Side
  // effect, worth knowing: channels now effectively refresh at least as
  // often as the EPG does (every epg_refresh_hours, not just
  // channel_refresh_hours) -- a real increase in background API calls
  // at the default 4h/12h split, judged worth it against silently wrong
  // per-channel guide data for hours at a time.
  //
  // Skipped when channels were already refreshed very recently (added
  // 2026-09-26, a 27th-pass audit, fixing a real, confirmed regression
  // risk in the fix above found via a project-wide review, not itself
  // independently reproduced) -- see kForceChannelRefreshMinAgeMinutes's
  // own comment (PVRDispatcharr.h) for why: without this, the force
  // above turned every already-due EPG retry into a redundant full
  // channel+groups fetch, certainly once at every startup and,
  // considerably worse, on every single retry of a persistent XMLTV
  // failure (e.g. the already-logged Network Access 403 case).
  bool channelsRecentlyLoaded;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    channelsRecentlyLoaded =
        !dispatcharr::IsStaleSince(m_channelsLoadedAt, now, std::chrono::minutes(kForceChannelRefreshMinAgeMinutes));
  }
  if (!channelsRecentlyLoaded && !EnsureChannelsLoaded(/*forceStale=*/true))
  {
    // The forced refresh did not happen -- it failed, or its own failure backoff
    // is still running. Fetching the guide anyway would commit XMLTV keyed by
    // Dispatcharr's *current* channel numbers against a channel list that may
    // still hold the old ones: the very mismatch this force exists to prevent,
    // reached a different way (docs/CLOSED_ITEMS.md, "Residual gaps in the forced
    // channel refresh before the EPG fetch", (a)). So treat this guide attempt as
    // failed too, and let both retry together on the ordinary retry interval. The
    // cost, accepted: while channels keep failing, the guide stays as stale as
    // they are. Left out of the durable-failure count on purpose -- that tracks
    // the guide endpoint rejecting this addon, which did not happen here.
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: deferring the guide fetch: the channel refresh it must follow did not "
              "complete");
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_epgLastFailedAt = std::chrono::steady_clock::now();
    return false;
  }

  // Taken only now, after the forced channel refresh above: a renumbering that refresh
  // detects bumps this generation and must not discard the guide fetched *after* it.
  uint64_t epgGenerationAtStart;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    epgGenerationAtStart = m_epgGeneration;
  }

  std::string xml, error;
  long httpStatus = 0;
  // Already-aired programmes too, as far back as the longest catch-up window of any
  // channel that offers it -- see dispatcharr::ComputeGuidePrevDays().
  int guidePrevDays = 0;
  {
    std::vector<int> offeredCatchupDays;
    std::lock_guard<std::mutex> lock(m_dataMutex);
    for (const auto& ch : m_channels)
    {
      if (dispatcharr::ShouldOfferCatchup(ch.catchupEnabled, m_catchupEnabledGlobally, m_catchupEnabledForCurrentUser))
        offeredCatchupDays.push_back(ch.catchupDays);
    }
    guidePrevDays = dispatcharr::ComputeGuidePrevDays(offeredCatchupDays);
  }
  bool guideUnusable = false;
  if (!m_client.GetXmlTvGuide(xml, error, &httpStatus, guidePrevDays, &guideUnusable))
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to fetch XMLTV guide: %s", error.c_str());
    // A fresh timestamp here, not the entry-time `now` above -- see
    // EnsureChannelsLoaded()'s own comment on m_channelsLastFailedAt for
    // the full account (fixed 2026-09-27, a 46th-pass audit). Matters
    // even more here: GetXmlTvGuide()'s own CURL timeout is
    // `timeoutSeconds * 4` (120s default), double
    // kChannelEpgFailureRetryMinutes (60s) even at default settings, so a
    // genuine XMLTV fetch timeout always immediately reopened the retry
    // gate the instant the failure was recorded.
    //
    // A durable rejection (the Network Access 403) also grows the retry
    // interval -- see dispatcharr::ShouldCountTowardEpgFailureBackoff(). An
    // outage (no response, 5xx) resets the count so a recovered server is
    // retried on the flat interval again.
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_epgLastFailedAt = std::chrono::steady_clock::now();
    m_epgDurableFailureCount =
        dispatcharr::ShouldCountTowardEpgFailureBackoff(httpStatus, guideUnusable) ? m_epgDurableFailureCount + 1 : 0;
    if (m_epgDurableFailureCount > 1)
      kodi::Log(ADDON_LOG_ERROR,
                "pvr.dispatcharr-unofficial: guide fetch rejected %d times in a row -- next retry in "
                "%lld minute(s)",
                m_epgDurableFailureCount,
                static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::minutes>(
                        dispatcharr::ComputeEpgFailureRetryInterval(
                            m_epgDurableFailureCount, std::chrono::minutes(kChannelEpgFailureRetryMinutes)))
                        .count()));
    return false;
  }

  std::unordered_map<std::string, std::vector<EpgEntry>> parsed;
  // Parsing builds a DOM (in xml's own buffer, which is not read again) and then the
  // per-channel map; on a constrained or 32-bit address space that is where a large
  // guide runs out of memory. This runs on the background thread, where an uncaught bad_alloc is
  // std::terminate() for the whole Kodi process, so it is a failed refresh instead.
  bool parsedOk = false;
  try
  {
    parsedOk = XmlTvParser::Parse(std::move(xml), parsed, error);
  }
  catch (const std::bad_alloc&)
  {
    parsed.clear();
    error = "out of memory parsing the XMLTV guide";
  }
  // Parsing in place left its DOM's text in xml's buffer; free it now rather than hold a guide-sized buffer beside
  // the old and new maps until this returns.
  std::string().swap(xml);
  if (!parsedOk)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to parse XMLTV guide: %s", error.c_str());
    // Same fresh-timestamp fix as the fetch failure above -- a CPU-bound
    // parse is unlikely to itself take anywhere near
    // kChannelEpgFailureRetryMinutes, but there's no reason to leave this
    // site inconsistent with the one right above it.
    //
    // A guide that downloaded but cannot be parsed (or parsed only by running out of memory) is
    // a durable failure: the same bytes come back a minute later -- see
    // dispatcharr::ShouldCountTowardEpgFailureBackoff()'s responseUnusable.
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_epgLastFailedAt = std::chrono::steady_clock::now();
    ++m_epgDurableFailureCount;
    return false;
  }

  // Real, confirmed bug found via a project-wide review (a 44th-pass
  // audit), confirmed against Kodi's own real current SDK source, not
  // itself independently reproduced: PVRDispatcharr::GetTimers()/
  // GetRecordings() compute their own EPG-tag link (SetEPGUid()/
  // SetEPGEventId(), see EpgProgramMatch.h) purely from whatever
  // m_epgByChannelNumber already holds at the moment they're called --
  // but at Kodi startup, CPVRManager::UpdateComponents() loads timers
  // and recordings *before* the EPG container starts, and this addon's
  // own XMLTV fetch/parse (a full-guide parse, seconds on a large one)
  // routinely finishes well after that. Nothing previously refreshed
  // timers/recordings again once the EPG cache actually did finish
  // loading, so a recording created shortly before its own EPG entry
  // was available (or one whose start got clamped, the pass-32 case)
  // kept showing "Record" instead of a recording indicator, and pressing
  // it again created a duplicate recording server-side -- until the next
  // unrelated timer/recording refresh happened to occur, or Kodi
  // restarted. The same gap re-opens after a channel renumbering clears
  // m_epgByChannelNumber outright (see EnsureChannelsLoaded()'s own
  // comment) -- the never-loaded check below is naturally true again in that
  // case too, since that same renumbering branch also resets
  // m_epgLoadedAt, so this closes both without special-casing the
  // renumbering path separately.
  bool refreshTimers;
  dispatcharr::GuideLoadSummary summary;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    // A channel renumbering detected while this guide was being fetched has already cleared
    // the cache and its loaded-at stamp; committing this (pre-renumber, keyed by the old
    // numbers) parse as fresh would undo that for a full epg_refresh_hours. Discard it; the
    // next cycle fetches again straight away (nothing is stamped as failed).
    if (!dispatcharr::IsFetchStillCurrent(epgGenerationAtStart, m_epgGeneration))
    {
      kodi::Log(ADDON_LOG_INFO,
                "pvr.dispatcharr-unofficial: discarding a guide fetched across a channel renumbering; it will be "
                "fetched again");
      return false;
    }
    if (dispatcharr::ShouldKeepHeldGuide(m_epgByChannelNumber, parsed, time(nullptr)))
    {
      // Counted as a guide that cannot be used: tried again in a minute, then less and less often, since a server that
      // keeps sending nothing would otherwise be asked every minute.
      m_epgLastFailedAt = std::chrono::steady_clock::now();
      ++m_epgDurableFailureCount;
      kodi::Log(ADDON_LOG_WARNING,
                "pvr.dispatcharr-unofficial: Dispatcharr sent a guide with no programmes; keeping the one already "
                "loaded and trying again later");
      return false;
    }
    refreshTimers = dispatcharr::HasNeverLoadedSuccessfully(m_epgLoadedAt);
    summary = dispatcharr::SummariseGuideLoad(parsed, m_channels, m_ambiguousChannelNumbers);
    // The same gap after the channels were away: what was listed meanwhile has no guide link. Not used up by a guide
    // that is still empty, which the server's own cache can give for a few minutes.
    if (summary.channelsWithGuide > 0 && std::exchange(m_timersWantGuide, false))
      refreshTimers = true;
    // swap, not move-assign: the previous guide goes to the caller, which destroys it outside m_dataMutex, which every
    // channel switch and guide call also takes (freeing it took 12 ms at 80,000 entries and 312 ms at 1.5 million).
    m_epgByChannelNumber.swap(parsed);
    m_epgLoadedAt = std::chrono::steady_clock::now();
    m_epgLastFailedAt = {};
    m_epgDurableFailureCount = 0;
    if (refetchServing && m_epgRefetchDueAt == refetchDueAtSeen)
    {
      m_epgRefetchDueAt = {};
      kodi::Log(ADDON_LOG_INFO,
                "pvr.dispatcharr-unofficial: guide fetched again after a channel renumbering or a guide refresh on "
                "the server");
    }
  }
  fetchLock.unlock();
  heldBefore = std::move(parsed);
  kodi::Log(summary.LooksWrong() ? ADDON_LOG_WARNING : ADDON_LOG_INFO,
            "pvr.dispatcharr-unofficial: guide loaded: %zu programme(s) under %zu channel id(s); %zu of %zu channel(s) "
            "have a guide, %zu left out for sharing a channel number",
            summary.programmes, summary.guideIds, summary.channelsWithGuide, summary.channels,
            summary.channelsSharingNumber);
  if (refreshTimers)
  {
    // Timers before recordings -- see HandleRealtimeUpdateMessage()'s own
    // comment on why the order matters.
    InvalidateAndTriggerTimerAndRecordingUpdate();
  }
  return true;
}

bool PVRDispatcharr::EnsureRecordingsLoaded()
{
  auto now = std::chrono::steady_clock::now();
  uint64_t generationAtStart, rulesGenerationAtStart;
  {
    // Same data-race fix as EnsureChannelsLoaded() above.
    std::lock_guard<std::mutex> lock(m_dataMutex);
    if (!dispatcharr::IsStaleSince(m_recordingsCachedAt, now,
                                   std::chrono::seconds(kRecordingsAndTimersCacheTtlSeconds)) ||
        !dispatcharr::IsRetryDue(m_recordingsLastFailedAt, now,
                                 std::chrono::seconds(kRecordingsAndTimersFailureRetrySeconds)))
      return false;
    generationAtStart = m_recordingsGeneration;
    rulesGenerationAtStart = m_seriesRulesGeneration;
  }

  std::vector<Recording> recordings;
  std::string error;
  long httpStatus = 0;
  if (!m_client.GetRecordings(recordings, error, &httpStatus))
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to load recordings: %s", error.c_str());
    // Stamped when it failed, not when it started: a timeout alone outlasts the gate. Not over an invalidation that
    // came meanwhile, whose own fetch must still go out.
    bool retryLater = false;
    {
      std::lock_guard<std::mutex> lock(m_dataMutex);
      const auto failedAt = std::chrono::steady_clock::now();
      if (dispatcharr::IsFetchStillCurrent(generationAtStart, m_recordingsGeneration))
        m_recordingsLastFailedAt = failedAt;
      if (httpStatus == 0 && dispatcharr::IsFetchStillCurrent(rulesGenerationAtStart, m_seriesRulesGeneration))
        m_timerRulesLastFailedAt = failedAt;
      retryLater = !std::exchange(m_recordingsRetryScheduled, true);
    }
    if (retryLater)
      InvalidateAndTriggerTimerAndRecordingUpdateLater(std::chrono::seconds(kRecordingsAndTimersFailureRetrySeconds));
    return false;
  }

  if (m_debugLogging)
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: recordings cache refreshed (%zu recording(s))",
              recordings.size());
  std::lock_guard<std::mutex> lock(m_dataMutex);
  // The channel's name stands in for a recording nothing titled, here rather than at display time so every reader of
  // the cache (the recordings list, the timers list, and the timer-edit check that compares a title Kodi echoes back
  // against the cached one) sees the same title. See dispatcharr::DisplayTitleForRecording().
  for (auto& rec : recordings)
  {
    if (!rec.titleIsPlaceholder)
      continue;
    const auto channel = std::find_if(m_channels.begin(), m_channels.end(),
                                      [&rec](const Channel& ch) { return ch.id == rec.channelId; });
    if (channel != m_channels.end())
      rec.title = dispatcharr::DisplayTitleForRecording(rec.title, rec.titleIsPlaceholder, channel->name);
  }
  m_cachedRecordings = std::move(recordings);
  m_recordingsEverLoaded = true;
  m_recordingsLastFailedAt = {};
  m_recordingsRetryScheduled = false;
  // Not marked fresh when an invalidation landed while this fetch was running: its result
  // predates whatever that invalidation is about, and the next call must fetch again.
  if (dispatcharr::IsFetchStillCurrent(generationAtStart, m_recordingsGeneration))
    m_recordingsCachedAt = now;
  return true;
}

bool PVRDispatcharr::EnsureTimerRulesLoaded(bool ignoreFailureGate)
{
  auto now = std::chrono::steady_clock::now();
  uint64_t seriesGenerationAtStart, recordingsGenerationAtStart;
  {
    // Same data-race fix as EnsureChannelsLoaded() above. Gated on
    // m_seriesRulesCachedAt alone (not also on the recurring rules) --
    // series rules need only view-level DVR access and so should always
    // be fetchable, the same role m_channelsLoadedAt plays for the
    // channels+groups combined fetch attempt above (see
    // m_seriesRulesCachedAt's own comment, PVRDispatcharr.h).
    std::lock_guard<std::mutex> lock(m_dataMutex);
    if (!dispatcharr::IsStaleSince(m_seriesRulesCachedAt, now,
                                   std::chrono::seconds(kRecordingsAndTimersCacheTtlSeconds)))
      return false;
    if (!ignoreFailureGate && !dispatcharr::IsRetryDue(m_timerRulesLastFailedAt, now,
                                                       std::chrono::seconds(kRecordingsAndTimersFailureRetrySeconds)))
      return false;
    seriesGenerationAtStart = m_seriesRulesGeneration;
    recordingsGenerationAtStart = m_recordingsGeneration;
  }

  // An empty rules list is itself a legitimate response (no series/
  // recurring timers exist), but a *failed* fetch must not be cached as
  // that same empty list -- both return values used to be discarded
  // entirely, so a transient failure here got cached as "zero rules"
  // for the next kRecordingsAndTimersCacheTtlSeconds regardless. A
  // concurrent UpdateTimer()/DeleteTimer() series-rule lookup landing in
  // that window would silently miss this cache and fall back to a
  // re-derived tvgId instead -- exactly the drifted-tvgId bug
  // TimerIdentity.h's own cache-based lookup was added to fix (see
  // MatchRecordingsToSeriesRules()'s own comment). If either fetch
  // fails, leave the existing cache (whatever it already was) in place
  // rather than overwrite it with a possibly-incomplete result.
  //
  // The two fetches are committed independently (added 2026-09-27, a
  // 41st-pass audit -- see m_seriesRulesCachedAt's own comment,
  // PVRDispatcharr.h, for the real regression this fixes): a permission-
  // denied recurring-rules fetch must not also block series rules (and,
  // downstream, the whole Timers list) from ever being considered loaded.
  std::vector<TimerRule> rules;
  std::vector<RecurringRule> recurringRules;
  std::string rulesError, recurringRulesError;
  long rulesStatus = 0, recurringStatus = 0;
  bool rulesOk = m_client.GetTimerRules(rules, rulesError, &rulesStatus);
  // Not after a request nobody answered: it would only wait out another timeout.
  bool recurringOk = false;
  if (rulesOk || rulesStatus != 0)
    recurringOk = m_client.GetRecurringRules(recurringRules, recurringRulesError, &recurringStatus);
  else
    recurringRulesError = "not asked for, the server did not answer the request before";
  if (!rulesOk)
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to load series timer rules: %s", rulesError.c_str());
  if (!recurringOk)
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to load recurring timer rules: %s",
              recurringRulesError.c_str());

  if (m_debugLogging)
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: timer-rules cache refreshed (series ok=%d, recurring ok=%d)", rulesOk,
              recurringOk);
  std::unique_lock<std::mutex> lock(m_dataMutex);
  if (rulesOk)
  {
    m_cachedTimerRules = std::move(rules);
    m_seriesRulesEverLoaded = true;
    if (dispatcharr::IsFetchStillCurrent(seriesGenerationAtStart, m_seriesRulesGeneration))
      m_seriesRulesCachedAt = now;
  }
  if (recurringOk)
    m_cachedRecurringRules = std::move(recurringRules);
  // Either one failing: they are fetched together, so a recurring-rules request that hangs costs the same wait. For a
  // view-only account, always refused the recurring rules, this only means asking every 10 s at most instead of 2.
  if (rulesOk && recurringOk)
  {
    m_timerRulesLastFailedAt = {};
    m_timerRulesRetryScheduled = false;
    return true;
  }
  const auto failedAt = std::chrono::steady_clock::now();
  if (dispatcharr::IsFetchStillCurrent(seriesGenerationAtStart, m_seriesRulesGeneration))
    m_timerRulesLastFailedAt = failedAt;
  const bool unanswered = rulesOk ? recurringStatus == 0 : rulesStatus == 0;
  if (unanswered && dispatcharr::IsFetchStillCurrent(recordingsGenerationAtStart, m_recordingsGeneration))
    m_recordingsLastFailedAt = failedAt;
  // That refusal of a view-only account is permanent, so it is no failure to retry.
  const bool onlyRefusedRecurring = rulesOk && recurringStatus == 403;
  const bool retryLater = !onlyRefusedRecurring && !m_timerRulesRetryScheduled;
  m_timerRulesRetryScheduled = !onlyRefusedRecurring;
  lock.unlock();
  if (retryLater)
    InvalidateAndTriggerTimerAndRecordingUpdateLater(std::chrono::seconds(kRecordingsAndTimersFailureRetrySeconds));
  return false;
}

const Channel* PVRDispatcharr::FindChannelByUid(int uid) const
{
  for (const auto& ch : m_channels)
  {
    if (ch.id == uid)
      return &ch;
  }
  return nullptr;
}

unsigned int PVRDispatcharr::ResolveRecordingBroadcastId(const dispatcharr::Recording& rec)
{
  if (rec.channelId <= 0)
    return EPG_TAG_INVALID_UID;

  std::lock_guard<std::mutex> lock(m_dataMutex);

  // The start time of the EPG programme this recording belongs to, from the cached
  // guide -- 0 when it cannot be found there (no channel, nothing usable keyed,
  // ambiguous, or the programme already dropped out of the guide).
  time_t programStart = 0;
  const Channel* ch = FindChannelByUid(rec.channelId);
  if (ch)
  {
    // The exact text Dispatcharr's own XMLTV export keys this channel by --
    // see dispatcharr::FormatChannelGuideKey() (ChannelNumber.h): the number's
    // text, or the channel's id when it has no number. Empty means nothing
    // usable, which is never looked up.
    std::string channelNumberKey = dispatcharr::ChannelGuideKey(*ch);
    // See m_ambiguousChannelNumbers's own comment -- a shared channel
    // number means m_epgByChannelNumber's own entry for it is the union of
    // every colliding channel's own programmes, with no way to tell which
    // one actually aired this recording. Fail toward "no linked EPG tag"
    // rather than risk matching against the wrong channel's programme.
    auto epgIt = channelNumberKey.empty() || m_ambiguousChannelNumbers.count(channelNumberKey)
                     ? m_epgByChannelNumber.end()
                     : m_epgByChannelNumber.find(channelNumberKey);
    if (epgIt != m_epgByChannelNumber.end())
    {
      // Prefer an exact match against the recording's own true, never-padded
      // programme start time when available -- see
      // dispatcharr::FindEpgEntryIndexByStartTime()'s own comment
      // (EpgProgramMatch.h) for why the overlap-ratio fallback below isn't
      // always enough (a padded and/or past-start-clamped recording).
      int entryIdx = -1;
      if (rec.programStartTime > 0)
        entryIdx = dispatcharr::FindEpgEntryIndexByStartTime(epgIt->second, rec.programStartTime,
                                                             kEpgStartTimeMatchToleranceSeconds);
      if (entryIdx < 0)
      {
        // dispatcharr::ResolveEpgOverlapWindow() (EpgProgramMatch.h) picks
        // the recording's own true, never-padded programme window over its
        // possibly-padded/clamped one when a valid one is known -- see that
        // function's own comment for the real, confirmed gap this closes (a
        // 36th-pass audit, not itself independently reproduced): the exact
        // match above can legitimately fail even with a known
        // programStartTime (this addon's own EPG cache drops an
        // already-ended entry at its next XMLTV refresh), and falling back
        // to the padded window in that case risked a wrong match, not just
        // a missing one.
        dispatcharr::EpgOverlapWindow window =
            dispatcharr::ResolveEpgOverlapWindow(rec.startTime, rec.endTime, rec.programStartTime, rec.programEndTime);
        entryIdx = dispatcharr::FindEpgEntryIndexCoveringRecording(epgIt->second, window.start, window.end);
      }
      if (entryIdx >= 0)
        programStart = epgIt->second[static_cast<std::size_t>(entryIdx)].startTime;
    }
  }

  if (programStart > 0)
  {
    // Found in the guide: remember it, so the link outlives this guide entry.
    dispatcharr::RecordingEpgLink link;
    link.channelId = rec.channelId;
    link.recordingStartTime = rec.startTime;
    link.programStartTime = programStart;
    if (dispatcharr::RememberRecordingEpgLink(m_recordingEpgLinks, rec.id, link))
      m_recordingEpgLinksDirty = true;
  }
  else
  {
    // Not in the guide (any more): fall back to what was remembered while it was.
    // Trusted even for a channel that is ambiguous now, since a link is only ever
    // remembered from an unambiguous match.
    programStart = dispatcharr::LookupRememberedProgramStart(m_recordingEpgLinks, rec.id, rec.channelId, rec.startTime);
  }
  if (programStart <= 0)
    return EPG_TAG_INVALID_UID;

  return dispatcharr::ComputeBroadcastId(rec.channelId, programStart);
}

void PVRDispatcharr::LoadRecordingEpgLinks()
{
  std::string text;
  if (!ReadStateFile(kodi::addon::GetUserPath("recording_epg_links.json"), text))
    return;

  dispatcharr::RecordingEpgLinkMap loaded;
  if (!dispatcharr::ParseRecordingEpgLinks(text, loaded))
  {
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: ignoring an unreadable recording guide-link file (it is rebuilt as "
              "recordings are matched)");
    return;
  }
  std::lock_guard<std::mutex> lock(m_dataMutex);
  m_recordingEpgLinks = std::move(loaded);
  m_recordingEpgLinksDirty = false;
}

void PVRDispatcharr::SaveRecordingEpgLinksIfDirty()
{
  std::lock_guard<std::mutex> saveLock(m_recordingEpgLinksSaveMutex);
  std::string text;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    if (!m_recordingEpgLinksDirty)
      return;
    text = dispatcharr::SerializeRecordingEpgLinks(m_recordingEpgLinks);
    m_recordingEpgLinksDirty = false;
  }
  if (!SaveStateFile("recording_epg_links.json", text))
  {
    kodi::Log(ADDON_LOG_WARNING, "pvr.dispatcharr-unofficial: could not save the recording guide-link file");
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_recordingEpgLinksDirty = true; // try again next time
  }
}

bool PVRDispatcharr::LoadRecordingPlayStates()
{
  const std::string path = kodi::addon::GetUserPath("recording_play_state.json");
  const std::string leftover = path + ".tmp";
  std::string text;
  dispatcharr::RecordingPlayStateMap loaded;
  bool needsSave = false;
  // A file that is there but held by another program (a virus scanner, a backup) or failing is neither none nor a
  // damaged one: nothing may be written before it was read.
  const bool leftoverThere = kodi::vfs::FileExists(leftover, false);
  if (leftoverThere && !ReadStateFile(leftover, text))
    return false;
  // What a save could not finish, on a file another program held or in a Kodi killed meanwhile. Complete, it is the
  // newer of the two (WriteStateFileAtomically()); cut short, it does not parse.
  if (leftoverThere && dispatcharr::ParseRecordingPlayStates(text, loaded))
  {
    needsSave = !kodi::vfs::RenameFile(leftover, path);
  }
  else if (!ReadStateFile(path, text))
  {
    return !kodi::vfs::FileExists(path, false);
  }
  else if (!dispatcharr::ParseRecordingPlayStates(text, loaded))
  {
    // Set aside rather than overwritten by the next save: nothing can rebuild it.
    kodi::vfs::DeleteFile(path + ".unreadable");
    const bool kept = kodi::vfs::RenameFile(path, path + ".unreadable");
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: the file with the recordings' watched marks and resume points is damaged; "
              "starting a new one%s",
              kept ? " and keeping it as recording_play_state.json.unreadable" : "");
    return true;
  }
  std::lock_guard<std::mutex> lock(m_recordingPlayStatesMutex);
  dispatcharr::MergeStoredPlayStates(m_recordingPlayStates, loaded);
  if (needsSave)
    m_recordingPlayStatesDirty = true;
  return true;
}

void PVRDispatcharr::LoadRecordingPlayStatesIfNeeded()
{
  std::lock_guard<std::mutex> saveLock(m_recordingPlayStatesSaveMutex);
  if (m_recordingPlayStatesLoaded)
    return;
  m_recordingPlayStatesLoaded = LoadRecordingPlayStates();
  if (!m_recordingPlayStatesLoaded)
    kodi::Log(ADDON_LOG_WARNING, "pvr.dispatcharr-unofficial: the file with the recordings' watched marks and resume "
                                 "points cannot be read; trying again later");
}

void PVRDispatcharr::SaveChangedRecordingPlayState()
{
  bool loaded = false;
  {
    std::lock_guard<std::mutex> saveLock(m_recordingPlayStatesSaveMutex);
    loaded = m_recordingPlayStatesLoaded;
  }
  if (loaded)
    SaveRecordingPlayStatesIfDirty();
  else
    TriggerRecordingUpdate();
}

bool PVRDispatcharr::SaveRecordingPlayStatesIfDirty()
{
  std::lock_guard<std::mutex> saveLock(m_recordingPlayStatesSaveMutex);
  std::string text;
  {
    std::lock_guard<std::mutex> lock(m_recordingPlayStatesMutex);
    if (!m_recordingPlayStatesDirty)
      return true;
    // Never written before it was read: that would replace everything in it with this session's few entries.
    if (!m_recordingPlayStatesLoaded)
      return false;
    text = dispatcharr::SerializeRecordingPlayStates(m_recordingPlayStates);
    m_recordingPlayStatesDirty = false;
  }
  if (SaveStateFile("recording_play_state.json", text))
    return true;
  kodi::Log(ADDON_LOG_WARNING,
            "pvr.dispatcharr-unofficial: could not save the recordings' watched marks and resume points");
  std::lock_guard<std::mutex> lock(m_recordingPlayStatesMutex);
  m_recordingPlayStatesDirty = true; // try again next time
  return false;
}

// ---------------------------------------------------------------------
// Channel groups
// ---------------------------------------------------------------------

PVR_ERROR PVRDispatcharr::GetChannelGroupsAmount(int& amount)
try
{
  NoteKodiAskedForBackendProperties();
  EnsureChannelsLoaded();
  std::lock_guard<std::mutex> lock(m_dataMutex);
  // Real, confirmed bug found via a project-wide review (a 40th-pass
  // audit): reporting PVR_ERROR_NO_ERROR here when groups have never
  // successfully loaded even once tells Kodi this (empty) result is
  // authoritative -- see dispatcharr::HasNeverLoadedSuccessfully()'s own
  // comment (Staleness.h) for the full Kodi-side deletion mechanism this
  // avoids triggering.
  if (dispatcharr::HasNeverLoadedSuccessfully(m_groupsLoadedAt))
    return PVR_ERROR_SERVER_ERROR;
  // A group with both kinds of channel is listed once per kind -- see FilterChannelGroupsByKind().
  amount = static_cast<int>(dispatcharr::FilterChannelGroupsByKind(m_groups, m_channels, false).size() +
                            dispatcharr::FilterChannelGroupsByKind(m_groups, m_channels, true).size());
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetChannelGroups(bool radio, kodi::addon::PVRChannelGroupsResultSet& results)
try
{
  NoteKodiCameForChannels();
  EnsureChannelsLoaded();
  std::lock_guard<std::mutex> lock(m_dataMutex);
  // See GetChannelGroupsAmount()'s own comment above.
  if (dispatcharr::HasNeverLoadedSuccessfully(m_groupsLoadedAt))
    return PVR_ERROR_SERVER_ERROR;
  // A group holding both kinds is listed under each -- see FilterChannelGroupsByKind().
  for (const auto& group : dispatcharr::FilterChannelGroupsByKind(m_groups, m_channels, radio))
  {
    kodi::addon::PVRChannelGroup g;
    g.SetGroupName(group.name);
    g.SetIsRadio(radio);
    results.Add(g);
  }
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetChannelGroupMembers(const kodi::addon::PVRChannelGroup& group,
                                                 kodi::addon::PVRChannelGroupMembersResultSet& results)
try
{
  EnsureChannelsLoaded();
  std::lock_guard<std::mutex> lock(m_dataMutex);
  // See GetChannelGroupsAmount()'s own comment above -- m_groupsLoadedAt
  // only ever advances once channels have also loaded successfully in
  // that same cycle (EnsureChannelsLoaded() returns before ever calling
  // GetChannelGroups() if the channels fetch itself fails), so this one
  // check alone covers both caches this function reads from.
  if (dispatcharr::HasNeverLoadedSuccessfully(m_groupsLoadedAt))
    return PVR_ERROR_SERVER_ERROR;

  // Through dispatcharr::FindChannelGroupIdByKodiName() (ChannelGroupFilter.h),
  // not a plain name comparison -- see that function's own comment for
  // the real truncated-name gap this closes.
  int groupId = dispatcharr::FindChannelGroupIdByKodiName(m_groups, group.GetGroupName());
  if (groupId == -1)
    return PVR_ERROR_NO_ERROR;

  for (const auto& ch : m_channels)
  {
    if (ch.groupId != groupId || ch.isRadio != group.GetIsRadio())
      continue;
    kodi::addon::PVRChannelGroupMember member;
    member.SetGroupName(group.GetGroupName());
    member.SetChannelUniqueId(ch.id);
    member.SetChannelNumber(static_cast<unsigned int>(dispatcharr::WholeChannelNumber(ch.channelNumber)));
    member.SetSubChannelNumber(static_cast<unsigned int>(dispatcharr::SubChannelNumber(ch.channelNumber)));
    results.Add(member);
  }
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

// ---------------------------------------------------------------------
// Channels
// ---------------------------------------------------------------------

PVR_ERROR PVRDispatcharr::GetChannelsAmount(int& amount)
try
{
  NoteKodiAskedForBackendProperties();
  EnsureChannelsLoaded();
  std::lock_guard<std::mutex> lock(m_dataMutex);
  // See GetChannelGroupsAmount()'s own comment above -- the channels-side
  // counterpart, keyed off m_channelsLoadedAt rather than m_groupsLoadedAt.
  if (dispatcharr::HasNeverLoadedSuccessfully(m_channelsLoadedAt))
    return PVR_ERROR_SERVER_ERROR;
  amount = static_cast<int>(m_channels.size());
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetChannels(bool radio, kodi::addon::PVRChannelsResultSet& results)
try
{
  NoteKodiCameForChannels();
  EnsureChannelsLoaded();
  std::lock_guard<std::mutex> lock(m_dataMutex);
  // See GetChannelsAmount()'s own comment above.
  if (dispatcharr::HasNeverLoadedSuccessfully(m_channelsLoadedAt))
    return PVR_ERROR_SERVER_ERROR;
  for (const auto& ch : m_channels)
  {
    if (ch.isRadio != radio)
      continue;
    kodi::addon::PVRChannel channel;
    channel.SetUniqueId(static_cast<unsigned int>(ch.id));
    channel.SetIsRadio(radio);
    // Both halves, not just the whole number: a subchannel (5.1) used to
    // reach Kodi as plain channel 5 -- see dispatcharr::SplitChannelNumber()
    // (ChannelNumber.h).
    channel.SetChannelNumber(static_cast<unsigned int>(dispatcharr::WholeChannelNumber(ch.channelNumber)));
    channel.SetSubChannelNumber(static_cast<unsigned int>(dispatcharr::SubChannelNumber(ch.channelNumber)));
    channel.SetChannelName(ch.name);
    if (ch.logoId >= 0)
      channel.SetIconPath(m_client.GetChannelLogoUrl(ch.logoId));
    channel.SetIsHidden(false);
    // Confirmed live (2026-09-14): this was never set, so Kodi's own
    // "hasarchive" (JSON-RPC PVR.GetChannels/PVR.GetChannelDetails, and
    // whatever GUI affordance the skin drives from it) always reported
    // false even for real catch-up-enabled channels -- despite
    // catchupEnabled/catchupDays already being parsed and correctly used
    // later in GetEPGTagStreamProperties()'s own catch-up logic below.
    // Also folds in the global/per-user catch-up gates (added 2026-09-28,
    // see dispatcharr::ShouldOfferCatchup()'s own comment, EpgTagUtil.h,
    // for the real, live-confirmed bug this fixes) -- a channel that
    // itself supports catch-up but whose account has it disabled used to
    // still report hasarchive=true here.
    channel.SetHasArchive(
        dispatcharr::ShouldOfferCatchup(ch.catchupEnabled, m_catchupEnabledGlobally, m_catchupEnabledForCurrentUser));
    results.Add(channel);
  }
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetChannelStreamProperties(const kodi::addon::PVRChannel& channel, PVR_SOURCE source,
                                                     std::vector<kodi::addon::PVRStreamProperty>& properties)
try
{
  // Kodi 22 passes PVR_SOURCE_EPG_AS_LIVE only for a guide entry the addon
  // marked PVR_STREAM_PROPERTY_EPGPLAYBACKASLIVE in GetEPGTagStreamProperties(),
  // which this addon deliberately never does (see the note there), so this is
  // always the plain live source here; log anything else rather than guess at
  // a different behaviour for it. (The unprefixed enumerator for the plain
  // source is called DEFAULT, so compare against the prefixed one.)
  if (source == PVR_SOURCE_EPG_AS_LIVE)
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: GetChannelStreamProperties: guide entry played as live");
  // Read once into a local, not twice from the atomic member (fixed
  // 2026-09-27, a 61st-pass audit, fixing a real, confirmed gap found
  // via a project-wide review, not itself independently reproduced,
  // corrected 2026-09-27, a 62nd-pass audit, for this comment's own
  // inaccurate claim that BuildLiveChannelStreamProperties() itself
  // reads the member -- it only ever reads whatever value its own
  // caller passes in as a parameter): a settings-dialog save can change
  // m_liveTimeshiftMode (OnAddonSettingChanged()) at any time, including
  // between this read and what USED to be this same function's own
  // second read further below, at the BuildLiveChannelStreamProperties()
  // call-site's own argument expression (fixed away by this same local
  // variable, reused there instead of re-reading the member) -- before
  // that fix, if the mode read here (deciding whether to populate
  // streamUrl) differed from the mode read there (deciding which
  // properties to actually build), the two could disagree: streamUrl
  // stayed empty because this read saw Server mode, but properties got
  // built for a non-Server mode that expects streamUrl populated,
  // failing that one channel-open attempt with an empty STREAMURL.
  int liveTimeshiftMode = m_liveTimeshiftMode;
  std::string streamUrl;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    const Channel* ch = FindChannelByUid(static_cast<int>(channel.GetUniqueId()));
    if (!ch)
      return PVR_ERROR_INVALID_PARAMETERS;
    if (liveTimeshiftMode != kLiveTimeshiftServer)
      streamUrl = m_client.GetLiveStreamUrl(*ch);
  }

  // Off and Local hand Kodi the proxy URL itself. Kodi 22 probes it and then plays it while Dispatcharr is still
  // starting a channel nobody is watching, which Dispatcharr answers with 503, so start the channel in the
  // background and stay attached to it while Kodi starts (StreamWarmUp.h). This must not wait for the channel: this
  // runs on Kodi's main thread, where a wait of the channel's start-up (2 to 7 s, a slow one more) freezes the whole
  // interface. A warm-up that fails is not an error; Kodi then makes its request unwarmed, as it did before this
  // existed.
  if (dispatcharr::ShouldWarmLiveStream(liveTimeshiftMode, streamUrl))
    m_client.StartLiveStreamWarmUp(streamUrl);

  // Live pause/rewind ("timeshift") is opt-in via live_timeshift_mode --
  // see docs/TIMESHIFT.md for the full history: an earlier local
  // (inputstream.ffmpegdirect on-device buffer) mode was removed once
  // server-side proved stable, then reintroduced once a real need for a
  // non-admin-account path came up (see kLiveTimeshiftLocal's own comment
  // and that setting's help text) -- Off and Local are both handled in
  // the branch below, alongside Server-side here. Server-side
  // deliberately leaves STREAMURL unset (confirmed elsewhere in this
  // addon, see GetRecordingStreamProperties()'s comment, that Kodi uses
  // STREAMURL directly via its generic CCurlFile when it's set,
  // bypassing addon stream callbacks entirely) so Kodi falls through to
  // this addon's own OpenLiveStream()/ReadLiveStream()/SeekLiveStream()
  // (PVRCapabilities::SetHandlesInputStream(), set in GetCapabilities())
  // instead of routing through inputstream.ffmpegdirect via a plain URL
  // -- ffmpegdirect's generic HLS seek is confirmed broken for this
  // addon's rolling server-side buffer (see docs/TIMESHIFT.md's seek
  // investigation). Local mode is delegated entirely to the separate
  // inputstream.ffmpegdirect addon instead: its own dedicated
  // TimeshiftStream class (stream_mode: timeshift) is exactly built for
  // a genuinely live, continuously arriving source with no native
  // pause/rewind of its own -- works independent of any Dispatcharr-side
  // support at all, since the buffer lives as a local on-device
  // recording managed entirely by ffmpegdirect's own settings. The
  // actual buffer-start call happens in OpenLiveStream(), not here.
  //
  // The field-mapping itself lives in
  // dispatcharr::BuildLiveChannelStreamProperties() (StreamPropertyUtil.h)
  // so it's unit-testable standalone -- see that function's own comment.
  for (const auto& p : dispatcharr::BuildLiveChannelStreamProperties(liveTimeshiftMode, streamUrl))
    properties.emplace_back(p.name, p.value);
  if (m_debugLogging)
  {
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: GetChannelStreamProperties: returning %zu properties",
              properties.size());
    for (const auto& p : properties)
      kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial:   prop %s = %s", p.GetName().c_str(),
                p.GetValue().c_str());
  }
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

bool PVRDispatcharr::OpenLiveStream(const kodi::addon::PVRChannel& channel)
try
{
  // Only ever actually called for a server-side-timeshift channel -- see
  // GetChannelStreamProperties(), which is the only mode that leaves STREAMURL
  // unset, so Kodi opening this callback is itself the signal that it chose Server
  // mode. There is deliberately no re-check of m_liveTimeshiftMode here: it was a
  // second, independent read of an atomic that a settings save can flip between
  // Kodi's two separate callbacks, and when it did, an open that Kodi had already
  // committed to failed because the two reads disagreed, for no benefit -- the
  // plugin call below is the real gate and fails clearly on its own (docs/CLOSED_ITEMS.md,
  // "OpenLiveStream() torn atomic read across Kodi callbacks").

  std::string channelUuid;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    const Channel* ch = FindChannelByUid(static_cast<int>(channel.GetUniqueId()));
    if (!ch)
      return false;
    channelUuid = ch->uuid;
  }

  std::string error;
  if (!m_client.OpenLiveTimeshiftStream(channelUuid, error))
  {
    kodi::Log(ADDON_LOG_ERROR,
              "pvr.dispatcharr-unofficial: failed to open server-side timeshift stream for channel %s: "
              "%s (confirm the timeshift_buffer Dispatcharr plugin is installed and enabled, and "
              "that this addon's configured account is a Dispatcharr admin)",
              channelUuid.c_str(), error.c_str());
    return false;
  }
  return true;
}
catch (...)
{
  LogEscapedException(__func__);
  // Kodi does not call CloseLiveStream() after a failed open, so a buffer started before the throw would keep its
  // viewer registered (and the provider connection) until the plugin's reaper ends it.
  try
  {
    m_client.CloseLiveTimeshiftStream();
  }
  catch (...)
  {
  }
  return false;
}

void PVRDispatcharr::CloseLiveStream()
try
{
  m_client.CloseLiveTimeshiftStream();
}
catch (...)
{
  LogEscapedException(__func__);
}

int PVRDispatcharr::ReadLiveStream(unsigned char* buffer, unsigned int size)
try
{
  return m_client.ReadLiveTimeshiftStream(buffer, size);
}
catch (...)
{
  LogEscapedException(__func__);
  return -1;
}

int64_t PVRDispatcharr::SeekLiveStream(int64_t position, int whence)
try
{
  return m_client.SeekLiveTimeshiftStream(position, whence);
}
catch (...)
{
  LogEscapedException(__func__);
  return -1;
}

int64_t PVRDispatcharr::LengthLiveStream()
try
{
  return m_client.GetLiveTimeshiftStreamLength();
}
catch (...)
{
  LogEscapedException(__func__);
  return -1;
}

// Live channels only: Kodi 22 answers pause and seek for a recording itself (CInputStreamPVRRecording returns true for
// both) and asks real-time, pause and times per stream id, see GetCapabilities().
bool PVRDispatcharr::CanPauseStream()
try
{
  return m_client.IsLiveTimeshiftStreamOpen();
}
catch (...)
{
  LogEscapedException(__func__);
  return false;
}

bool PVRDispatcharr::CanSeekStream()
try
{
  return m_client.IsLiveTimeshiftStreamOpen();
}
catch (...)
{
  LogEscapedException(__func__);
  return false;
}

bool PVRDispatcharr::IsRealTimeStream()
try
{
  return m_client.IsLiveTimeshiftStreamOpen();
}
catch (...)
{
  LogEscapedException(__func__);
  return false;
}

PVR_ERROR PVRDispatcharr::GetStreamTimes(kodi::addon::PVRStreamTimes& times)
try
{
  // Live channels only; a recording's times come from GetRecordedStreamTimes().
  //
  // ptsEnd is in microseconds and grows on every call as the growing source's own manifest gets refreshed -- that
  // growth, reported live, is what gives real pause/rewind/live-follow instead of the fixed-duration-or-nothing
  // ffmpegdirect route this replaced (see docs/TIMESHIFT.md). Checking the *setting*
  // (m_liveTimeshiftMode == kLiveTimeshiftServer) here instead of actual open state was a real bug, not just
  // imprecision: that setting doesn't change once a stream closes, so it kept reporting the live buffer's 0 (no live
  // stream open) as ptsEnd -- confirmed live: canseek/totaltime stayed false/0.
  //
  // All three from one call, under one lock after one manifest poll (GetLiveTimeshiftStreamTimes()), so PTSBegin
  // cannot lag a poll behind PTSEnd and a stream closing meanwhile is not reported as open with an empty range.
  DispatcharrClient::LiveTimeshiftStreamTimes liveTimes;
  if (m_client.GetLiveTimeshiftStreamTimes(liveTimes))
  {
    // A real, non-zero startTime here is load-bearing, not cosmetic -- see LiveTimeshiftStreamTimes::startTime's own
    // comment: a zero/falsy one collapses Kodi's "is timeshifting supported" to false and makes the on-screen seek
    // bar's position fall back to raw wall-clock time regardless of where a seek landed (confirmed live via
    // screenshots before this fix; docs/TIMESHIFT.md's "PVR.TimeshiftProgress*"/seek bar section).
    times.SetStartTime(liveTimes.startTime);
    times.SetPTSStart(0);
    // Moves forward once the plugin's rolling buffer starts dropping
    // segments, so the seek bar stops offering history that is gone.
    times.SetPTSBegin(liveTimes.beginMs * 1000);
    times.SetPTSEnd(liveTimes.endMs * 1000);
    return PVR_ERROR_NO_ERROR;
  }
  return PVR_ERROR_NOT_IMPLEMENTED;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetStreamReadChunkSize(int& chunksize)
try
{
  // See the declaration comment in PVRDispatcharr.h -- without this, ffmpeg
  // reads 4KB at a time from our HTTP-backed live-timeshift/recording
  // streams, which measurably stalls higher-bitrate channels. 256KB cuts
  // that to a handful of requests per second even for a ~14 Mbps stream,
  // while staying well under a single timeshift segment's typical size so a
  // read still resolves in one HTTP request in the common case.
  chunksize = 256 * 1024;
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

// ---------------------------------------------------------------------
// EPG
// ---------------------------------------------------------------------

PVR_ERROR PVRDispatcharr::GetEPGForChannel(int channelUid, time_t start, time_t end,
                                           kodi::addon::PVREPGTagsResultSet& results)
try
{
  EnsureChannelsLoaded();
  // Never EnsureEpgLoaded() here: the guide is fetched only by the background
  // thread, and this call -- made on Kodi's PVR manager and EPG threads -- must
  // not wait on that fetch or make it (see m_epgFetchMutex's comment for the
  // live-reproduced Kodi exit that hung on it). Wake the thread if a fetch is
  // wanted and answer from the cache; the thread triggers a per-channel EPG
  // update once the guide has landed.
  RequestGuideFetchIfWanted();

  std::lock_guard<std::mutex> lock(m_dataMutex);
  // Real, confirmed bug found via a project-wide review (a 43rd-pass
  // audit), confirmed against Kodi's own real current SDK source, not
  // itself independently reproduced: returning PVR_ERROR_NO_ERROR here
  // when channels/EPG have never loaded even once told Kodi this
  // (empty) result was a genuinely completed scan, not a transient
  // startup gap. CPVREpg::Update() (Epg.cpp) only calls its own
  // UpdateEntries() (which sets/persists m_lastScanTime) when
  // UpdateFromScraper()'s own `client->GetEPGForChannel(...) ==
  // PVR_ERROR_NO_ERROR` check passes -- so a success return with zero
  // tags made Kodi wait its full advanced-settings
  // m_iEpgUpdateEmptyTagsInterval (2 hours by default) before asking
  // again for that channel, rather than its much shorter
  // m_iEpgUpdateCheckInterval (5 minutes) an error return actually
  // triggers. CPVREpg::IsValid() never looks at scan success/failure
  // (only the channel's own client id), so returning an error here
  // doesn't risk the EPG table itself being torn down. This mattered
  // most right at Kodi startup with Dispatcharr still unreachable (or
  // briefly so): a device that boots faster than its Dispatcharr
  // server, or one whose VPN/network comes up after Kodi does.
  //
  // Deliberately checked before the per-channel/per-EPG-entry lookups
  // below, not folded into their own `!ch`/cache-miss cases: a genuinely
  // unknown channelUid, or a real channel with no guide data at all
  // once channels/EPG have actually loaded at least once, are legitimate
  // "nothing to report" results, not this same startup gap -- returning
  // an error for those instead would make Kodi retry every 5 minutes,
  // forever, for a channel that will never have guide data regardless.
  if (dispatcharr::HasNeverLoadedSuccessfully(m_channelsLoadedAt) ||
      dispatcharr::HasNeverLoadedSuccessfully(m_epgLoadedAt))
    return PVR_ERROR_SERVER_ERROR;
  const Channel* ch = FindChannelByUid(channelUid);
  if (!ch)
    return PVR_ERROR_NO_ERROR;

  // The exact text Dispatcharr's own XMLTV export keys this channel by --
  // see dispatcharr::FormatChannelGuideKey() (ChannelNumber.h): the number's
  // text, or the channel's id when it has no number. Empty means nothing
  // usable, which is never looked up.
  std::string channelNumberKey = dispatcharr::ChannelGuideKey(*ch);
  if (channelNumberKey.empty())
    return PVR_ERROR_NO_ERROR;
  // See m_ambiguousChannelNumbers's own comment (PVRDispatcharr.h) for
  // the real, live-confirmed bug this guards against (2026-09-28,
  // docs/OPEN_ITEMS.md): a channel number Dispatcharr's own real
  // instance had shared by two channels, both exported under the
  // identical XMLTV <channel id>, with no way to tell which programmes
  // actually belong to which. A plain "no guide data" here (matching
  // the null-channelNumber case just above) is safer than showing a
  // possibly-wrong, possibly-merged guide. It stops new data only: Kodi
  // ignores an empty answer (CPVREpgTagsContainer::UpdateEntries() returns
  // at once, both Kodi 21 and 22) and keeps a guide it already holds until
  // the entries age out.
  if (m_ambiguousChannelNumbers.count(channelNumberKey))
  {
    if (m_debugLogging)
    {
      kodi::Log(ADDON_LOG_DEBUG,
                "pvr.dispatcharr-unofficial: GetEPGForChannel: channel %d's own number (%s) is shared by another "
                "channel on this Dispatcharr instance -- refusing to guess which channel's guide data is real, "
                "reporting no guide data for this channel instead",
                channelUid, channelNumberKey.c_str());
    }
    return PVR_ERROR_NO_ERROR;
  }

  // Confirmed against a live instance: Dispatcharr's XMLTV export keys
  // <channel id="..."> by channel_number, not tvg_id (see XmlTvParser.h).
  auto it = m_epgByChannelNumber.find(channelNumberKey);
  // Kodi has come for the channel only once it has the answer: one that throws below, or the empty ones above for a
  // channel that is missing or shares its number just now, leave it owed (m_guideAsksOwed).
  const bool settlesAsk = dispatcharr::IsWholeGuideAsk(start, end);
  if (settlesAsk)
    m_lastWholeGuideAskAt = std::chrono::steady_clock::now();
  if (it == m_epgByChannelNumber.end())
  {
    if (settlesAsk)
      m_guideAsksOwed.erase(channelUid);
    return PVR_ERROR_NO_ERROR;
  }

  for (const auto& entry : it->second)
  {
    if (entry.endTime < start || entry.startTime > end)
      continue;

    kodi::addon::PVREPGTag tag;
    // See ComputeBroadcastId()'s own doc comment in EpgTagUtil.h for why
    // this specific hash (full start time, multiplicative channel-id
    // mixing) rather than something simpler -- pulled out there so it's
    // unit-testable standalone.
    tag.SetUniqueBroadcastId(dispatcharr::ComputeBroadcastId(channelUid, entry.startTime));
    tag.SetUniqueChannelId(static_cast<unsigned int>(channelUid));
    tag.SetTitle(entry.title);
    tag.SetPlotOutline(entry.subtitle);
    tag.SetEpisodeName(entry.subtitle);
    tag.SetPlot(entry.description);
    tag.SetStartTime(entry.startTime);
    tag.SetEndTime(entry.endTime);
    if (const dispatcharr::EpgEntryExtras* extras = entry.extras.Get())
    {
      if (!extras->iconPath.empty())
        tag.SetIconPath(m_client.UrlForKodi(extras->iconPath));
      if (!extras->cast.empty())
        tag.SetCast(extras->cast);
      if (!extras->director.empty())
        tag.SetDirector(extras->director);
      if (!extras->writer.empty())
        tag.SetWriter(extras->writer);
    }
    // See ShouldIncludeEpisodeDates()'s own doc comment in EpgTagUtil.h for
    // why Year/FirstAired are only passed through with a real episode
    // identity -- both derive from the same XMLTV <date> element, which a
    // real instance confirmed is unreliable placeholder data without one.
    bool includeEpisodeDates = dispatcharr::ShouldIncludeEpisodeDates(entry.seasonNumber, entry.episodeNumber);
    if (entry.year > 0 && includeEpisodeDates)
      tag.SetYear(entry.year);
    if (!entry.firstAired.empty() && includeEpisodeDates)
      tag.SetFirstAired(entry.firstAired);

    if (!entry.categories.empty())
    {
      tag.SetGenreDescription(dispatcharr::JoinCategories(entry.categories, EPG_STRING_TOKEN_SEPARATOR));

      static_assert(dispatcharr::kEpgGenreUseString == EPG_GENRE_USE_STRING);
      const dispatcharr::EpgGenre genre = dispatcharr::GenreForCategories(entry.categories);
      tag.SetGenreType(genre.type);
      tag.SetGenreSubType(genre.subType);
    }

    // >= 0, not > 0: season 0 (a "specials" episode) is a real,
    // legitimate value, not a sentinel -- XmlTvParser's own -1 default
    // is what actually means "unknown" here (matching Kodi's own
    // EPG_TAG_INVALID_SERIES_EPISODE == -1, confirmed against its real
    // SDK header; 0 is accepted as a normal season by Kodi). Fix for a
    // real, confirmed bug found via a project-wide review (a 25th-pass
    // audit), confirmed against Dispatcharr's own real current upstream
    // source, not itself independently reproduced: Dispatcharr's own
    // XMLTV export emits xmltv_ns as "-1.<ep>." for a stored season of
    // 0 (its own 0-indexed xmltv_ns convention, `season - 1`), which
    // ParseEpisodeNum() already converts back to 0 correctly -- but this
    // `> 0` check then discarded that real season-0 value, silently
    // dropping the episode's own series/episode grouping, its
    // EPG_TAG_FLAG_IS_SERIES flag, and (per ShouldIncludeEpisodeDates(),
    // unaffected here since episodeNumber alone already satisfies its
    // own `> 0` OR-check) nothing else changes there.
    if (entry.seasonNumber >= 0)
      tag.SetSeriesNumber(entry.seasonNumber);
    if (entry.episodeNumber > 0)
      tag.SetEpisodeNumber(entry.episodeNumber);

    bool categorySaysSeries = dispatcharr::CategoriesIndicateSeries(entry.categories);
    tag.SetFlags(dispatcharr::ComputeEpgTagFlags(entry.isNew, entry.isPremiere, entry.isLive, entry.seasonNumber,
                                                 entry.episodeNumber, categorySaysSeries));

    results.Add(tag);
  }
  if (settlesAsk)
    m_guideAsksOwed.erase(channelUid);
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::IsEPGTagPlayable(const kodi::addon::PVREPGTag& tag, bool& isPlayable)
try
{
  isPlayable = false;
  std::lock_guard<std::mutex> lock(m_dataMutex);
  const Channel* ch = FindChannelByUid(static_cast<int>(tag.GetUniqueChannelId()));
  if (!ch)
    return PVR_ERROR_NO_ERROR;

  // The window check itself lives in dispatcharr::IsWithinCatchupWindow()
  // (EpgTagUtil.h) so it's unit-testable standalone -- see that
  // function's own comment. catchupEnabled folds in the global/per-user
  // catch-up gates first (added 2026-09-28, see
  // dispatcharr::ShouldOfferCatchup()'s own comment, EpgTagUtil.h) --
  // without this, Kodi kept offering "Play" for an already-aired
  // programme on a catch-up-capable channel even when the account itself
  // had catch-up disabled, only to have the actual playback attempt fail
  // with nothing but a debug log line explaining why (confirmed live).
  bool catchupEnabled =
      dispatcharr::ShouldOfferCatchup(ch->catchupEnabled, m_catchupEnabledGlobally, m_catchupEnabledForCurrentUser);
  isPlayable = dispatcharr::IsWithinCatchupWindow(catchupEnabled, ch->catchupDays, tag.GetStartTime(), time(nullptr));
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetEPGTagStreamProperties(const kodi::addon::PVREPGTag& tag,
                                                    std::vector<kodi::addon::PVRStreamProperty>& properties)
try
{
  std::string channelUuid;
  bool channelCatchupEnabled = false;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    const Channel* ch = FindChannelByUid(static_cast<int>(tag.GetUniqueChannelId()));
    if (!ch)
      return PVR_ERROR_INVALID_PARAMETERS;
    channelUuid = ch->uuid;
    channelCatchupEnabled = ch->catchupEnabled;
  }

  // Defense in depth alongside IsEPGTagPlayable()'s own gate above --
  // reachable if Kodi still calls through here on a stale "is playable"
  // decision it cached before either flag changed this session. Fails
  // with a clear, user-visible reason instead of attempting a network
  // call already known doomed to a 403 (added 2026-09-28, see
  // dispatcharr::ShouldOfferCatchup()'s own comment for the real,
  // live-confirmed bug: previously this always attempted the call
  // regardless, and the only trace of the eventual failure was a debug
  // log line).
  if (!dispatcharr::ShouldOfferCatchup(channelCatchupEnabled, m_catchupEnabledGlobally, m_catchupEnabledForCurrentUser))
  {
    kodi::QueueNotification(QUEUE_ERROR, "",
                            "Catch-up is disabled for this Dispatcharr account or instance -- ask an admin to "
                            "enable it, or turn it off in Dispatcharr's own Users settings.");
    return PVR_ERROR_REJECTED;
  }

  const int durationMinutes = dispatcharr::CatchupSessionDurationMinutes(tag.GetStartTime(), tag.GetEndTime());
  std::string playbackUrl, error;
  if (!m_client.CreateCatchupSession(channelUuid, tag.GetStartTime(), durationMinutes, playbackUrl, error))
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to create catch-up session: %s", error.c_str());
    return PVR_ERROR_FAILED;
  }

  // The field-mapping itself lives in
  // dispatcharr::BuildCatchupStreamProperties() (StreamPropertyUtil.h,
  // extracted 2026-09-26 in a 24th-pass audit) so it's unit-testable
  // standalone -- see that function's own comment. Always a plain
  // streamurl+isrealtimestream=false+mimetype; the
  // enable_catchup_ffmpegdirect_seek pair below is added only when that
  // setting is on.
  //
  // Third attempt at improving catch-up seek reliability, after the two
  // documented further down (still kept here for history) were tried and
  // reverted -- this one deliberately sets neither ffmpegdirect property
  // either of those set. Confirmed via ffmpegdirect's own source
  // (StreamManager.cpp's Open()): leaving
  // "inputstream.ffmpegdirect.stream_mode" unset at all (neither "catchup"
  // nor "timeshift") makes it instantiate the plain FFmpegStream class
  // instead of FFmpegCatchupStream or TimeshiftStream -- the same base
  // class this addon already routes in-progress-recording playback
  // through. Its SeekTime() calls libavformat's own av_seek_frame() against
  // the mpegts demuxer directly, rather than the generic
  // CCurlFile-plus-bitrate-estimate seek Kodi-core falls back to on its own
  // (byte offset computed first from duration/filesize outside any
  // format-specific logic, then handed to FFmpeg to resync) when no
  // PVR_STREAM_PROPERTY_INPUTSTREAM is set at all -- the plain STREAMURL
  // path set above, still what plays when this setting is off.
  //
  // Requires the separate inputstream.ffmpegdirect addon to actually be
  // installed; if it isn't, this would fail to open the stream at all, so
  // it's opt-in (enable_catchup_ffmpegdirect_seek, default off) rather than
  // silently changed for everyone.
  //
  // Verified live against a real instance, both directions, several times:
  // seeks land precisely (within ~10-15s of the requested target, e.g. a
  // seek to 18:20 landing at 18:09, one to 5:00 landing at 5:15) and
  // playback resumes and continues normally afterward -- a real
  // improvement over the plain-STREAMURL path's known-imprecise byte-
  // estimation seeking.
  //
  // open_mode is deliberately left unset, deferring to ffmpegdirect's own
  // DEFAULT-mode detection, which lands on OpenMode::CURL for a plain
  // http:// URL with this mimetype. A companion session's macOS testing
  // found a credible explanation for this path's intermittent
  // multi-second-to-85+-second seek latency: OpenMode::CURL means
  // ffmpegdirect's I/O still goes through Kodi-core's own CCurlFile/
  // CFileCache rather than an independent connection, and a real macOS log
  // showed libavformat's mpegts demuxer's normal PCR-probe seek algorithm
  // (~15-30 probe-and-adjust reads, expected for a format with no real
  // index) paying CFileCache's own "cache completely reset for seek to
  // position X" cost on every single probe before the seek finally landed.
  // Forcing open_mode to "ffmpeg" was tried as the fix (matching the
  // in-progress-recording HLS path, for the same reasoning: bypass
  // Kodi-core's cache layer by having FFmpeg's own native http:// protocol
  // handler own the I/O instead) -- and made things measurably worse in
  // direct, patient live testing on Windows, not better. A forward seek
  // that would typically land within ~10-20s under CURL mode (worst case
  // observed: 85+s) instead sat completely unmoved for nearly 5 minutes
  // (280s) under forced "ffmpeg" mode before finally landing 68 seconds off
  // target (21:08 for a 20:00 request) -- both slower to resolve and less
  // precise once it did, confirmed via patient polling specifically
  // designed not to repeat the mistake of giving up too early (a first,
  // shorter attempt at this same test was called "stuck" after only 60s,
  // which in hindsight wasn't long enough to tell the difference between
  // "slow" and "actually stuck" -- a real lesson from this investigation:
  // this path's seeks need patience on the order of minutes, not seconds,
  // before concluding anything). Reverted for that reason and left here as
  // a documented dead end -- the *diagnosis* of why CURL mode is
  // occasionally slow is still credible, but this particular fix for it
  // isn't, so a future attempt shouldn't retry forcing "ffmpeg" mode
  // without knowing it was already tried and made things worse.
  for (const auto& p :
       dispatcharr::BuildCatchupStreamProperties(m_client.UrlForKodi(playbackUrl), m_enableCatchupFfmpegdirectSeek))
    properties.emplace_back(p.name, p.value);

  // PVR_STREAM_PROPERTY_EPGPLAYBACKASLIVE was tried here too (a plain
  // Kodi-core flag, unrelated to ffmpegdirect) to make the OSD feel more
  // like live TV. Reverted: setting it makes Kodi re-route playback through
  // GetChannelStreamProperties() -- the *live-channel* path -- instead of
  // just using the catch-up URL returned here, which isn't what a static,
  // already-complete archived file needs and broke seeking further.
  //
  // inputstream.ffmpegdirect was tried here (both "timeshift" and "catchup"
  // stream_mode) to address unreliable seeking, then reverted after
  // confirming via its actual source (src/stream/TimeshiftBuffer.cpp,
  // src/stream/FFmpegCatchupStream.cpp) that neither mode's seek model
  // matches how Dispatcharr's catch-up API actually works:
  //   - "timeshift" mode locally records and segments what it assumes is a
  //     *live*, continuously-arriving source, then seeks only within what
  //     it has already recorded itself -- our catch-up URL is instead a
  //     single, already-complete archived file.
  //   - "catchup" mode seeks by reconstructing a *new* URL for the exact
  //     wall-clock time being sought to (FFmpegCatchupStream::
  //     SeekCatchupStream -> GetUpdatedCatchupUrl()), which requires the
  //     backend to support starting playback from an arbitrary in-programme
  //     timestamp. Dispatcharr's own docs are explicit that its catch-up
  //     `start` parameter only selects *which programme* to fetch, not a
  //     time within it -- in-programme seeking is meant to happen via plain
  //     HTTP Range on the byte stream, which is exactly what Kodi's default
  //     player already does (see docs/API_NOTES.md for why that's still
  //     imprecise for raw MPEG-TS, and why this was worth investigating).
  // Confirmed live with a real install: "timeshift" mode didn't just fail
  // to improve seeking, it broke it entirely (no seeking at all), which
  // fits -- it isn't merely suboptimal for this URL shape, it's the wrong
  // mechanism for it.
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

// ---------------------------------------------------------------------
// Recordings
// ---------------------------------------------------------------------

PVR_ERROR PVRDispatcharr::GetRecordingsAmount(bool deleted, int& amount)
try
{
  NoteKodiAskedForBackendProperties();
  if (deleted)
  {
    amount = 0; // Dispatcharr recording trash/undelete not implemented here
    return PVR_ERROR_NO_ERROR;
  }
  // Deliberately NOT given the same PVR_ERROR_SERVER_ERROR-on-never-loaded
  // guard as GetChannels()/GetTimers() (a 40th-pass audit; see
  // GetTimersAmount()'s own comment on the general mechanism, and
  // dispatcharr::HasNeverLoadedSuccessfully()'s, Staleness.h): confirmed
  // against Kodi's own real current SDK source that it would have no
  // effect here even if added.
  //
  // Corrected 2026-09-27, a 50th-pass audit, fixing a real, confirmed
  // inaccuracy in this same comment's own original (9th-pass) reasoning,
  // found via a project-wide review, confirmed against Kodi's own real
  // current SDK source, not itself independently reproduced: the
  // original version of this comment said the `deleted` branch above
  // "always returns PVR_ERROR_NO_ERROR unconditionally", implying that's
  // what lets a second CPVRRecordings::UpdateFromClients() call
  // (PVRRecordings.cpp) wipe out a real failure the first call recorded.
  // That branch's own return value is irrelevant, because it never runs
  // at all: CPVRClient::GetRecordingsAmount()/GetRecordings() (PVRClient.cpp)
  // gate the `deleted=true` call on m_clientCapabilities.SupportsRecordingsUndelete()
  // -- never declared true anywhere in this addon (only
  // SetSupportsRecordings(true) is) -- via DoAddonCall()'s own
  // `bIsImplemented` parameter, which short-circuits to
  // PVR_ERROR_NOT_IMPLEMENTED *before* ever calling into this addon's own
  // GetRecordingsAmount()/GetRecordings() for that call. And
  // CPVRClients::ForClients() (PVRClients.cpp) explicitly excludes
  // PVR_ERROR_NOT_IMPLEMENTED from counting as a failure in the first
  // place (`currentError != PVR_ERROR_NO_ERROR && currentError !=
  // PVR_ERROR_NOT_IMPLEMENTED`) -- so even setting aside that this
  // addon's own code for that branch is unreachable, returning anything
  // else from it wouldn't change what counts as a failure either. The
  // conclusion this comment reaches (no effect from adding the guard
  // here) still holds, just for this simpler, more fundamental reason:
  // ForClients() unconditionally clears its own failedClients vector on
  // entry to each call regardless of what either call actually returns,
  // so the second call always wins -- unlike CPVRTimers::Update(), which
  // also makes two such calls (UpdateTimerTypes() then GetTimers()) but
  // where the LAST one is what survives, and this addon's own
  // GetTimers() is that last call.
  EnsureRecordingsLoaded();
  std::lock_guard<std::mutex> lock(m_dataMutex);
  // In-progress recordings belong here too, not just upcoming/scheduled
  // ones excluded below -- Kodi's own CPVRRecording::IsInProgress() cross-
  // references GetRecordings() against the active timer list by
  // channel+time overlap to decide whether a *listed recording* is still
  // being written, and that's also what makes it clickable/playable while
  // recording. Omitting in-progress ones here (as an earlier version of
  // this code did) made them show up only as an uneditable timer entry,
  // with nothing to actually click and play.
  amount = static_cast<int>(
      std::count_if(m_cachedRecordings.begin(), m_cachedRecordings.end(), dispatcharr::IsListedAsRecording));
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetRecordings(bool deleted, kodi::addon::PVRRecordingsResultSet& results)
try
{
  if (deleted)
    return PVR_ERROR_NO_ERROR;

  EnsureRecordingsLoaded();
  // For a file that could not be read before, or a save that failed. Read here and nowhere later in a session: until
  // Kodi has this list it holds, and hands back, the zeros it was given instead.
  LoadRecordingPlayStatesIfNeeded();
  SaveRecordingPlayStatesIfDirty();
  // Copied out under the lock, then processed lock-free below -- matches
  // GetTimers()'s own established pattern (see its own comment), needed
  // here now that this loop also calls ResolveRecordingBroadcastId(),
  // which takes m_dataMutex itself and would otherwise deadlock against
  // this same, non-recursive mutex still held for the whole loop.
  std::vector<Recording> recordings;
  // Channel id -> what the recording shows of its channel below.
  struct RecordedChannel
  {
    bool isRadio;
    std::string name;
  };
  std::unordered_map<int, RecordedChannel> channelsById;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    recordings = m_cachedRecordings;
    for (const auto& ch : m_channels)
      channelsById[ch.id] = {ch.isRadio, ch.name};
    // Forget links for recordings that no longer exist -- but only against a list
    // that really loaded, so a failed refresh never wipes the lot.
    if (m_recordingsEverLoaded)
    {
      std::unordered_set<int> liveIds;
      for (const auto& rec : recordings)
        liveIds.insert(rec.id);
      if (dispatcharr::PruneRecordingEpgLinks(m_recordingEpgLinks, liveIds) > 0)
        m_recordingEpgLinksDirty = true;
    }
  }
  for (const auto& rec : recordings)
  {
    // Only a not-yet-started recording has nothing to play at all; skip
    // that case. In-progress ones belong here too (see
    // GetRecordingsAmount() above for why) -- must match its filter, via
    // the same dispatcharr::IsListedAsRecording() (RecordingVisibility.h).
    if (!dispatcharr::IsListedAsRecording(rec))
      continue;
    kodi::addon::PVRRecording recording;
    recording.SetRecordingId(std::to_string(rec.id));
    recording.SetTitle(rec.title);
    // Groups recordings into a per-show folder in Kodi's own recordings UI.
    // rec.title is already the show name, not an episode-specific one --
    // confirmed against Dispatcharr's own source: the exact same
    // custom_properties.program.title read that populates this field is
    // also, verbatim, what Dispatcharr itself uses as the show-folder
    // path segment when it writes the file to disk (apps/channels/
    // tasks.py's _build_output_paths) -- but only after that function's
    // own _safe_name() sanitization, which dispatcharr::
    // SanitizeRecordingDirectory() (RecordingDirectory.h) now mirrors
    // (added 2026-09-26, a 21st-pass audit, fixing a real, confirmed
    // bug: a raw title containing '/' -- e.g. "Alpha/Beta", "10/12" --
    // turned SetDirectory() into a *nested* Kodi folder instead of
    // Dispatcharr's own single flat one, confirmed against Kodi's real
    // source, CPVRRecordingsPath treats a raw '/' in Directory as a path
    // separator). Never empty -- rec.title already falls back to
    // "Recording <id>" server-side when nothing else is available, and
    // SanitizeRecordingDirectory() has its own "Recording" fallback for
    // the rare case sanitizing consumes the whole title -- so a
    // one-off/unmatched recording still gets its own single-item folder
    // rather than an empty Directory, matching normal Kodi PVR/
    // video-library grouping conventions.
    recording.SetDirectory(dispatcharr::SanitizeRecordingDirectory(rec.title));
    recording.SetEpisodeName(rec.subtitle);
    recording.SetPlot(rec.description);
    // The cached copy on Dispatcharr is preferred over the programme's external address (one server for the device to
    // reach, and the image is already fetched); the external address stands in only when no logo was made for it.
    const std::string poster =
        rec.posterLogoId >= 0 ? m_client.GetChannelLogoUrl(rec.posterLogoId) : m_client.UrlForKodi(rec.posterUrl);
    if (!poster.empty())
      recording.SetThumbnailPath(poster);
    // The same rule as the guide entry the recording came from (a season of 0 is a real one, an episode needs a
    // positive number).
    if (rec.seasonNumber >= 0)
      recording.SetSeriesNumber(rec.seasonNumber);
    if (rec.episodeNumber > 0)
      recording.SetEpisodeNumber(rec.episodeNumber);
    recording.SetChannelUid(rec.channelId > 0 ? rec.channelId : PVR_CHANNEL_INVALID_UID);
    // Left unknown for a channel that is gone from the lineup, so Kodi falls back to its own lookup rather than
    // being told TV for something that may have been radio.
    auto channelIt = channelsById.find(rec.channelId);
    if (channelIt != channelsById.end())
    {
      recording.SetChannelType(channelIt->second.isRadio ? PVR_RECORDING_CHANNEL_TYPE_RADIO
                                                         : PVR_RECORDING_CHANNEL_TYPE_TV);
      // Part of the path Kodi files its own per-recording state under, so this was safe to set only once the addon kept
      // the watched mark and the resume point itself.
      recording.SetChannelName(channelIt->second.name);
    }
    recording.SetRecordingTime(rec.startTime);
    recording.SetDuration(rec.durationSeconds);
    recording.SetSizeInBytes(rec.bytesWritten);
    recording.SetIsDeleted(false);
    // Links this recording back to the actual EPG tag it was recorded
    // from -- fix for a real, confirmed bug found via a project-wide
    // review (a 34th-pass audit, confirmed against Kodi's own real
    // current SDK source, not itself independently reproduced): without
    // SetEPGEventId(), Kodi's own CPVRRecordings::GetRecordingForEpgTag()
    // (a real consumer, not a lookalike -- it backs LISTITEM_HASRECORDING,
    // the "Play recording" context menu entry, the guide's past-event
    // click behavior, and JSON-RPC's FileItemHandler) falls back to
    // requiring this recording's own RecordingTimeAsUTC()/EndTimeAsUTC()
    // to fully cover the EPG tag's own window -- which the pass-32
    // start-time clamp, and this addon's own stopped-early/interrupted
    // duration shortening (ParseRecordingFields()'s own stopped_at/
    // ended_at handling), routinely leave it unable to do once the
    // recording has actually finished. Uses the exact same matching
    // strategy GetTimers() already applies to a still-recording timer
    // (ResolveRecordingBroadcastId(), shared by both) -- see its own
    // comment, and docs/OPEN_ITEMS.md, for the one durability gap this
    // doesn't close: a match here depends on the EPG entry still being
    // present in this addon's own cached guide, which drops an
    // already-ended entry at its own next XMLTV refresh.
    unsigned int broadcastId = ResolveRecordingBroadcastId(rec);
    if (broadcastId != EPG_TAG_INVALID_UID)
      recording.SetEPGEventId(broadcastId);
    // Read last: the lookup above can wait on a guide load, and Kodi would show what was read before it over a mark or
    // position set meanwhile.
    {
      std::lock_guard<std::mutex> lock(m_recordingPlayStatesMutex);
      const auto state = dispatcharr::LookupRecordingPlayState(m_recordingPlayStates, rec.id, rec.startTime);
      recording.SetPlayCount(state.playCount);
      recording.SetLastPlayedPosition(state.positionSeconds);
    }
    results.Add(recording);
  }
  SaveRecordingEpgLinksIfDirty();
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

// The three below stay local, so they work with the server out of reach. Kodi hands back the recording time it was
// given in GetRecordings(), which is what tells a reused id apart. A failed save is not an error to Kodi: the state
// holds for this session and is written with the next one.
PVR_ERROR PVRDispatcharr::SetRecordingPlayCount(const kodi::addon::PVRRecording& recording, int count)
try
{
  {
    std::lock_guard<std::mutex> lock(m_recordingPlayStatesMutex);
    if (dispatcharr::SetRecordingPlayCount(m_recordingPlayStates, std::atoi(recording.GetRecordingId().c_str()),
                                           recording.GetRecordingTime(), count, std::time(nullptr)))
      m_recordingPlayStatesDirty = true;
  }
  SaveChangedRecordingPlayState();
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::SetRecordingLastPlayedPosition(const kodi::addon::PVRRecording& recording,
                                                         int lastPlayedPosition)
try
{
  {
    std::lock_guard<std::mutex> lock(m_recordingPlayStatesMutex);
    if (dispatcharr::SetRecordingPosition(m_recordingPlayStates, std::atoi(recording.GetRecordingId().c_str()),
                                          recording.GetRecordingTime(), lastPlayedPosition, std::time(nullptr)))
      m_recordingPlayStatesDirty = true;
  }
  SaveChangedRecordingPlayState();
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetRecordingLastPlayedPosition(const kodi::addon::PVRRecording& recording, int& position)
try
{
  std::lock_guard<std::mutex> lock(m_recordingPlayStatesMutex);
  position = dispatcharr::LookupRecordingPlayState(m_recordingPlayStates, std::atoi(recording.GetRecordingId().c_str()),
                                                   recording.GetRecordingTime())
                 .positionSeconds;
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

bool PVRDispatcharr::FindRecordingById(int id, dispatcharr::Recording& recordingOut, long* httpStatusOut)
{
  std::string error;
  return m_client.GetRecordingById(id, recordingOut, error, httpStatusOut);
}

void PVRDispatcharr::InvalidateAndTriggerRecordingUpdate()
{
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_recordingsCachedAt = {};
    m_recordingsLastFailedAt = {};
    ++m_recordingsGeneration;
  }
  TriggerRecordingUpdate();
}

void PVRDispatcharr::InvalidateAndTriggerTimerUpdate()
{
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_recordingsCachedAt = {};
    m_recordingsLastFailedAt = {};
    m_seriesRulesCachedAt = {};
    m_timerRulesLastFailedAt = {};
    ++m_recordingsGeneration;
    ++m_seriesRulesGeneration;
  }
  TriggerTimerUpdate();
}

void PVRDispatcharr::InvalidateAndTriggerTimerAndRecordingUpdate()
{
  // One invalidation of everything either trigger reads, then the two triggers. Written out as the two calls above, the
  // recordings cache was invalidated a second time between them, which only dropped what the timer update had just
  // fetched after this change; a fetch begun before it is refused by the generations either way.
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_recordingsCachedAt = {};
    m_recordingsLastFailedAt = {};
    m_seriesRulesCachedAt = {};
    m_timerRulesLastFailedAt = {};
    ++m_recordingsGeneration;
    ++m_seriesRulesGeneration;
  }
  TriggerTimerUpdate();
  TriggerRecordingUpdate();
}

void PVRDispatcharr::InvalidateAndTriggerTimerAndRecordingUpdateLater(std::chrono::seconds delay)
{
  TrackDetachedThread(
      [this, delay]()
      {
        if (SleepUnlessShuttingDown(delay))
          InvalidateAndTriggerTimerAndRecordingUpdate();
      });
}

void PVRDispatcharr::EvaluateSeriesRulesLater(const std::string& tvgId)
{
  TrackDetachedThread(
      [this, tvgId]()
      {
        // Asked for again, not just waited for: an evaluation Dispatcharr skipped because another was running leaves
        // the rule without recordings until its next guide refresh. Repeating one that did finish adds nothing.
        for (int attempt = 0; attempt < kLateEvaluationMaxTries; ++attempt)
        {
          if (!SleepUnlessShuttingDown(std::chrono::seconds(kLateEvaluationRetrySeconds)))
            return;
          const bool evaluated = m_client.EvaluateSeriesRules(tvgId);
          InvalidateAndTriggerTimerAndRecordingUpdate();
          if (evaluated)
            return;
        }
        kodi::Log(ADDON_LOG_WARNING,
                  "pvr.dispatcharr-unofficial: could not confirm that Dispatcharr scheduled a saved series rule's "
                  "recordings; it does so at its next guide refresh");
      });
}

PVRDispatcharr::ApiKeyPersistScope::ApiKeyPersistScope(PVRDispatcharr& owner)
    : m_owner(owner), m_keyBefore(owner.m_client.GetApiKey()), m_exceptionsAtStart(std::uncaught_exceptions())
{
}

PVRDispatcharr::ApiKeyPersistScope::~ApiKeyPersistScope()
{
  if (std::uncaught_exceptions() > m_exceptionsAtStart)
    return;
  try
  {
    m_owner.PersistApiKeyIfChanged(m_keyBefore);
  }
  catch (...)
  {
    LogEscapedException(__func__);
  }
}

void PVRDispatcharr::ApiKeyPersistScope::PersistNow()
{
  m_owner.PersistApiKeyIfChanged(m_keyBefore);
  m_keyBefore = m_owner.m_client.GetApiKey();
}

void PVRDispatcharr::PersistApiKeyIfChanged(const std::string& keyBefore)
{
  std::string keyAfter = m_client.GetApiKey();
  if (keyAfter == keyBefore)
    return;
  {
    std::lock_guard<std::mutex> apiKeyLock(m_lastAppliedApiKeyMutex);
    m_lastAppliedConfig.apiKey = keyAfter;
  }
  // Held back, it is stored by WriteHeldApiKeySettings() once the instance is registered (m_settingsWritesHeld), over
  // what Kodi stores now. Likewise in an instance being replaced, whose successor looks the key up again.
  if (SettingsWritesBlocked())
  {
    const std::string stored = kodi::addon::GetSettingString("api_key");
    std::lock_guard<std::mutex> apiKeyLock(m_lastAppliedApiKeyMutex);
    if (!m_apiKeyStoredWhenHeld)
      m_apiKeyStoredWhenHeld = stored;
  }
  else
    StoreApiKeySetting(keyAfter);
  // api_key_host/api_key_username (added 2026-09-27, a 45th-pass audit):
  // recorded alongside every real key change, not just the constructor's
  // own first-generation case, so a *later* host/username change is
  // still correctly detected as an owner mismatch by the next instance's
  // own constructor -- see its own comment.
  //
  // Stamped from m_apiKeyOwnerHost/m_apiKeyOwnerUsername, deliberately
  // NOT m_lastAppliedConfig.host/.username (fixed 2026-09-27, a 46th-pass
  // audit, correcting a real, confirmed bug in the fix above found via a
  // project-wide review, confirmed against Kodi's own real current
  // source, not itself independently reproduced -- see
  // m_apiKeyOwnerHost's own comment, PVRDispatcharr.h, for the full
  // account): m_lastAppliedConfig.host/.username are written with no lock
  // by OnAddonSettingChanged() on the settings/GUI thread -- a genuine
  // data race against this read from whatever thread calls
  // OpenRecordedStream()/ReadRecordedStream()/etc. -- and, even ignoring
  // the race, can already reflect a *newer*, not-yet-applied
  // host/username change while this (old, not-yet-destroyed) instance's
  // own m_client is still actually using the previous one, for however
  // long Kodi's blocking NEED_RESTART OK dialog stays up.
  // m_apiKeyOwnerHost/m_apiKeyOwnerUsername are `const`, snapshotting
  // what m_client was actually constructed with -- always correct for
  // this instance's entire lifetime, safe to read from any thread with
  // no lock at all.
  WriteApiKeyOwnerStampsIfChanged();
}

void PVRDispatcharr::StoreApiKeySetting(const std::string& key)
{
  kodi::addon::SetSettingString("api_key", key);
  // Read back: while this addon's settings dialog is open Kodi keeps the write in the dialog's pending value
  // instead of storing it (docs/CLOSED_ITEMS.md, "SetSetting*() swallowed while the settings dialog is open").
  // Remembering what is still stored lets the key Kodi re-delivers after a cancelled dialog be told from a
  // user's edit, and lets ReassertApiKeySetting() write it again once the dialog is gone.
  const std::string stored = kodi::addon::GetSettingString("api_key");
  std::lock_guard<std::mutex> apiKeyLock(m_lastAppliedApiKeyMutex);
  if (stored == key)
  {
    m_apiKeyStoredAfterDroppedWrite.clear();
  }
  else
  {
    m_apiKeyStoredAfterDroppedWrite = stored;
    kodi::Log(ADDON_LOG_INFO, "pvr.dispatcharr-unofficial: the new API key was not stored (the settings dialog is "
                              "probably open) -- will write it again");
  }
}

void PVRDispatcharr::WriteApiKeyOwnerStampsIfChanged()
{
  // Only when they differ: each write is a settings.xml save and a re-delivery of every setting to this addon, and
  // this can run on a stream's read thread, where the stamps are almost always unchanged.
  if (SettingsWritesBlocked())
  {
    if (kodi::addon::GetSettingString("api_key_host") != m_apiKeyOwnerHost ||
        kodi::addon::GetSettingString("api_key_username") != m_apiKeyOwnerUsername)
      m_ownerStampsOwed = true;
    return;
  }
  if (kodi::addon::GetSettingString("api_key_host") != m_apiKeyOwnerHost)
    kodi::addon::SetSettingString("api_key_host", m_apiKeyOwnerHost);
  // Blocked checked again before the second (WriteSettingChecked()): the first one's re-delivery may have asked for a
  // restart.
  if (WriteSettingChecked("api_key_username", m_apiKeyOwnerUsername, std::string()) == SettingWrite::kBlocked)
    m_ownerStampsOwed = true;
}

void PVRDispatcharr::ReassertApiKeySetting()
{
  std::string stale;
  {
    std::lock_guard<std::mutex> apiKeyLock(m_lastAppliedApiKeyMutex);
    stale = m_apiKeyStoredAfterDroppedWrite;
  }
  if (stale.empty() || SettingsWritesBlocked())
    return;

  const std::string current = m_client.GetApiKey();
  switch (dispatcharr::DecideApiKeyStoreAction(kodi::addon::GetSettingString("api_key"), current, stale))
  {
  case dispatcharr::ApiKeyStoreAction::kNothingToDo:
  case dispatcharr::ApiKeyStoreAction::kStop:
  {
    // Landed meanwhile, or the user entered a key of their own (its restart path handles that).
    std::lock_guard<std::mutex> apiKeyLock(m_lastAppliedApiKeyMutex);
    if (m_apiKeyStoredAfterDroppedWrite == stale)
      m_apiKeyStoredAfterDroppedWrite.clear();
    return;
  }
  case dispatcharr::ApiKeyStoreAction::kRewrite:
    break;
  }
  kodi::addon::SetSettingString("api_key", current);
  if (kodi::addon::GetSettingString("api_key") == current)
  {
    std::lock_guard<std::mutex> apiKeyLock(m_lastAppliedApiKeyMutex);
    if (m_apiKeyStoredAfterDroppedWrite == stale)
      m_apiKeyStoredAfterDroppedWrite.clear();
    kodi::Log(ADDON_LOG_INFO, "pvr.dispatcharr-unofficial: the API key setting is stored now");
  }
}

PVR_ERROR PVRDispatcharr::GetRecordingStreamProperties(const kodi::addon::PVRRecording& recording,
                                                       std::vector<kodi::addon::PVRStreamProperty>& /*properties*/)
try
{
  // Confirmed against a real failed playback (a live kodi.log showed
  // Kodi's generic CCurlFile opening a populated STREAMURL directly,
  // bypassing this addon's own OpenRecordedStream() entirely, including
  // its 401-retry/API-key-regen logic) that leaving STREAMURL unset is
  // what actually forces Kodi through CInputStreamPVRRecording's
  // OpenRecordedStream()/ReadRecordedStream()/etc. below -- true for a
  // completed recording, and, since the growing-buffer approach proven
  // for live-timeshift replaced the old ffmpegdirect-routed in-progress
  // mechanism, now equally true for an in-progress one: see
  // DispatcharrClient::OpenInProgressRecordingStream()'s comment for why
  // this no longer needs its own STREAMURL/inputstream.ffmpegdirect
  // properties at all.
  //
  // No ISREALTIMESTREAM either, and so no lookup of the recording: this runs on Kodi's main thread
  // (CPVRPlaybackState::OnPreparePlayback()), and the GetRecordingById() it used to make waited the full request
  // timeout against a hung server before playback could start. On Kodi 22, with SetSupportsMultipleRecordedStreams()
  // set (GetCapabilities()), the property is never read for a PVR recording: CInputStreamPVRBase::IsRealtime()
  // overrides the base CDVDInputStream's property-backed answer and asks IsRecordedStreamRealTime() per stream id
  // (checked against the Kodi 22 RC1 source: InputStreamPVRBase.cpp, InputStreamPVRRecording.cpp,
  // PVRClient.cpp's IsRecordedStreamRealTime()). That answer comes from the stream OpenRecordedStream() actually
  // opened.
  const int id = std::atoi(recording.GetRecordingId().c_str());
  std::lock_guard<std::mutex> lock(m_viewerOpenMutex);
  m_lastStreamPropertiesRecordingId = id;
  m_lastStreamPropertiesAt = std::chrono::steady_clock::now();
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::DeleteRecording(const kodi::addon::PVRRecording& recording)
try
{
  int id = std::atoi(recording.GetRecordingId().c_str());
  std::string error;
  if (!m_client.DeleteRecording(id, error))
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to delete recording %d: %s", id, error.c_str());
    return PVR_ERROR_SERVER_ERROR;
  }
  // Timers before recordings -- see HandleRealtimeUpdateMessage()'s own
  // comment on why the order matters (fixed here 2026-09-27, a 42nd-pass
  // audit, fixing a real, confirmed gap the 41st-pass fix left open,
  // found via a project-wide review, confirmed against Kodi's own real
  // current SDK source, not itself independently reproduced): the latch
  // bug that fix closed can strike *any* recording whose corresponding
  // Kodi timer hasn't caught up yet, not just the one this call itself
  // acted on -- a recordings-only refresh triggered here is exactly as
  // capable of exposing a *different*, freshly-started recording to
  // Kodi's own ambient IsInProgress() check before its own timer update
  // has separately caught up.
  InvalidateAndTriggerTimerAndRecordingUpdate();
  {
    std::lock_guard<std::mutex> lock(m_recordingPlayStatesMutex);
    if (m_recordingPlayStates.erase(id) > 0)
      m_recordingPlayStatesDirty = true;
  }
  SaveChangedRecordingPlayState();
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::RenameRecording(const kodi::addon::PVRRecording& recording)
try
{
  int id = std::atoi(recording.GetRecordingId().c_str());
  std::string error;
  if (!m_client.RenameRecording(id, recording.GetTitle(), error))
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to rename recording %d: %s", id, error.c_str());
    // Real, confirmed bug found via a project-wide review (a 48th-pass
    // audit), confirmed against Kodi's own real current SDK source, not
    // itself independently reproduced: CPVRRecording::Rename()
    // (PVRRecording.cpp) sets its own `m_strTitle` to the new name
    // *before* ever calling into this addon, unconditionally -- so a
    // failed rename here still leaves Kodi displaying the new, never-
    // actually-applied title, with nothing correcting it: the caller
    // (AsyncRecordingAction::Run(), PVRGUIActionsRecordings.cpp) only
    // triggers a recordings refresh on *success*. A recordings refresh
    // here corrects the wrongly-optimistic in-memory title back to the
    // real server-side value promptly instead of leaving it wrong until
    // some unrelated refresh happens to occur.
    //
    // Timers before recordings here too (added 2026-09-27, a 50th-pass
    // audit, fixing a real, confirmed gap in this same 48th-pass fix,
    // found via a project-wide review, confirmed against Kodi's own real
    // current SDK source, not itself independently reproduced): this
    // failure path was added after the "timers before recordings" rule
    // below (`DeleteRecording()`'s own comment) already existed, and
    // missed it -- a recordings-only refresh here is exactly as capable
    // of exposing a *different*, freshly-started recording to Kodi's own
    // ambient `IsInProgress()` latch check (`CPVRRecording::IsInProgress()`,
    // `PVRRecording.cpp`) before that recording's own timer update has
    // separately caught up, same as `DeleteRecording()`'s own comment
    // already documents.
    InvalidateAndTriggerTimerAndRecordingUpdate();
    return PVR_ERROR_SERVER_ERROR;
  }
  // See DeleteRecording()'s own comment above.
  InvalidateAndTriggerTimerAndRecordingUpdate();
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetRecordingEdl(const kodi::addon::PVRRecording& recording,
                                          std::vector<kodi::addon::PVREDLEntry>& edl)
try
{
  int id = std::atoi(recording.GetRecordingId().c_str());

  // What the recording cache knows about this one, copied out so the plugin call below runs without the lock. A
  // recording not in the cache is asked about as before and its breaks are kept: nothing is known to say otherwise.
  ComskipInfo comskip;
  int durationSeconds = 0;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    auto it = std::find_if(m_cachedRecordings.begin(), m_cachedRecordings.end(),
                           [id](const Recording& r) { return r.id == id; });
    if (it != m_cachedRecordings.end())
    {
      comskip = it->comskip;
      durationSeconds = it->durationSeconds;
    }
  }
  if (!dispatcharr::ShouldAskPluginForEdl(comskip))
  {
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: no EDL for recording %d: comskip left no markers (%s)", id,
              comskip.status.c_str());
    return PVR_ERROR_NO_ERROR;
  }

  std::vector<RecordingEdlEntry> entries;
  std::string error;
  if (!m_client.GetRecordingEdl(id, entries, error))
  {
    // Not installing the companion recording_edl plugin is an entirely
    // normal, expected configuration (unlike the timeshift plugin, this
    // one has no setting gating it, so most installs simply won't have
    // it) -- log at DEBUG rather than ERROR so declining to install an
    // optional plugin doesn't read as a real problem in the log.
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: no EDL for recording %d: %s", id, error.c_str());
    return PVR_ERROR_NO_ERROR; // empty edl -- not a failure, just nothing to show
  }
  const size_t entriesFromServer = entries.size();
  entries = dispatcharr::WithoutBreaksCoveringRecording(std::move(entries), durationSeconds);
  if (entries.size() != entriesFromServer)
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: ignoring %zu EDL break(s) covering all of recording %d",
              entriesFromServer - entries.size(), id);
  for (const auto& entry : entries)
  {
    kodi::addon::PVREDLEntry e;
    e.SetStart(entry.startMs);
    e.SetEnd(entry.endMs);
    e.SetType(static_cast<PVR_EDL_TYPE>(entry.type));
    edl.emplace_back(std::move(e));
  }
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

bool PVRDispatcharr::OpenRecordedStream(const kodi::addon::PVRRecording& recording, int64_t& streamId)
try
{
  streamId = 0;
  int id = std::atoi(recording.GetRecordingId().c_str());
  std::string error;
  ApiKeyPersistScope persistKey(*this);

  // Real, confirmed bug found via a project-wide review (a 44th-pass
  // audit), confirmed against Dispatcharr's own real current upstream
  // source, not itself independently reproduced: an empty API key never
  // self-heals via any of the 401-triggered regenerate-and-retry paths
  // elsewhere in DispatcharrClient.cpp (OpenRecordingStream()/
  // ReadRecordingStreamImpl()/FetchRawInProgressPlaylist()), because
  // Dispatcharr's own RecordingViewSet `file`/`hls` actions use
  // `AllowAny` at the DRF permission-class level specifically so an
  // unauthenticated request reaches its own gate at all
  // (`_playable_recording()` in 0.34.1, `_user_can_play_recording()` before) --
  // which then returns **403** for a request with no credentials, not
  // 401 (401 is only what a *bad*, non-empty key gets from
  // ApiKeyAuthentication's own AuthenticationFailed). The key can end up
  // permanently empty on a fresh install if the constructor's own
  // initial Login() attempt (see its own comment) happened to fail --
  // e.g. Dispatcharr not yet reachable at Kodi startup, the same
  // scenario the 43rd-pass channels/EPG fix addressed -- since nothing
  // else in this addon ever revisits "no key yet" afterward. Without
  // this, every recording (completed and in-progress alike) failed to
  // open for the entire lifetime of that addon instance.
  //
  // !m_apiKeyOwnershipVerified (added 2026-09-27, a 46th-pass audit,
  // fixing a real, confirmed gap in the 45th-pass account-mismatch fix,
  // found via a project-wide review, not itself independently
  // reproduced): the constructor's own api_key_host/api_key_username
  // comparison (moved to run unconditionally as of a 47th-pass fix --
  // see its own comment in the constructor) only actually resolves a
  // detected mismatch if ObtainApiKey() itself also succeeds -- if the
  // initial login fails (this same startup-timing class of gap again) or
  // that recovery attempt itself fails, m_apiKeyOwnershipVerified
  // stays false and a stale, wrong-account key never gets re-checked for
  // the rest of the session otherwise, since KeyBefore().empty() alone
  // can't detect a *non-empty*, merely wrong-account key. Retried here
  // on every OpenRecordedStream() call until it actually succeeds, the
  // same self-correcting convention as the plain-empty-key case just
  // above.
  if (persistKey.KeyBefore().empty() || !m_apiKeyOwnershipVerified)
  {
    std::string genKey, genError;
    if (m_client.ObtainApiKey(genKey, genError))
    {
      // Key first, then the stamps, as in the constructor: stamps written before a new key would vouch for the old
      // account's key at the next start if Kodi exited during this open (the glue harness's owner_stamps newkey).
      persistKey.PersistNow();
      // An unchanged key never reaches PersistApiKeyIfChanged()'s stamp writes.
      WriteApiKeyOwnerStampsIfChanged();
      m_apiKeyOwnershipVerified = true;
    }
    else
      kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to obtain an API key before opening recording: %s",
                genError.c_str());
  }

  // Check current in-progress status directly, right before choosing the read path: both paths handle a recording
  // that finishes mid-session, but OpenRecordingStream() isn't the right one to start with if it is in progress now.
  // This is the only lookup on the way to playback (GetRecordingStreamProperties() makes none, see its comment).
  Recording rec; // stays default-constructed (isInProgress/hlsDirStillPresent both false) if not found
  FindRecordingById(id, rec);

  // The decision itself lives in dispatcharr::ShouldUseGrowingBufferPlayback()
  // (RecordingVisibility.h) so it's unit-testable standalone -- see that function's
  // own comment, including the real reported bug this guards against.
  bool useGrowingBuffer = dispatcharr::ShouldUseGrowingBufferPlayback(rec);

  kodi::Log(ADDON_LOG_DEBUG,
            "pvr.dispatcharr-unofficial: OpenRecordedStream: rawId=%s parsedId=%d inProgress=%d "
            "hlsDirStillPresent=%d",
            recording.GetRecordingId().c_str(), id, rec.isInProgress ? 1 : 0, rec.hlsDirStillPresent ? 1 : 0);
  // A file that cannot be opened is explained in a notification only when the viewer pressed Play on this recording,
  // not when Kodi's thumbnail loader probes it (dispatcharr::IsViewerRequestedOpen()). A properties call is used once.
  bool viewerAsked = false;
  {
    std::lock_guard<std::mutex> lock(m_viewerOpenMutex);
    constexpr std::chrono::minutes kViewerOpenWindow{3};
    viewerAsked = dispatcharr::IsViewerRequestedOpen(m_lastStreamPropertiesRecordingId, m_lastStreamPropertiesAt, id,
                                                     std::chrono::steady_clock::now(), kViewerOpenWindow);
    if (viewerAsked)
      m_lastStreamPropertiesRecordingId = 0;
  }
  kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: OpenRecordedStream: recording %d viewerAsked=%d", id,
            viewerAsked ? 1 : 0);
  bool finishedPlaylistGone = false;
  bool opened = useGrowingBuffer ? m_client.OpenInProgressRecordingStream(id, streamId, error, &finishedPlaylistGone)
                                 : m_client.OpenRecordingStream(id, streamId, error, viewerAsked);
  // A leftover `_hls_dir` sent a finished recording down the HLS path (see
  // InProgressColdStartStep::kFinishedPlaylistGone); whatever is left of it is the finished file.
  if (!opened && finishedPlaylistGone)
  {
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: OpenRecordedStream: recording %d is finished and its HLS playlist is "
              "gone (%s) -- opening the finished file instead",
              id, error.c_str());
    error.clear();
    useGrowingBuffer = false;
    opened = m_client.OpenRecordingStream(id, streamId, error, viewerAsked);
  }
  kodi::Log(ADDON_LOG_DEBUG,
            "pvr.dispatcharr-unofficial: OpenRecordedStream: opened=%d inProgress=%d streamId=%lld openStreams=%zu",
            opened ? 1 : 0, useGrowingBuffer ? 1 : 0, static_cast<long long>(streamId),
            m_client.OpenRecordedStreamCount());
  if (!opened)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to open recording %d: %s", id, error.c_str());
    // Persist here too (added 2026-09-27, a 46th-pass audit, fixing a
    // real, confirmed gap found via a project-wide review, not itself
    // independently reproduced): a key freshly (re)generated just above,
    // before this open attempt, is already live server-side and in
    // m_client's own in-memory config regardless of whether the open
    // itself then succeeds -- if the open fails for an unrelated reason
    // (the recording genuinely doesn't exist, a transient network issue)
    // and this returns early without persisting, the next restart would
    // still see the *old*, already-invalidated key on disk and
    // needlessly regenerate yet again. (persistKey, on the way out.)
    return false;
  }
  // OpenRecordingStream()/OpenInProgressRecordingStream() may have silently
  // regenerated the API key (see OpenRecordingStream()'s comment) if
  // another Kodi install using this same Dispatcharr account had
  // invalidated the one persisted here. Save the new one so a restart of
  // this install doesn't immediately invalidate it again -- but update
  // m_lastAppliedConfig.apiKey first (see PersistApiKeyIfChanged()'s own
  // comment): the stream above already opened successfully with the new
  // key live in DispatcharrClient's own m_config.apiKey, so persisting it
  // is purely for durability, not something this already-open stream
  // needs a restart to pick up. Confirmed live as a real bug without
  // this: it tore down the very stream that had just opened. (persistKey, on the way out.)
  return true;
}
catch (...)
{
  LogEscapedException(__func__);
  // Kodi does not call CloseRecordedStream() after a failed open; streamId is non-zero only once the stream was
  // registered (it is cleared first), so this closes exactly the one this call opened.
  if (streamId != 0)
  {
    try
    {
      m_client.CloseRecordedStream(streamId);
    }
    catch (...)
    {
    }
  }
  return false;
}

void PVRDispatcharr::CloseRecordedStream(int64_t streamId)
try
{
  m_client.CloseRecordedStream(streamId);
  kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: CloseRecordedStream: streamId=%lld openStreams=%zu",
            static_cast<long long>(streamId), m_client.OpenRecordedStreamCount());
}
catch (...)
{
  LogEscapedException(__func__);
}

int PVRDispatcharr::ReadRecordedStream(int64_t streamId, unsigned char* buffer, unsigned int size)
try
{
  // Same self-heal persistence as the completed-recording branch below --
  // including updating m_lastAppliedConfig.apiKey first, for the same
  // reason: the key can also be invalidated mid-playback by another
  // install, not just between opens, and this already-open stream
  // doesn't need a restart to keep using the new one. A real, confirmed
  // gap this fixes (found via a project-wide review): this branch used
  // to return early with no key-persist wrapper at all, even though
  // FetchRawInProgressPlaylist()'s own 401 handling and
  // ReadInProgressRecordingStreamImpl()'s own segment-fetch 401 handling
  // both independently regenerate the key from deep inside this same
  // call -- so a regeneration triggered during in-progress playback
  // specifically was silently never saved, unlike the identical
  // scenario during completed-recording playback.
  ApiKeyPersistScope persistKey(*this);
  return m_client.ReadRecordedStream(streamId, buffer, size);
}
catch (...)
{
  LogEscapedException(__func__);
  return -1;
}

int64_t PVRDispatcharr::SeekRecordedStream(int64_t streamId, int64_t position, int whence)
try
{
  // Same self-heal persistence gap as ReadRecordedStream()/
  // LengthRecordedStream() above (see their own comment) --
  // SeekInProgressRecordingStreamImpl()'s own SEEK_END branch calls
  // RefreshInProgressRecordingManifest() directly, which can trigger the
  // same proactive key-regeneration self-heal. Found via a project-wide
  // review, not reproduced live; low severity, same as GetStreamTimes()'s
  // own identical gap -- self-healing, just an extra round trip on this
  // install's next restart if left unpersisted.
  ApiKeyPersistScope persistKey(*this);
  return m_client.SeekRecordedStream(streamId, position, whence);
}
catch (...)
{
  LogEscapedException(__func__);
  return -1;
}

int64_t PVRDispatcharr::LengthRecordedStream(int64_t streamId)
try
{
  // Same self-heal persistence gap as ReadRecordedStream() above --
  // GetInProgressRecordingStreamLengthImpl() also calls
  // RefreshInProgressRecordingManifest() internally, which can trigger
  // the same proactive key-regeneration self-heal.
  ApiKeyPersistScope persistKey(*this);
  return m_client.GetRecordedStreamLength(streamId);
}
catch (...)
{
  LogEscapedException(__func__);
  return -1;
}

PVR_ERROR PVRDispatcharr::IsRecordedStreamRealTime(int64_t streamId, bool& isRealTime)
try
{
  // An in-progress recording is a growing source (the live edge is where it ends), a completed one a fixed file.
  return m_client.IsRecordedStreamRealTime(streamId, isRealTime) ? PVR_ERROR_NO_ERROR : PVR_ERROR_INVALID_PARAMETERS;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::PauseRecordedStream(int64_t streamId, bool /*paused*/)
try
{
  // Nothing to tell the server: a paused viewer's HLS key is kept alive by the poll of GetRecordedStreamTimes(), which
  // Kodi keeps making through a pause (see HlsViewerKeepAlive.h), and reads simply stop arriving. Answering NO_ERROR
  // for a known id is all this needs; the legacy PauseStream() is likewise unimplemented.
  bool unused = false;
  return m_client.IsRecordedStreamRealTime(streamId, unused) ? PVR_ERROR_NO_ERROR : PVR_ERROR_INVALID_PARAMETERS;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetRecordedStreamTimes(int64_t streamId, kodi::addon::PVRStreamTimes& times)
try
{
  // The same self-heal persistence gap as ReadRecordedStream() (see its comment): the duration below can reach
  // RefreshInProgressRecordingManifest()'s proactive key regeneration. Kodi polls this far more often than a read, so
  // it is plausibly the first place a stale key is noticed.
  DispatcharrClient::RecordedStreamTimes recordedTimes;
  DispatcharrClient::RecordedStreamLookup lookup;
  {
    ApiKeyPersistScope persistKey(*this);
    lookup = m_client.GetRecordedStreamTimes(streamId, recordedTimes);
  }
  switch (lookup)
  {
  case DispatcharrClient::RecordedStreamLookup::kUnknownStream:
    return PVR_ERROR_INVALID_PARAMETERS;
  case DispatcharrClient::RecordedStreamLookup::kNoTimes:
    return PVR_ERROR_NOT_IMPLEMENTED;
  case DispatcharrClient::RecordedStreamLookup::kOk:
    break;
  }
  // Start time 0, unlike a live channel's: VideoPlayer saves a resume point only when it is 0 (VideoPlayer.cpp,
  // OnExit() and the item change in HandleMessages()), so the recording's real start left an in-progress recording
  // without one. The seek bar problem a 0 causes (LiveTimeshiftStreamTimes::startTime) is CPVRGUITimesInfo's, which
  // resets itself unless a channel is playing. ptsEnd is in microseconds and grows as the recording does, which is what
  // gives real seeking and live-follow.
  times.SetStartTime(0);
  times.SetPTSStart(0);
  times.SetPTSBegin(0);
  times.SetPTSEnd(recordedTimes.durationMs * 1000);
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

// ---------------------------------------------------------------------
// Timers
// ---------------------------------------------------------------------

PVR_ERROR PVRDispatcharr::GetTimerTypes(std::vector<kodi::addon::PVRTimerType>& types)
try
{
  kodi::addon::PVRTimerType oneTime;
  oneTime.SetId(kTimerTypeOneTime);
  // No PVR_TIMER_TYPE_SUPPORTS_TITLE_EPG_MATCH on either one-time type: only
  // the series type reads GetEPGSearchString() (AddTimer()/UpdateTimer()), so
  // on these two it only made Kodi's "Search guide for" field show up as a
  // dead field. Confirmed against Kodi's own source that nothing else reads
  // the flag for a one-time type: CPVRTimerInfoTag::CreateFromEpg() consults
  // it only on its repeating-rule branch (`bCreateRule`), so the guide's
  // "Record" button, which takes the one-time branch, is unaffected; and
  // CPVRTimerRuleMatcher uses it only to match a repeating rule's own search
  // text against the guide.
  oneTime.SetAttributes(PVR_TIMER_TYPE_IS_MANUAL | PVR_TIMER_TYPE_SUPPORTS_CHANNELS |
                        PVR_TIMER_TYPE_SUPPORTS_START_TIME | PVR_TIMER_TYPE_SUPPORTS_END_TIME);
  oneTime.SetDescription("One-time recording (manual)");
  types.push_back(oneTime);

  // Separate from the manual type above: Kodi's own "Record" button on an
  // EPG guide entry (CGUIDialogPVRGuideInfo::OnClickButtonRecord /
  // PVRContextMenus.cpp's StartRecording) creates a timer via
  // CPVRTimerInfoTag::CreateFromEpg(), which explicitly searches for a
  // timer type WITHOUT PVR_TIMER_TYPE_IS_MANUAL and WITHOUT
  // PVR_TIMER_TYPE_IS_REPEATING (confirmed in Kodi's own source,
  // xbmc/pvr/timers/PVRTimerInfoTag.cpp). The one-time type above has
  // IS_MANUAL set (needed for Kodi's separate "add a manual timer with no
  // EPG event" flow), and the series type below has IS_REPEATING set, so
  // neither one qualifies -- without this type, CreateFromEpg() always
  // returned null and "Record" from the guide could never create a real
  // timer. AddTimer()/DeleteTimer() already branch on kTimerTypeSeries and
  // kTimerTypeRecurring separately, falling through to one-time handling
  // for anything else -- this type isn't either of those, so no other
  // code needed to change for it to work.
  kodi::addon::PVRTimerType oneTimeEpg;
  oneTimeEpg.SetId(kTimerTypeOneTimeEpgBased);
  oneTimeEpg.SetAttributes(PVR_TIMER_TYPE_SUPPORTS_CHANNELS | PVR_TIMER_TYPE_SUPPORTS_START_TIME |
                           PVR_TIMER_TYPE_SUPPORTS_END_TIME);
  oneTimeEpg.SetDescription("One-time recording (from guide)");
  types.push_back(oneTimeEpg);

  kodi::addon::PVRTimerType series;
  series.SetId(kTimerTypeSeries);
  // PVR_TIMER_TYPE_SUPPORTS_ANY_CHANNEL added 2026-09-26 (a 30th-pass
  // audit, fixing a real, confirmed bug found via a project-wide review,
  // confirmed against Kodi's own real current SDK source, not itself
  // independently reproduced): a channel-less series rule is real and
  // reachable in practice (Dispatcharr's own "Record series" Guide
  // button creates one -- see GetTimers()'s own comment), sent to Kodi
  // with SetClientChannelUid(PVR_CHANNEL_INVALID_UID). Without this
  // flag, Kodi's own GUIDialogPVRTimerSettings -- confirmed in its real
  // source -- never initializes m_channel for an *existing* timer whose
  // uid is already PVR_CHANNEL_INVALID_UID unless the type declares this
  // (its "select first regular channel entry" fallback only applies to a
  // brand-new timer, not an edit): m_channel stayed at its own
  // default-constructed ChannelDescriptor(), clientId -1, which
  // CPVRTimerInfoTag::UpdateOnClient() then failed to resolve to any
  // real PVR client at all -- silently failing the whole edit
  // ("Could not update the timer") before this addon's own UpdateTimer()
  // was ever called, for every field, not just the channel. See
  // UpdateTimer()'s own comment for the second bug this exposes once
  // fixed.
  series.SetAttributes(PVR_TIMER_TYPE_IS_REPEATING | PVR_TIMER_TYPE_SUPPORTS_CHANNELS |
                       PVR_TIMER_TYPE_SUPPORTS_ANY_CHANNEL | PVR_TIMER_TYPE_SUPPORTS_TITLE_EPG_MATCH |
                       PVR_TIMER_TYPE_SUPPORTS_RECORD_ONLY_NEW_EPISODES);
  series.SetDescription("Record series (via Dispatcharr series rule)");
  // Maps to Dispatcharr's SeriesRuleRequest.mode ("all" vs "new") --
  // confirmed against the live schema. Kodi shows this as a normal
  // per-timer setting when creating/editing a series rule.
  series.SetPreventDuplicateEpisodes({{0, "Record all episodes"}, {1, "Record only new episodes"}}, 0);
  types.push_back(series);

  // Backed by Dispatcharr's own RecurringRecordingRule model/scheduler
  // (see DispatcharrClient::CreateRecurringRule()) -- a fixed weekly
  // time-of-day pattern, not EPG-title matching, so no
  // SUPPORTS_TITLE_EPG_MATCH here (unlike the series type above).
  // SUPPORTS_ENABLE_DISABLE is now wired up via UpdateTimer() ->
  // DispatcharrClient::UpdateRecurringRule() (a pre-existing gap when
  // this addon didn't implement UpdateTimer() at all -- see
  // docs/RECORDINGS.md's UpdateTimer entry for how that was closed);
  // deleting the timer (DeleteTimer()) remains the way to stop one for
  // good, rather than just disabling it.
  kodi::addon::PVRTimerType recurring;
  recurring.SetId(kTimerTypeRecurring);
  recurring.SetAttributes(PVR_TIMER_TYPE_IS_REPEATING | PVR_TIMER_TYPE_SUPPORTS_CHANNELS |
                          PVR_TIMER_TYPE_SUPPORTS_START_TIME | PVR_TIMER_TYPE_SUPPORTS_END_TIME |
                          PVR_TIMER_TYPE_SUPPORTS_WEEKDAYS | PVR_TIMER_TYPE_SUPPORTS_FIRST_DAY |
                          PVR_TIMER_TYPE_SUPPORTS_ENABLE_DISABLE);
  recurring.SetDescription("Recurring recording (day-of-week)");
  types.push_back(recurring);

  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

void PVRDispatcharr::LogUnencodableTimerIdOnce(std::atomic<bool>& logged, const char* kind, int id)
{
  // Once per run: GetTimers() runs on every refresh, and the id stays out of range until the server's data changes.
  if (logged.exchange(true))
    return;
  kodi::Log(ADDON_LOG_WARNING,
            "pvr.dispatcharr-unofficial: left a %s with id %d out of the Timers list, its id is outside the range "
            "a timer index can carry (1 to 0x1FFFFFFF)",
            kind, id);
}

namespace
{
// UpdateTimer() and DeleteTimer() on a series rule whose ClientIndex two rules share (kAmbiguousSeriesRuleIndex).
void LogAmbiguousSeriesRuleIndex(const char* action)
{
  kodi::Log(ADDON_LOG_WARNING,
            "pvr.dispatcharr-unofficial: not %s a series rule: two rules share its timer index in Kodi, so which one "
            "was meant is unknown",
            action);
  kodi::QueueNotification(QUEUE_WARNING, "",
                          "Two series rules share one timer in Kodi, so this one was left unchanged. Edit or delete "
                          "it in Dispatcharr instead.");
}
} // namespace

PVR_ERROR PVRDispatcharr::GetTimersAmount(int& amount)
try
{
  NoteKodiAskedForBackendProperties();
  EnsureRecordingsLoaded();
  EnsureTimerRulesLoaded();
  std::lock_guard<std::mutex> lock(m_dataMutex);
  // Same class of real, confirmed bug as GetChannels()/GetChannelGroups()
  // (see dispatcharr::HasNeverLoadedSuccessfully()'s own comment,
  // Staleness.h), confirmed independently against Kodi's own real current
  // SDK source rather than assumed to be equivalent: CPVRTimers::UpdateEntries()
  // (PVRTimers.cpp) deletes any existing timer missing from this addon's
  // own just-returned list unless this client is in Kodi's own
  // failedClients -- which, same as the channels case, only ever gets
  // populated from a non-PVR_ERROR_NO_ERROR/PVR_ERROR_NOT_IMPLEMENTED
  // return. Unlike GetRecordings() (deliberately left unfixed -- see its
  // own comment below on why an equivalent fix there wouldn't actually
  // help), there's no second ForClients() call after this one to clear
  // Kodi's own failedClients list back out: CPVRTimers::Update() calls
  // UpdateTimerTypes() first, then GetTimers() last, and each ForClients()
  // call clears failedClients on entry -- so whichever call runs last is
  // the only one that actually reaches UpdateEntries(), and that's this
  // one. If recordings/series rules have never successfully loaded even
  // once, every real pending one-time recording and series rule would
  // otherwise vanish from Kodi's own Timers list instead of merely being
  // unavailable until the next successful refresh.
  //
  // Deliberately checks the series rules only, not the recurring
  // rules (fixed 2026-09-27, a 41st-pass audit,
  // correcting a real, confirmed regression this same guard introduced
  // one pass earlier -- see m_seriesRulesCachedAt's own comment,
  // PVRDispatcharr.h): a Standard Dispatcharr account with default
  // (view-level) DVR access can never successfully fetch recurring
  // rules at all -- confirmed against Dispatcharr's own real current
  // upstream source, a permanent 403, not a transient failure -- so
  // requiring the recurring rules to have ever loaded made this
  // guard itself permanently block that account's entire Timers list.
  if (!m_recordingsEverLoaded || !m_seriesRulesEverLoaded)
    return PVR_ERROR_SERVER_ERROR;
  time_t now = time(nullptr);
  // The same two filters GetTimers() applies, so the counts agree (IsEncodableTimerId(), TimerIdentity.h).
  int scheduled = static_cast<int>(std::count_if(
      m_cachedRecordings.begin(), m_cachedRecordings.end(), [now](const Recording& rec)
      { return dispatcharr::IsListedAsTimer(rec, now) && IsEncodableTimerId(rec.id, kRecurringRuleIndexFlag); }));
  int recurring = static_cast<int>(std::count_if(m_cachedRecurringRules.begin(), m_cachedRecurringRules.end(),
                                                 [](const RecurringRule& rule)
                                                 { return IsEncodableTimerId(rule.id, kRecurringRuleIndexFlag); }));
  amount = scheduled + static_cast<int>(m_cachedTimerRules.size()) + recurring;
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

PVR_ERROR PVRDispatcharr::GetTimers(kodi::addon::PVRTimersResultSet& results)
try
{
  EnsureRecordingsLoaded();
  EnsureTimerRulesLoaded();
  // Copied out under the lock, then processed lock-free below -- this
  // function's own processing (hashing, multi-pass matching) never
  // touches any other shared state, so there's no need to hold
  // m_dataMutex for all of it, only for this snapshot.
  std::vector<Recording> recordings;
  std::vector<TimerRule> rules;
  std::vector<RecurringRule> recurringRules;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    // See GetTimersAmount()'s own comment above.
    if (!m_recordingsEverLoaded || !m_seriesRulesEverLoaded)
      return PVR_ERROR_SERVER_ERROR;
    recordings = m_cachedRecordings;
    rules = m_cachedTimerRules;
    recurringRules = m_cachedRecurringRules;
  }
  // Before any rule below is given its display times, which read the effective offset.
  UpdateServerOffsetCrossCheck(recordings, recurringRules);

  // Series rules have no numeric id at all in Dispatcharr's API (confirmed
  // against a real rule: {mode, title, tvg_id, channel_id, title_mode,
  // description, description_mode} -- nothing else), so rule.id is always
  // 0 and can't be used for a ClientIndex -- every series rule would
  // collide on the same one. Hash the (title, tvgId) pair instead, the
  // same identity DeleteSeriesRule() uses, masked into the lower 30 bits
  // so the series-rule flag bit above it is never disturbed.
  //
  // The matching itself -- which recording belongs to which series rule,
  // and each rule's own earliest upcoming/in-progress match -- lives in
  // dispatcharr::MatchRecordingsToSeriesRules() (SeriesRuleMatching.{h,cpp})
  // so it's unit-testable standalone; see that function's own comment
  // for why a series rule needs this at all (a real "12/31/1969" display
  // bug, not a cosmetic nitpick).
  std::vector<unsigned int> ruleClientIndex(rules.size());
  for (std::size_t i = 0; i < rules.size(); ++i)
    ruleClientIndex[i] = ComputeSeriesRuleClientIndex(rules[i].title, rules[i].tvgId, rules[i].epgSourceId);
  SeriesRuleMatchResult matches = MatchRecordingsToSeriesRules(recordings, rules);

  time_t now = time(nullptr);
  for (std::size_t recIdx = 0; recIdx < recordings.size(); ++recIdx)
  {
    const Recording& rec = recordings[recIdx];
    // Completed recordings are surfaced via GetRecordings(), not as
    // timers -- must match GetTimersAmount()'s own filter, via the same
    // dispatcharr::IsListedAsTimer() (RecordingVisibility.h).
    if (!dispatcharr::IsListedAsTimer(rec, now))
      continue;
    if (!IsEncodableTimerId(rec.id, kRecurringRuleIndexFlag))
    {
      LogUnencodableTimerIdOnce(m_loggedUnencodableRecordingId, "recording", rec.id);
      continue;
    }
    kodi::addon::PVRTimer timer;
    timer.SetClientIndex(static_cast<unsigned int>(rec.id));
    timer.SetTimerType(kTimerTypeOneTime);
    timer.SetTitle(rec.title);
    // Same PVR_CHANNEL_INVALID_UID convention GetRecordings() already
    // applies to this same field -- a real, confirmed inconsistency
    // found via a project-wide review: this raw channelId could pass 0
    // straight through (Dispatcharr's own channel ids are always >= 1,
    // so 0 only ever means "no known channel", the same case
    // GetRecordings() already guards), letting Kodi treat "channel 0" as
    // a real, resolvable UID for the timer instead of "no channel".
    timer.SetClientChannelUid(rec.channelId > 0 ? rec.channelId : PVR_CHANNEL_INVALID_UID);
    timer.SetStartTime(rec.startTime);
    timer.SetEndTime(rec.endTime);
    timer.SetState(rec.isInProgress ? PVR_TIMER_STATE_RECORDING : PVR_TIMER_STATE_SCHEDULED);
    // Links this timer back to the actual EPG tag it was recorded from,
    // so Kodi's guide shows a recording indicator on it and its context
    // menu offers "Stop recording" instead of "Record" -- fix for a
    // real, confirmed bug found via a project-wide review (a 32nd-pass
    // audit, confirmed against Kodi's own real current SDK source, not
    // itself independently reproduced): without SetEPGUid(), Kodi falls
    // back to CPVRTimerInfoTag::GetEpgInfoTag()'s own
    // GetTagBetween(timerStart-2min, timerEnd+2min) window probe
    // (PVRTimerInfoTag.cpp), which requires the EPG tag's own start time
    // to fall at or after timerStart-2min -- but rec.startTime here can
    // already be later than the programme's own real start time,
    // confirmed against Dispatcharr's own real current upstream source:
    // RecordingSerializer.validate() silently clamps a past start_time
    // to now on create/update. Pressing "Record" on a programme more
    // than 2 minutes into its own run therefore left Kodi with no way to
    // link the resulting timer back to its EPG tag at all -- the guide
    // kept offering "Record" instead of showing it as already recording,
    // and a second press created a second, duplicate Recording
    // server-side (Dispatcharr has no overlap guard of its own).
    //
    // ResolveRecordingBroadcastId() finds the right EPG entry anyway --
    // preferring an exact match against the recording's own true,
    // never-padded programme start time when available
    // (Recording::programStartTime), falling back to the same >=80%-of-
    // recording-duration overlap-ratio rule Dispatcharr's own server-side
    // auto-enrichment already uses (apps/channels/tasks.py's
    // _match_epg_program_by_timeslot(), confirmed against its own real
    // current upstream source) otherwise -- see
    // dispatcharr::FindEpgEntryIndexByStartTime()/
    // FindEpgEntryIndexCoveringRecording()'s own comments (EpgProgramMatch.h)
    // for why both exist: the overlap-ratio fallback alone still fails a
    // *padded* recording (a real, confirmed gap found via a project-wide
    // review, a 34th-pass audit, not itself independently reproduced --
    // Dispatcharr's own web UI Guide "Record" button and series-rule-
    // materialized occurrences both apply global pre/post-padding
    // directly to a recording's own start_time/end_time, which can push
    // the overlap ratio below 80% well before the programme is even
    // over, especially combined with the same past-start clamp).
    unsigned int broadcastId = ResolveRecordingBroadcastId(rec);
    if (broadcastId != EPG_TAG_INVALID_UID)
      timer.SetEPGUid(broadcastId);
    // Links this one occurrence back to its parent rule (recurring or
    // series) as a Kodi PVR_TIMER child -- the standard Kodi PVR
    // convention for a repeating timer's individual materialized
    // instances (kodi-dev-kit's PVR_TIMER_NO_PARENT is 0,
    // SetParentClientIndex()'s own default, so this is a plain
    // stand-alone one-time timer when neither matches).
    // A parent rule whose id is left out below (IsEncodableTimerId()) leaves its occurrences without a parent,
    // rather than pointing them at whatever another index decodes to.
    if (rec.recurringRuleId != 0)
    {
      if (IsEncodableTimerId(rec.recurringRuleId, kRecurringRuleIndexFlag))
        timer.SetParentClientIndex(static_cast<unsigned int>(rec.recurringRuleId) | kRecurringRuleIndexFlag);
    }
    else
    {
      int ruleIdx = matches.recordingRuleIndex[recIdx];
      if (ruleIdx >= 0)
        timer.SetParentClientIndex(ruleClientIndex[static_cast<std::size_t>(ruleIdx)]);
    }
    results.Add(timer);
  }

  for (std::size_t i = 0; i < rules.size(); ++i)
  {
    const TimerRule& rule = rules[i];
    kodi::addon::PVRTimer timer;
    timer.SetClientIndex(ruleClientIndex[i]);
    timer.SetTimerType(kTimerTypeSeries);
    timer.SetTitle(rule.title);
    // rule.title IS Dispatcharr's own actual EPG-title match pattern --
    // there's no separate cosmetic-name field server-side, so this is
    // shown as both Kodi's "Name" and "Search guide for" fields, the
    // same convention Kodi's own CPVRTimerInfoTag::CreateFromEpg() uses
    // for a brand-new EPG-created series timer. Fix for a real,
    // confirmed bug found via a project-wide review, not itself
    // independently reproduced -- see
    // dispatcharr::ResolveSeriesRuleMatchTitle()'s own comment
    // (TimerIdentity.h) for the full story: without this, "Search guide
    // for" always displayed empty, and AddTimer()/UpdateTimer() never
    // read it at all.
    timer.SetEPGSearchString(rule.title);
    // Same PVR_CHANNEL_INVALID_UID convention as the one-time-recording
    // branch above -- see its own comment.
    timer.SetClientChannelUid(rule.channelId > 0 ? rule.channelId : PVR_CHANNEL_INVALID_UID);
    timer.SetState(PVR_TIMER_STATE_SCHEDULED);
    timer.SetPreventDuplicateEpisodes(rule.recordNewOnly ? 1 : 0);
    int earliestIdx = matches.ruleEarliestRecordingIndex[i];
    if (earliestIdx >= 0)
    {
      const Recording& earliest = recordings[static_cast<std::size_t>(earliestIdx)];
      timer.SetStartTime(earliest.startTime);
      timer.SetEndTime(earliest.endTime);
    }
    else
    {
      // Fix for a real, confirmed bug found live (see docs/OPEN_ITEMS.md's
      // 2026-09-29 live check): a correctly-linkable rule with genuinely
      // no upcoming/in-progress occurrence right now (a show between
      // seasons, a "new episodes only" rule while only reruns currently
      // air, a show outside the fetched EPG window) otherwise leaves
      // SetStartTime()/SetEndTime() at Kodi's own zero-initialized
      // default, displaying as the Unix epoch in the Timers list --
      // confirmed live, a real test rule with no possible match rendered
      // as exactly "1970-01-01 00:00:00" for both fields.
      //
      // SetStartAnyTime()/SetEndAnyTime()/SetWeekdays(PVR_WEEKDAY_ALLDAYS)
      // render as "Any day at any time" instead -- confirmed against
      // Kodi's own real current source, CPVRTimerInfoTag::UpdateSummary()
      // (PVRTimerInfoTag.cpp): the list-view summary text substitutes
      // these unconditionally, entirely independent of whether the timer
      // TYPE itself declares PVR_TIMER_TYPE_SUPPORTS_START_ANYTIME/
      // END_ANYTIME (that pair only gates a user-facing toggle in Kodi's
      // own *edit* dialog, GUIDialogPVRTimerSettings.cpp, for letting a
      // person manually pick "any time" on a new/edited timer -- a
      // separate concern from this read-only display fix). Deliberately
      // does NOT add either flag to kTimerTypeSeries's own
      // GetTimerTypes() declaration: this addon never offers "any time"
      // as an editable choice, it only ever computes it here for display,
      // and the series type already has no SUPPORTS_START_TIME/END_TIME
      // of its own for the edit dialog to react to either way -- so
      // there's no dialog-behavior/CreateFromEpg() regression risk to
      // this fix's actual scope, unlike this open item's own original,
      // overcautious "fix direction" note assumed.
      timer.SetStartAnyTime(true);
      timer.SetEndAnyTime(true);
      timer.SetWeekdays(PVR_WEEKDAY_ALLDAYS);
    }
    results.Add(timer);
  }

  {
    // What Kodi is shown for each recurring rule, recorded below as the baseline UpdateTimer() diffs an edit
    // against -- see m_reportedRecurringRules.
    std::map<int, ReportedRecurringRule> reported;
    for (const auto& rule : recurringRules)
    {
      if (!IsEncodableTimerId(rule.id, kRecurringRuleIndexFlag))
      {
        LogUnencodableTimerIdOnce(m_loggedUnencodableRecurringRuleId, "recurring rule", rule.id);
        continue;
      }
      kodi::addon::PVRTimer timer;
      // Recurring rules have a real numeric id (unlike series rules
      // above), so it's used directly rather than hashed -- just needs
      // its own namespace bit so it does not collide with a plain
      // one-time recording's own id (kTimerTypeOneTime above) or a
      // hashed series-rule index, which holds for an id below that bit
      // (IsEncodableTimerId(), checked above).
      timer.SetClientIndex(static_cast<unsigned int>(rule.id) | kRecurringRuleIndexFlag);
      timer.SetTimerType(kTimerTypeRecurring);
      // Kodi is shown the name without the ownership tag (ManagedRecurringRule.h).
      const std::string ruleDisplayName = StripManagedRuleMarker(rule.name);
      timer.SetTitle(ruleDisplayName.empty() ? ("Recurring recording " + std::to_string(rule.id)) : ruleDisplayName);
      // Same PVR_CHANNEL_INVALID_UID convention as the one-time-recording
      // branch above -- see its own comment.
      timer.SetClientChannelUid(rule.channelId > 0 ? rule.channelId : PVR_CHANNEL_INVALID_UID);
      // The computation itself lives in
      // dispatcharr::ComputeRecurringRuleDisplayTimes() (RecurringRuleUtil.h,
      // the inverse of ComputeRecurringRuleFields() below) so it's
      // unit-testable standalone -- see that function's own comment,
      // including the open question on overnight rules tracked in
      // docs/OPEN_ITEMS.md, and firstDayOut's own comment for the real
      // bug fixed by shifting it here rather than passing rule.startDate
      // straight through to SetFirstDay() unshifted.
      //
      // Passes a resolver callback, not a single pre-resolved offset --
      // see that function's own comment for the real, live-confirmed DST
      // bug this fixes (a single offset resolved at rule.startDate's own
      // UTC midnight was wrong by the DST delta whenever startDate and
      // the rule's own real start instant landed on opposite sides of a
      // transition). AddTimer()/UpdateTimer()'s own create/edit path
      // (ComputeRecurringRuleFields() below) doesn't need this same
      // iteration -- it already resolves at timer.GetStartTime(), an
      // exact absolute instant handed in directly, not a startDate+
      // time-of-day combination that needs resolving before it's even
      // known which side of a transition it lands on.
      time_t startTime, endTime, firstDay;
      int dayShift = 0;
      ComputeRecurringRuleDisplayTimes(
          rule.startDate, rule.startTimeOfDaySeconds, rule.endTimeOfDaySeconds,
          [this](time_t at) { return EffectiveRecurringRuleUtcOffsetMinutes(at); }, dispatcharr::LocalUtcOffsetMinutes,
          startTime, endTime, firstDay, dayShift);
      timer.SetFirstDay(firstDay);
      timer.SetStartTime(startTime);
      timer.SetEndTime(endTime);
      ReportedRecurringRule report;
      report.fields = EditableFieldsOf(rule);
      report.start = startTime;
      report.end = endTime;
      // Comes back with an edit from Kodi's timer dialog and names the report it was opened from.
      timer.SetSeriesLink(ComputeReportedRecurringRuleToken(report));
      reported[rule.id] = std::move(report);
      // Dispatcharr's days_of_week is in its own zone's calendar and Kodi
      // reads the weekday bitmask in its own (Kodi's offset for an instant
      // is libc's localtime() of it, dispatcharr::LocalUtcOffsetMinutes())
      // -- see dispatcharr::ComputeRecurringRuleDayShift()
      // (RecurringRuleUtil.h) for why, and for the real, live-confirmed
      // display mismatch this fixes (a rule read from a Dispatcharr in a
      // different zone than Kodi's listed the wrong weekdays, or none that
      // matched its real occurrences). Always zero when the two zones agree,
      // at every time of year. The base bitmask conversion itself lives in
      // dispatcharr::ComputeRecurringRuleWeekdaysBitmask()
      // (RecurringRuleWeekdays.h) so it's unit-testable standalone -- see
      // that function's own comment and RecurringRule's own comment for
      // why Dispatcharr's days_of_week needs no reordering to become a
      // Kodi PVR_WEEKDAY bitmask.
      timer.SetWeekdays(
          dispatcharr::RotateWeekdaysBitmask(ComputeRecurringRuleWeekdaysBitmask(rule.daysOfWeek), -dayShift));
      if (m_debugLogging && dayShift != 0)
      {
        kodi::Log(ADDON_LOG_DEBUG,
                  "pvr.dispatcharr-unofficial: recurring rule %d: Kodi is at UTC%+d min, Dispatcharr at UTC%+d min -- "
                  "weekdays shown %+d day(s) from Dispatcharr's",
                  rule.id, dispatcharr::LocalUtcOffsetMinutes(startTime),
                  EffectiveRecurringRuleUtcOffsetMinutes(startTime), -dayShift);
      }
      // dispatcharr::HasRecurringRuleEndDatePassed() (RecurringRuleRenewal.h)
      // -- a rule past its end_date that ShouldRenewRecurringRule() does not
      // push forward (one that is not this addon's own `[Kodi]` rule, or an
      // owned one still waiting for its next renewal cycle) would otherwise
      // display as a perfectly healthy SCHEDULED repeating timer here, with
      // nothing telling the user it's silently recording nothing at all --
      // see that function's own comment. The offset is looked up at
      // rule.startDate rather than rule.endDate: end_date's own
      // inclusive-day/UTC-vs-Dispatcharr-local nuance (that function's own
      // comment) doesn't need a DST-precise lookup; this is already a
      // deliberately conservative check, not a precise one.
      timer.SetState(!rule.enabled ? PVR_TIMER_STATE_DISABLED
                     : dispatcharr::HasRecurringRuleEndDatePassed(
                           rule.enabled, rule.endDate, now, EffectiveRecurringRuleUtcOffsetMinutes(rule.startDate))
                         ? PVR_TIMER_STATE_ERROR
                         : PVR_TIMER_STATE_SCHEDULED);
      results.Add(timer);
    }
    std::lock_guard<std::mutex> lock(m_dataMutex);
    m_reportedRecurringRules.Record(reported);
  }

  SaveRecordingEpgLinksIfDirty();
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

bool PVRDispatcharr::ComputeRecurringRuleFields(const kodi::addon::PVRTimer& timer, std::vector<int>& daysOfWeekOut,
                                                int& startSecondsOut, int& endSecondsOut, time_t& startDateOut,
                                                std::string& error)
{
  // Delegates to the free function in RecurringRuleUtil.{h,cpp} -- pulled
  // out specifically so this pure UTC day/time-of-day math is
  // unit-testable standalone; see tests/test_recurring_rule_util.cpp.
  // This method stays as the public entry point since AddTimer()/
  // UpdateTimer() already call it via this exact name.
  //
  // The *only* place a real timezone enters is the explicit
  // EffectiveRecurringRuleUtcOffsetMinutes() shift below, bridging to
  // Dispatcharr's own (non-UTC-by-default) system timezone -- computed
  // live for a known zone (see recurring_rule_timezone), or falling back
  // to the plain manual recurring_rule_utc_offset_minutes setting
  // otherwise; see that method's own comment and RecurringRule's comment
  // in DispatcharrClient.h for why an arbitrary zone can't be handled
  // automatically.
  //
  // Resolved at timer.GetStartTime(), not "now" -- a real, confirmed
  // regression this fixes, found via a project-wide review (introduced
  // by, and not caught within, this same day's own earlier DST display
  // fix): GetTimers() now computes the displayed startTime/endTime using
  // the offset resolved at the rule's own startDate, but UpdateTimer()
  // (which receives that exact displayed value back from Kodi on ANY
  // edit, including one that doesn't touch the time fields at all, e.g.
  // toggling enabled/disabled) still resolved its own offset at "now" --
  // whenever startDate and "now" fall on opposite sides of a DST
  // transition, the two different offsets applied on each leg of the
  // round trip don't cancel out, silently shifting the rule's actual
  // recording time by the DST delta on every such edit. Using
  // timer.GetStartTime() here instead recovers a matching offset in the
  // ordinary case (its calendar date is always very close to
  // startDate's own), and is also at least as correct as "now" for a
  // genuinely new rule (AddTimer()'s own start time is normally today or
  // the near future anyway).
  //
  // Kodi's own offset is asked about an instant, not read once: Kodi turns
  // each timer time into local time (and back) with libc's localtime() of
  // that very instant (CPVRTimerInfoTag::ConvertUTCToLocalTime()/
  // ConvertLocalTimeToUTC()), so it follows daylight saving per date rather
  // than applying one bias to all of them. It's what turns the weekday
  // bitmask and first day, both read in Kodi's local calendar, into
  // Dispatcharr's own -- see dispatcharr::ComputeRecurringRuleDayShift()
  // (RecurringRuleUtil.h).
  const int dispatcharrOffsetMinutes = EffectiveRecurringRuleUtcOffsetMinutes(timer.GetStartTime());
  const bool ok = dispatcharr::ComputeRecurringRuleFields(
      timer.GetStartTime(), timer.GetEndTime(), timer.GetFirstDay(), timer.GetWeekdays(), dispatcharrOffsetMinutes,
      dispatcharr::LocalUtcOffsetMinutes, time(nullptr), daysOfWeekOut, startSecondsOut, endSecondsOut, startDateOut,
      error);
  if (m_debugLogging)
  {
    const time_t startTime = timer.GetStartTime();
    const int kodiOffsetMinutes = dispatcharr::LocalUtcOffsetMinutes(startTime);
    const int utcSecondsOfDay = SecondsIntoUtcDay(startTime);
    std::string dispatcharrDays;
    for (int day : daysOfWeekOut)
      dispatcharrDays += (dispatcharrDays.empty() ? "" : ",") + std::to_string(day);
    kodi::Log(ADDON_LOG_DEBUG,
              "pvr.dispatcharr-unofficial: recurring rule from Kodi: weekdays 0x%02x at UTC %02d:%02d, Kodi at UTC%+d "
              "min, Dispatcharr at UTC%+d min -> day shift %+d, Dispatcharr days [%s]",
              timer.GetWeekdays() & 0x7Fu, utcSecondsOfDay / 3600, (utcSecondsOfDay / 60) % 60, kodiOffsetMinutes,
              dispatcharrOffsetMinutes,
              dispatcharr::ComputeRecurringRuleDayShift(utcSecondsOfDay, kodiOffsetMinutes, dispatcharrOffsetMinutes),
              dispatcharrDays.c_str());
  }
  return ok;
}

bool PVRDispatcharr::ResolveChannelSeriesRuleTvgId(int channelUid, std::string& tvgIdOut, std::string& error)
{
  // Only the channel lookup itself needs m_dataMutex -- copy out the
  // two plain fields ResolveSeriesRuleTvgId() needs and release the
  // lock before it (a real HTTP GET) and the caller's CreateSeriesRule()
  // (a POST) run. A real, confirmed bug otherwise (found via code
  // reading, not reproduced live): holding m_dataMutex across up to
  // two full HTTP round trips (each up to `timeout` seconds, longer
  // still with a Login() retry) blocked every other caller of that
  // same mutex -- GetChannels()/GetEPGForChannel()/GetRecordings()/
  // GetTimers() and the background refresh thread's own commits --
  // for the whole duration, a real Kodi-UI-visible stall over what's
  // meant to be a normal, responsive PVR API call.
  bool channelFound = false;
  int epgDataId = 0;
  std::string channelTvgId;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    const Channel* ch = FindChannelByUid(channelUid);
    channelFound = ch != nullptr;
    if (ch)
    {
      epgDataId = ch->epgDataId;
      channelTvgId = ch->tvgId;
    }
  }
  tvgIdOut.clear();
  return !channelFound || m_client.ResolveSeriesRuleTvgId(epgDataId, channelTvgId, tvgIdOut, error);
}

bool PVRDispatcharr::AddSeriesTimer(const kodi::addon::PVRTimer& timer, std::string& error)
{
  std::string tvgId;
  if (!ResolveChannelSeriesRuleTvgId(static_cast<int>(timer.GetClientChannelUid()), tvgId, error))
    return false;
  // dispatcharr::ResolveSeriesRuleMatchTitle() (TimerIdentity.h) is the
  // actual EPG-title match pattern Kodi's own "Search guide for" field
  // represents -- not GetTitle() ("Name", a separate, cosmetic label)
  // -- see that function's own comment for the real bug this fixes.
  // description/descriptionMode/untaggedIsNew/epgSourceId are left at their "nothing to echo" sentinel
  // here -- a brand-new rule has nothing cached yet to preserve, and none of them have any Kodi-side UI of
  // their own (see dispatcharr::BuildSeriesRuleRequestBody()'s own comment, TimerRequestBuilder.h). The
  // title mode is the one exception: it comes from the global series_rule_title_mode setting, and is ""
  // (key omitted, the server's own "exact") unless the user chose otherwise. Only a NEW rule reads it;
  // UpdateSeriesTimer() echoes the rule's own cached mode, so changing the setting never rewrites an existing rule.
  bool evaluationPending = false;
  const bool ok = m_client.CreateSeriesRule(
      static_cast<int>(timer.GetClientChannelUid()), tvgId,
      dispatcharr::ResolveSeriesRuleMatchTitle(timer.GetEPGSearchString(), timer.GetTitle()),
      timer.GetPreventDuplicateEpisodes() != 0, dispatcharr::SeriesRuleTitleModeForSetting(m_seriesRuleTitleMode),
      /*description=*/"", /*descriptionMode=*/"", /*untaggedIsNew=*/false, /*epgSourceId=*/0, error,
      &evaluationPending);
  if (evaluationPending)
    EvaluateSeriesRulesLater(tvgId);
  return ok;
}

bool PVRDispatcharr::AddRecurringTimer(const kodi::addon::PVRTimer& timer, std::string& error)
{
  std::vector<int> daysOfWeek;
  int startSeconds = 0, endSeconds = 0;
  time_t startDate = 0;
  if (!ComputeRecurringRuleFields(timer, daysOfWeek, startSeconds, endSeconds, startDate, error))
    return false;
  // Create only -- see TruncateRuleTimesToWholeMinutes()'s own comment
  // for why an edit must keep whatever seconds Kodi echoes back.
  dispatcharr::TruncateRuleTimesToWholeMinutes(startSeconds, endSeconds);
  time_t endDate = startDate + static_cast<time_t>(kRecurringRuleWindowDays) * 86400;
  // Fix for a real, confirmed bug found via a project-wide review,
  // not itself independently reproduced: see
  // CreateRecurringRule()'s own comment on `enabled` -- this used to
  // be hardcoded true regardless of Kodi's own timer-settings
  // dialog Enabled toggle, silently ignoring a user creating a new
  // recurring timer already unchecked.
  bool enabled = timer.GetState() != PVR_TIMER_STATE_DISABLED;
  // A rule created from Kodi is the addon's own: it carries the ownership tag, which
  // is what lets the addon renew (and revive) it and nothing else -- see
  // ManagedRecurringRule.h.
  if (!m_client.CreateRecurringRule(static_cast<int>(timer.GetClientChannelUid()),
                                    AddManagedRuleMarkerBounded(timer.GetTitle()), daysOfWeek, startSeconds, endSeconds,
                                    startDate, endDate, enabled, error))
    return false;
  WarnIfRecurringRuleOffsetUnset();
  return true;
}

bool PVRDispatcharr::AddOneTimeTimer(const kodi::addon::PVRTimer& timer, std::string& error)
{
  // isEpgBased (added 2026-09-29, fixing a real, confirmed,
  // live-verified bug -- see dispatcharr::BuildOneTimeRecordingCreateBody()'s
  // own comment, TimerRequestBuilder.h) is what actually lets
  // Dispatcharr's own configured pre/post padding apply to a recording
  // created by pressing "Record" in Kodi's own EPG guide -- a manual,
  // non-EPG timer (GetEPGUid() == PVR_TIMER_NO_EPG_UID) has no real
  // programme window to associate with that mechanism in the first
  // place, so it's deliberately excluded.
  const bool isEpgBased = timer.GetEPGUid() != PVR_TIMER_NO_EPG_UID;
  int createdRecordingId = 0;
  const bool ok =
      m_client.CreateOneTimeRecording(static_cast<int>(timer.GetClientChannelUid()), timer.GetStartTime(),
                                      timer.GetEndTime(), timer.GetTitle(), isEpgBased, error, &createdRecordingId);
  // A name the user typed for a manual timer would otherwise live only in the three-minute pending-title cache and
  // then give way to the channel's name (see ShouldPersistTypedTimerTitle()). A failure here costs only that: the
  // timer exists and shows the cached title for now.
  if (ok && createdRecordingId > 0)
  {
    std::string channelName;
    {
      std::lock_guard<std::mutex> lock(m_dataMutex);
      const Channel* ch = FindChannelByUid(static_cast<int>(timer.GetClientChannelUid()));
      if (ch)
        channelName = ch->name;
    }
    std::string renameError;
    if (dispatcharr::ShouldPersistTypedTimerTitle(isEpgBased, timer.GetTitle(), channelName) &&
        !m_client.RenameRecording(createdRecordingId, timer.GetTitle(), renameError))
      kodi::Log(ADDON_LOG_WARNING, "pvr.dispatcharr-unofficial: created timer %d but could not store its name: %s",
                createdRecordingId, renameError.c_str());
  }
  return ok;
}

PVR_ERROR PVRDispatcharr::AddTimer(const kodi::addon::PVRTimer& timer)
try
{
  std::string error;
  // One method per timer kind, each answering whether it succeeded; the common tail below handles both.
  bool ok = false;
  if (timer.GetTimerType() == kTimerTypeSeries)
    ok = AddSeriesTimer(timer, error);
  else if (timer.GetTimerType() == kTimerTypeRecurring)
    ok = AddRecurringTimer(timer, error);
  else
    ok = AddOneTimeTimer(timer, error);

  if (!ok)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to create timer: %s", error.c_str());
    return PVR_ERROR_SERVER_ERROR;
  }
  // The recordings too: a one-time recording for a start time at or near "now" (or an already
  // in-progress EPG event, e.g. Kodi's "Record" button on a live guide
  // entry) may already be actively recording by the time this returns.
  // Without this, Kodi has no reason to re-poll GetRecordings() until its
  // own next periodic refresh -- confirmed: a freshly-created recording
  // did not appear under Recordings for several minutes without it, and a
  // full Kodi restart was what actually surfaced it. Harmless no-op for a
  // genuinely future recording or a series rule.
  InvalidateAndTriggerTimerAndRecordingUpdate();
  // Dispatcharr fills in the recording's real title (custom_properties.
  // program.title, see GetRecordings()) asynchronously, a moment after it
  // actually starts -- confirmed: right at creation, custom_properties is
  // still `{}`. The immediate InvalidateAndTriggerTimerAndRecordingUpdate() above
  // fires before that happens, so Kodi's first (and, confirmed, often
  // *only* -- nothing else prompts it to ask again) fetch gets our
  // "Recording <id>" fallback and keeps showing it indefinitely, even
  // after the recording finishes. A second, delayed trigger (also
  // invalidating the cache, not just re-triggering against a still-fresh
  // one) gives Dispatcharr time to enrich it first. AddTimer() shouldn't
  // block Kodi's calling thread for this, so it's not run inline -- tracked
  // via TrackDetachedThread() rather than .detach()'d outright so the
  // destructor can still join it -- see m_detachedThreads's own comment.
  // Recurring rules are excluded from this delayed, title-enrichment-
  // specific retrigger, but not for the reason originally stated here
  // (corrected 2026-09-27, a 52nd-pass audit, fixing a real, confirmed
  // factual error found via a project-wide review, confirmed against
  // Dispatcharr's own real current upstream source, not itself
  // independently reproduced): `RecurringRecordingRuleViewSet.perform_create()`
  // (apps/channels/api_views.py) calls `sync_recurring_rule_impl(rule.id,
  // drop_existing=True)` synchronously, inside the same POST that creates
  // the rule -- not deferred to an hourly scheduler task at all -- and
  // that function creates every real `Recording` row for the rule's own
  // scheduling window (`horizon_days`, or up to `end_date` when set)
  // immediately, each already carrying its own real title in
  // `custom_properties.program.title` (corrected 2026-09-27, a 53rd-pass
  // audit, fixing this comment's own imprecise original field-name
  // citation, confirmed against Dispatcharr's own real current upstream
  // source: `RecordingParser.cpp`'s own `r.title` read comes from this
  // exact field, populated from `rule.name or rule.channel.name` --
  // `custom_properties.rule.name` alone, a *different* field this addon
  // never actually reads for the title, is simply `rule.name or ""`,
  // empty for an unnamed rule), not an empty `{}` needing async
  // enrichment the way a plain one-time recording does.
  // The immediate InvalidateAndTriggerTimerAndRecordingUpdate() above already
  // covers surfacing those without delay; there's simply nothing here for
  // a second, delayed retrigger to catch up on.
  if (timer.GetTimerType() != kTimerTypeSeries && timer.GetTimerType() != kTimerTypeRecurring)
  {
    // The timers too (added 2026-09-27, a 42nd-pass audit -- see
    // DeleteRecording()'s own comment for the full account), so the
    // timer's own placeholder "Recording <id>" title doesn't linger in
    // Kodi's Timers list once Dispatcharr's async enrichment has landed.
    InvalidateAndTriggerTimerAndRecordingUpdateLater(std::chrono::seconds(5));
  }
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

bool PVRDispatcharr::UpdateSeriesTimer(const kodi::addon::PVRTimer& timer, std::string& error)
{
  EnsureTimerRulesLoaded(/*ignoreFailureGate=*/true);
  // Prefer the rule's own originally-stored tvgId (looked up in the
  // cache by this exact ClientIndex, via
  // dispatcharr::FindSeriesRuleIndexByClientIndex() -- TimerIdentity.h)
  // over re-deriving it from the channel's own *current* state, but
  // only when the channel hasn't actually changed from what this rule
  // was created against (still re-derives for a genuine channel
  // change, which needs a fresh tvgId for the new channel anyway --
  // see the upsert-semantics comment below). A real, confirmed bug
  // this fixes: re-deriving on every edit meant a channel's EPG
  // mapping drifting after the rule was created (or a rule predating
  // ResolveSeriesRuleTvgId() itself, see docs/RECORDINGS.md) silently
  // upserted a *separate* rule under the new, drifted identity
  // instead of editing the existing one -- the same "identity
  // changed" behavior documented below, just triggered by drift the
  // user never asked for.
  //
  // Only the cache scan below needs m_dataMutex -- copy out plain fields
  // and release the lock before any network call (ResolveSeriesRuleTvgId()'s
  // GET, CreateSeriesRule()'s POST) runs. See ResolveChannelSeriesRuleTvgId()'s
  // own comment for the real, Kodi-UI-visible stall this avoids: this same
  // mutex also guards GetChannels()/GetEPGForChannel()/GetRecordings()/
  // GetTimers() and the background refresh thread's own commits.
  std::string tvgId;
  // Echoed straight back to CreateSeriesRule() below when this rule is
  // found in the cache, unchanged -- see
  // dispatcharr::BuildSeriesRuleRequestBody()'s own comment
  // (TimerRequestBuilder.h) for the real, live-confirmed bug this
  // fixes: none of these five have any Kodi-side UI of their own, so
  // the only correct value to send on an edit is whatever this rule's
  // own last-known cached value was, never a sentinel that would
  // silently reset it server-side.
  std::string titleMode, description, descriptionMode;
  bool untaggedIsNew = false;
  int epgSourceId = 0;
  bool foundInCache = false;
  // The rule as it was before this edit, found by ClientIndex whether or not the
  // channel changed (unlike foundInCache above, which is also false for a channel
  // change) -- what a replaced rule is deleted by, see below.
  bool foundOldRule = false;
  std::string oldTitle, oldTvgId;
  int oldEpgSourceId = 0;
  bool ambiguous = false;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    int ruleIdx = dispatcharr::FindSeriesRuleIndexByClientIndex(m_cachedTimerRules, timer.GetClientIndex());
    ambiguous = ruleIdx == dispatcharr::kAmbiguousSeriesRuleIndex;
    if (ruleIdx >= 0)
    {
      const TimerRule& old = m_cachedTimerRules[static_cast<std::size_t>(ruleIdx)];
      foundOldRule = true;
      oldTitle = old.title;
      oldTvgId = old.tvgId;
      oldEpgSourceId = old.epgSourceId;
      // Echoed whatever the channel does: none of these five has any Kodi-side UI, so a
      // channel edit must not reset them either. Only tvg_id depends on the channel and is
      // re-derived below when it changed. Before this, a channel change (or "any channel" to a
      // specific one) took the else branch and sent all five as empty, resetting a `contains`
      // rule to `exact` and leaving an EPG-source-pinned rule's replacement as a separate,
      // unpinned rule (found by the 2026-10-04 sixth hardening sweep).
      titleMode = old.titleMode;
      description = old.description;
      descriptionMode = old.descriptionMode;
      untaggedIsNew = old.untaggedIsNew;
      epgSourceId = old.epgSourceId;
    }
    // dispatcharr::IsSameSeriesRuleChannel() (TimerIdentity.h) rather
    // than a plain == -- see that function's own comment for the real
    // bug a plain comparison has for a channel-less rule (cached
    // channelId 0, PVR_TIMER_TYPE_SUPPORTS_ANY_CHANNEL's own
    // clientChannelUid -1 -- neither is the other, but both mean "no
    // channel").
    if (ruleIdx >= 0 &&
        dispatcharr::IsSameSeriesRuleChannel(m_cachedTimerRules[static_cast<std::size_t>(ruleIdx)].channelId,
                                             static_cast<int>(timer.GetClientChannelUid())))
    {
      tvgId = m_cachedTimerRules[static_cast<std::size_t>(ruleIdx)].tvgId;
      foundInCache = true;
    }
  }
  if (!foundInCache && !ambiguous &&
      !ResolveChannelSeriesRuleTvgId(static_cast<int>(timer.GetClientChannelUid()), tvgId, error))
    return false;
  // The pinned source is only meaningful for the tvg_id it was pinned with -- see
  // dispatcharr::ResolveSeriesRuleSourceOnEdit().
  if (foundOldRule)
    epgSourceId = dispatcharr::ResolveSeriesRuleSourceOnEdit(oldTvgId, tvgId, oldEpgSourceId);
  // Upsert semantics, same call AddTimer() uses to create one --
  // confirmed against Dispatcharr's own source that re-POSTing with
  // the same identity (title + tvg_id) edits mode/title_mode/
  // description/etc. of the existing rule in place rather than
  // creating a duplicate; there is no PATCH-by-id route since series
  // rules have no id at all. If the title (or the channel, which
  // changes tvgId) genuinely changed from what this rule was
  // originally created with, this instead creates a *separate* rule
  // under the new identity -- the old one is left behind untouched,
  // not renamed. Not worked around here: Dispatcharr's own identity
  // key is title+tvg_id+epg_source_id by design, and Kodi's own series
  // timer dialog doesn't meaningfully support "rename this rule" as a
  // normal workflow to begin with.
  //
  // dispatcharr::ResolveSeriesRuleMatchTitle() (TimerIdentity.h) is the
  // actual EPG-title match pattern Kodi's own "Search guide for" field
  // represents, not GetTitle() ("Name", a separate, cosmetic label) --
  // see that function's own comment for the real bug this fixes:
  // editing "Search guide for" alone used to be silently dropped, and
  // editing "Name" alone silently changed the match rule instead.
  const std::string newTitle = dispatcharr::ResolveSeriesRuleMatchTitle(timer.GetEPGSearchString(), timer.GetTitle());
  // The refusals and whether the save replaces the old rule: dispatcharr::PlanSeriesRuleEdit() (TimerIdentity.h).
  const dispatcharr::SeriesRuleEditPlan plan = dispatcharr::PlanSeriesRuleEdit(
      ambiguous, foundOldRule, oldTitle, oldTvgId, oldEpgSourceId, newTitle, tvgId, epgSourceId);
  switch (plan.action)
  {
  case dispatcharr::SeriesRuleEditAction::kRefuseAmbiguous:
    // See kAmbiguousSeriesRuleIndex: which of the two rules sharing this ClientIndex Kodi means is unknown, and the
    // channel-derived fallback would upsert a rule with its mode and description reset.
    LogAmbiguousSeriesRuleIndex("editing");
    error = "two series rules share this timer's index in Kodi";
    return false;
  case dispatcharr::SeriesRuleEditAction::kRefuseRekeyWithoutTitle:
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: not editing a series rule that has no title in a way that changes its "
              "identity: the old rule could not be deleted afterwards without removing other recordings");
    kodi::QueueNotification(QUEUE_WARNING, "",
                            "This series rule has no title (it matches on the description), so its search text or "
                            "channel cannot be changed: the old rule could not be removed without other "
                            "recordings. Its description can be edited in Dispatcharr.");
    error = "a series rule with no title cannot be re-keyed without removing other recordings";
    return false;
  case dispatcharr::SeriesRuleEditAction::kSave:
    break;
  }
  bool evaluationPending = false;
  if (!m_client.CreateSeriesRule(static_cast<int>(timer.GetClientChannelUid()), tvgId, newTitle,
                                 timer.GetPreventDuplicateEpisodes() != 0, titleMode, description, descriptionMode,
                                 untaggedIsNew, epgSourceId, error, &evaluationPending))
    return false;
  if (evaluationPending)
    EvaluateSeriesRulesLater(tvgId);
  // A new search pattern or channel is a new identity, which Dispatcharr stores as
  // a second rule beside the original. Replace rather than duplicate: create
  // first, delete the old one only once that succeeded, so a failed create never
  // costs the user their rule. The delete purges the old rule's future recordings,
  // which is what replacing it means; the new rule's own (a different tvg_id or
  // title, so not matched by that purge) are untouched, and Dispatcharr does not
  // evaluate a rule at create time, so there are none yet to lose.
  if (!plan.replacesOldRule)
    return true;
  bool oldDeleteTakesSibling = false;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    oldDeleteTakesSibling =
        dispatcharr::SeriesRuleDeleteTakesSibling(m_cachedTimerRules, oldTitle, oldTvgId, oldEpgSourceId);
  }
  if (oldDeleteTakesSibling)
  {
    // The delete of the old rule would remove the other rule with the same title and tvg_id as well, and
    // purge its recordings: an unscoped delete takes a pinned rule (found by the 2026-10-04 eighth hardening
    // sweep), a scoped one the unpinned rule (confirmed live 2026-11-12; SeriesRuleDeleteTakesSibling()).
    // Leave the old rule and say so.
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: not deleting the old series rule: another rule has the same title "
              "and tvg_id, and the delete would remove it too");
    kodi::QueueNotification(QUEUE_WARNING, "",
                            "The edited series rule was saved, but the old one was left in place: another rule "
                            "has the same title and channel, and Dispatcharr can only delete the two together.");
  }
  else
  {
    std::string deleteError;
    if (m_client.DeleteSeriesRule(oldTitle, oldTvgId, oldEpgSourceId, deleteError))
    {
      kodi::Log(ADDON_LOG_INFO,
                "pvr.dispatcharr-unofficial: series rule edit changed its identity; replaced the old rule");
    }
    else
    {
      // The edit itself went through (the new rule exists), so this is not a
      // failure of the user's action -- but they now have two rules.
      kodi::Log(ADDON_LOG_ERROR,
                "pvr.dispatcharr-unofficial: created the edited series rule but could not delete the old one: %s",
                deleteError.c_str());
      kodi::QueueNotification(QUEUE_WARNING, "",
                              "The edited series rule was saved, but the old one could not be removed -- delete it "
                              "manually.");
    }
  }
  return true;
}

bool PVRDispatcharr::UpdateRecurringTimer(const kodi::addon::PVRTimer& timer,
                                          const dispatcharr::DecodedTimerIdentity& identity, std::string& error)
{
  int ruleId = identity.id;
  // Needed below to look up this rule's own cached name/end_date -- see
  // ResolveRecurringRuleNameForUpdate()'s and
  // ShouldExtendRecurringRuleEndDateOnUpdate()'s own call sites further
  // down for why.
  EnsureTimerRulesLoaded(/*ignoreFailureGate=*/true);
  // Its name, end date and enabled state are read below; it is also the baseline an edit is diffed against when
  // GetTimers() never reported the rule, see dispatcharr::ComputeRecurringRuleEditPatch().
  std::optional<RecurringRule> cachedRule;
  RecurringRuleFields baselineRule;
  bool haveBaselineRule = false;
  // What GetTimers() showed Kodi as this rule's start and end -- see ResolveRecurringRuleTimesOnEdit().
  std::optional<time_t> reportedStart, reportedEnd;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    for (const auto& cached : m_cachedRecurringRules)
    {
      if (cached.id == ruleId)
      {
        cachedRule = cached;
        break;
      }
    }
    // The baseline is what the dialog was filled from, not the cache -- see
    // m_reportedRecurringRules. Falls back to the cache only for a rule GetTimers()
    // never reported (it cannot be editable then, but be safe).
    if (auto reported = m_reportedRecurringRules.Find(ruleId, timer.GetSeriesLink()))
    {
      baselineRule = reported->fields;
      reportedStart = reported->start;
      reportedEnd = reported->end;
      haveBaselineRule = true;
    }
    else if (cachedRule)
    {
      baselineRule = EditableFieldsOf(*cachedRule);
      haveBaselineRule = true;
    }
  }
  // Re-read from the server rather than trusting the cache for the end date: the
  // open-ended-rule and First Day extension decisions below both turn on it, and
  // the cache can be minutes old. A failed read leaves the cached value in use;
  // a 404 means the rule is gone, which no edit can fix.
  time_t cachedEndDate = cachedRule ? cachedRule->endDate : 0;
  bool cachedWasEnabled = cachedRule ? cachedRule->enabled : false;
  long freshStatus = 0;
  RecurringRule freshRule;
  std::string freshError;
  bool haveFresh = m_client.GetRecurringRuleById(ruleId, freshRule, freshError, &freshStatus);
  const bool ruleGone = !haveFresh && freshStatus == 404;
  if (ruleGone)
  {
    error = "this recurring rule no longer exists on Dispatcharr";
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: UpdateTimer: recurring rule %d is gone: %s", ruleId,
              freshError.c_str());
  }
  if (haveFresh)
  {
    cachedEndDate = freshRule.endDate;
    cachedWasEnabled = freshRule.enabled;
  }
  // The two end-date decisions below need a known end date; the fresh read
  // supplies one just as well as the cache (added 2026-10-03: they used to be
  // skipped on a cache miss even when the fresh read had succeeded, so a First
  // Day moved past the end date 400'd, and a re-enable left a stale end date).
  const bool haveRuleEndDate = cachedRule.has_value() || haveFresh;
  std::vector<int> daysOfWeek;
  int startSeconds = 0, endSeconds = 0;
  time_t startDate = 0;
  if (ruleGone)
    return false;
  if (!ComputeRecurringRuleFields(timer, daysOfWeek, startSeconds, endSeconds, startDate, error))
    return false;
  // This is also how Kodi's "enable/disable" timer action reaches a
  // recurring rule -- GetTimerTypes() declares
  // PVR_TIMER_TYPE_SUPPORTS_ENABLE_DISABLE for this type specifically
  // so that action is offered at all, and Kodi implements it by
  // calling UpdateTimer() with everything else unchanged and just
  // GetState() flipped, not a separate dedicated call.
  bool enabled = timer.GetState() != PVR_TIMER_STATE_DISABLED;
  // Fix for a real, confirmed bug found via a project-wide review,
  // not itself independently reproduced: timer.GetTitle() can itself
  // be the synthesized "Recurring recording <id>" placeholder
  // GetTimers() falls back to when this rule's own `name` is empty
  // -- UpdateRecurringRule()'s single PATCH always sends whatever
  // `name` it's given (no separate "don't touch name" option the way
  // one-time recordings have via RenameRecording()), so an edit that
  // doesn't actually rename anything (e.g. a bare enable/disable
  // toggle) would otherwise send that placeholder straight back as
  // the rule's own new, permanent name. See
  // ResolveRecurringRuleNameForUpdate()'s own comment (TimerIdentity.h)
  // -- the same fix ShouldRenameOnTimerEdit() already applies to a
  // one-time recording's own analogous placeholder, just reached
  // here as the value to send rather than a separate action to skip.
  // Applied unconditionally, not just when cachedRule is set -- a rare
  // cache miss (m_cachedRecurringRules stale/empty) still shouldn't
  // bypass this guard entirely; falling back to an empty cached name
  // in that case is the same "preserve an empty name" outcome the
  // common (empty-name) case already produces, at the cost of
  // clearing a real name that happened to coincidentally equal this
  // exact placeholder text -- the same narrow tradeoff
  // ShouldRenameOnTimerEdit() already accepts for its own analogous
  // placeholder.
  std::string nameToSend = ResolveRecurringRuleNameForUpdate(
      timer.GetTitle(), cachedRule ? StripManagedRuleMarker(cachedRule->name) : "", ruleId);

  // Fix for a real, confirmed bug found via a project-wide review
  // (a 19th-pass audit), not itself independently reproduced: moving
  // this rule's own First Day forward to reach or pass its own
  // currently-cached end_date -- entirely possible via Kodi's own
  // First Day picker, which offers dates up to a year out, against a
  // renewed rule's own end_date sitting at most
  // kRecurringRuleWindowDays out -- fails the PATCH below outright,
  // since an ordinary edit omits end_date and relies on the server falling back to
  // the existing one. See ComputeRecurringRuleEndDateForStartDateChange()'s
  // own comment (RecurringRuleRenewal.h) for why. Extending first,
  // before the PATCH that would otherwise 400, not after (unlike
  // ShouldExtendRecurringRuleEndDateOnUpdate() below, which restores
  // an already-stale end_date once the main edit has already
  // succeeded) -- best-effort: if this fails, UpdateRecurringRule()
  // below is left to fail on its own and report that instead.
  if (haveRuleEndDate)
  {
    time_t requiredEndDate =
        ComputeRecurringRuleEndDateForStartDateChange(startDate, cachedEndDate, kRecurringRuleWindowDays);
    if (requiredEndDate > 0)
    {
      std::string extendError;
      if (m_client.ExtendRecurringRuleEndDate(ruleId, requiredEndDate, extendError))
        cachedEndDate = requiredEndDate;
      else
        kodi::Log(ADDON_LOG_ERROR,
                  "pvr.dispatcharr-unofficial: failed to extend recurring rule %d's end_date ahead of a First "
                  "Day edit: %s",
                  ruleId, extendError.c_str());
    }
  }

  // Only what the user changed: diffed against the cached rule, which is what
  // Kodi's dialog was filled from. A save that changes nothing sends nothing --
  // and so doesn't make the server drop and regenerate every future occurrence.
  // See RecurringRuleEdit.h.
  RecurringRuleFields editedFields;
  editedFields.channelId = static_cast<int>(timer.GetClientChannelUid());
  editedFields.name = nameToSend;
  editedFields.daysOfWeek = daysOfWeek;
  editedFields.startTimeOfDaySeconds = startSeconds;
  editedFields.endTimeOfDaySeconds = endSeconds;
  editedFields.startDate = startDate;
  editedFields.enabled = enabled;
  // The PATCH itself: dispatcharr::BuildRecurringRuleEditPatch() (RecurringRuleEdit.h, tested). Names are compared
  // and sent as Kodi knows them, so the baseline's ownership marker comes off first; times Kodi handed back
  // exactly as shown are not an edit, whatever re-deriving them would give (the skipped spring-forward hour); and a
  // rule with no end date at all cannot be saved without being given one.
  RecurringRuleEditRequest editRequest;
  if (haveBaselineRule)
  {
    RecurringRuleFields b = baselineRule;
    b.name = StripManagedRuleMarker(baselineRule.name);
    editRequest.baseline = b;
  }
  editRequest.edited = editedFields;
  editRequest.timerStart = timer.GetStartTime();
  editRequest.timerEnd = timer.GetEndTime();
  editRequest.reportedStart = reportedStart;
  editRequest.reportedEnd = reportedEnd;
  editRequest.ownedRule = IsManagedRuleName(haveFresh ? freshRule.name : (haveBaselineRule ? baselineRule.name : ""));
  editRequest.hasEndDateField = haveRuleEndDate;
  editRequest.currentEndDate = cachedEndDate;
  editRequest.now = time(nullptr);
  editRequest.windowDays = kRecurringRuleWindowDays;
  const RecurringRuleEditPlan editPlan = BuildRecurringRuleEditPatch(editRequest);
  const RecurringRuleEditPatch& patch = editPlan.patch;
  if (editPlan.gaveOpenEndedRuleAnEndDate)
    kodi::Log(ADDON_LOG_INFO,
              "pvr.dispatcharr-unofficial: recurring rule %d has no end_date; giving it a %d-day rolling window "
              "so it can be edited",
              ruleId, kRecurringRuleWindowDays);
  bool ok = true;
  if (patch.IsEmpty())
  {
    kodi::Log(ADDON_LOG_DEBUG, "pvr.dispatcharr-unofficial: UpdateTimer: recurring rule %d unchanged, nothing to send",
              ruleId);
  }
  else
  {
    ok = m_client.UpdateRecurringRule(ruleId, patch, error);
    // Once an open-ended rule has an end date, the checks below see it.
    if (ok && patch.endDate)
      cachedEndDate = *patch.endDate;
    if (ok && patch.ChangesSchedule())
      WarnIfRecurringRuleOffsetUnset();
  }

  // Fix for a real, confirmed gap found via a project-wide review,
  // not itself independently reproduced: UpdateRecurringRule()'s own
  // PATCH deliberately omits end_date (see its own comment), so a
  // rule left disabled long enough for its existing end_date to
  // fall into the past, then re-enabled from here, would otherwise
  // stay enabled with an end_date already in the past forever --
  // ShouldRenewRecurringRule()'s own periodic renewal loop now
  // correctly refuses to touch an already-expired end_date (a
  // separate, deliberate fix), since it can't tell that case apart
  // from a rule a user created directly with a genuine, intentionally
  // -finite end_date. This explicit edit is exactly the moment a
  // stale end_date can safely be restored -- the user's own action
  // is the signal, not a background guess. Requires a genuine
  // disabled -> enabled transition (`cachedWasEnabled`), not just the
  // post-edit `enabled` value alone -- see
  // ShouldExtendRecurringRuleEndDateOnUpdate()'s own comment for the
  // real, confirmed gap this closes (found via a project-wide review
  // in a later pass than the one that added this call): checking
  // only the post-edit state fired on any edit of an already-enabled
  // rule, not just an explicit re-enable, silently resurrecting a
  // deliberately-finite, already-expired, still-enabled rule the
  // "don't resurrect an expired rule" fix elsewhere in this file
  // exists to leave alone. Best-effort: a failure here doesn't fail
  // the whole edit, since the rule's core fields (days/times/
  // enabled/etc.) already updated successfully above -- just logged,
  // since the periodic renewal loop can't retry this one on its own
  // (that's the entire reason this exists).
  if (ok && haveRuleEndDate &&
      ShouldExtendRecurringRuleEndDateOnUpdate(cachedWasEnabled, enabled, cachedEndDate, time(nullptr),
                                               kRecurringRuleWindowDays))
  {
    time_t newEndDate = time(nullptr) + static_cast<time_t>(kRecurringRuleWindowDays) * 86400;
    std::string extendError;
    if (!m_client.ExtendRecurringRuleEndDate(ruleId, newEndDate, extendError))
    {
      kodi::Log(ADDON_LOG_ERROR,
                "pvr.dispatcharr-unofficial: failed to restore recurring rule %d's end_date on edit: %s", ruleId,
                extendError.c_str());
    }
  }
  return ok;
}

std::optional<PVR_ERROR> PVRDispatcharr::UpdateOneTimeTimer(const kodi::addon::PVRTimer& timer,
                                                            const dispatcharr::DecodedTimerIdentity& identity,
                                                            std::string& error, bool& ok)
{
  int id = identity.id;
  // Fix for a real, confirmed bug: this used to branch on
  // timer.GetState() == PVR_TIMER_STATE_RECORDING -- Kodi's own
  // *cached* copy of this timer, which only changes when this addon's
  // own GetTimers() runs (the recording-refresh thread, every
  // recording_refresh_minutes, up to 5 minutes by default -- Kodi
  // itself never flips a timer to RECORDING on its own). A scheduled
  // recording that had genuinely already started, but within that
  // stale window, still read as SCHEDULED to Kodi -- so an edit fell
  // through to the plain-PATCH branch below instead of the dedicated
  // extend endpoint, and per ExtendRecording()'s own comment, that
  // bare PATCH revoked the running Celery task instead of extending
  // it (on the Dispatcharr of the time; 0.34.1's signal skips the revoke
  // while recording, see that comment): exactly the failure this dedicated-endpoint routing exists to
  // avoid, just reached via stale Kodi state instead of never routing
  // there at all. Fetching the recording's own live isInProgress
  // fresh (rather than trusting timer.GetState()) fixes this the same
  // way the extend branch already had to, one step earlier: it needed
  // rec.endTime anyway (Kodi doesn't send the pre-edit value), so this
  // adds no new network round trip to the common case, and a failed
  // lookup now refuses rather than risking a PATCH against unknown
  // state.
  Recording rec;
  if (!FindRecordingById(id, rec))
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to update timer: recording %d not found", id);
    // Triggered here too (added 2026-09-27, a 51st-pass audit, fixing a
    // real gap the 49th-pass "trigger unconditionally" fix below left
    // open, found via a project-wide review, not itself independently
    // reproduced): this return happens before ever reaching that
    // trigger. FindRecordingById() is a live GET (GetRecordingById()),
    // not a cache lookup -- corrected 2026-09-27, a 52nd-pass audit,
    // fixing a real inaccuracy in this comment's own original wording,
    // found via a project-wide review, confirmed against
    // DispatcharrClient::GetRecordingById()'s own real current source,
    // not itself independently reproduced -- so this can fail for any
    // reason (a transient network error, a 5xx, an auth failure), not
    // only a confirmed-gone 404. Triggering here is harmless for a
    // transient failure too (corrected 2026-09-27, a 53rd-pass audit,
    // fixing a real, confirmed false claim in this comment's own prior
    // wording, found via a project-wide review, confirmed by tracing
    // this function to its own end: this early return -- like the
    // no-op-edit one right after it -- never reaches the shared tail
    // below at all, that comment's own "neither can reach this shared
    // tail" already says so) -- a plain wasted refresh, nothing more --
    // but most usefully closes the case where the recording is
    // genuinely gone server-side (deleted by another install, or
    // Dispatcharr's own
    // cleanup, since the timer was last listed), which otherwise left
    // the stale timer sitting in Kodi's Timers list until some
    // unrelated refresh happened to occur.
    InvalidateAndTriggerTimerAndRecordingUpdate();
    return PVR_ERROR_SERVER_ERROR;
  }
  // Pure classification core in dispatcharr::ClassifyOneTimeTimerEdit()
  // (RecordingVisibility.h) -- an inline, order-sensitive 4-way
  // decision that two separate earlier passes (20 and 21) each added a
  // new case to, each time inserting it at a specific point in what
  // used to be an if/else-if chain here to get the ordering right
  // relative to the others. Extracted (a 22nd-pass audit) so that
  // ordering is locked in by a test instead of resting on each future
  // change getting it right again by inspection.
  switch (dispatcharr::ClassifyOneTimeTimerEdit(rec.isInProgress, rec.isUpcoming, rec.endTime, time(nullptr)))
  {
  case dispatcharr::OneTimeTimerEditAction::Extend:
  {
    // Editing an already-recording timer's end time is Kodi's native
    // "extend this recording" UX (its player OSD's "Record for longer"
    // action opens exactly this same timer-edit dialog) -- routed to
    // the dedicated extend endpoint, NOT UpdateOneTimeRecording()'s
    // generic PATCH: see ExtendRecording()'s own comment for why a bare
    // PATCH here revoked the running Celery task instead of extending it
    // on the Dispatcharr of the time (0.34.1 no longer does), and why the
    // endpoint is kept regardless. Dispatcharr's endpoint takes a relative
    // extra_minutes, not the absolute end time Kodi hands back here, so
    // the current end time has to be fetched fresh first -- Kodi
    // doesn't send the pre-edit value, and this addon's own last-polled
    // copy could be stale.
    //
    // The delta-to-minutes conversion and non-positive-delta rejection
    // itself lives in dispatcharr::ComputeRecordingExtendMinutes()
    // (TimerIdentity.h) so it's unit-testable standalone -- see that
    // function's own comment.
    int extraMinutes = 0;
    bool wantsExtend = dispatcharr::ComputeRecordingExtendMinutes(rec.endTime, timer.GetEndTime(), extraMinutes);
    bool titleChanged = dispatcharr::ShouldRenameOnTimerEdit(timer.GetTitle(), rec.title, id);
    if (!wantsExtend && !titleChanged)
    {
      kodi::Log(ADDON_LOG_ERROR,
                "pvr.dispatcharr-unofficial: failed to update timer: new end time is not later than the current one");
      // Deliberately returns with no trigger (noted 2026-09-27, a
      // 51st-pass audit): unlike the "recording not found" return just
      // above, this is a pure client-side validation rejection -- no
      // PATCH or any other server call was ever attempted, so there's
      // nothing server-side a refresh could possibly pick up here.
      return PVR_ERROR_INVALID_PARAMETERS;
    }
    ok = true;
    if (wantsExtend)
      ok = m_client.ExtendRecording(id, extraMinutes, error);
    // RenameRecording() only ever writes custom_properties.program.title
    // via a dedicated metadata endpoint (see its own comment) -- unrelated
    // to the recording's actual schedule/status, so it's just as safe to
    // call on a still-in-progress recording as it already was in the
    // not-yet-started case below. Fix for two real, confirmed bugs (the
    // same class as an earlier fix's own "editing a one-time timer's
    // title silently did nothing" note, just reached from this case
    // instead): a title-only edit on an in-progress recording used to
    // always fail outright (no genuine end-time change meant wantsExtend
    // was false, treated as an error regardless of whether the title
    // itself changed) -- and even a title+time edit together silently
    // dropped the title, since this case never called RenameRecording()
    // at all before.
    if (ok && titleChanged)
      ok = m_client.RenameRecording(id, timer.GetTitle(), error);
    break;
  }
  case dispatcharr::OneTimeTimerEditAction::RenameOnly:
    // A missed occurrence (still `isUpcoming` to this addon forever,
    // see IsMissedOccurrence()'s own comment) or an already-finished
    // recording (a stale-cache window IsAlreadyFinishedRecording()
    // already documents, RecordingVisibility.h) -- either way,
    // there's nothing left to reschedule: a start/end-time PATCH via
    // UpdateOneTimeRecording() would resend an end_time Dispatcharr's
    // own validation rejects outright (`end_time < now`, confirmed
    // live -- see UpdateOneTimeRecording()'s own comment), which used
    // to fail even a harmless title-only edit, since RenameRecording()
    // was never reached once that PATCH failed first. Only a rename
    // applies; any other field Kodi's dialog might have changed
    // (start/end time) is silently ignored rather than attempting a
    // PATCH that would just be rejected anyway.
    ok = true;
    if (dispatcharr::ShouldRenameOnTimerEdit(timer.GetTitle(), rec.title, id))
      ok = m_client.RenameRecording(id, timer.GetTitle(), error);
    break;
  case dispatcharr::OneTimeTimerEditAction::Reschedule:
    // A recurring rule's own occurrence can't be moved from here -- see
    // IsRecurringOccurrenceReschedule() (RecordingVisibility.h): Dispatcharr
    // recreates the original slot within the hour and reverts the edit on
    // the next rule-level change. Refused before any server call, so nothing
    // to refresh.
    if (dispatcharr::IsRecurringOccurrenceReschedule(rec.recurringRuleId, rec.startTime, rec.endTime,
                                                     timer.GetStartTime(), timer.GetEndTime()))
    {
      kodi::Log(ADDON_LOG_ERROR,
                "pvr.dispatcharr-unofficial: refusing to move recurring-rule occurrence %d: Dispatcharr would "
                "recreate its original slot and revert the change -- edit the recurring rule instead",
                id);
      kodi::QueueNotification(QUEUE_ERROR, "",
                              "This recording belongs to a recurring rule, so its time can't be changed on its "
                              "own -- edit the recurring rule instead.");
      return PVR_ERROR_REJECTED;
    }
    // One-time (manual or EPG-based) recording, not yet started.
    // UpdateOneTimeRecording() itself deliberately doesn't touch title/
    // custom_properties -- see its own comment for why (a real crash risk
    // on a bare partial PATCH, and this mirrors CreateOneTimeRecording()'s
    // own choice not to stomp Dispatcharr's auto-enrichment). A title
    // change is instead sent separately, via the same dedicated
    // update-metadata/ endpoint RenameRecording() (the Extend case
    // above) already uses for a completed/in-progress recording -- and
    // only when the title actually changed, so an edit that only touches
    // start/end time doesn't send a stale title and prematurely mark
    // user_edited, which would block Dispatcharr's own EPG-based
    // auto-enrichment from ever filling the title in. Real reported bug:
    // editing a one-time timer's title from Kodi's own Timers-list edit
    // dialog silently did nothing before this.
    ok = m_client.UpdateOneTimeRecording(
        id, timer.GetStartTime(), timer.GetEndTime(),
        dispatcharr::ChannelToSendOnOneTimeEdit(static_cast<int>(timer.GetClientChannelUid()), rec.channelId), error);
    if (ok && dispatcharr::ShouldRenameOnTimerEdit(timer.GetTitle(), rec.title, id))
      ok = m_client.RenameRecording(id, timer.GetTitle(), error);
    break;
  }
  return std::nullopt;
}

PVR_ERROR PVRDispatcharr::UpdateTimer(const kodi::addon::PVRTimer& timer)
try
{
  // The kind/id decoding itself lives in dispatcharr::DecodeTimerClientIndex()
  // (TimerIdentity.h) so it's unit-testable standalone -- see that
  // function's own comment.
  dispatcharr::DecodedTimerIdentity identity =
      dispatcharr::DecodeTimerClientIndex(timer.GetClientIndex(), kRecurringRuleIndexFlag);
  bool isSeries = identity.kind == dispatcharr::TimerIdentityKind::SeriesRule;
  bool isRecurring = identity.kind == dispatcharr::TimerIdentityKind::RecurringRule;
  std::string error;
  // One method per timer kind, each answering whether it succeeded; a one-time recording's can also answer Kodi
  // early, without the common tail below.
  bool ok = false;
  if (isSeries)
  {
    ok = UpdateSeriesTimer(timer, error);
  }
  else if (isRecurring)
  {
    ok = UpdateRecurringTimer(timer, identity, error);
  }
  else
  {
    if (const std::optional<PVR_ERROR> early = UpdateOneTimeTimer(timer, identity, error, ok))
      return *early;
  }

  // Triggered unconditionally past this point, even on failure below
  // (fixed 2026-09-27, a 49th-pass audit, fixing a real, confirmed bug
  // found via a project-wide review, confirmed against Kodi's own real
  // current SDK source, not itself independently reproduced) -- two
  // early returns above this point (recording-not-found, its own
  // trigger added a pass later; and the no-op-edit rejection, which
  // deliberately has none -- see each one's own comment) are the only
  // exceptions, since neither can reach this shared tail at all: Kodi's
  // own
  // CPVRGUIActionsTimers::ToggleTimerState() (the enable/disable toggle
  // this addon's own GetTimerTypes() PVR_TIMER_TYPE_SUPPORTS_ENABLE_DISABLE
  // flag offers) calls `timer->SetState(...)` on its own shared, cached
  // timer object *before* calling into this addon at all -- and
  // CPVRTimers::UpdateTimer() -> CPVRTimerInfoTag::UpdateOnClient() has no
  // rollback of any kind on a failed return, only an error dialog. A
  // failed enable/disable (a network blip, a non-manager account getting
  // a 403) left Kodi displaying the *opposite* of the rule's real
  // server-side state until some unrelated refresh happened to correct
  // it -- the same class of stale-optimistic-UI-state bug already fixed
  // for a failed RenameRecording()/DeleteRecording() one pass earlier.
  // This also covers a *partial* success reported as an overall failure
  // (e.g. Extend succeeds but the accompanying Rename fails, or the
  // pre-PATCH ExtendRecurringRuleEndDate succeeds but UpdateRecurringRule()
  // itself then fails) -- triggering the refresh regardless of `ok`
  // correctly picks up whatever *did* actually change server-side rather
  // than leaving Kodi's cache silently wrong about that too. Harmless
  // when nothing changed at all: Kodi just re-fetches and sees the same
  // state again.
  InvalidateAndTriggerTimerUpdate();
  // A rescheduled one-time recording (or a recurring rule's own edit,
  // which can add/remove materialized occurrences) changes what
  // GetRecordings() would return too, same reasoning as AddTimer()'s own
  // trigger -- series rules have no recording-list-visible effect from
  // an edit alone (evaluation is a separate, explicit step).
  if (!isSeries)
    InvalidateAndTriggerRecordingUpdate();
  if (!ok)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to update timer: %s", error.c_str());
    return PVR_ERROR_SERVER_ERROR;
  }
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}

bool PVRDispatcharr::DeleteSeriesTimer(const kodi::addon::PVRTimer& timer, std::string& error)
{
  // Series rules have no numeric id in Dispatcharr's API -- they're
  // deleted by title + tvg_id, the same identity AddTimer() used to
  // create them (see CreateSeriesRule() above). Prefer the rule's own
  // originally-stored identity (looked up in the cache by this exact
  // ClientIndex, via dispatcharr::FindSeriesRuleIndexByClientIndex() --
  // TimerIdentity.h) over re-deriving tvgId from the channel's own
  // *current* state: a real, confirmed bug this fixes -- a channel's
  // EPG mapping drifting after the rule was created (or a rule
  // predating ResolveSeriesRuleTvgId() itself, see docs/RECORDINGS.md)
  // meant the re-derived tvgId no longer matched what Dispatcharr
  // actually stored, so the DELETE silently matched nothing and the
  // rule was never removed. If the rule isn't found in the cache at
  // all (e.g. already deleted server-side since GetTimers() last cached
  // it) nothing is deleted: the old channel-derived fallback sent no EPG
  // source and so removed every source's copy of the title and tvg_id.
  EnsureTimerRulesLoaded(/*ignoreFailureGate=*/true);
  // Only the cache scan below needs m_dataMutex -- copy out plain fields
  // and release the lock before DeleteSeriesRule()'s DELETE runs. See
  // ResolveChannelSeriesRuleTvgId()'s own comment for the real,
  // Kodi-UI-visible stall this avoids.
  std::string title, tvgId;
  // See UpdateTimer()'s own identical field for why this is echoed
  // from the cache rather than left at its "unpinned" sentinel: a
  // real, confirmed data-loss bug (docs/OPEN_ITEMS.md) -- Dispatcharr's
  // own delete only restricts by epg_source_id when the request itself
  // supplies one, so omitting it here matched and removed *every* EPG
  // source's own copy of a rule sharing title+tvgId, not just the one
  // pinned copy the user meant to delete.
  int epgSourceId = 0;
  bool foundInCache = false;
  bool siblingTaken = false;
  bool ambiguous = false;
  {
    std::lock_guard<std::mutex> lock(m_dataMutex);
    int ruleIdx = dispatcharr::FindSeriesRuleIndexByClientIndex(m_cachedTimerRules, timer.GetClientIndex());
    ambiguous = ruleIdx == dispatcharr::kAmbiguousSeriesRuleIndex;
    if (ruleIdx >= 0)
    {
      const TimerRule& cached = m_cachedTimerRules[static_cast<std::size_t>(ruleIdx)];
      title = cached.title;
      tvgId = cached.tvgId;
      epgSourceId = cached.epgSourceId;
      foundInCache = true;
      siblingTaken = dispatcharr::SeriesRuleDeleteTakesSibling(m_cachedTimerRules, title, tvgId, epgSourceId);
    }
  }
  // The order of the refusals: dispatcharr::DecideSeriesRuleDelete() (TimerIdentity.h).
  switch (dispatcharr::DecideSeriesRuleDelete(ambiguous, foundInCache, title, siblingTaken))
  {
  case dispatcharr::SeriesRuleDeleteAction::kRefuseAmbiguous:
    LogAmbiguousSeriesRuleIndex("deleting");
    error = "two series rules share this timer's index in Kodi";
    return false;
  case dispatcharr::SeriesRuleDeleteAction::kRefuseNotInCache:
    // Not deleted by guessing: a rule that is not in the freshly loaded cache is either already
    // gone or the load failed, and the old fallback (re-deriving title and tvg_id from Kodi's
    // own copy and sending no EPG source) deleted every source's copy of a rule sharing that
    // title and tvg_id -- the data-loss path the cached branch above closed (found by the
    // 2026-10-04 sixth hardening sweep). Kodi drops a rule the server no longer lists at its
    // next timer refresh.
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: not deleting a series rule that is not in the loaded rule list "
              "(already deleted, or the list could not be loaded)");
    error = "the series rule was not found on the server";
    return false;
  case dispatcharr::SeriesRuleDeleteAction::kRefuseNoTitle:
    // See IsSeriesRuleSafeToDeleteFromKodi(): the server's delete of a rule with no title also removes every
    // upcoming recording on the rule's channel (all of them, for a channel-less rule), whichever rule or timer
    // made them, and this addon cannot narrow that. Dispatcharr's own Remove does the same and more, so the
    // notification does not send the user there; editing the description to match nothing stops the rule.
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: not deleting a series rule that has no title: Dispatcharr's delete "
              "would also remove every upcoming recording on its channel");
    kodi::QueueNotification(QUEUE_WARNING, "",
                            "This series rule has no title (it matches on the description). Dispatcharr deletes "
                            "such a rule with every upcoming recording on its channel, from Kodi or its own "
                            "interface, so it was left in place. To stop it, edit its description in Dispatcharr "
                            "to match nothing.");
    error = "a series rule with no title cannot be deleted without removing other recordings";
    return false;
  case dispatcharr::SeriesRuleDeleteAction::kRefuseTakesSibling:
    // See SeriesRuleDeleteTakesSibling(): Dispatcharr's delete of this rule would also remove the other rule
    // with the same title and tvg_id (a pinned one for this unscoped delete, the unpinned one for this scoped
    // delete) and purge its recordings. Dispatcharr's own interface deletes through the same endpoint with the
    // rule's source, so it removes both as well: the notification says so rather than send the user there to lose
    // the other rule (found by the branch's review, read in its frontend at v0.33.0).
    kodi::Log(ADDON_LOG_WARNING,
              "pvr.dispatcharr-unofficial: not deleting a series rule whose title and tvg_id are shared with "
              "another rule (one pinned to an EPG source, one not): Dispatcharr's delete would remove both");
    kodi::QueueNotification(QUEUE_WARNING, "",
                            "Another series rule has the same title and channel, and Dispatcharr can only delete "
                            "the two together (from Kodi or its own interface). To remove one, delete both in "
                            "Dispatcharr and record the other again.");
    error = "another series rule shares this rule's title and channel; Dispatcharr can only delete them together";
    return false;
  case dispatcharr::SeriesRuleDeleteAction::kDelete:
    break;
  }
  return m_client.DeleteSeriesRule(title, tvgId, epgSourceId, error);
}

bool PVRDispatcharr::DeleteRecurringTimer(const dispatcharr::DecodedTimerIdentity& identity, std::string& error)
{
  // Deleting the rule also purges its future materialized recordings
  // server-side (confirmed against Dispatcharr's source:
  // RecurringRecordingRuleViewSet.perform_destroy calls
  // purge_recurring_rule_impl), so the
  // InvalidateAndTriggerRecordingUpdate() below (fires for anything
  // other than a series rule) correctly reflects those disappearing
  // too, not just the rule itself.
  return m_client.DeleteRecurringRule(identity.id, error);
}

bool PVRDispatcharr::DeleteOneTimeTimer(bool forceDelete, const dispatcharr::DecodedTimerIdentity& identity,
                                        std::string& error)
{
  int id = identity.id;
  // Confirmed against Kodi's own source (xbmc/pvr/timers/PVRTimers.cpp):
  // forceDelete is specifically how Kodi tells the addon "this timer is
  // still actively recording" -- both its dedicated "Stop Recording"
  // action and "Delete" on a timer it already knows is recording pass
  // it as true. That must route to Dispatcharr's dedicated stop
  // endpoint ("stop a recording early while retaining the partial
  // content for playback"), NOT the delete endpoint (removes the file
  // entirely) -- confirmed by testing: routing it to delete wiped out
  // an actively-recording file the user only meant to stop.
  //
  // forceDelete itself comes from Kodi's own *cached* copy of this
  // timer's state (see UpdateTimer()'s own comment on the identical
  // staleness this fixes there) -- only refreshed by this addon's own
  // GetTimers(), up to recording_refresh_minutes stale. A recording
  // that genuinely started within that window still reads as
  // "scheduled" to Kodi, so it can pass forceDelete=false here even
  // though the server-side recording is actually in progress. The
  // decision itself lives in dispatcharr::ShouldStopInsteadOfDelete()
  // (RecordingVisibility.h) so it's unit-testable standalone -- see
  // that function's own comment, including the real data-loss risk
  // this fixes.
  Recording rec;
  long lookupHttpStatus = 0;
  bool lookupOk = FindRecordingById(id, rec, &lookupHttpStatus);
  // A second real, confirmed data-loss risk found via a project-wide
  // review, checked before ShouldStopInsteadOfDelete() below -- see
  // dispatcharr::IsAlreadyFinishedRecording()'s own comment
  // (RecordingVisibility.h): a recording short enough to both start
  // and finish inside one recording_refresh_minutes interval can still
  // show as a SCHEDULED timer to Kodi's own stale cache even though
  // it already completed normally server-side. Neither stopping
  // (nothing left recording) nor deleting (real, wanted content, not
  // an empty timer) is correct there -- Kodi's own next refresh
  // naturally drops the now-stale Timers entry once this addon's own
  // cache catches up.
  //
  // The whole decision, including a lookup that failed, is
  // dispatcharr::DecideDeleteTimerAction() -- see its comment for why an
  // unverifiable recording is refused rather than guessed at.
  switch (
      dispatcharr::DecideDeleteTimerAction(forceDelete, lookupOk, lookupHttpStatus, rec.isInProgress, rec.isUpcoming))
  {
  case dispatcharr::DeleteTimerAction::kAlreadyDone:
    return true;
  case dispatcharr::DeleteTimerAction::kStop:
    return m_client.StopRecording(id, error);
  case dispatcharr::DeleteTimerAction::kDelete:
    return m_client.DeleteRecording(id, error);
  case dispatcharr::DeleteTimerAction::kRefuseUnverified:
    break;
  }
  error = "couldn't check whether this recording is in progress";
  kodi::QueueNotification(QUEUE_WARNING, "",
                          "Couldn't check this recording's state on Dispatcharr, so it was not deleted. Try "
                          "again in a moment.");
  return false;
}

PVR_ERROR PVRDispatcharr::DeleteTimer(const kodi::addon::PVRTimer& timer, bool forceDelete)
try
{
  // See UpdateTimer()'s own comment on DecodeTimerClientIndex(). The
  // recurring-rule flag is only ever set on a recurring rule's own parent
  // timer (see GetTimers()) -- one of its individual materialized child
  // instances keeps a plain, unflagged ClientIndex (just the underlying
  // Recording's own id), so it falls through to the ordinary one-time
  // delete path below like any other Recording.
  dispatcharr::DecodedTimerIdentity identity =
      dispatcharr::DecodeTimerClientIndex(timer.GetClientIndex(), kRecurringRuleIndexFlag);
  bool isSeries = identity.kind == dispatcharr::TimerIdentityKind::SeriesRule;
  bool isRecurring = identity.kind == dispatcharr::TimerIdentityKind::RecurringRule;
  std::string error;
  // One method per timer kind, each answering whether it succeeded; the common tail below handles both.
  bool ok = false;
  if (isSeries)
    ok = DeleteSeriesTimer(timer, error);
  else if (isRecurring)
    ok = DeleteRecurringTimer(identity, error);
  else
    ok = DeleteOneTimeTimer(forceDelete, identity, error);

  // Triggered unconditionally, even on failure below -- see UpdateTimer()'s
  // own comment (added the same, 49th, pass) for the full reasoning: a
  // failed delete/stop can still have partially changed server-side
  // state (or Kodi's own cached copy may already assume the delete/stop
  // succeeded in some UI path), and this refresh corrects either case;
  // it's a harmless no-op when nothing actually changed.
  InvalidateAndTriggerTimerUpdate();
  // Stopping a recording (forceDelete=true, see above) turns it into a
  // normal completed recording immediately, not just a future timer-list
  // change -- make sure Kodi's Recordings view picks that up too, same
  // reasoning as AddTimer()'s trigger.
  if (!isSeries)
    InvalidateAndTriggerRecordingUpdate();
  if (!ok)
  {
    kodi::Log(ADDON_LOG_ERROR, "pvr.dispatcharr-unofficial: failed to delete timer: %s", error.c_str());
    return PVR_ERROR_SERVER_ERROR;
  }
  return PVR_ERROR_NO_ERROR;
}
catch (...)
{
  LogEscapedException(__func__);
  return PVR_ERROR_FAILED;
}
