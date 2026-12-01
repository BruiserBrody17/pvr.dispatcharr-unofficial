// What the addon transferred to Kodi through the PVR_HANDLE result callbacks, kept for the drivers to inspect. Shared
// by pvr_stub.cpp (which fills it) and pvr_driver.cpp (which reads it), so both see the same layout.
#pragma once

#include <kodi/addon-instance/PVR.h>
#include <mutex>
#include <string>
#include <vector>

struct Collected
{
  std::mutex mu;
  std::vector<PVR_CHANNEL> channels;
  std::vector<PVR_CHANNEL_GROUP> groups;
  std::vector<PVR_CHANNEL_GROUP_MEMBER> members;
  std::vector<EPG_TAG> epg;
  std::vector<std::string> epgTitles;
  struct EpgExtras
  {
    std::string icon, cast, director, writer;
  };
  std::vector<EpgExtras> epgExtras; // beside epgTitles, one per tag
  std::vector<PVR_RECORDING> recordings;
  std::vector<PVR_TIMER> timers;
};
