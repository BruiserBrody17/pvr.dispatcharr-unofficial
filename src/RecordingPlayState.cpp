#include "RecordingPlayState.h"

#include "JsonFieldUtil.h"
#include "JsonResponse.h"

#include <nlohmann/json.hpp>

#include <algorithm>

namespace dispatcharr
{

namespace
{
constexpr int kFormatVersion = 1;

void DropLeastRecentlyChanged(RecordingPlayStateMap& states)
{
  states.erase(std::min_element(states.begin(), states.end(),
                                [](const auto& a, const auto& b) { return a.second.changedAt < b.second.changedAt; }));
}

bool Store(RecordingPlayStateMap& states, int recordingId, RecordingPlayState state, time_t now)
{
  const auto it = states.find(recordingId);
  if (state.playCount == 0 && state.positionSeconds == 0)
  {
    if (it == states.end())
      return false;
    states.erase(it);
    return true;
  }
  if (it != states.end() && it->second.recordingStartTime == state.recordingStartTime &&
      it->second.playCount == state.playCount && it->second.positionSeconds == state.positionSeconds)
    return false;
  if (it == states.end() && states.size() >= kMaxRecordingPlayStates)
    DropLeastRecentlyChanged(states);
  state.changedAt = now;
  states[recordingId] = state;
  return true;
}
} // namespace

std::string SerializeRecordingPlayStates(const RecordingPlayStateMap& states)
{
  nlohmann::json entries = nlohmann::json::array();
  for (const auto& [id, state] : states)
  {
    entries.push_back({{"id", id},
                       {"recording_start", static_cast<long long>(state.recordingStartTime)},
                       {"play_count", state.playCount},
                       {"position", state.positionSeconds},
                       {"changed", static_cast<long long>(state.changedAt)}});
  }
  return DumpJson(nlohmann::json({{"version", kFormatVersion}, {"recordings", entries}}));
}

bool ParseRecordingPlayStates(const std::string& text, RecordingPlayStateMap& out)
{
  out.clear();
  nlohmann::json doc = ParseJsonOrDiscarded(text);
  if (!doc.is_object() || FieldOr(doc, "version", 0) != kFormatVersion || !doc.contains("recordings") ||
      !doc["recordings"].is_array())
    return false;

  for (const auto& entry : doc["recordings"])
  {
    if (out.size() >= kMaxRecordingPlayStates)
      break;
    if (!entry.is_object())
      continue;
    const int id = FieldOr(entry, "id", 0);
    RecordingPlayState state;
    state.recordingStartTime = static_cast<time_t>(FieldOr<long long>(entry, "recording_start", 0));
    state.playCount = std::max(0, FieldOr(entry, "play_count", 0));
    state.positionSeconds = std::max(0, FieldOr(entry, "position", 0));
    state.changedAt = static_cast<time_t>(FieldOr<long long>(entry, "changed", 0));
    if (id <= 0 || state.recordingStartTime <= 0 || (state.playCount == 0 && state.positionSeconds == 0))
      continue;
    out[id] = state;
  }
  return true;
}

bool SetRecordingPlayCount(RecordingPlayStateMap& states, int recordingId, time_t recordingStartTime, int playCount,
                           time_t now)
{
  if (recordingId <= 0 || recordingStartTime <= 0)
    return false;
  RecordingPlayState state = LookupRecordingPlayState(states, recordingId, recordingStartTime);
  state.recordingStartTime = recordingStartTime;
  state.playCount = std::max(0, playCount);
  return Store(states, recordingId, state, now);
}

bool SetRecordingPosition(RecordingPlayStateMap& states, int recordingId, time_t recordingStartTime,
                          int positionSeconds, time_t now)
{
  if (recordingId <= 0 || recordingStartTime <= 0)
    return false;
  RecordingPlayState state = LookupRecordingPlayState(states, recordingId, recordingStartTime);
  state.recordingStartTime = recordingStartTime;
  state.positionSeconds = std::max(0, positionSeconds);
  return Store(states, recordingId, state, now);
}

void MergeStoredPlayStates(RecordingPlayStateMap& states, const RecordingPlayStateMap& stored)
{
  for (const auto& [id, old] : stored)
  {
    const auto [it, added] = states.emplace(id, old);
    if (!added && it->second.recordingStartTime == old.recordingStartTime)
      it->second.playCount = std::max(it->second.playCount, old.playCount);
  }
  while (states.size() > kMaxRecordingPlayStates)
    DropLeastRecentlyChanged(states);
}

RecordingPlayState LookupRecordingPlayState(const RecordingPlayStateMap& states, int recordingId,
                                            time_t recordingStartTime)
{
  const auto it = states.find(recordingId);
  if (it == states.end() || it->second.recordingStartTime != recordingStartTime)
    return {};
  return it->second;
}

} // namespace dispatcharr
