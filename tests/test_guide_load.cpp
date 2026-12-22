#include "GuideLoad.h"

#include <catch2/catch_test_macros.hpp>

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
