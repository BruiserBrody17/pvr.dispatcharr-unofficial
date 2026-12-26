#pragma once

#include "DispatcharrTypes.h"
#include "Staleness.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace dispatcharr
{

// Whether the just-fetched channel/group lineup differs from the one
// already cached in any field this addon hands to Kodi (or that a stream
// URL/EPG lookup is built from) -- order-insensitive, matched by id.
// Flagged from a 26th-pass audit (docs/OPEN_ITEMS.md): EnsureChannelsLoaded()
// used to fire TriggerChannelUpdate()/TriggerChannelGroupsUpdate() on
// every successful commit whether or not anything changed, so every
// otherwise-uneventful periodic refresh (and up to two extra at startup)
// cost Kodi a full channel/group resync for nothing. Deliberately
// conservative: any field difference at all counts, including ones Kodi
// may not even display -- a spurious "changed" only costs one redundant
// resync (the status quo), whereas a missed one would leave Kodi stale.
// Naturally true on a first load (empty old vs. non-empty new).
inline bool HasChannelLineupChanged(const std::vector<Channel>& oldChannels, const std::vector<ChannelGroup>& oldGroups,
                                    const std::vector<Channel>& newChannels, const std::vector<ChannelGroup>& newGroups)
{
  if (oldChannels.size() != newChannels.size() || oldGroups.size() != newGroups.size())
    return true;

  std::map<int, const Channel*> oldById;
  for (const Channel& c : oldChannels)
    oldById[c.id] = &c;
  if (oldById.size() != oldChannels.size())
    return true; // duplicate ids in the old snapshot: can't compare reliably, assume changed
  for (const Channel& n : newChannels)
  {
    auto it = oldById.find(n.id);
    if (it == oldById.end())
      return true;
    const Channel& o = *it->second;
    if (o.uuid != n.uuid || o.name != n.name || o.logoId != n.logoId || o.channelNumber != n.channelNumber ||
        o.groupId != n.groupId || o.groupName != n.groupName || o.tvgId != n.tvgId || o.epgDataId != n.epgDataId ||
        o.catchupEnabled != n.catchupEnabled || o.catchupDays != n.catchupDays || o.isRadio != n.isRadio)
      return true;
  }

  std::set<std::pair<int, std::string>> oldGroupSet;
  for (const ChannelGroup& g : oldGroups)
    oldGroupSet.emplace(g.id, g.name);
  for (const ChannelGroup& g : newGroups)
    if (oldGroupSet.count({g.id, g.name}) == 0)
      return true;
  return false;
}

// How long an empty answer must have stood before it is believed.
constexpr std::chrono::seconds kEmptyLineupConfirmAfter{60};

// Whether a successful but empty channel (or group) list is refused in favour of the one held. Kodi deletes every
// channel missing from an answer it is given, with that channel's own settings, and a server that is restoring or
// rebuilding its lineup can answer the same `[]` as one that really has no channels. So the first empty answer after a
// list with something in it only starts the clock, and one that still stands kEmptyLineupConfirmAfter later is
// believed. `firstEmptyAt` is the zero time_point when the last answer was not empty.
//
// The first answer of a new instance (`neverLoaded`) is treated the same: it holds nothing itself, but Kodi's database
// may hold a whole lineup from the last run, which the addon has no way to ask about. Until the answer is believed Kodi
// is given an error, as for a server that cannot be reached, and keeps what it has. An empty list that was believed is
// nothing to protect.
inline bool ShouldRefuseEmptyLineup(bool holdsSome, bool neverLoaded, bool answerIsEmpty,
                                    std::chrono::steady_clock::time_point firstEmptyAt,
                                    std::chrono::steady_clock::time_point now)
{
  if (!answerIsEmpty || (!holdsSome && !neverLoaded))
    return false;
  return firstEmptyAt == std::chrono::steady_clock::time_point{} || now - firstEmptyAt < kEmptyLineupConfirmAfter;
}

// How often a believed empty channel list is looked at again. Without realtime updates the next look was otherwise
// the next guide or channel refresh, hours after the server had its channels back.
constexpr std::chrono::minutes kEmptyLineupRecheckInterval{5};

// How old the channel list held may get before it is fetched again: the configured interval, or
// kEmptyLineupRecheckInterval while the list is empty.
inline std::chrono::steady_clock::duration ChannelListMaxAge(bool holdsSome,
                                                             std::chrono::steady_clock::duration configured)
{
  return holdsSome ? configured
                   : std::min<std::chrono::steady_clock::duration>(configured, kEmptyLineupRecheckInterval);
}

// When the background thread should look at a believed empty list again. A failed look waits for its own retry gate:
// `loadedAt` does not move then, and would leave the thread overdue, running once a second for the whole outage.
inline std::chrono::steady_clock::time_point EmptyLineupRecheckDueAt(std::chrono::steady_clock::time_point loadedAt,
                                                                     std::chrono::steady_clock::time_point lastFailedAt,
                                                                     std::chrono::steady_clock::duration failureRetry)
{
  const auto dueAt = loadedAt + kEmptyLineupRecheckInterval;
  return lastFailedAt == std::chrono::steady_clock::time_point{} ? dueAt : std::max(dueAt, lastFailedAt + failureRetry);
}

// The full "should EnsureChannelsLoaded() poke Kodi" decision: a real
// lineup change always does; an unchanged one only does if it's been
// longer than `maxSilence` since the last poke (a zero/never-fired
// `lastTriggerAt` counts as due, IsStaleSince()'s own sentinel). The
// periodic fallback keeps the old every-refresh trigger's incidental
// self-healing for a poke Kodi's own manager missed (both triggers are
// fire-and-forget, so a lost one would otherwise stay lost until the next
// real change) at a fraction of the cost.
inline bool ShouldTriggerKodiChannelSync(bool lineupChanged, std::chrono::steady_clock::time_point lastTriggerAt,
                                         std::chrono::steady_clock::time_point now,
                                         std::chrono::steady_clock::duration maxSilence)
{
  return lineupChanged || IsStaleSince(lastTriggerAt, now, maxSilence);
}

} // namespace dispatcharr
