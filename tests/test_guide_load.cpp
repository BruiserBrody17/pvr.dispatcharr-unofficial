#include "GuideLoad.h"

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace dispatcharr;

namespace
{
constexpr time_t kNow = 1000000;

EpgEntry Entry(time_t start, time_t end)
{
  EpgEntry entry;
  entry.startTime = start;
  entry.endTime = end;
  return entry;
}

Channel MakeChannel(int id, double number)
{
  Channel ch;
  ch.id = id;
  ch.channelNumber = number;
  return ch;
}
} // namespace

TEST_CASE("ShouldKeepHeldGuide refuses an empty guide while the held one has programmes to come", "[GuideLoad]")
{
  GuideMap held;
  held["1"].push_back(Entry(kNow - 7200, kNow - 3600));
  held["2"].push_back(Entry(kNow - 60, kNow + 60));
  CHECK(ShouldKeepHeldGuide(held, {}, kNow));

  // Channel ids with nothing under them are as empty as no ids at all.
  GuideMap idsOnly;
  idsOnly["1"];
  CHECK(ShouldKeepHeldGuide(held, idsOnly, kNow));
}

TEST_CASE("ShouldKeepHeldGuide takes any guide with a programme", "[GuideLoad]")
{
  GuideMap held, fetched;
  held["1"].push_back(Entry(kNow, kNow + 60));
  fetched["9"].push_back(Entry(kNow - 120, kNow - 60));
  CHECK_FALSE(ShouldKeepHeldGuide(held, fetched, kNow));
}

TEST_CASE("ShouldKeepHeldGuide takes an empty guide when nothing held is still to come", "[GuideLoad]")
{
  CHECK_FALSE(ShouldKeepHeldGuide({}, {}, kNow));

  GuideMap agedOut;
  agedOut["1"].push_back(Entry(kNow - 3600, kNow));
  CHECK_FALSE(ShouldKeepHeldGuide(agedOut, {}, kNow));
}

TEST_CASE("SummariseGuideLoad tells the causes of an empty guide apart", "[GuideLoad]")
{
  const std::vector<Channel> channels = {MakeChannel(10, 1), MakeChannel(11, 2), MakeChannel(12, 3),
                                         MakeChannel(13, 3)};
  const auto shared = FindAmbiguousChannelNumbers(channels);
  GuideMap guide;
  guide["1"].push_back(Entry(kNow, kNow + 60));
  guide["1"].push_back(Entry(kNow + 60, kNow + 120));
  guide["2"];
  guide["3"].push_back(Entry(kNow, kNow + 60));

  const GuideLoadSummary normal = SummariseGuideLoad(guide, channels, shared);
  CHECK(normal.programmes == 3);
  CHECK(normal.guideIds == 2);
  CHECK(normal.channels == 4);
  CHECK(normal.channelsWithGuide == 1);
  CHECK(normal.channelsSharingNumber == 2);
  CHECK_FALSE(normal.LooksWrong());

  const GuideLoadSummary nothingSent = SummariseGuideLoad({}, channels, shared);
  CHECK(nothingSent.programmes == 0);
  CHECK(nothingSent.LooksWrong());

  GuideMap otherIds;
  otherIds["channel.one"].push_back(Entry(kNow, kNow + 60));
  const GuideLoadSummary noMatch = SummariseGuideLoad(otherIds, channels, shared);
  CHECK(noMatch.programmes == 1);
  CHECK(noMatch.channelsWithGuide == 0);
  CHECK(noMatch.LooksWrong());

  CHECK_FALSE(SummariseGuideLoad({}, {}, {}).LooksWrong());
}

TEST_CASE("DescribeSharedNumbers is ordered and bounded", "[GuideLoad]")
{
  CHECK(DescribeSharedNumbers({}) == "");
  CHECK(DescribeSharedNumbers({"10", "2", "5.1"}) == "2, 10, 5.1");
  CHECK(DescribeSharedNumbers({"4", "3", "2", "1"}, 2) == "1, 2 and 2 more");
}

namespace
{
// Four half-hour programmes, the first two over at kNow, with every field the comparison reads filled in.
std::vector<EpgEntry> SampleGuide()
{
  std::vector<EpgEntry> guide;
  for (int i = -2; i < 2; ++i)
  {
    EpgEntry entry = Entry(kNow + i * 1800, kNow + (i + 1) * 1800);
    entry.title = "Show " + std::to_string(i);
    entry.subtitle = "Episode";
    entry.description = "Plot";
    entry.firstAired = "2026-01-01";
    entry.categories = {"News", "Local"};
    EpgEntryExtras extras;
    extras.iconPath = "https://example.invalid/a.png";
    extras.cast = "Ann Actor";
    extras.director = "Dee Director";
    extras.writer = "Wes Writer";
    entry.extras.Set(std::move(extras));
    entry.year = 2026;
    entry.seasonNumber = 1;
    entry.episodeNumber = 2;
    guide.push_back(std::move(entry));
  }
  return guide;
}
} // namespace

