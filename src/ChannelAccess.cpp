#include "ChannelAccess.h"

#include <nlohmann/json.hpp>

namespace dispatcharr
{

bool IsChannelListRefused(long httpStatus)
{
  return httpStatus == 403;
}

ConnectionReport ReportWhileChannelListRefused(ConnectionReport observed, bool channelListRefused)
{
  return channelListRefused && observed == ConnectionReport::kConnected ? ConnectionReport::kAccessDenied : observed;
}

bool IsStreamerAccount(const nlohmann::json& user)
{
  if (!user.is_object())
    return false;
  const auto level = user.find("user_level");
  return level != user.end() && level->is_number() && level->get<double>() < 1;
}

std::string DescribeChannelListRefused(bool streamerAccount)
{
  if (streamerAccount)
    return "This Dispatcharr account has the Streamer role, which can't read the channel list. Use a Standard or "
           "Admin account in the addon's settings.";
  return "Dispatcharr refused this account access to the channel list. Check the account's role and its allowed "
         "networks in Dispatcharr.";
}

} // namespace dispatcharr
