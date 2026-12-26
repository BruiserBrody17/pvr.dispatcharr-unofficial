#include "RecordingPlayState.h"

#include <catch2/catch_test_macros.hpp>

using namespace dispatcharr;

namespace
{
constexpr time_t kStart = 1767225600;
constexpr time_t kNow = 1767300000;
} // namespace

TEST_CASE("play state survives a serialize/parse round trip", "[RecordingPlayState]")
{
  RecordingPlayStateMap states;
  REQUIRE(SetRecordingPosition(states, 12, kStart, 1234, kNow));
  REQUIRE(SetRecordingPlayCount(states, 40, kStart + 60, 2, kNow + 5));

  RecordingPlayStateMap parsed;
  REQUIRE(ParseRecordingPlayStates(SerializeRecordingPlayStates(states), parsed));
  REQUIRE(parsed.size() == 2);
  CHECK(parsed[12].recordingStartTime == kStart);
  CHECK(parsed[12].positionSeconds == 1234);
  CHECK(parsed[12].playCount == 0);
  CHECK(parsed[12].changedAt == kNow);
  CHECK(parsed[40].playCount == 2);
  CHECK(parsed[40].positionSeconds == 0);
}

TEST_CASE("the count and the position are set independently", "[RecordingPlayState]")
{
  RecordingPlayStateMap states;
  SetRecordingPosition(states, 12, kStart, 600, kNow);
  SetRecordingPlayCount(states, 12, kStart, 1, kNow);
  auto state = LookupRecordingPlayState(states, 12, kStart);
  CHECK(state.positionSeconds == 600);
  CHECK(state.playCount == 1);
  SetRecordingPosition(states, 12, kStart, 0, kNow);
  state = LookupRecordingPlayState(states, 12, kStart);
  CHECK(state.positionSeconds == 0);
  CHECK(state.playCount == 1);
}

TEST_CASE("only a change asks for a save", "[RecordingPlayState]")
{
  RecordingPlayStateMap states;
  CHECK_FALSE(SetRecordingPosition(states, 12, kStart, 0, kNow)); // nothing remembered, nothing to clear
  CHECK_FALSE(SetRecordingPlayCount(states, 12, kStart, 0, kNow));
  CHECK(SetRecordingPosition(states, 12, kStart, 600, kNow));
  CHECK_FALSE(SetRecordingPosition(states, 12, kStart, 600, kNow + 60));
  CHECK(SetRecordingPosition(states, 12, kStart, 601, kNow + 60));
}

TEST_CASE("an entry with nothing left is dropped, and Kodi's negative position is none", "[RecordingPlayState]")
{
  RecordingPlayStateMap states;
  SetRecordingPosition(states, 12, kStart, 600, kNow);
  CHECK(SetRecordingPosition(states, 12, kStart, -1, kNow));
  CHECK(states.empty());
  CHECK_FALSE(SetRecordingPlayCount(states, 12, kStart, -1, kNow));
  CHECK(states.empty());
}

TEST_CASE("another recording under the same id inherits nothing", "[RecordingPlayState]")
{
  RecordingPlayStateMap states;
  SetRecordingPosition(states, 12, kStart, 600, kNow);
  SetRecordingPlayCount(states, 12, kStart, 3, kNow);
  const auto other = LookupRecordingPlayState(states, 12, kStart + 86400);
  CHECK(other.positionSeconds == 0);
  CHECK(other.playCount == 0);
  // Its own first state replaces the old entry whole.
  CHECK(SetRecordingPosition(states, 12, kStart + 86400, 30, kNow));
  CHECK(LookupRecordingPlayState(states, 12, kStart + 86400).playCount == 0);
  CHECK(LookupRecordingPlayState(states, 12, kStart + 86400).positionSeconds == 30);
  CHECK(LookupRecordingPlayState(states, 12, kStart).playCount == 0);
}

TEST_CASE("a recording without an id or a start time is not remembered", "[RecordingPlayState]")
{
  RecordingPlayStateMap states;
  CHECK_FALSE(SetRecordingPosition(states, 0, kStart, 600, kNow));
  CHECK_FALSE(SetRecordingPosition(states, 12, 0, 600, kNow));
  CHECK_FALSE(SetRecordingPlayCount(states, -1, kStart, 1, kNow));
  CHECK(states.empty());
}

TEST_CASE("the cap gives up the entry unchanged for longest", "[RecordingPlayState]")
{
  RecordingPlayStateMap states;
  for (int id = 1; id <= static_cast<int>(kMaxRecordingPlayStates); ++id)
    SetRecordingPosition(states, id, kStart, 60, kNow + id);
  SetRecordingPosition(states, 1, kStart, 61, kNow + 100000); // the oldest is used again
  CHECK(SetRecordingPosition(states, 999999, kStart, 60, kNow + 100001));
  CHECK(states.size() == kMaxRecordingPlayStates);
  CHECK(states.count(1) == 1);
  CHECK(states.count(2) == 0);
  CHECK(states.count(999999) == 1);
}

