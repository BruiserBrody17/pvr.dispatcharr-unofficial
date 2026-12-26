#pragma once

#include <cstddef>
#include <ctime>
#include <map>
#include <string>

namespace dispatcharr
{

// How often each recording was watched and where playback stopped, kept by the addon rather than by Kodi.
//
// Kodi's own store files both under a path built from the recording's title, episode, channel name and start time, and
// reads them once, when it first sees the recording. A rename, or Dispatcharr filling in the title or episode later,
// changes that path, so the state was gone after the next Kodi restart (docs/CLOSED_ITEMS.md, "Recordings carry no
// channel name, and Kodi keys their resume state on a path that changes"). Persisted as a small JSON file in the
// addon's own user directory, saved at every change.
struct RecordingPlayState
{
  // The recording's start time. A mismatch means the id belongs to another recording now (a database reset, or another
  // server). It no longer changes once the recording has begun, except that Dispatcharr before 0.35.1 moved it to the
  // time of an edit made while recording; the state is then lost, as it was in Kodi's own store.
  time_t recordingStartTime = 0;
  int playCount = 0;
  // Seconds into the recording; 0 is no resume point.
  int positionSeconds = 0;
  // When this entry last changed, to tell which one to give up at the cap.
  time_t changedAt = 0;
};

using RecordingPlayStateMap = std::map<int, RecordingPlayState>;

// Entries are never dropped because their recording is missing from a list: Dispatcharr answers with an empty one while
// its database is being restored, and unlike a guide link this cannot be found again. The cap bounds the file instead.
constexpr std::size_t kMaxRecordingPlayStates = 5000;

std::string SerializeRecordingPlayStates(const RecordingPlayStateMap& states);

// Parses what SerializeRecordingPlayStates() wrote. False, with `out` empty, for anything else; a malformed entry is
// skipped and the rest kept.
bool ParseRecordingPlayStates(const std::string& text, RecordingPlayStateMap& out);

// Each returns true when it changed the map, i.e. when it needs saving. An entry of another recording under the same id
// is replaced whole, and one with nothing left to remember is dropped. A negative value (Kodi's "no resume point") is
// 0.
bool SetRecordingPlayCount(RecordingPlayStateMap& states, int recordingId, time_t recordingStartTime, int playCount,
                           time_t now);
bool SetRecordingPosition(RecordingPlayStateMap& states, int recordingId, time_t recordingStartTime,
                          int positionSeconds, time_t now);

// Adds what the file held to what was set before it could be read. For a recording in both, what was set since is
// newer, except that a play count of 0 only says that nobody set one: the higher count stays. A position of 0 beside a
// play count is taken for Kodi's end of playback, so the file's older one goes; a count raised in Kodi's edit dialog
// looks the same and costs the resume point.
void MergeStoredPlayStates(RecordingPlayStateMap& states, const RecordingPlayStateMap& stored);

// What is remembered for this recording; zeros when nothing is, or when the entry is another recording's.
RecordingPlayState LookupRecordingPlayState(const RecordingPlayStateMap& states, int recordingId,
                                            time_t recordingStartTime);

} // namespace dispatcharr