TEST_CASE("HasChannelGuideChanged is false for the same guide, however much of it has aged out", "[GuideLoad]")
{
  const auto held = SampleGuide();
  CHECK_FALSE(HasChannelGuideChanged(held, held, kNow));
  CHECK_FALSE(HasChannelGuideChanged({}, {}, kNow));

  // The server's export drops a programme once it has ended (a programme ending exactly now has).
  auto fetched = held;
  fetched.erase(fetched.begin());
  CHECK_FALSE(HasChannelGuideChanged(held, fetched, kNow));
  fetched.erase(fetched.begin());
  CHECK_FALSE(HasChannelGuideChanged(held, fetched, kNow));
  // One dropped from between two that stayed, and a guide that has ended altogether.
  auto gap = held;
  gap.erase(gap.begin() + 1);
  CHECK_FALSE(HasChannelGuideChanged(held, gap, kNow));
  CHECK_FALSE(HasChannelGuideChanged(held, {}, kNow + 7200));
}

TEST_CASE("HasChannelGuideChanged sees a programme added, moved or taken away", "[GuideLoad]")
{
  const auto held = SampleGuide();

  auto longer = held;
  longer.push_back(Entry(kNow + 3600, kNow + 5400));
  CHECK(HasChannelGuideChanged(held, longer, kNow));
  CHECK(HasChannelGuideChanged({}, held, kNow));

  // More past programmes than before: a channel's catch-up window grew.
  auto earlier = held;
  earlier.insert(earlier.begin(), Entry(kNow - 5400, kNow - 3600));
  CHECK(HasChannelGuideChanged(held, earlier, kNow));

  // Gone though still running or still to come: the first, the last, all of them.
  auto noCurrent = held;
  noCurrent.erase(noCurrent.begin() + 2);
  CHECK(HasChannelGuideChanged(held, noCurrent, kNow));
  auto noLast = held;
  noLast.pop_back();
  CHECK(HasChannelGuideChanged(held, noLast, kNow));
  CHECK(HasChannelGuideChanged(held, {}, kNow));

  // An edit to a programme that has ended still counts: Kodi shows past programmes too.
  auto editedPast = held;
  editedPast[0].title = "Corrected";
  CHECK(HasChannelGuideChanged(held, editedPast, kNow));

  auto swapped = held;
  std::swap(swapped[2], swapped[3]);
  CHECK(HasChannelGuideChanged(held, swapped, kNow));
}

TEST_CASE("HasChannelGuideChanged sees a change in any one field of a programme", "[GuideLoad]")
{
  const auto extrasWith = [](std::string EpgEntryExtras::*field)
  {
    return [field](EpgEntry& e)
    {
      EpgEntryExtras extras = *e.extras.Get();
      extras.*field = "Other";
      e.extras.Set(std::move(extras));
    };
  };
  const std::vector<std::pair<const char*, std::function<void(EpgEntry&)>>> edits = {
      {"title", [](EpgEntry& e) { e.title = "Other"; }},
      {"subtitle", [](EpgEntry& e) { e.subtitle = "Other"; }},
      {"description", [](EpgEntry& e) { e.description = "Other"; }},
      {"firstAired", [](EpgEntry& e) { e.firstAired = "2025"; }},
      {"categories", [](EpgEntry& e) { e.categories.pop_back(); }},
      {"startTime", [](EpgEntry& e) { e.startTime += 60; }},
      {"endTime", [](EpgEntry& e) { e.endTime += 60; }},
      {"year", [](EpgEntry& e) { e.year = 2025; }},
      {"seasonNumber", [](EpgEntry& e) { e.seasonNumber = 3; }},
      {"episodeNumber", [](EpgEntry& e) { e.episodeNumber = 3; }},
      {"isNew", [](EpgEntry& e) { e.isNew = true; }},
      {"isPremiere", [](EpgEntry& e) { e.isPremiere = true; }},
      {"isLive", [](EpgEntry& e) { e.isLive = true; }},
      {"iconPath", extrasWith(&EpgEntryExtras::iconPath)},
      {"cast", extrasWith(&EpgEntryExtras::cast)},
      {"director", extrasWith(&EpgEntryExtras::director)},
      {"writer", extrasWith(&EpgEntryExtras::writer)},
      {"no extras", [](EpgEntry& e) { e.extras.Set(EpgEntryExtras()); }},
  };
  const auto held = SampleGuide();
  for (const auto& [field, edit] : edits)
  {
    INFO("field " << field);
    auto fetched = held;
    edit(fetched.back());
    CHECK(HasChannelGuideChanged(held, fetched, kNow));
    CHECK(HasChannelGuideChanged(fetched, held, kNow));
  }
}

