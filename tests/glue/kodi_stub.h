// What kodi_stub.cpp (the Kodi runtime of the stream harness) gives stream_driver.cpp. kodi_stub.cpp includes this
// too, so a declaration that drifts from its definition fails to compile.
#pragma once

#include <atomic>
#include <mutex>
#include <string>

void InitKodiStub();

// What the viewer is told (g_lastNotify under g_notifyMutex).
extern std::atomic<long> g_notifyCount;
extern std::mutex g_notifyMutex;
extern std::string g_lastNotify;

// The count of log lines containing g_logWatch (set under g_logWatchMutex), for a scenario that must prove a path was
// really taken.
extern std::mutex g_logWatchMutex;
extern std::string g_logWatch;
extern std::atomic<long> g_logWatchCount;
