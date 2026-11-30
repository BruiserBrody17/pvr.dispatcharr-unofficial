#pragma once

#include "ConnectionReport.h"

#include <nlohmann/json_fwd.hpp>

#include <string>

namespace dispatcharr
{

// Dispatcharr 0.34.1 lets an account list and read channels, channel groups and core settings only from user_level 1
// up (`IsStandardUser`, apps/accounts/permissions.py), whatever credential it sends. A Streamer (user_level 0) logs in,
// may create an API key, and then gets 403 for everything the addon shows, which Kodi displayed as a connected server
// with no channels, no recordings and no explanation (docs/CLOSED_ITEMS.md, "A Streamer-role account is reported as
// connected and shows an empty channel list with no explanation").

// Whether the channel list's answer says this account may not read channels: a 403 once the login has worked (a 401
// is the login's own failure, which ReportForAuthFailure() already reports).
bool IsChannelListRefused(long httpStatus);

// The report to deliver for an observed one while the channel list is refused. Any authenticated 2xx (users/me
// answers one for a Streamer) proves the login works and is observed as kConnected, which must not turn "access
// denied" back into "connected" while the account still cannot read what the addon shows. Everything else, an
// unreachable server included, is delivered as observed.
ConnectionReport ReportWhileChannelListRefused(ConnectionReport observed, bool channelListRefused);

// Whether a `GET /api/accounts/users/me/` answer is a Streamer account: a numeric user_level below 1, as the server's
// own get_dvr_access() and IsStandardUser read it. False when there is no usable user_level.
bool IsStreamerAccount(const nlohmann::json& user);

// The notification for a refused channel list, worded for the Streamer role when the account is known to have it. The
// generic one names the allowed networks too: `Authenticated` (apps/accounts/permissions.py) also checks the user's own
// `allowed_networks.UI`, which the login does not, so an account restricted to another network logs in and is then
// refused the same way.
std::string DescribeChannelListRefused(bool streamerAccount);

} // namespace dispatcharr