TEST_CASE("unreadable play state yields an empty map and false", "[RecordingPlayState]")
{
  RecordingPlayStateMap parsed;
  for (const char* text : {"", "not json", "[]", "{\"version\":1,\"recordings\":[{\"id\":",
                           "{\"version\":2,\"recordings\":[]}", "{\"version\":1}"})
  {
    parsed[1] = {kStart, 1, 1, kNow};
    CHECK_FALSE(ParseRecordingPlayStates(text, parsed));
    CHECK(parsed.empty());
  }
  CHECK(ParseRecordingPlayStates("{\"version\":1,\"recordings\":[]}", parsed));
}

TEST_CASE("a malformed play state entry is skipped and the rest kept", "[RecordingPlayState]")
{
  RecordingPlayStateMap parsed;
  REQUIRE(ParseRecordingPlayStates("{\"version\":1,\"recordings\":[\"junk\",{\"id\":0,\"recording_start\":5,"
                                   "\"position\":9},{\"id\":3,\"position\":9},{\"id\":4,\"recording_start\":5,"
                                   "\"position\":-9,\"play_count\":\"x\"},{\"id\":5,\"recording_start\":5,"
                                   "\"position\":9,\"play_count\":-2}]}",
                                   parsed));
  REQUIRE(parsed.size() == 1);
  CHECK(parsed[5].positionSeconds == 9);
  CHECK(parsed[5].playCount == 0);
}

TEST_CASE("the file's play state is added to what was set before it could be read", "[RecordingPlayState]")
{
  RecordingPlayStateMap stored;
  SetRecordingPlayCount(stored, 1, kStart, 2, kNow); // only here
  SetRecordingPlayCount(stored, 2, kStart, 2, kNow); // a position set since
  SetRecordingPosition(stored, 2, kStart, 600, kNow);
  SetRecordingPosition(stored, 3, kStart, 600, kNow); // played to its end since
  SetRecordingPlayCount(stored, 4, kStart, 9, kNow);  // another recording has the id now
  SetRecordingPlayCount(stored, 6, kStart, 1, kNow);  // marked and unmarked since: a 0 may be Kodi's own
  RecordingPlayStateMap states;
  SetRecordingPlayCount(states, 6, kStart, 1, kNow + 4);
  SetRecordingPlayCount(states, 6, kStart, 0, kNow + 5);
  SetRecordingPosition(states, 2, kStart, 30, kNow + 5);
  SetRecordingPlayCount(states, 3, kStart, 1, kNow + 5);
  SetRecordingPosition(states, 4, kStart + 86400, 30, kNow + 5);
  SetRecordingPosition(states, 5, kStart, 40, kNow + 5);

  MergeStoredPlayStates(states, stored);

  REQUIRE(states.size() == 6);
  CHECK(LookupRecordingPlayState(states, 6, kStart).playCount == 1);
  CHECK(LookupRecordingPlayState(states, 1, kStart).playCount == 2);
  CHECK(LookupRecordingPlayState(states, 2, kStart).playCount == 2);
  CHECK(LookupRecordingPlayState(states, 2, kStart).positionSeconds == 30);
  CHECK(LookupRecordingPlayState(states, 2, kStart).changedAt == kNow + 5);
  CHECK(LookupRecordingPlayState(states, 3, kStart).playCount == 1);
  CHECK(LookupRecordingPlayState(states, 3, kStart).positionSeconds == 0);
  CHECK(LookupRecordingPlayState(states, 4, kStart + 86400).playCount == 0);
  CHECK(LookupRecordingPlayState(states, 4, kStart + 86400).positionSeconds == 30);
  CHECK(LookupRecordingPlayState(states, 5, kStart).positionSeconds == 40);
}

TEST_CASE("adding the file's play state keeps to the cap", "[RecordingPlayState]")
{
  RecordingPlayStateMap stored;
  for (int id = 1; id <= static_cast<int>(kMaxRecordingPlayStates); ++id)
    SetRecordingPosition(stored, id, kStart, 60, kNow + id);
  RecordingPlayStateMap states;
  SetRecordingPosition(states, 999999, kStart, 60, kNow + 100000);
  MergeStoredPlayStates(states, stored);
  CHECK(states.size() == kMaxRecordingPlayStates);
  CHECK(states.count(1) == 0);
  CHECK(states.count(999999) == 1);
}
