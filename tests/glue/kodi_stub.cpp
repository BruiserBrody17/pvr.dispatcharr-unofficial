#include <kodi/AddonBase.h>
#include <kodi/General.h>
#include "kodi_stub.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <mutex>
#include <string>
AddonGlobalInterface* kodi::addon::CPrivateBase::m_interface = nullptr;
// Read by stream_driver.cpp's scenarios that must prove a path was really taken: the count of log lines containing
// g_logWatch, a line only that path writes.
std::mutex g_logWatchMutex;
std::string g_logWatch;
std::atomic<long> g_logWatchCount{0};
static void my_log(const KODI_ADDON_BACKEND_HDL, const int lvl, const char* msg)
{
  if (getenv("GLUE_LOG"))
    fprintf(stderr, "[kodi %d] %s\n", lvl, msg);
  std::lock_guard<std::mutex> lock(g_logWatchMutex);
  if (msg && !g_logWatch.empty() && strstr(msg, g_logWatch.c_str()))
    g_logWatchCount++;
}
static void my_free(const KODI_ADDON_BACKEND_HDL, char* s)
{
  free(s);
}
// Read by stream_driver.cpp's scenarios that check what the viewer is told.
std::atomic<long> g_notifyCount{0};
std::mutex g_notifyMutex;
std::string g_lastNotify;
static bool my_notify(void*, int, const char* h, const char* m, const char*, unsigned int, bool, unsigned int)
{
  fprintf(stderr, "[notify] %s: %s\n", h, m);
  {
    std::lock_guard<std::mutex> lock(g_notifyMutex);
    g_lastNotify = m ? m : "";
  }
  g_notifyCount++;
  return true;
}
static void my_kodi_version(void*, char** compile_name, int* major, int* minor, char** revision, char** tag,
                            char** tagversion)
{
  // A plausible answer, minus the strings: the addon reads only the major version, and passes it on.
  *compile_name = *revision = *tag = *tagversion = nullptr;
  *major = 22;
  *minor = 0;
}
static AddonToKodiFuncTable_kodi g_kodi;
static AddonToKodiFuncTable_Addon g_toKodi;
static KodiToAddonFuncTable_Addon g_toAddon;
static AddonGlobalInterface g_iface;
void InitKodiStub()
{
  memset(&g_kodi, 0, sizeof g_kodi);
  g_kodi.queue_notification = my_notify;
  g_kodi.kodi_version = my_kodi_version;
  memset(&g_toKodi, 0, sizeof g_toKodi);
  g_toKodi.addon_log_msg = my_log;
  g_toKodi.free_string = my_free;
  g_toKodi.kodi = &g_kodi;
  g_iface.toKodi = &g_toKodi;
  g_iface.toAddon = &g_toAddon;
  kodi::addon::CPrivateBase::m_interface = &g_iface;
}
