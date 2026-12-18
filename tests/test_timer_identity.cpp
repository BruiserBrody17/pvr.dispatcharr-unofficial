#include "TimerIdentity.h"
#include "TimeUtil.h"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <unordered_map>

using namespace dispatcharr;

TEST_CASE("ComputeSeriesRuleClientIndex is deterministic for the same input", "[TimerIdentity]")
{
  CHECK(ComputeSeriesRuleClientIndex("My Show", "abc.tvg", 0) == ComputeSeriesRuleClientIndex("My Show", "abc.tvg", 0));
}

TEST_CASE("ComputeSeriesRuleClientIndex always sets the series-rule flag bit (0x40000000)", "[TimerIdentity]")
{
  CHECK((ComputeSeriesRuleClientIndex("My Show", "abc.tvg", 0) & 0x40000000u) != 0);
  CHECK((ComputeSeriesRuleClientIndex("", "", 0) & 0x40000000u) != 0);
}

TEST_CASE("ComputeSeriesRuleClientIndex never sets bit 0x80000000 (masked out of the hash)", "[TimerIdentity]")
{
  // The top bit is masked out of the hash itself (& 0x3FFFFFFFu) before the
  // flag bit is OR'd in, so this bit combination (both 0x80000000 and
  // 0x40000000 set) should never occur -- distinguishes this from a
  // different id scheme this project uses elsewhere (kRecurringRuleIndexFlag),
  // which does use the top bit.
  for (const auto& [title, tvgId] : {std::pair<std::string, std::string>{"A", "1"}, {"B", "2"}, {"", ""}, {"C", "3"}})
  {
    unsigned int index = ComputeSeriesRuleClientIndex(title, tvgId, 0);
    CHECK((index & 0x80000000u) == 0);
  }
}

TEST_CASE("ComputeSeriesRuleClientIndex distinguishes different titles with the same tvgId", "[TimerIdentity]")
{
  CHECK(ComputeSeriesRuleClientIndex("Show A", "same.tvg", 0) != ComputeSeriesRuleClientIndex("Show B", "same.tvg", 0));
}

TEST_CASE("ComputeSeriesRuleClientIndex distinguishes the same title with different tvgIds", "[TimerIdentity]")
{
  CHECK(ComputeSeriesRuleClientIndex("Same Show", "tvg.a", 0) != ComputeSeriesRuleClientIndex("Same Show", "tvg.b", 0));
}

TEST_CASE("ComputeSeriesRuleClientIndex handles empty title/tvgId without crashing", "[TimerIdentity]")
{
  CHECK((ComputeSeriesRuleClientIndex("", "", 0) & 0x40000000u) != 0);
}

TEST_CASE("ComputeSeriesRuleClientIndex distinguishes the same title+tvgId pinned to different EPG sources",
          "[TimerIdentity]")
{
  // The real, confirmed bug this fixes (see docs/OPEN_ITEMS.md): two
  // genuinely distinct rules server-side (Dispatcharr's own upsert
  // matches by title+tvg_id+epg_source_id) used to collide onto the
  // same ClientIndex here, since epgSourceId wasn't part of the hash at
  // all.
  CHECK(ComputeSeriesRuleClientIndex("Same Show", "same.tvg", 1) !=
        ComputeSeriesRuleClientIndex("Same Show", "same.tvg", 2));
}

TEST_CASE("ComputeSeriesRuleClientIndex treats every non-positive epgSourceId as the same canonical 'unpinned'",
          "[TimerIdentity]")
{
  // Matches Dispatcharr's own parse_optional_epg_source_id() treating
  // anything <= 0 as "not pinned" -- two callers representing "unpinned"
  // differently (0, a negative sentinel) must still agree.
  CHECK(ComputeSeriesRuleClientIndex("Same Show", "same.tvg", 0) ==
        ComputeSeriesRuleClientIndex("Same Show", "same.tvg", -1));
}

// ---------------------------------------------------------------------
// DecodeTimerClientIndex
// ---------------------------------------------------------------------

constexpr unsigned int kTestRecurringRuleIndexFlag = 0x20000000u;

TEST_CASE("DecodeTimerClientIndex identifies a series rule and leaves id at 0", "[TimerIdentity]")
{
  unsigned int clientIndex = ComputeSeriesRuleClientIndex("My Show", "abc.tvg", 0);
  DecodedTimerIdentity decoded = DecodeTimerClientIndex(clientIndex, kTestRecurringRuleIndexFlag);
  CHECK(decoded.kind == TimerIdentityKind::SeriesRule);
  CHECK(decoded.id == 0);
}

TEST_CASE("DecodeTimerClientIndex identifies a recurring rule and unmasks its id", "[TimerIdentity]")
{
  unsigned int clientIndex = 42u | kTestRecurringRuleIndexFlag;
  DecodedTimerIdentity decoded = DecodeTimerClientIndex(clientIndex, kTestRecurringRuleIndexFlag);
  CHECK(decoded.kind == TimerIdentityKind::RecurringRule);
  CHECK(decoded.id == 42);
}

TEST_CASE("DecodeTimerClientIndex treats an unmasked ClientIndex as a plain one-time recording", "[TimerIdentity]")
{
  DecodedTimerIdentity decoded = DecodeTimerClientIndex(7u, kTestRecurringRuleIndexFlag);
  CHECK(decoded.kind == TimerIdentityKind::OneTimeRecording);
  CHECK(decoded.id == 7);
}

