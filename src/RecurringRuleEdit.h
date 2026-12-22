#pragma once

#include <cstddef>
#include <ctime>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace dispatcharr
{

// What UpdateTimer() sends when Kodi's timer dialog saves a recurring rule, built
// from the *difference* between what the user was shown and what they saved.
//
// Before, every edit PATCHed all seven fields from Kodi's own copy of the timer --
// a copy only as fresh as the addon's last GetTimers() refresh (5 minutes by
// default) -- so a change made to any other field from Dispatcharr's web UI or a
// second Kodi in that window was silently reverted by an edit as narrow as an
// enable/disable toggle, and every edit also made the server drop and regenerate
// every future occurrence whether or not anything it depends on had changed
// (docs/CLOSED_ITEMS.md, "Recurring-rule edits send back Kodi's possibly-stale cached
// fields"). Now only what the user actually changed is sent, and a save that
// changed nothing sends nothing.
struct RecurringRuleFields
{
  int channelId = 0;
  std::string name;
  std::vector<int> daysOfWeek;
  int startTimeOfDaySeconds = 0;
  int endTimeOfDaySeconds = 0;
  time_t startDate = 0;
  bool enabled = true;
};

struct RecurringRuleEditPatch
{
  std::optional<int> channelId;
  std::optional<std::string> name;
  std::optional<std::vector<int>> daysOfWeek;
  std::optional<int> startTimeOfDaySeconds;
  std::optional<int> endTimeOfDaySeconds;
  std::optional<time_t> startDate;
  std::optional<bool> enabled;
  // Only ever set to give an open-ended rule an end date -- see
  // ComputeEndDateForOpenEndedRuleEdit(). Never a plain edit of an existing one.
  std::optional<time_t> endDate;

  bool IsEmpty() const
  {
    return !channelId && !name && !daysOfWeek && !startTimeOfDaySeconds && !endTimeOfDaySeconds && !startDate &&
           !enabled && !endDate;
  }
  // Whether the edit moves when the rule records: a rename or an enable/disable leaves its times as the server has
  // them.
  bool ChangesSchedule() const
  {
    return daysOfWeek || startTimeOfDaySeconds || endTimeOfDaySeconds || startDate;
  }
};

// Every field of `edited` that differs from `baseline`. With no baseline (the
// rule is not in the cache, so nothing says what the user changed) every field is
// included, which is the previous behaviour. Start dates compare by calendar day:
// they cross the wire as "YYYY-MM-DD", so two instants in one day are one value.
// Times of day compare modulo one day for the same reason (they cross as
// "HH:MM:SS"): a zone shift can express the edited side as a negative or >24h
// value the server would never report.
// The start and end times of day an edit should be diffed with. Kodi hands back the start and end
// instants it was shown; re-deriving a Dispatcharr time of day from them is not always the inverse of the
// display: a rule whose start time falls in the zone's skipped spring-forward hour on its own start date
// is DISPLAYED an hour later than stored, and re-deriving from that instant gave a time an hour off, so an
// unchanged save (even the enabled toggle) sent both times and the server regenerated every occurrence an
// hour away for good (found by the 2026-10-04 eighth hardening sweep: 967 of 658,398 round trips, every
// one in a nonexistent hour). When both instants are exactly what GetTimers() reported, the user did not
// touch them, so the stored times of day are used as they are; otherwise the derived values stand.
struct RuleTimesOfDay
{
  int startSeconds = 0;
  int endSeconds = 0;
};
RuleTimesOfDay ResolveRecurringRuleTimesOnEdit(const std::optional<RecurringRuleFields>& baseline, time_t timerStart,
                                               time_t timerEnd, const std::optional<time_t>& reportedStart,
                                               const std::optional<time_t>& reportedEnd, int derivedStartSeconds,
                                               int derivedEndSeconds);

RecurringRuleEditPatch ComputeRecurringRuleEditPatch(const std::optional<RecurringRuleFields>& baseline,
                                                     const RecurringRuleFields& edited);

// What GetTimers() showed Kodi for one recurring rule: its fields (the name as the server has it, ownership tag
// included) and the start and end instants it was displayed with.
struct ReportedRecurringRule
{
  RecurringRuleFields fields;
  time_t start = 0;
  time_t end = 0;
};

// Names one report of a rule. GetTimers() puts it in the timer's series link, which Kodi copies into the clone its
// timer dialog edits and hands back to UpdateTimer() untouched (the dialog has no control for it, and this timer type
// does not set PVR_TIMER_TYPE_REQUIRES_EPG_SERIESLINK_ON_CREATE, the only thing that makes Kodi match on it; read in
// Kodi 21's and 22.0-RC1's PVRGUIActionsTimers.cpp, PVRTimerInfoTag.cpp and PVRTimerRuleMatcher.cpp). The same
// content always gives the same token, so a refresh that changes nothing does not make Kodi see a changed timer.
std::string ComputeReportedRecurringRuleToken(const ReportedRecurringRule& report);

// The baseline an edit of a recurring rule is diffed against. Kodi's dialog edits a copy taken when it opened, but a
// GetTimers() that finishes while it is open (a WebSocket event, the periodic refresh) reports newer values; diffing
// against those made a change another client made meanwhile look like the user's edit and sent the dialog's older
// value back (docs/CLOSED_ITEMS.md, "A refresh while Kodi's timer dialog is open can revert another client's change
// to a recurring rule"). So the last few distinct reports of each rule are kept, and an edit finds the one it was
// opened from by the token it carries.
class ReportedRecurringRuleHistory
{
public:
  // A dialog left open across more changes than this falls back to the newest report.
  static constexpr std::size_t kMaxReportsPerRule = 8;

  // One GetTimers() report, by rule id. Each rule's report becomes its newest; a rule missing from it is forgotten.
  void Record(const std::map<int, ReportedRecurringRule>& report);
  // The report whose token Kodi handed back for `ruleId`; for a token not known (empty, evicted, or from before a
  // restart) the rule's newest report, which is all a baseline could be before; nullopt for a rule never reported.
  std::optional<ReportedRecurringRule> Find(int ruleId, const std::string& token) const;

private:
  struct Entry
  {
    std::string token;
    ReportedRecurringRule report;
  };
  // Oldest first.
  std::map<int, std::vector<Entry>> m_reports;
};

// The end date to send so an edit of an open-ended rule (no `end_date` on the
// server) is accepted, or 0 when none is needed. Dispatcharr's serializer refuses
// any save of a rule that has no end date and is not being given one ("End date is
// required"), even a bare enable/disable toggle -- and such a rule is reachable: a
// PATCH of `{"end_date": null}` is accepted, while a create without one is refused
// (confirmed live 2026-09-30, docs/RECURRING_RULES.md). The rule gets the same
// rolling window a rule created from Kodi does, so the addon renews it like any
// other; that turns "records until you stop it" into "records while a Kodi running
// this addon renews it", which is the cost of being editable at all.
// `currentEndDate` is the rule's end date as the server last reported it (0 = none),
// `startDate` the start date the rule will have after the edit.
time_t ComputeEndDateForOpenEndedRuleEdit(time_t currentEndDate, time_t startDate, time_t now, int windowDays);

// Everything PVRDispatcharr::UpdateTimer() knows about an edit of a recurring rule from Kodi's dialog.
struct RecurringRuleEditRequest
{
  // The cached rule Kodi's dialog was filled from, its name without the ownership marker; none when it is not cached.
  std::optional<RecurringRuleFields> baseline;
  // The dialog's values, with the times of day derived from the timer.
  RecurringRuleFields edited;
  time_t timerStart = 0;
  time_t timerEnd = 0;
  // What this addon last reported for the rule's occurrence (ReportedRecurringRuleHistory), if anything.
  std::optional<time_t> reportedStart;
  std::optional<time_t> reportedEnd;
  // The rule carries this addon's ownership marker (ManagedRecurringRule.h), on the server's newest copy.
  bool ownedRule = false;
  // The server's rule has an end_date field at all; `currentEndDate` is its value (0 = none).
  bool hasEndDateField = false;
  time_t currentEndDate = 0;
  time_t now = 0;
  int windowDays = 0;
};

struct RecurringRuleEditPlan
{
  RecurringRuleEditPatch patch;
  bool gaveOpenEndedRuleAnEndDate = false; // the patch's endDate is ComputeEndDateForOpenEndedRuleEdit()'s
};

// The PATCH for that edit: the times as Kodi showed them kept (ResolveRecurringRuleTimesOnEdit()), only what changed
// (ComputeRecurringRuleEditPatch()), a renamed owned rule keeping its marker (AddManagedRuleMarkerBounded(); a rule
// that is not owned is not made so by an edit), and an open-ended rule given an end date so it can be saved
// (ComputeEndDateForOpenEndedRuleEdit()).
RecurringRuleEditPlan BuildRecurringRuleEditPatch(const RecurringRuleEditRequest& request);

} // namespace dispatcharr