TEST_CASE("GuideKeysInLineupOrder keeps the channel order and leaves a shared number without a key", "[GuideLoad]")
{
  const std::vector<Channel> channels = {MakeChannel(30, 2), MakeChannel(10, 5), MakeChannel(20, 5),
                                         MakeChannel(5, 5.1)};
  const auto keys = GuideKeysInLineupOrder(channels, FindAmbiguousChannelNumbers(channels));
  const std::vector<std::pair<int, std::string>> expected = {{30, "2"}, {10, ""}, {20, ""}, {5, "5.1"}};
  CHECK(keys == expected);
}

TEST_CASE("ShouldTellChannelGuide tells of a changed guide, a new channel and one answered from another key",
          "[GuideLoad]")
{
  GuideMap held, guide;
  held["1"] = held["2"] = guide["1"] = guide["2"] = SampleGuide();
  guide["2"].back().title = "Other";
  const std::unordered_map<int, std::string> before = {{10, "1"}, {11, "2"}, {12, "3"}, {13, ""}};

  CHECK_FALSE(ShouldTellChannelGuide(10, "1", before, held, guide, kNow));
  CHECK(ShouldTellChannelGuide(11, "2", before, held, guide, kNow));
  // No programmes before or now.
  CHECK_FALSE(ShouldTellChannelGuide(12, "3", before, held, guide, kNow));
  // Refused a guide before and still.
  CHECK_FALSE(ShouldTellChannelGuide(13, "", before, held, guide, kNow));
  // Not in the lineup at the last load; its number shared then, or shared only now.
  CHECK(ShouldTellChannelGuide(14, "1", before, held, guide, kNow));
  CHECK(ShouldTellChannelGuide(13, "1", before, held, guide, kNow));
  CHECK(ShouldTellChannelGuide(10, "", before, held, guide, kNow));
  // The guide was dropped by a renumbering, so there is nothing to compare with.
  CHECK(ShouldTellChannelGuide(10, "1", before, {}, guide, kNow));
}

TEST_CASE("IsWholeGuideAsk tells Kodi's update of a channel from its lookup of one programme", "[GuideLoad]")
{
  // The smallest update: no past days, one future day.
  CHECK(IsWholeGuideAsk(kNow, kNow + 86400));
  CHECK(IsWholeGuideAsk(kNow - 86400, kNow + 3 * 86400));
  CHECK_FALSE(IsWholeGuideAsk(kNow, kNow + 86399));
  CHECK_FALSE(IsWholeGuideAsk(kNow, kNow + 1800));
}

TEST_CASE("GuideRepeatDueAt waits for quiet once Kodi has loaded and after each channel it takes", "[GuideLoad]")
{
  using Clock = std::chrono::steady_clock;
  const Clock::time_point came{std::chrono::hours(5)};
  const auto loaded = came + std::chrono::seconds(40);
  CHECK(GuideRepeatDueAt(came, loaded, {}) == loaded + kGuideRepeatQuiet);
  // Taken before Kodi's manager started, so it says nothing about its first pass.
  CHECK(GuideRepeatDueAt(came, loaded, came - std::chrono::seconds(1)) == loaded + kGuideRepeatQuiet);
  const auto last = loaded + std::chrono::minutes(3);
  CHECK(GuideRepeatDueAt(came, loaded, last) == last + kGuideRepeatQuiet);
  // Something else asked for the amounts before Kodi came for the channels.
  CHECK(GuideRepeatDueAt(came, came - std::chrono::seconds(30), {}) == came + kGuideRepeatQuiet);
}

TEST_CASE("GuideRepeatDueAt gives Kodi a bounded time to finish loading", "[GuideLoad]")
{
  using Clock = std::chrono::steady_clock;
  const Clock::time_point came{std::chrono::hours(5)};
  CHECK(GuideRepeatDueAt(came, {}, {}) == came + kGuideRepeatMaxLoad);
  CHECK(GuideRepeatDueAt(came, {}, came + std::chrono::seconds(20)) == came + kGuideRepeatMaxLoad);
  const auto last = came + kGuideRepeatMaxLoad;
  CHECK(GuideRepeatDueAt(came, {}, last) == last + kGuideRepeatQuiet);
}

TEST_CASE("GuideAsksToRepeat names the discarded channels Kodi has not come for, in lineup order", "[GuideLoad]")
{
  const std::vector<Channel> channels = {MakeChannel(30, 1), MakeChannel(10, 2), MakeChannel(20, 3),
                                         MakeChannel(40, 4)};
  // 20 has been taken since, 40 was asked for only after the start, 99 has left the lineup.
  CHECK(GuideAsksToRepeat(channels, {10, 20, 30, 99}, {10, 30, 40, 99}) == std::vector<int>{30, 10});
  CHECK(GuideAsksToRepeat(channels, {}, {10, 30}).empty());
}