TEST_CASE("DecodeTimerClientIndex prioritizes the series-rule bit over the recurring-rule bit", "[TimerIdentity]")
{
  // Not a real combination GetTimers() ever produces, but the series check
  // must still come first per the documented bit layout.
  unsigned int clientIndex = 0x40000000u | kTestRecurringRuleIndexFlag;
  DecodedTimerIdentity decoded = DecodeTimerClientIndex(clientIndex, kTestRecurringRuleIndexFlag);
  CHECK(decoded.kind == TimerIdentityKind::SeriesRule);
}

TEST_CASE("IsEncodableTimerId accepts exactly the ids that decode back to themselves", "[TimerIdentity]")
{
  CHECK(IsEncodableTimerId(1, kTestRecurringRuleIndexFlag));
  CHECK(IsEncodableTimerId(0x1FFFFFFF, kTestRecurringRuleIndexFlag));
  CHECK_FALSE(IsEncodableTimerId(0, kTestRecurringRuleIndexFlag));
  CHECK_FALSE(IsEncodableTimerId(-1, kTestRecurringRuleIndexFlag));
  CHECK_FALSE(IsEncodableTimerId(std::numeric_limits<int>::min(), kTestRecurringRuleIndexFlag));
  CHECK_FALSE(IsEncodableTimerId(0x20000000, kTestRecurringRuleIndexFlag));
  CHECK_FALSE(IsEncodableTimerId(0x40000000, kTestRecurringRuleIndexFlag));
  CHECK_FALSE(IsEncodableTimerId(std::numeric_limits<int>::max(), kTestRecurringRuleIndexFlag));
}

TEST_CASE("IsEncodableTimerId's range round-trips through DecodeTimerClientIndex for both kinds", "[TimerIdentity]")
{
  // The sweep's case: a recording id of 0x20000005 decoded as recurring rule 5.
  DecodedTimerIdentity collided = DecodeTimerClientIndex(0x20000005u, kTestRecurringRuleIndexFlag);
  CHECK(collided.kind == TimerIdentityKind::RecurringRule);
  CHECK_FALSE(IsEncodableTimerId(0x20000005, kTestRecurringRuleIndexFlag));

  for (int id : {1, 5, 0x1FFFFFFF})
  {
    REQUIRE(IsEncodableTimerId(id, kTestRecurringRuleIndexFlag));
    DecodedTimerIdentity recording = DecodeTimerClientIndex(static_cast<unsigned int>(id), kTestRecurringRuleIndexFlag);
    CHECK(recording.kind == TimerIdentityKind::OneTimeRecording);
    CHECK(recording.id == id);
    DecodedTimerIdentity rule = DecodeTimerClientIndex(static_cast<unsigned int>(id) | kTestRecurringRuleIndexFlag,
                                                       kTestRecurringRuleIndexFlag);
    CHECK(rule.kind == TimerIdentityKind::RecurringRule);
    CHECK(rule.id == id);
  }
}

// ---------------------------------------------------------------------
// ComputeRecordingExtendMinutes
// ---------------------------------------------------------------------

TEST_CASE("ComputeRecordingExtendMinutes ceils a partial-minute delta up", "[TimerIdentity]")
{
  int extraMinutes = 0;
  // 61s delta -- must round up to 2 minutes, not truncate to 1.
  CHECK(ComputeRecordingExtendMinutes(1000, 1061, extraMinutes));
  CHECK(extraMinutes == 2);
}

TEST_CASE("ComputeRecordingExtendMinutes returns exact whole-minute deltas unchanged", "[TimerIdentity]")
{
  int extraMinutes = 0;
  CHECK(ComputeRecordingExtendMinutes(1000, 1000 + 300, extraMinutes));
  CHECK(extraMinutes == 5);
}

TEST_CASE("ComputeRecordingExtendMinutes rejects a zero delta", "[TimerIdentity]")
{
  int extraMinutes = 999;
  CHECK_FALSE(ComputeRecordingExtendMinutes(1000, 1000, extraMinutes));
  CHECK(extraMinutes == 999); // left untouched
}

TEST_CASE("ComputeRecordingExtendMinutes rejects a negative delta (a shorten, not an extend)", "[TimerIdentity]")
{
  int extraMinutes = 999;
  CHECK_FALSE(ComputeRecordingExtendMinutes(1000, 900, extraMinutes));
  CHECK(extraMinutes == 999);
}

TEST_CASE("ComputeRecordingExtendMinutes accepts a 1-second delta as a 1-minute extension", "[TimerIdentity]")
{
  int extraMinutes = 0;
  CHECK(ComputeRecordingExtendMinutes(1000, 1001, extraMinutes));
  CHECK(extraMinutes == 1);
}

// ---------------------------------------------------------------------
// ShouldPersistTypedTimerTitle
TEST_CASE("ShouldPersistTypedTimerTitle is true for a name typed on a manual timer", "[TimerIdentity]")
{
  CHECK(ShouldPersistTypedTimerTitle(false, "Garden show", "Channel A"));
}

TEST_CASE("ShouldPersistTypedTimerTitle is false when the name is the channel's", "[TimerIdentity]")
{
  // Kodi's timer dialog sends the channel's name for an empty or default name, and instant recordings carry it too.
  CHECK_FALSE(ShouldPersistTypedTimerTitle(false, "Channel A", "Channel A"));
}

TEST_CASE("ShouldPersistTypedTimerTitle is false for a guide timer", "[TimerIdentity]")
{
  // The server looks the programme's title up itself; writing one would stop its enrichment for nothing.
  CHECK_FALSE(ShouldPersistTypedTimerTitle(true, "Garden show", "Channel A"));
}

TEST_CASE("ShouldPersistTypedTimerTitle is false for an empty or blank name", "[TimerIdentity]")
{
  CHECK_FALSE(ShouldPersistTypedTimerTitle(false, "", "Channel A"));
  CHECK_FALSE(ShouldPersistTypedTimerTitle(false, " \t", "Channel A"));
}

