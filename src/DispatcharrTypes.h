#pragma once

// The plain data DispatcharrClient hands its callers: a channel, a channel group, a recording (with its comskip
// status), a timer rule, a recurring rule and an EDL entry. Kept apart from DispatcharrClient.h, which the pure-logic
// headers used to include only for these, so a change to the client's own declarations no longer rebuilds every test
// that reads one (docs/CLOSED_ITEMS.md, "Structural refactors in the pure-logic modules"). No logic lives here.

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

namespace dispatcharr
{

struct Channel
{
  int id = 0;
  std::string uuid; // used to build the live-stream proxy URL
  std::string name;
  int logoId = -1; // -1 means no logo; pass to GetChannelLogoUrl()
  // Dispatcharr's channel_number is a float server-side, so a subchannel
  // like 5.1 is real -- see ChannelNumber.h for how it splits into Kodi's
  // channel/sub-channel numbers and the exact text (also what the XMLTV
  // guide's <channel id="..."> uses, not tvgId) the guide lookup keys by.
  // 0 for a null channel_number too -- `hasChannelNumber` below tells the two
  // apart.
  double channelNumber = 0.0;
  // False for a null channel_number (which `channelNumber` above reads as 0):
  // the guide export keys such a channel by its id, not a number -- see
  // FormatChannelGuideKey() (ChannelNumber.h). A literal 0 is a number.
  bool hasChannelNumber = true;
  int groupId = -1;
  std::string groupName;
  std::string tvgId;
  // The channel's *effective* epg_data id (its own, or a channel-level
  // override's -- see effective_epg_data_id in the live schema). NOT
  // guaranteed to be the EPGData row tvgId actually came from: a
  // channel-level EPG-data override can repoint this at a different EPG
  // source's row without updating the channel's own tvg_id field,
  // confirmed live (an auto-channel-merge tool did exactly this) -- see
  // ResolveSeriesRuleTvgId()'s own comment. 0 if absent.
  int epgDataId = 0;
  // Catch-up/archive playback, backed by the upstream provider's own
  // archive (Xtream "tv_archive"), not a generic Dispatcharr-side rolling
  // timeshift buffer for every channel -- see docs/API_NOTES.md.
  bool catchupEnabled = false;
  int catchupDays = 0;
  // Dispatcharr 0.32.0's effective_is_radio (override-aware, else is_radio);
  // false on a server that predates the field, so every channel stays TV.
  bool isRadio = false;
};

struct ChannelGroup
{
  int id = 0;
  std::string name;
};

// What Dispatcharr's comskip step left in custom_properties.comskip (`comskip_process_recording`,
// apps/channels/tasks.py), reduced to what decides whether there can be markers to fetch -- see ShouldAskPluginForEdl()
// (EdlDecision.h).
struct ComskipInfo
{
  bool present = false; // the key exists at all; absent before comskip has run, when it is off, or on an older server
  std::string status;   // "completed", "skipped" (comskip is not installed on the server), "error", ...
  bool noCommercials = false; // `skipped: true`: comskip found no commercials, so there is no EDL file worth reading
  bool cutMode = false; // `segments_kept` present: the commercials were cut out of the file and the EDL file removed
};

struct Recording
{
  int id = 0;
  // Dispatcharr's Recording object itself carries no title/subtitle/
  // description fields at all (confirmed against its live OpenAPI schema:
  // just id, start_time, end_time, task_id, custom_properties, channel) --
  // these are read out of custom_properties on a best-effort basis, see
  // DispatcharrClient.cpp.
  std::string title;
  // True when `title` is the addon's own "Recording <id>" default: neither Dispatcharr nor a title Kodi sent with the
  // request had one. See dispatcharr::DisplayTitleForRecording().
  bool titleIsPlaceholder = false;
  std::string subtitle;
  std::string description;
  time_t startTime = 0;
  time_t endTime = 0;
  int durationSeconds = 0;
  int channelId = 0;
  bool isInProgress = false; // startTime <= now < endTime
  bool isUpcoming = false;   // now < startTime (scheduled, not yet started)
  // True while custom_properties._hls_dir is still present -- Dispatcharr
  // sets status away from "recording" (to "stopped") the instant the user
  // stops it, synchronously in the stop endpoint, well before the HLS-to-MKV
  // concat that happens afterward in the background recording task actually
  // finishes (confirmed in tasks.py: the stop endpoint's own comment says so
  // outright, and _hls_dir is only ever popped from custom_properties after
  // the directory is actually removed, post-concat, post-viewer-wait). So
  // isInProgress alone going false does NOT mean a stable, complete file
  // exists yet to open for byte-range playback -- confirmed live: opening a
  // just-stopped recording as a completed one errored outright (the file
  // didn't exist yet) or played without seeking (the file existed but was
  // still being actively written by the concat, an unstable Content-Length
  // this addon's completed-recording path was never designed to handle).
  // OpenRecordedStream() uses this, independent of isInProgress, to decide
  // whether to keep using the growing-buffer HLS reader -- which handles a
  // frozen (no-longer-growing) manifest correctly already, since
  // RefreshInProgressRecordingManifest() ties "finished" to isInProgress,
  // not to whether the underlying ffmpeg process happens to still be alive.
  // Deliberately NOT folded into isInProgress itself: that field also drives
  // Kodi's timer-state UI (PVR_TIMER_STATE_RECORDING), which must keep
  // reflecting Dispatcharr's real status, not this file-readiness detail.
  bool hlsDirStillPresent = false;
  // 0 while genuinely still recording -- Dispatcharr only writes this into
  // custom_properties at finalization, see the comment where this is parsed
  // in DispatcharrClient.cpp.
  int64_t bytesWritten = 0;
  // See ComskipInfo.
  ComskipInfo comskip;
  // Non-zero when this Recording was materialized by Dispatcharr's own
  // recurring-rule scheduler (custom_properties.rule.{type:"recurring",id})
  // rather than created directly -- see RecurringRule below. Used to link
  // this occurrence back to its parent rule as a Kodi PVR_TIMER child
  // (PVRTimer::SetParentClientIndex()).
  int recurringRuleId = 0;
  // The EPG programme's own, never-padded/never-clamped start/end time,
  // from custom_properties.program.start_time/end_time -- 0 when absent
  // (added 2026-09-26, a 34th-pass audit, fixing a real, confirmed gap
  // found via a project-wide review, confirmed against Dispatcharr's own
  // real current upstream source, not itself independently reproduced).
  // Only present for a recording created with an explicit
  // custom_properties.program in its own create/update request --
  // Dispatcharr's own web UI Guide "Record" button always sends one
  // (frontend/src/pages/Guide.jsx), and series-rule-materialized
  // occurrences carry one from their own snapshot (apps/channels/tasks.py)
  // -- never this addon's own CreateOneTimeRecording(), which
  // deliberately omits custom_properties on create (see that function's
  // own comment) and whose later server-side enrichment
  // (_match_epg_program_by_timeslot(), apps/channels/tasks.py) only ever
  // fills in id/title/sub_title/description, never times. This is the
  // one place this addon can recover a recording's real programme window
  // independent of RecordingSerializer.validate()'s own pre/post-padding
  // and past-start-time clamping (both applied to startTime/endTime
  // above, never to this field) -- see
  // dispatcharr::FindEpgEntryIndexByStartTime()'s own comment
  // (EpgProgramMatch.h) for why the padded/clamped window alone isn't
  // always enough to find the right EPG entry.
  time_t programStartTime = 0;
  time_t programEndTime = 0;
  // custom_properties.program.tvg_id: the guide id of the programme this
  // recording was materialized from, empty when the snapshot carries none. A
  // series rule with no pinned channel is identified by its own tvg_id instead of
  // a channel, so this is what links such a recording back to its rule (see
  // MatchRecordingsToSeriesRules()).
  std::string programTvgId;
  // Dispatcharr's artwork task writes poster_url (the programme's own artwork, an external address) and
  // poster_logo_id (that artwork cached as a Dispatcharr logo) for every recording, but when the programme has no
  // artwork the logo id is the channel's own logo, so a poster exists only when poster_url is non-empty (confirmed
  // across a lab server's recordings: poster_url present on exactly the ones whose logo id differs from the
  // channel's). Both stay empty/-1 otherwise, and posterLogoId is only ever set alongside a posterUrl.
  std::string posterUrl;
  int posterLogoId = -1;
  // custom_properties.season / .episode (also on the programme snapshot); -1 means absent or not a whole number.
  int seasonNumber = -1;
  int episodeNumber = -1;
};

// A scheduled recording: either a one-off (isSeries == false) or a
// standing series rule (isSeries == true) evaluated by Dispatcharr itself.
struct TimerRule
{
  int id = 0;
  int channelId = 0;
  std::string tvgId;
  std::string title;
  std::string titlePattern; // series rules only
  time_t startTime = 0;
  time_t endTime = 0;
  bool isSeries = false;
  bool recordNewOnly = false; // Dispatcharr's mode == "new" vs "all"
  // Series rules only, added 2026-09-29 fixing a real, confirmed bug
  // (see docs/OPEN_ITEMS.md): CreateSeriesRule()'s own POST/upsert never
  // sent these, and Dispatcharr's own SeriesRulesAPIView.post() does a
  // full existing.clear(); existing.update(rule_record) on match -- so
  // any edit from Kodi (even a bare enable/disable-equivalent toggle)
  // silently reset a rule's own title_mode/description/description_mode
  // customized via Dispatcharr's own web UI back to these plain
  // defaults. Cached here (populated by ParseTimerRuleJson()) so
  // UpdateTimer()'s own series-rule branch can echo them straight back
  // on every edit instead of letting them default. epgSourceId <= 0
  // means "not pinned to a specific EPG source" (Dispatcharr's own
  // "omit to use every mapped copy of that tvg_id" default), matching
  // this project's established channelId <= 0 "no channel" convention.
  std::string titleMode = "exact";
  std::string description;
  std::string descriptionMode = "contains";
  bool untaggedIsNew = false;
  int epgSourceId = 0;
};

// A recurring day-of-week rule, backed by Dispatcharr's own
// RecurringRecordingRule model/scheduler (confirmed against its live
// source and API: GET/POST /api/channels/recurring-rules/, an hourly
// Celery task materializing real Recording rows up to 14 days ahead,
// each tagged custom_properties.rule.{type:"recurring",id} -- see
// GetRecurringRules()/CreateRecurringRule() below). Distinct from
// TimerRule (series rules): this one has a real numeric id, and its
// schedule is a fixed weekly time-of-day pattern rather than
// EPG-title matching.
struct RecurringRule
{
  int id = 0;
  int channelId = 0;
  std::string name;
  // 0=Monday .. 6=Sunday (confirmed against Dispatcharr's own source:
  // RecurringRecordingRuleSerializer's validation error text and
  // sync_recurring_rule_impl's date.weekday() comparison both agree on
  // this convention) -- conveniently the same convention Kodi's own
  // PVR_WEEKDAY_MONDAY=(1<<0)..PVR_WEEKDAY_SUNDAY=(1<<6) bitmask uses, so
  // converting between the two is a plain 1 << day, no reordering.
  std::vector<int> daysOfWeek;
  // Seconds since midnight, in Dispatcharr's own configured system
  // timezone (NOT UTC -- confirmed via source that Dispatcharr's
  // recurring-rule scheduler combines these naive values with its system
  // timezone CoreSetting, with no server-side conversion; see
  // recurring_rule_utc_offset_minutes in settings.xml for how this addon
  // bridges that against Kodi's UTC-based timer times).
  int startTimeOfDaySeconds = 0;
  int endTimeOfDaySeconds = 0;
  time_t startDate = 0; // UTC midnight of Dispatcharr's local start_date
  time_t endDate = 0;   // likewise, end_date
  bool enabled = true;
};

// One comskip-detected commercial break (or other marker), as returned by
// the recording_edl companion plugin's get_edl action -- see
// GetRecordingEdl()'s own comment.
struct RecordingEdlEntry
{
  int64_t startMs = 0;
  int64_t endMs = 0;
  int type = 3; // matches Kodi's own PVR_EDL_TYPE_COMBREAK; see plugin.py
};

} // namespace dispatcharr
