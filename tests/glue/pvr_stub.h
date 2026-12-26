// What pvr_stub.cpp (the Kodi runtime of the PVR harness) gives pvr_driver.cpp: the stored settings and the record of
// the addon's writes, notifications and connection reports, the hooks a scenario sets to steer the stub, and the PVR
// instance. pvr_stub.cpp includes this too, so a declaration that drifts from its definition fails to compile.
#pragma once

#include <kodi/addon-instance/PVR.h>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

void InitKodiStub();
KODI_ADDON_INSTANCE_STRUCT* MakePvrInstanceStruct();

// Settings, and every addon-side write Kodi stores (all under g_setMu).
extern std::mutex g_setMu;
extern std::map<std::string, std::string> g_settings;
extern std::vector<std::string> g_apiKeyAtHostStamp;
extern std::vector<std::pair<std::string, std::thread::id>> g_setLog;
extern std::function<void()> g_afterSet;
extern std::atomic<bool> g_dropSetSetting;
extern std::atomic<long> g_setCount, g_notifyCount, g_triggerCount;
extern std::string g_userPath;
extern std::mutex g_epgTriggerMu;
extern std::vector<unsigned int> g_epgTriggers;

// Notifications (under g_notifyMu) and connection-state reports (under g_connMu).
extern std::mutex g_notifyMu;
extern std::vector<std::string> g_notifyMessages;
extern std::mutex g_connMu;
extern std::vector<int> g_connCalls;
extern std::vector<std::string> g_connMessages;
extern std::atomic<bool> g_connDrop;
extern std::atomic<int> g_connDropped;

extern AddonInstance_PVR g_pvr;

// Holding a thread at a log line, counting log lines, and Kodi calls that throw.
extern std::atomic<const char*> g_logGate, g_logWatch;
extern std::atomic<bool> g_logGateHit, g_logGateOpen;
extern std::atomic<int> g_logWatchCount;
extern std::atomic<const char*> g_throwOnSetting;
extern std::atomic<bool> g_throwInRecordingTransfer;
extern std::atomic<const char*> g_refuseOpenOf, g_refuseWriteOf, g_failReadOf, g_refuseDeleteOf;
extern std::atomic<int> g_refuseRename;
extern std::atomic<bool> g_diskFull;
extern std::function<void()> g_onChannelTransfer, g_onRecordingTransfer;
extern std::atomic<bool> g_throwInEpgTransfer;