TEST_CASE("ShouldPersistTypedTimerTitle is false when the channel's name is unknown", "[TimerIdentity]")
{
  // Without it a default cannot be told from a typed name, so nothing is written.
  CHECK_FALSE(ShouldPersistTypedTimerTitle(false, "Garden show", ""));
}

TEST_CASE("ShouldPersistTypedTimerTitle compares the whole name, case sensitively", "[TimerIdentity]")
{
  CHECK(ShouldPersistTypedTimerTitle(false, "channel a", "Channel A"));
  CHECK(ShouldPersistTypedTimerTitle(false, "Channel A news", "Channel A"));
}

// ShouldRenameOnTimerEdit
// ---------------------------------------------------------------------

TEST_CASE("ShouldRenameOnTimerEdit is true for a genuine title change", "[TimerIdentity]")
{
  CHECK(ShouldRenameOnTimerEdit("New Title", "Old Title", 42));
}

TEST_CASE("ShouldRenameOnTimerEdit is false when the title didn't actually change", "[TimerIdentity]")
{
  CHECK_FALSE(ShouldRenameOnTimerEdit("Same Title", "Same Title", 42));
}

TEST_CASE("ShouldRenameOnTimerEdit is false for an empty Kodi-side title", "[TimerIdentity]")
{
  CHECK_FALSE(ShouldRenameOnTimerEdit("", "Real Title", 42));
}

TEST_CASE("ShouldRenameOnTimerEdit ignores a stale client-side 'Recording <id>' placeholder", "[TimerIdentity]")
{
  // The real, confirmed bug this fixes: Kodi's own cached timer title can
  // still be the synthesized "Recording <id>" default (see
  // DispatcharrClient.cpp's ParseRecordingJson()) from before Dispatcharr's
  // async title enrichment caught up. Extending an already-recording timer
  // via Kodi's "record for longer" OSD action round-trips that stale
  // placeholder back unchanged -- without this guard, that read as a
  // genuine title edit and permanently overwrote the real, since-enriched
  // title with the placeholder.
  CHECK_FALSE(ShouldRenameOnTimerEdit("Recording 42", "Real Enriched Title", 42));
}

TEST_CASE("ShouldRenameOnTimerEdit still catches the placeholder as a real title for a DIFFERENT recording id",
          "[TimerIdentity]")
{
  // "Recording 42" is only a placeholder for recording id 42 specifically
  // -- a real user-entered title that happens to look like a different
  // recording's placeholder shouldn't be silently ignored.
  CHECK(ShouldRenameOnTimerEdit("Recording 42", "Some Other Title", 99));
}

TEST_CASE("ShouldRenameOnTimerEdit ignores Kodi's own byte-truncated copy of an over-long title", "[TimerIdentity]")
{
  // Regression: Kodi's PVR_TIMER strTitle is char[1024], filled via a
  // byte-level strncpy(..., 1023) -- an unrelated edit (e.g. extending an
  // in-progress recording) used to read the truncated copy as a rename
  // and truncate the real title server-side.
  std::string full(1500, 'A');
  CHECK_FALSE(ShouldRenameOnTimerEdit(full.substr(0, kKodiTimerTitleMaxBytes), full, 42));

  // Same, when the cut lands mid-UTF-8-sequence (2-byte characters).
  std::string multiByte;
  for (int i = 0; i < 600; ++i)
    multiByte += "\xD0\x96";
  CHECK_FALSE(ShouldRenameOnTimerEdit(multiByte.substr(0, kKodiTimerTitleMaxBytes), multiByte, 42));
}

TEST_CASE("ShouldRenameOnTimerEdit still renames an over-long title to a genuinely different one", "[TimerIdentity]")
{
  std::string full(1500, 'A');
  CHECK(ShouldRenameOnTimerEdit("Channel A special", full, 42));
  // A prefix that isn't exactly Kodi's own truncation length is a real edit.
  CHECK(ShouldRenameOnTimerEdit(full.substr(0, 500), full, 42));
}

TEST_CASE("ShouldRenameOnTimerEdit's truncation guard doesn't apply to a title Kodi could hold in full",
          "[TimerIdentity]")
{
  // freshTitle exactly kKodiTimerTitleMaxBytes long fits unmodified, so
  // an identical kodiTitle is just "unchanged", and a shorter prefix is a
  // real edit, not truncation.
  std::string fits(kKodiTimerTitleMaxBytes, 'B');
  CHECK_FALSE(ShouldRenameOnTimerEdit(fits, fits, 42));
  CHECK(ShouldRenameOnTimerEdit(fits.substr(0, 1000), fits, 42));
}

// ---------------------------------------------------------------------
// ResolveRecurringRuleNameForUpdate
// ---------------------------------------------------------------------

TEST_CASE("ResolveRecurringRuleNameForUpdate sends the Kodi title through unchanged for a genuine rename",
          "[TimerIdentity]")
{
  CHECK(ResolveRecurringRuleNameForUpdate("New Name", "Old Name", 42) == "New Name");
}

TEST_CASE("ResolveRecurringRuleNameForUpdate preserves the cached (possibly empty) name instead of the "
          "placeholder -- the real bug this fixes",
          "[TimerIdentity]")
{
  // The recurring-rule counterpart of the one-time-recording placeholder
  // bug: a rule with no name displays as "Recurring recording <id>" in
  // Kodi's Timers list, and any edit that doesn't touch the title at all
  // (e.g. a bare enable/disable toggle) echoes that placeholder straight
  // back. Without this, UpdateRecurringRule()'s own PATCH -- which always
  // sends whatever `name` it's given, unlike a one-time recording's
  // separate RenameRecording() call -- would permanently overwrite the
  // rule's genuinely empty name with the placeholder text.
  CHECK(ResolveRecurringRuleNameForUpdate("Recurring recording 42", "", 42) == "");
}

