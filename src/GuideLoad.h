#pragma once

#include "ChannelRenumbering.h"
#include "XmlTvParser.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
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

// Every field GetEPGForChannel() hands to Kodi, and the few it holds back (a <date> without an episode). The bindings
// name every member on purpose: a field added to either struct fails to compile here until it is compared too.
inline bool IsSameProgramme(const EpgEntry& a, const EpgEntry& b)
{
  const auto& [title, subtitle, description, firstAired, categories, extras, startTime, endTime, year, seasonNumber,
               episodeNumber, isNew, isPremiere, isLive] = a;
  if (startTime != b.startTime || endTime != b.endTime || year != b.year || seasonNumber != b.seasonNumber ||
      episodeNumber != b.episodeNumber || isNew != b.isNew || isPremiere != b.isPremiere || isLive != b.isLive ||
      title != b.title || subtitle != b.subtitle || description != b.description || firstAired != b.firstAired ||
      categories != b.categories)
    return false;
  const EpgEntryExtras* mine = extras.Get();
  const EpgEntryExtras* theirs = b.extras.Get();
  if (!mine || !theirs)
    return mine == theirs; // Set() keeps nothing for all-empty extras, so none and some always differ
  const auto& [iconPath, cast, director, writer] = *mine;
  return iconPath == theirs->iconPath && cast == theirs->cast && director == theirs->director &&
         writer == theirs->writer;
}

// Whether Kodi would learn anything from asking for this channel's guide again. Programmes that were held and are gone
// do not count once they have ended: the server's export drops them as they age out, so every list loses its head on
// every fetch, and Kodi keeps what it was given (it merges an answer into its own tags and never deletes for an entry
// that is missing). Everything else does count, in order, so a wrong "changed" costs one needless import, and
// "unchanged" means that each fetched programme was matched to a held one. That Kodi really took the held ones is not
// decided here: it can lose a request to update a channel, which IsWholeGuideAsk() is for.
inline bool HasChannelGuideChanged(const std::vector<EpgEntry>& held, const std::vector<EpgEntry>& fetched, time_t now)
{
  auto old = held.begin();
  for (const EpgEntry& entry : fetched)
  {
    while (old != held.end() && old->endTime <= now && !IsSameProgramme(*old, entry))
      ++old;
    if (old == held.end() || !IsSameProgramme(*old, entry))
      return true;
    ++old;
  }
  return std::any_of(old, held.end(), [now](const EpgEntry& entry) { return entry.endTime > now; });
}

// The guide key each channel (by id) is answered from, empty for one refused a guide (a shared number, or none usable).
// In lineup order, which is the order Kodi is told in: a slow device takes minutes over a full round, so the channels
// at the top of the list should come first.
inline std::vector<std::pair<int, std::string>>
GuideKeysInLineupOrder(const std::vector<Channel>& channels, const std::unordered_set<std::string>& sharedNumbers)
{
  std::vector<std::pair<int, std::string>> keys;
  keys.reserve(channels.size());
  for (const auto& channel : channels)
  {
    std::string key = ChannelGuideKey(channel);
    if (sharedNumbers.count(key))
      key.clear();
    keys.emplace_back(channel.id, std::move(key));
  }
  return keys;
}

// Whether Kodi is to be told of channel `id` after a guide load. `keysBefore` is what GuideKeysInLineupOrder() said at
// the previous load: a channel that is new since then, or answered from another key (its number stopped being shared),
// is told whatever the guide says, because Kodi may never have been given that key's programmes for it.
inline bool ShouldTellChannelGuide(int id, const std::string& key,
                                   const std::unordered_map<int, std::string>& keysBefore, const GuideMap& heldBefore,
                                   const GuideMap& guide, time_t now)
{
  const auto before = keysBefore.find(id);
  if (before == keysBefore.end() || before->second != key)
    return true;
  static const std::vector<EpgEntry> kNone;
  const auto old = heldBefore.find(key);
  const auto current = guide.find(key);
  return HasChannelGuideChanged(old == heldBefore.end() ? kNone : old->second,
                                current == guide.end() ? kNone : current->second, now);
}

// Whether a GetEPGForChannel() call is Kodi updating the channel, as opposed to looking up one programme it is missing
// (CPVREpg::GetTagBetween(), over about that programme's length). An update spans the past days plus the future days to
// show, and the latter are at least one.
inline bool IsWholeGuideAsk(time_t start, time_t end)
{
  return end - start >= 24 * 60 * 60;
}

// How long Kodi must have been quiet before the updates it discarded at its start are asked for again.
constexpr std::chrono::seconds kGuideRepeatQuiet{10};

// How long after it came for channels Kodi is given to finish loading, should the sign that it has never come.
constexpr std::chrono::minutes kGuideRepeatMaxLoad{5};

// When those updates may be asked for again. Kodi's own first pass imports the channels that are due, for minutes on a
// slow device, and each one it comes for needs no repeat, so the wait starts over with every channel it takes. The pass
// begins only once Kodi has loaded channels, timers and recordings (`kodiLoadedAt`, zero until then), which can itself
// take longer than the quiet period.
inline std::chrono::steady_clock::time_point GuideRepeatDueAt(std::chrono::steady_clock::time_point kodiCameAt,
                                                              std::chrono::steady_clock::time_point kodiLoadedAt,
                                                              std::chrono::steady_clock::time_point lastWholeAskAt)
{
  if (kodiLoadedAt == std::chrono::steady_clock::time_point{})
    return std::max(kodiCameAt + kGuideRepeatMaxLoad, lastWholeAskAt + kGuideRepeatQuiet);
  return std::max({kodiCameAt, kodiLoadedAt, lastWholeAskAt}) + kGuideRepeatQuiet;
}

// The channels to ask for again, in lineup order (see GuideKeysInLineupOrder()): those whose request was discarded and
// that Kodi has not come for since. One that has left the lineup is not asked for.
inline std::vector<int> GuideAsksToRepeat(const std::vector<Channel>& channels,
                                          const std::unordered_set<int>& discarded, const std::unordered_set<int>& owed)
{
  std::vector<int> ids;
  for (const auto& channel : channels)
    if (discarded.count(channel.id) && owed.count(channel.id))
      ids.push_back(channel.id);
  return ids;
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
