#pragma once

#include "ChannelRenumbering.h"
#include "XmlTvParser.h"

#include <algorithm>
#include <cstddef>
#include <ctime>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dispatcharr
{

using GuideMap = std::unordered_map<std::string, std::vector<EpgEntry>>;

inline std::size_t CountGuideProgrammes(const GuideMap& guide)
{
  std::size_t count = 0;
  for (const auto& channel : guide)
    count += channel.second.size();
  return count;
}

// Whether a guide that arrived well formed but without a single programme is refused in favour of the one held. A
// server rebuilding its guide can answer that way, and taking it emptied every lookup made against the guide for a
// whole epg_refresh_hours. Only while the held guide still has something to come: once it has aged out it is worth no
// more than the empty one, so a server whose guide sources were really removed is believed in the end.
inline bool ShouldKeepHeldGuide(const GuideMap& held, const GuideMap& fetched, time_t now)
{
  if (CountGuideProgrammes(fetched) > 0)
    return false;
  return std::any_of(held.begin(), held.end(),
                     [now](const auto& channel)
                     {
                       return std::any_of(channel.second.begin(), channel.second.end(),
                                          [now](const EpgEntry& entry) { return entry.endTime > now; });
                     });
}

// What one guide load amounted to, for the log: "the guide is empty but channels play" has several causes that look
// the same once /output/epg has answered 200 (no programmes sent, ids that match no channel, numbers shared by two
// channels), and these counts tell them apart.
struct GuideLoadSummary
{
  std::size_t programmes = 0;
  std::size_t guideIds = 0; // ids in the guide with at least one programme
  std::size_t channels = 0;
  std::size_t channelsWithGuide = 0;
  std::size_t channelsSharingNumber = 0; // refused a guide on purpose, see FindAmbiguousChannelNumbers()

  bool LooksWrong() const
  {
    return channels > 0 && channelsWithGuide == 0;
  }
};

inline GuideLoadSummary SummariseGuideLoad(const GuideMap& guide, const std::vector<Channel>& channels,
                                           const std::unordered_set<std::string>& sharedNumbers)
{
  GuideLoadSummary summary;
  summary.channels = channels.size();
  for (const auto& channel : guide)
  {
    summary.programmes += channel.second.size();
    if (!channel.second.empty())
      ++summary.guideIds;
  }
  for (const auto& channel : channels)
  {
    const std::string key = ChannelGuideKey(channel);
    if (sharedNumbers.count(key))
    {
      ++summary.channelsSharingNumber;
      continue;
    }
    const auto it = guide.find(key);
    if (it != guide.end() && !it->second.empty())
      ++summary.channelsWithGuide;
  }
  return summary;
}

// The shared channel numbers as log text, in a stable order and no more than `limit` of them.
inline std::string DescribeSharedNumbers(const std::unordered_set<std::string>& numbers, std::size_t limit = 10)
{
  std::vector<std::string> sorted(numbers.begin(), numbers.end());
  std::sort(sorted.begin(), sorted.end(), [](const std::string& a, const std::string& b)
            { return a.size() != b.size() ? a.size() < b.size() : a < b; });
  std::string text;
  for (std::size_t i = 0; i < sorted.size() && i < limit; ++i)
  {
    if (i > 0)
      text += ", ";
    text += sorted[i];
  }
  if (sorted.size() > limit)
    text += " and " + std::to_string(sorted.size() - limit) + " more";
  return text;
}

} // namespace dispatcharr