TEST_CASE("ResolveRecurringRuleNameForUpdate preserves a real cached name too, not just an empty one",
          "[TimerIdentity]")
{
  CHECK(ResolveRecurringRuleNameForUpdate("Recurring recording 42", "Real Cached Name", 42) == "Real Cached Name");
}

TEST_CASE("ResolveRecurringRuleNameForUpdate still catches the placeholder as a real title for a DIFFERENT rule id",
          "[TimerIdentity]")
{
  // "Recurring recording 42" is only a placeholder for rule id 42
  // specifically -- a real user-entered title that happens to look like
  // a different rule's placeholder shouldn't be silently ignored.
  CHECK(ResolveRecurringRuleNameForUpdate("Recurring recording 42", "Some Other Name", 99) == "Recurring recording 42");
}

// ---------------------------------------------------------------------
// ResolveSeriesRuleMatchTitle
// ---------------------------------------------------------------------

TEST_CASE("ResolveSeriesRuleMatchTitle prefers the EPG search string when present -- the real bug this fixes",
          "[TimerIdentity]")
{
  // The real bug: this addon used to send the cosmetic "Name" field
  // (title) as the actual match pattern, silently dropping any edit to
  // "Search guide for" specifically.
  CHECK(ResolveSeriesRuleMatchTitle("The Real Search Pattern", "Cosmetic Name") == "The Real Search Pattern");
}

TEST_CASE("ResolveSeriesRuleMatchTitle falls back to title when the search string is empty", "[TimerIdentity]")
{
  // Matches Kodi's own dialog convention for a genuinely new timer,
  // which doesn't auto-fill an empty search field from the title before
  // handing the timer back -- a manually-created series timer with
  // "Search guide for" left blank still matches on "Name".
  CHECK(ResolveSeriesRuleMatchTitle("", "Some Title") == "Some Title");
}

// ---------------------------------------------------------------------
// FindSeriesRuleIndexByClientIndex
// ---------------------------------------------------------------------

namespace
{
struct FakeRule
{
  std::string title;
  std::string tvgId;
  int epgSourceId = 0;
};
} // namespace

TEST_CASE("FindSeriesRuleIndexByClientIndex finds the matching rule", "[TimerIdentity]")
{
  std::vector<FakeRule> rules = {{"Show A", "tvg.a"}, {"Show B", "tvg.b"}};
  unsigned int clientIndex = ComputeSeriesRuleClientIndex("Show B", "tvg.b", 0);
  CHECK(FindSeriesRuleIndexByClientIndex(rules, clientIndex) == 1);
}

TEST_CASE("FindSeriesRuleIndexByClientIndex returns -1 when no rule matches", "[TimerIdentity]")
{
  std::vector<FakeRule> rules = {{"Show A", "tvg.a"}};
  unsigned int clientIndex = ComputeSeriesRuleClientIndex("Show B", "tvg.b", 0);
  CHECK(FindSeriesRuleIndexByClientIndex(rules, clientIndex) == -1);
}

TEST_CASE("FindSeriesRuleIndexByClientIndex returns -1 for an empty list", "[TimerIdentity]")
{
  std::vector<FakeRule> rules;
  CHECK(FindSeriesRuleIndexByClientIndex(rules, ComputeSeriesRuleClientIndex("Show A", "tvg.a", 0)) == -1);
}

TEST_CASE("FindSeriesRuleIndexByClientIndex is the exact reverse of ComputeSeriesRuleClientIndex "
          "-- the real bug this fixes",
          "[TimerIdentity]")
{
  // Simulates a channel's tvgId drifting after the rule was created: the
  // rule was created (and cached by GetTimers()) under "tvg.original",
  // but re-deriving from the channel's *current* state now yields
  // "tvg.drifted" -- looking the rule up by its own ClientIndex must
  // still recover the original identity, not the drifted one.
  std::vector<FakeRule> rules = {{"My Show", "tvg.original"}};
  unsigned int clientIndex = ComputeSeriesRuleClientIndex("My Show", "tvg.original", 0);
  int idx = FindSeriesRuleIndexByClientIndex(rules, clientIndex);
  REQUIRE(idx == 0);
  CHECK(rules[static_cast<std::size_t>(idx)].tvgId == "tvg.original");
}

TEST_CASE("FindSeriesRuleIndexByClientIndex returns the first of one rule listed twice", "[TimerIdentity]")
{
  // The same identity twice is one rule, not a collision; 0 and -1 are both "unpinned".
  std::vector<FakeRule> rules = {{"Show A", "tvg.a", 0}, {"Show A", "tvg.a", -1}};
  unsigned int clientIndex = ComputeSeriesRuleClientIndex("Show A", "tvg.a", 0);
  CHECK(FindSeriesRuleIndexByClientIndex(rules, clientIndex) == 0);
}

namespace
{
// Two titles whose rules (no tvg_id, no source) hash to the same ClientIndex. Searched rather than hard-coded: the pair
// depends on the standard library's std::hash and the pointer width ("Show 13765"/"Show 57079" with 64-bit libstdc++,
// "Show 1864"/"Show 53313" with -m32), which the sweep that found this reached by about 55,000 titles.
bool FindCollidingTitles(std::string& a, std::string& b)
{
  std::unordered_map<unsigned int, int> seen;
  for (int i = 0; i < 400000; ++i)
  {
    const std::string title = "Show " + std::to_string(i);
    auto inserted = seen.emplace(ComputeSeriesRuleClientIndex(title, "", 0), i);
    if (!inserted.second)
    {
      a = "Show " + std::to_string(inserted.first->second);
      b = title;
      return true;
    }
  }
  return false;
}
} // namespace

