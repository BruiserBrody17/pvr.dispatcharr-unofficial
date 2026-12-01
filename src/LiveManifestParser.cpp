#include "LiveManifestParser.h"

#include "JsonFieldUtil.h"
#include "JsonResponse.h"
#include "PluginUrlUtil.h"

#include <nlohmann/json.hpp>

namespace dispatcharr
{

namespace
{
// Same generous per-segment ceiling as M3u8SegmentParser's own #EXTINF
// clamp (see its own comment) -- kept in sync deliberately, not shared,
// since these two parsers cover unrelated JSON shapes from unrelated
// producers (this addon's own timeshift_buffer plugin here, vs. a
// Dispatcharr-server-generated HLS playlist there).
constexpr int64_t kMaxSegmentDurationMs = 86400000;
// A generous per-segment byte-size ceiling (1 TiB), added 2026-09-27, a
// 52nd-pass audit, fixing a real, confirmed gap found via a project-wide
// review, not reproduced live: unlike durationMs just below, byteSize
// had no upper bound at all before this, despite the exact same
// overflow risk this file's own comment on durationMs already
// documents -- AppendSegmentOffsets() (SegmentAppendOffsets.h) adds each
// entry's byteSize into the caller's own running cumulative total
// (totalBytesInOut += sizeBytes), and two sufficiently huge byteSize
// values summed is signed int64 overflow, undefined behavior in C++.
// No real HLS segment is ever legitimately anywhere near this large.
constexpr int64_t kMaxSegmentByteSize = 1099511627776; // 1 TiB
} // namespace

std::vector<LiveManifestSegmentEntry> ParseNewLiveManifestSegments(const nlohmann::json& segmentsArray,
                                                                   int64_t lastKnownSequence)
{
  std::vector<LiveManifestSegmentEntry> out;
  int64_t newestKept = lastKnownSequence;
  for (const nlohmann::json& seg : segmentsArray)
  {
    int64_t sequence = FieldOr<int64_t>(seg, "sequence", -1);
    if (sequence < 0 || sequence <= newestKept)
      continue;

    LiveManifestSegmentEntry entry;
    entry.filename = FieldOr<std::string>(seg, "filename", "");
    entry.byteSize = FieldOr<int64_t>(seg, "byte_size", 0);
    entry.durationMs = FieldOr<int64_t>(seg, "duration_ms", 0);
    if (entry.filename.empty() || entry.byteSize <= 0)
      continue; // malformed entry -- don't let it corrupt the caller's own cumulative offsets
    if (entry.byteSize > kMaxSegmentByteSize)
      entry.byteSize = kMaxSegmentByteSize;

    // A negative or absurdly large duration_ms (found via a project-wide
    // review, not reproduced live -- timeshift_buffer's own plugin.py is
    // the only realistic producer, and its own #EXTINF-derived
    // computation has no bound of its own either) would otherwise make
    // the caller's cumulative totalDurationMs non-monotonic, or, at the
    // extreme, contribute toward overflowing it -- clamp rather than
    // drop the whole entry, since its filename/byteSize can still be
    // perfectly valid.
    if (entry.durationMs < 0)
      entry.durationMs = 0;
    else if (entry.durationMs > kMaxSegmentDurationMs)
      entry.durationMs = kMaxSegmentDurationMs;

    entry.sequence = sequence;
    newestKept = sequence;
    out.push_back(std::move(entry));
  }
  return out;
}

int64_t OldestLiveManifestSequence(const nlohmann::json& segmentsArray)
{
  int64_t oldest = -1;
  for (const nlohmann::json& seg : segmentsArray)
  {
    const int64_t sequence = FieldOr<int64_t>(seg, "sequence", -1);
    if (sequence >= 0 && (oldest < 0 || sequence < oldest))
      oldest = sequence;
  }
  return oldest;
}

bool IsValidManifestRouteName(const std::string& name)
{
  if (name.empty() || name.size() > 64 || name.front() == '.')
    return false;
  for (const char c : name)
  {
    const bool ok =
        (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    if (!ok)
      return false;
  }
  return name.find("..") == std::string::npos;
}

bool ReadStartAnswerManifestRoute(const nlohmann::json& result, std::string& routePrefixOut, std::string& routeNameOut)
{
  std::string routePrefix = FieldOr<std::string>(result, "segment_route_prefix", "");
  std::string routeName = FieldOr<std::string>(result, "manifest_route_name", "");
  if (!IsValidTimeshiftRoute(routePrefix) || !IsValidManifestRouteName(routeName))
    return false;
  routePrefixOut = std::move(routePrefix);
  routeNameOut = std::move(routeName);
  return true;
}

bool WrapManifestRouteAnswer(bool transferOk, long httpStatus, const std::string& body, nlohmann::json& envelopeOut)
{
  if (!transferOk || httpStatus != 200)
    return false;
  nlohmann::json parsed;
  std::string parseError;
  if (!ParseJsonResponseBody(body, parsed, parseError) || !parsed.is_object())
    return false;
  const auto status = parsed.find("status");
  if (status == parsed.end() || !status->is_string())
    return false;
  envelopeOut = nlohmann::json::object();
  envelopeOut["success"] = true;
  envelopeOut["result"] = std::move(parsed);
  return true;
}

namespace
{
std::string WithoutWeakPrefix(const std::string& etag)
{
  return etag.compare(0, 2, "W/") == 0 ? etag.substr(2) : etag;
}
} // namespace

ManifestRouteOutcome ClassifyManifestRouteResponse(bool transferOk, long httpStatus, const std::string& sentEtag,
                                                   const std::string& answeredEtag)
{
  if (!transferOk)
    return ManifestRouteOutcome::Failed;
  if (httpStatus == 200)
    return ManifestRouteOutcome::Answered;
  if (httpStatus == 304 && !sentEtag.empty() &&
      (answeredEtag.empty() || WithoutWeakPrefix(answeredEtag) == WithoutWeakPrefix(sentEtag)))
    return ManifestRouteOutcome::NotModified;
  return ManifestRouteOutcome::Failed;
}

bool IsUnchangedManifestRouteAnswer(const std::string& body, const std::string& lastAppliedBody)
{
  return !lastAppliedBody.empty() && body == lastAppliedBody;
}

} // namespace dispatcharr