TEST_CASE("FindSeriesRuleIndexByClientIndex reports two different rules sharing a ClientIndex as ambiguous",
          "[TimerIdentity]")
{
  // The 2026-11-14 sweep: the first match won, so an edit or delete of the second rule acted on the first.
  std::string a, b;
  REQUIRE(FindCollidingTitles(a, b));
  const unsigned int clientIndex = ComputeSeriesRuleClientIndex(a, "", 0);
  REQUIRE(ComputeSeriesRuleClientIndex(b, "", 0) == clientIndex);
  std::vector<FakeRule> rules = {{"Other Show", "tvg.o"}, {a, ""}, {b, ""}};
  CHECK(FindSeriesRuleIndexByClientIndex(rules, clientIndex) == kAmbiguousSeriesRuleIndex);
  // Either order, and the unrelated rule is still found.
  std::vector<FakeRule> reversed = {{b, ""}, {a, ""}, {"Other Show", "tvg.o"}};
  CHECK(FindSeriesRuleIndexByClientIndex(reversed, clientIndex) == kAmbiguousSeriesRuleIndex);
  CHECK(FindSeriesRuleIndexByClientIndex(rules, ComputeSeriesRuleClientIndex("Other Show", "tvg.o", 0)) == 0);
  // With only one of the pair listed, it is found.
  std::vector<FakeRule> single = {{"Other Show", "tvg.o"}, {b, ""}};
  CHECK(FindSeriesRuleIndexByClientIndex(single, clientIndex) == 1);
}

TEST_CASE("FindSeriesRuleIndexByClientIndex distinguishes two rules sharing title+tvgId but pinned to "
          "different EPG sources -- the real bug this fixes",
          "[TimerIdentity]")
{
  // Two genuinely distinct rules server-side (same title+tvgId, but
  // Dispatcharr's own upsert also matches by epg_source_id) must resolve
  // to their own distinct index, not collide onto whichever one happens
  // to be first in the list.
  std::vector<FakeRule> rules = {{"Same Show", "same.tvg", 1}, {"Same Show", "same.tvg", 2}};
  unsigned int clientIndexForSourceTwo = ComputeSeriesRuleClientIndex("Same Show", "same.tvg", 2);
  int idx = FindSeriesRuleIndexByClientIndex(rules, clientIndexForSourceTwo);
  REQUIRE(idx == 1);
  CHECK(rules[static_cast<std::size_t>(idx)].epgSourceId == 2);
}

// ---------------------------------------------------------------------
// IsSameSeriesRuleChannel
// ---------------------------------------------------------------------

TEST_CASE("IsSameSeriesRuleChannel is true for two matching real channel ids", "[TimerIdentity]")
{
  CHECK(IsSameSeriesRuleChannel(42, 42));
}

TEST_CASE("IsSameSeriesRuleChannel is false for two different real channel ids -- a genuine channel change",
          "[TimerIdentity]")
{
  CHECK_FALSE(IsSameSeriesRuleChannel(42, 7));
}

TEST_CASE("IsSameSeriesRuleChannel treats a cached 0 and a timer's PVR_CHANNEL_INVALID_UID (-1) as the same "
          "channel -- the real bug this fixes",
          "[TimerIdentity]")
{
  // A channel-less rule's cached channelId is 0 (TimerRuleParser's own
  // FieldOr default); PVR_TIMER_TYPE_SUPPORTS_ANY_CHANNEL's own
  // clientChannelUid sentinel is -1. A plain == read this as "channel
  // changed" (0 != -1), missing the cache and silently resolving tvgId
  // to "" -- appending a brand-new, match-everything rule instead of
  // editing the original.
  CHECK(IsSameSeriesRuleChannel(0, -1));
}

TEST_CASE("IsSameSeriesRuleChannel is false when a channel-less rule gains a pinned channel on edit", "[TimerIdentity]")
{
  // A genuine channel change still needs a fresh tvgId derived from the
  // newly-pinned channel -- "no channel" on one side and a real channel
  // on the other must never read as unchanged.
  CHECK_FALSE(IsSameSeriesRuleChannel(0, 42));
  CHECK_FALSE(IsSameSeriesRuleChannel(42, -1));
}

// ---------------------------------------------------------------------
// ShouldReplaceSeriesRuleOnEdit
// ---------------------------------------------------------------------

TEST_CASE("ShouldReplaceSeriesRuleOnEdit is false when the identity is unchanged -- the upsert edits in place",
          "[TimerIdentity]")
{
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("Evening News", "tvg.news", "Evening News", "tvg.news"));
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("", "", "", ""));
}

TEST_CASE("ShouldReplaceSeriesRuleOnEdit is true for a new search pattern or a channel that changes tvg_id",
          "[TimerIdentity]")
{
  CHECK(ShouldReplaceSeriesRuleOnEdit("Evening News", "tvg.news", "Late News", "tvg.news"));
  CHECK(ShouldReplaceSeriesRuleOnEdit("Evening News", "tvg.news", "Evening News", "tvg.other"));
  CHECK(ShouldReplaceSeriesRuleOnEdit("Evening News", "", "Evening News", "tvg.news"));
}

TEST_CASE("ShouldReplaceSeriesRuleOnEdit compares exactly, as Dispatcharr's own upsert does", "[TimerIdentity]")
{
  // A case-only change is a different rule server-side (title match is exact and
  // case-sensitive), so it is replaced rather than left as a duplicate.
  CHECK(ShouldReplaceSeriesRuleOnEdit("Evening News", "tvg.news", "evening news", "tvg.news"));
}

TEST_CASE("ShouldReplaceSeriesRuleOnEdit with sources: a pinned rule's changed source is a new identity",
          "[TimerIdentity]")
{
  // The same title and tvg_id under a different source is another rule: the old one must go.
  CHECK(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 5, "News", "tvg.news", 7));
  CHECK(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 5, "News", "tvg.news", 0));
  CHECK(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 5, "News", "tvg.news", -1));
  // Unchanged identity, source echoed: edited in place.
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 5, "News", "tvg.news", 5));
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 0, "News", "tvg.news", 0));
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", -3, "News", "tvg.news", 0));
  // An unsourced old rule is never replaced for a source alone: an unscoped delete would also
  // remove the new rule.
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 0, "News", "tvg.news", 5));
  // Title or tvg_id still decide, whatever the sources.
  CHECK(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 5, "Late News", "tvg.news", 5));
  CHECK(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 5, "News", "tvg.other", 5));
}

TEST_CASE("ComputeSeriesRuleClientIndex always has bit 30 set and bit 31 clear", "[TimerIdentity]")
{
  // Bit 30 flags a series rule and bit 31 must never be set (the hash fills the low 30 bits).
  for (const char* title : {"", "a", "Evening News", "ZZZ", "A very long title that hashes somewhere else entirely"})
  {
    for (int source : {0, 1, 5, -1, 123456})
    {
      const unsigned int index = ComputeSeriesRuleClientIndex(title, "tvg.x", source);
      CHECK((index & 0x40000000u) != 0);
      CHECK((index & 0x80000000u) == 0);
    }
  }
}

TEST_CASE("ResolveSeriesRuleSourceOnEdit keeps the pin only for the tvg_id it was pinned with", "[TimerIdentity]")
{
  // Same tvg_id (an HD/SD variant of the channel): the pin is echoed and the rule is edited in place.
  CHECK(ResolveSeriesRuleSourceOnEdit("tvg.news", "tvg.news", 5) == 5);
  // A different tvg_id: the old source need not carry it, so the new rule is sent unpinned...
  CHECK(ResolveSeriesRuleSourceOnEdit("tvg.news", "tvg.other", 5) == 0);
  CHECK(ResolveSeriesRuleSourceOnEdit("tvg.news", "", 5) == 0);
  CHECK(ResolveSeriesRuleSourceOnEdit("", "tvg.news", 5) == 0);
  // ...and an unpinned rule stays unpinned whatever happens.
  CHECK(ResolveSeriesRuleSourceOnEdit("tvg.news", "tvg.news", 0) == 0);
  CHECK(ResolveSeriesRuleSourceOnEdit("tvg.news", "tvg.other", -3) == 0);
  // And the replace decision for that case still deletes the old pinned rule by its own source.
  CHECK(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 5, "News", "tvg.other",
                                      ResolveSeriesRuleSourceOnEdit("tvg.news", "tvg.other", 5)));
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 5, "News", "tvg.news",
                                            ResolveSeriesRuleSourceOnEdit("tvg.news", "tvg.news", 5)));
}

TEST_CASE("HasPinnedSiblingSeriesRule finds a pinned rule sharing title and tvg_id, and nothing else",
          "[TimerIdentity]")
{
  struct Rule
  {
    std::string title;
    std::string tvgId;
    int epgSourceId;
  };
  const std::vector<Rule> rules = {
      {"News", "tvg.news", 0}, {"News", "tvg.news", 7}, {"Other", "tvg.news", 9}, {"News", "tvg.other", 5}};
  CHECK(HasPinnedSiblingSeriesRule(rules, "News", "tvg.news"));
  // Only an unpinned rule exists for this pair: no pinned sibling.
  CHECK_FALSE(HasPinnedSiblingSeriesRule(std::vector<Rule>{{"News", "tvg.news", 0}}, "News", "tvg.news"));
  CHECK_FALSE(HasPinnedSiblingSeriesRule(std::vector<Rule>{{"News", "tvg.news", -1}}, "News", "tvg.news"));
  // A different title or tvg_id is not a sibling, pinned or not.
  CHECK_FALSE(HasPinnedSiblingSeriesRule(std::vector<Rule>{{"Other", "tvg.news", 9}}, "News", "tvg.news"));
  CHECK_FALSE(HasPinnedSiblingSeriesRule(std::vector<Rule>{{"News", "tvg.other", 5}}, "News", "tvg.news"));
  CHECK_FALSE(HasPinnedSiblingSeriesRule(std::vector<Rule>{}, "News", "tvg.news"));
}

namespace
{
struct SiblingRule
{
  std::string title;
  std::string tvgId;
  int epgSourceId;
};
} // namespace

TEST_CASE("HasUnpinnedSiblingSeriesRule finds an unpinned rule sharing title and tvg_id, and nothing else",
          "[TimerIdentity]")
{
  const std::vector<SiblingRule> rules = {{"News", "tvg.news", 5}, {"News", "tvg.news", 0}};
  CHECK(HasUnpinnedSiblingSeriesRule(rules, "News", "tvg.news"));
  CHECK(HasUnpinnedSiblingSeriesRule(std::vector<SiblingRule>{{"News", "tvg.news", -1}}, "News", "tvg.news"));
  // Only pinned rules: none is unpinned.
  CHECK_FALSE(HasUnpinnedSiblingSeriesRule(std::vector<SiblingRule>{{"News", "tvg.news", 5}, {"News", "tvg.news", 7}},
                                           "News", "tvg.news"));
  // A different title or tvg_id is not a sibling.
  CHECK_FALSE(HasUnpinnedSiblingSeriesRule(std::vector<SiblingRule>{{"Other", "tvg.news", 0}}, "News", "tvg.news"));
  CHECK_FALSE(HasUnpinnedSiblingSeriesRule(std::vector<SiblingRule>{{"News", "tvg.other", 0}}, "News", "tvg.news"));
}

TEST_CASE("SeriesRuleDeleteTakesSibling follows the server's delete match in both directions", "[TimerIdentity]")
{
  // The pair confirmed live 2026-11-12: a pinned rule and an unpinned one with the same title and tvg_id. Deleting
  // either from Kodi would remove both.
  const std::vector<SiblingRule> pair = {{"News", "tvg.news", 5}, {"News", "tvg.news", 0}};
  CHECK(SeriesRuleDeleteTakesSibling(pair, "News", "tvg.news", 5));
  CHECK(SeriesRuleDeleteTakesSibling(pair, "News", "tvg.news", 0));
  // Two rules pinned to different sources: a scoped delete takes only its own.
  const std::vector<SiblingRule> twoSources = {{"News", "tvg.news", 5}, {"News", "tvg.news", 7}};
  CHECK_FALSE(SeriesRuleDeleteTakesSibling(twoSources, "News", "tvg.news", 5));
  // A rule alone, pinned or not, has nothing to take.
  CHECK_FALSE(SeriesRuleDeleteTakesSibling(std::vector<SiblingRule>{{"News", "tvg.news", 5}}, "News", "tvg.news", 5));
  CHECK_FALSE(SeriesRuleDeleteTakesSibling(std::vector<SiblingRule>{{"News", "tvg.news", 0}}, "News", "tvg.news", 0));
}

TEST_CASE("IsSameSeriesRuleChannel treats every non-positive id on both sides as the same 'no channel'",
          "[TimerIdentity]")
{
  CHECK(IsSameSeriesRuleChannel(0, 0));
  CHECK(IsSameSeriesRuleChannel(-1, 0));
  CHECK_FALSE(IsSameSeriesRuleChannel(0, 5));
  CHECK_FALSE(IsSameSeriesRuleChannel(5, -1));
}

TEST_CASE("ShouldReplaceSeriesRuleOnEdit does not replace for an unsourced old rule or a non-positive source",
          "[TimerIdentity]")
{
  // An unsourced old rule is left to the title/tvg_id test: deleting it without a source would match the
  // new rule as well. Any non-positive source is "unpinned".
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("T", "v", 0, "T", "v", 5));
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("T", "v", -2, "T", "v", 5));
  CHECK(ShouldReplaceSeriesRuleOnEdit("T", "v", 5, "T", "v", 0));
  CHECK(ShouldReplaceSeriesRuleOnEdit("T", "v", 5, "T", "v", 6));
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("T", "v", 5, "T", "v", 5));
}

TEST_CASE("A series rule with no title is never deleted from Kodi", "[TimerIdentity]")
{
  // Dispatcharr's delete purges every upcoming recording of the rule's tvg_id when the title is empty (its
  // title filter is skipped `if title:`), whichever rule or timer made them; confirmed live 2026-10-13, where such a
  // delete answered removed: 2 for two recordings the rule had nothing to do with.
  CHECK_FALSE(IsSeriesRuleSafeToDeleteFromKodi(""));
}

TEST_CASE("A series rule with any title is safe to delete from Kodi", "[TimerIdentity]")
{
  CHECK(IsSeriesRuleSafeToDeleteFromKodi("Evening News"));
  CHECK(IsSeriesRuleSafeToDeleteFromKodi("x"));
  // The server tests the title for truthiness, so a title that is only whitespace is truthy there and filters on the
  // exact string, which matches no recording: nothing extra is purged, and refusing it would only strand the rule.
  CHECK(IsSeriesRuleSafeToDeleteFromKodi(" "));
  CHECK(IsSeriesRuleSafeToDeleteFromKodi("\xC2\xA0"));
}

TEST_CASE("The refusal applies to the old title of an edit that changes a rule's identity", "[TimerIdentity]")
{
  // An edit of a rule with no title that gives it a search text is a new identity, so the old rule would have to be
  // deleted afterwards; the same edit of a titled rule is safe to complete.
  CHECK(ShouldReplaceSeriesRuleOnEdit("", "tvg", 0, "Typed", "tvg", 0));
  CHECK_FALSE(IsSeriesRuleSafeToDeleteFromKodi(""));
  CHECK(ShouldReplaceSeriesRuleOnEdit("Old", "tvg", 0, "New", "tvg", 0));
  CHECK(IsSeriesRuleSafeToDeleteFromKodi("Old"));
  // An edit that keeps the identity (same empty title, same tvg_id) replaces nothing, so there is nothing to refuse.
  CHECK_FALSE(ShouldReplaceSeriesRuleOnEdit("", "tvg", 0, "", "tvg", 0));
}

// DecideSeriesRuleDelete / PlanSeriesRuleEdit: DeleteSeriesTimer()'s and UpdateSeriesTimer()'s decision ladders, moved
// out of PVRDispatcharr.cpp unchanged. The glue harness's `functional` scenario drives the same cases end to end.

TEST_CASE("DecideSeriesRuleDelete checks the refusals in order", "[TimerIdentity]")
{
  struct Row
  {
    bool ambiguous;
    bool foundInCache;
    const char* title;
    bool takesSibling;
    SeriesRuleDeleteAction expected;
  };
  const Row rows[] = {
      // An ambiguous index wins over everything: which rule Kodi means is unknown.
      {true, false, "News", false, SeriesRuleDeleteAction::kRefuseAmbiguous},
      {true, false, "", true, SeriesRuleDeleteAction::kRefuseAmbiguous},
      // Not in the cache: never delete by a guessed identity, whatever the title.
      {false, false, "News", false, SeriesRuleDeleteAction::kRefuseNotInCache},
      {false, false, "", true, SeriesRuleDeleteAction::kRefuseNotInCache},
      // No title comes before the sibling check.
      {false, true, "", false, SeriesRuleDeleteAction::kRefuseNoTitle},
      {false, true, "", true, SeriesRuleDeleteAction::kRefuseNoTitle},
      {false, true, "News", true, SeriesRuleDeleteAction::kRefuseTakesSibling},
      {false, true, "News", false, SeriesRuleDeleteAction::kDelete},
      // A whitespace title is safe (see IsSeriesRuleSafeToDeleteFromKodi()).
      {false, true, " ", false, SeriesRuleDeleteAction::kDelete},
  };
  for (const Row& row : rows)
  {
    CAPTURE(row.ambiguous, row.foundInCache, row.title, row.takesSibling);
    CHECK(DecideSeriesRuleDelete(row.ambiguous, row.foundInCache, row.title, row.takesSibling) == row.expected);
  }
}

TEST_CASE("PlanSeriesRuleEdit refuses an ambiguous index and the re-key of a rule with no title", "[TimerIdentity]")
{
  struct Row
  {
    bool ambiguous;
    bool foundOldRule;
    const char* oldTitle;
    const char* oldTvgId;
    int oldSource;
    const char* newTitle;
    const char* newTvgId;
    int newSource;
    SeriesRuleEditAction expected;
    bool replaces;
  };
  const Row rows[] = {
      // Ambiguous: refused, nothing replaced (the old fields are empty then, as the caller leaves them).
      {true, false, "", "", 0, "News", "tvg", 0, SeriesRuleEditAction::kRefuseAmbiguous, false},
      // Ambiguous wins over the re-key refusal even with an old rule that would trip it.
      {true, true, "", "tvg", 0, "Typed", "tvg", 0, SeriesRuleEditAction::kRefuseAmbiguous, false},
      // No cached rule (the channel-derived identity): saved, nothing to replace even if it differs.
      {false, false, "", "", 0, "News", "tvg", 0, SeriesRuleEditAction::kSave, false},
      // Same identity: an in-place upsert.
      {false, true, "News", "tvg", 0, "News", "tvg", 0, SeriesRuleEditAction::kSave, false},
      {false, true, "", "tvg", 0, "", "tvg", 0, SeriesRuleEditAction::kSave, false},
      // A new title or tvg_id: saved, then the old rule replaced.
      {false, true, "News", "tvg", 0, "Late News", "tvg", 0, SeriesRuleEditAction::kSave, true},
      {false, true, "News", "tvg", 0, "News", "tvg.other", 0, SeriesRuleEditAction::kSave, true},
      // A pinned rule moved to another source is a new identity too.
      {false, true, "News", "tvg", 5, "News", "tvg", 0, SeriesRuleEditAction::kSave, true},
      // An unsourced rule given a source is not (the delete would match the new rule).
      {false, true, "News", "tvg", 0, "News", "tvg", 5, SeriesRuleEditAction::kSave, false},
      // Re-keying a rule with no title: refused before the create.
      {false, true, "", "tvg", 0, "Typed", "tvg", 0, SeriesRuleEditAction::kRefuseRekeyWithoutTitle, false},
      {false, true, "", "tvg", 0, "", "tvg.other", 0, SeriesRuleEditAction::kRefuseRekeyWithoutTitle, false},
  };
  for (const Row& row : rows)
  {
    CAPTURE(row.ambiguous, row.foundOldRule, row.oldTitle, row.oldTvgId, row.oldSource, row.newTitle, row.newTvgId,
            row.newSource);
    const SeriesRuleEditPlan plan = PlanSeriesRuleEdit(row.ambiguous, row.foundOldRule, row.oldTitle, row.oldTvgId,
                                                       row.oldSource, row.newTitle, row.newTvgId, row.newSource);
    CHECK(plan.action == row.expected);
    CHECK(plan.replacesOldRule == row.replaces);
  }
}

// End times further apart than a 32-bit time_t holds (one clamped to the floor): the subtraction overflowed
// (docs/CLOSED_ITEMS.md, "Windows (and 32-bit) parse a pre-1970 (pre-1901) date to a floor that later subtractions
// overflow").
TEST_CASE("ComputeRecordingExtendMinutes takes end times at the parse bounds without overflowing", "[TimerIdentity]")
{
  const time_t now = 1791072000;
  int minutes = 0;
  REQUIRE(ComputeRecordingExtendMinutes(kEarliestRepresentableTime, now, minutes));
  CHECK(minutes > 0);
  REQUIRE(ComputeRecordingExtendMinutes(kEarliestRepresentableTime, kLatestRepresentableTime, minutes));
  CHECK(minutes > 0);
  CHECK_FALSE(ComputeRecordingExtendMinutes(now, kEarliestRepresentableTime, minutes));
  REQUIRE(ComputeRecordingExtendMinutes(now, now + 61, minutes));
  CHECK(minutes == 2);
}

// The 2026-12-18 test-effectiveness sweep: boundary values no case above used.
TEST_CASE("ShouldReplaceSeriesRuleOnEdit treats EPG source 1 as pinned", "[TimerIdentity]")
{
  CHECK(ShouldReplaceSeriesRuleOnEdit("News", "tvg.news", 1, "News", "tvg.news", 0));
}

TEST_CASE("ComputeRecordingExtendMinutes converts an hour to 60 minutes", "[TimerIdentity]")
{
  int extraMinutes = 0;
  CHECK(ComputeRecordingExtendMinutes(1000, 1000 + 3600, extraMinutes));
  CHECK(extraMinutes == 60);
}
