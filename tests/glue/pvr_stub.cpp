// Minimal Kodi runtime for driving PVRDispatcharr outside Kodi: settings, user path, VFS on the real
// filesystem, notifications, logging, and the PVR "to Kodi" callbacks (collecting transferred entries).
#include <kodi/AddonBase.h>
#include <kodi/General.h>
#include "collected.h"
#include "pvr_stub.h"
#include <kodi/addon-instance/PVR.h>
#include <kodi/Filesystem.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

AddonGlobalInterface* kodi::addon::CPrivateBase::m_interface = nullptr;

std::mutex g_setMu;
std::map<std::string, std::string> g_settings;
std::vector<std::string> g_apiKeyAtHostStamp; // the stored api_key at each write of api_key_host (under g_setMu)
std::atomic<bool> g_dropSetSetting{false};    // Kodi drops addon writes while its settings dialog is open
// Every addon-side write that Kodi stores, in order, with the thread it was made on (under g_setMu).
std::vector<std::pair<std::string, std::thread::id>> g_setLog;
// Called after each stored write, on the writing thread and without g_setMu: what Kodi's SaveSettings() then
// TransferSettings() do, delivering every setting again (set by a driver that wants that).
std::function<void()> g_afterSet;
std::atomic<long> g_setCount{0}, g_notifyCount{0}, g_triggerCount{0};
std::string g_userPath;

static char* dupstr(const std::string& s)
{
  return strdup(s.c_str());
}
// A log line is the only place a driver can hold one of the addon's own threads at a chosen point. The first line
// containing g_logGate parks the thread that logs it (g_logGateHit) until a driver sets g_logGateOpen.
// g_logWatchCount counts the lines containing g_logWatch.
std::atomic<const char*> g_logGate{nullptr}, g_logWatch{nullptr};
std::atomic<bool> g_logGateHit{false}, g_logGateOpen{false};
std::atomic<int> g_logWatchCount{0};
static void my_log(const KODI_ADDON_BACKEND_HDL, const int lvl, const char* msg)
{
  static int minLvl = getenv("GLUE_LOG") ? atoi(getenv("GLUE_LOG")) : 99;
  if (lvl >= minLvl)
    fprintf(stderr, "[kodi %d] %s\n", lvl, msg);
  const char* watch = g_logWatch.load();
  if (watch && strstr(msg, watch))
    g_logWatchCount++;
  const char* gate = g_logGate.load();
  if (gate && strstr(msg, gate) && !g_logGateHit.exchange(true))
    while (!g_logGateOpen.load())
      usleep(10000);
}
static void my_free(const KODI_ADDON_BACKEND_HDL, char* s)
{
  free(s);
}
static void my_free_arr(const KODI_ADDON_BACKEND_HDL, char** a, int n)
{
  for (int i = 0; i < n; i++)
    free(a[i]);
  free(a);
}
std::mutex g_notifyMu;
std::vector<std::string> g_notifyMessages;
static bool my_notify(void*, int, const char* h, const char* m, const char*, unsigned int, bool, unsigned int)
{
  g_notifyCount++;
  {
    std::lock_guard<std::mutex> lock(g_notifyMu);
    g_notifyMessages.push_back(m ? m : "");
  }
  if (getenv("SHOW_NOTIFY"))
    fprintf(stderr, "[notify] %s: %s\n", h, m);
  return true;
}
static char* get_user_path(const KODI_ADDON_BACKEND_HDL)
{
  return dupstr(g_userPath);
}
static char* get_addon_path(const KODI_ADDON_BACKEND_HDL)
{
  return dupstr(g_userPath);
}
// A Kodi call that throws, for the escaped_exception scenarios: reading the setting named by g_throwOnSetting, or a
// recording transfer while g_throwInRecordingTransfer is set, throws std::bad_alloc (Kodi allocates in both).
std::atomic<const char*> g_throwOnSetting{nullptr};
std::atomic<bool> g_throwInRecordingTransfer{false};
// Called for each entry the addon hands over, on its thread. Set with no call in progress.
std::function<void()> g_onChannelTransfer, g_onRecordingTransfer;
static bool lookup(const char* id, std::string& out)
{
  const char* throwOn = g_throwOnSetting.load();
  if (throwOn && strcmp(id, throwOn) == 0)
    throw std::bad_alloc();
  std::lock_guard<std::mutex> g(g_setMu);
  auto it = g_settings.find(id);
  if (it == g_settings.end())
    return false;
  out = it->second;
  return true;
}
static bool gs_bool(const KODI_ADDON_BACKEND_HDL, const char* id, bool* v)
{
  std::string s;
  if (!lookup(id, s))
    return false;
  *v = s == "true" || s == "1";
  return true;
}
static bool gs_int(const KODI_ADDON_BACKEND_HDL, const char* id, int* v)
{
  std::string s;
  if (!lookup(id, s))
    return false;
  *v = atoi(s.c_str());
  return true;
}
static bool gs_float(const KODI_ADDON_BACKEND_HDL, const char* id, float* v)
{
  std::string s;
  if (!lookup(id, s))
    return false;
  *v = (float)atof(s.c_str());
  return true;
}
static bool gs_str(const KODI_ADDON_BACKEND_HDL, const char* id, char** v)
{
  std::string s;
  if (!lookup(id, s))
    return false;
  *v = dupstr(s);
  return true;
}
static bool ss(const char* id, const std::string& v)
{
  g_setCount++;
  if (g_dropSetSetting)
    return true; // Kodi reports success and drops it
  {
    std::lock_guard<std::mutex> g(g_setMu);
    if (std::string(id) == "api_key_host")
      g_apiKeyAtHostStamp.push_back(g_settings["api_key"]);
    g_setLog.emplace_back(id, std::this_thread::get_id());
    g_settings[id] = v;
  }
  if (g_afterSet)
    g_afterSet();
  return true;
}
static bool ss_bool(const KODI_ADDON_BACKEND_HDL, const char* id, bool v)
{
  return ss(id, v ? "true" : "false");
}
static bool ss_int(const KODI_ADDON_BACKEND_HDL, const char* id, int v)
{
  return ss(id, std::to_string(v));
}
static bool ss_float(const KODI_ADDON_BACKEND_HDL, const char* id, float v)
{
  return ss(id, std::to_string(v));
}
static bool ss_str(const KODI_ADDON_BACKEND_HDL, const char* id, const char* v)
{
  return ss(id, v);
}

// VFS on the real filesystem
static bool fs_exists(void*, const char* f, bool)
{
  struct stat st;
  return stat(f, &st) == 0 && S_ISREG(st.st_mode);
}
static bool fs_direxists(void*, const char* f)
{
  struct stat st;
  return stat(f, &st) == 0 && S_ISDIR(st.st_mode);
}
static bool fs_mkdir(void*, const char* f)
{
  return mkdir(f, 0755) == 0;
}
// Whether `path` ends with the name in a g_refuse... or g_fail... switch.
static bool names(const std::atomic<const char*>& what, const char* path)
{
  const char* end = what.load();
  const std::string_view p(path);
  return end && p.size() >= strlen(end) && p.substr(p.size() - strlen(end)) == end;
}
// A file held without letting others delete it, as most programs on Windows hold one.
std::atomic<const char*> g_refuseDeleteOf{nullptr};
static bool fs_delete(void*, const char* f)
{
  return !names(g_refuseDeleteOf, f) && unlink(f) == 0;
}
// 1: only over an existing file, as on Windows; 2: always.
std::atomic<int> g_refuseRename{0};
static bool fs_rename(void*, const char* a, const char* b)
{
  struct stat st;
  if (g_refuseRename == 2 || (g_refuseRename == 1 && stat(b, &st) == 0))
    return false;
  return rename(a, b) == 0;
}
// A file another program holds: opening a path that ends with this for reading fails, though it exists.
std::atomic<const char*> g_refuseOpenOf{nullptr};
// The same for writing, and a file that opens but whose reads fail (a range another program has locked).
std::atomic<const char*> g_refuseWriteOf{nullptr}, g_failReadOf{nullptr};
// A write takes half of what it is given.
std::atomic<bool> g_diskFull{false};
static std::atomic<void*> g_failingFile{nullptr};
static void* fs_open(void*, const char* f, unsigned int)
{
  if (names(g_refuseOpenOf, f))
    return nullptr;
  void* file = fopen(f, "rb");
  if (names(g_failReadOf, f))
    g_failingFile = file;
  return file;
}
static void* fs_openw(void*, const char* f, bool)
{
  return names(g_refuseWriteOf, f) ? nullptr : fopen(f, "wb");
}
static ssize_t fs_read(void*, void* fp, void* p, size_t n)
{
  if (fp == g_failingFile)
    return -1;
  return (ssize_t)fread(p, 1, n, (FILE*)fp);
}
static ssize_t fs_write(void*, void* fp, const void* p, size_t n)
{
  return (ssize_t)fwrite(p, 1, g_diskFull ? n / 2 : n, (FILE*)fp);
}
static void fs_close(void*, void* fp)
{
  if (fp == g_failingFile)
    g_failingFile = nullptr;
  fclose((FILE*)fp);
}
static void fs_flush(void*, void* fp)
{
  fflush((FILE*)fp);
}
static int64_t fs_len(void*, void* fp)
{
  long c = ftell((FILE*)fp);
  fseek((FILE*)fp, 0, SEEK_END);
  long e = ftell((FILE*)fp);
  fseek((FILE*)fp, c, SEEK_SET);
  return e;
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
static AddonToKodiFuncTable_kodi_addon g_kodiAddon;
static AddonToKodiFuncTable_kodi_filesystem g_fs;
static AddonToKodiFuncTable_Addon g_toKodi;
static KodiToAddonFuncTable_Addon g_toAddon;
static AddonGlobalInterface g_iface;

void InitKodiStub()
{
  memset(&g_kodi, 0, sizeof g_kodi);
  g_kodi.queue_notification = my_notify;
  g_kodi.kodi_version = my_kodi_version;
  memset(&g_kodiAddon, 0, sizeof g_kodiAddon);
  g_kodiAddon.get_user_path = get_user_path;
  g_kodiAddon.get_addon_path = get_addon_path;
  g_kodiAddon.get_setting_bool = gs_bool;
  g_kodiAddon.get_setting_int = gs_int;
  g_kodiAddon.get_setting_float = gs_float;
  g_kodiAddon.get_setting_string = gs_str;
  g_kodiAddon.set_setting_bool = ss_bool;
  g_kodiAddon.set_setting_int = ss_int;
  g_kodiAddon.set_setting_float = ss_float;
  g_kodiAddon.set_setting_string = ss_str;
  memset(&g_fs, 0, sizeof g_fs);
  g_fs.file_exists = fs_exists;
  g_fs.directory_exists = fs_direxists;
  g_fs.create_directory = fs_mkdir;
  g_fs.delete_file = fs_delete;
  g_fs.rename_file = fs_rename;
  g_fs.open_file = fs_open;
  g_fs.open_file_for_write = fs_openw;
  g_fs.read_file = fs_read;
  g_fs.write_file = fs_write;
  g_fs.close_file = fs_close;
  g_fs.flush_file = fs_flush;
  g_fs.get_file_length = fs_len;
  memset(&g_toKodi, 0, sizeof g_toKodi);
  g_toKodi.addon_log_msg = my_log;
  g_toKodi.free_string = my_free;
  g_toKodi.free_string_array = my_free_arr;
  g_toKodi.kodi = &g_kodi;
  g_toKodi.kodi_addon = &g_kodiAddon;
  g_toKodi.kodi_filesystem = &g_fs;
  memset(&g_iface, 0, sizeof g_iface);
  g_iface.toKodi = &g_toKodi;
  g_iface.toAddon = &g_toAddon;
  kodi::addon::CPrivateBase::m_interface = &g_iface;
}

// ---------------- PVR callbacks
static void t_chan(void*, const PVR_HANDLE h, const PVR_CHANNEL* c)
{
  if (g_onChannelTransfer)
    g_onChannelTransfer();
  auto* r = (Collected*)h;
  std::lock_guard<std::mutex> g(r->mu);
  r->channels.push_back(*c);
  PVR_CHANNEL& o = r->channels.back();
  o.strChannelName = r->Own(o.strChannelName);
  o.strMimeType = r->Own(o.strMimeType);
  o.strIconPath = r->Own(o.strIconPath);
}
static void t_group(void*, const PVR_HANDLE h, const PVR_CHANNEL_GROUP* c)
{
  auto* r = (Collected*)h;
  std::lock_guard<std::mutex> g(r->mu);
  r->groups.push_back(*c);
  r->groups.back().strGroupName = r->Own(r->groups.back().strGroupName);
}
static void t_member(void*, const PVR_HANDLE h, const PVR_CHANNEL_GROUP_MEMBER* c)
{
  auto* r = (Collected*)h;
  std::lock_guard<std::mutex> g(r->mu);
  r->members.push_back(*c);
  r->members.back().strGroupName = r->Own(r->members.back().strGroupName);
}
// While set, taking a guide entry throws, as an answer that runs out of memory halfway does.
std::atomic<bool> g_throwInEpgTransfer{false};
static void t_epg(void*, const PVR_HANDLE h, const EPG_TAG* c)
{
  if (g_throwInEpgTransfer)
    throw std::bad_alloc();
  auto* r = (Collected*)h;
  std::lock_guard<std::mutex> g(r->mu);
  r->epg.push_back(*c);
  // the pointers inside are only valid during the call -- copy the title now (what Kodi does)
  r->epgTitles.push_back(c->strTitle ? c->strTitle : "");
  auto str = [](const char* v) { return std::string(v ? v : ""); };
  r->epgExtras.push_back({str(c->strIconPath), str(c->strCast), str(c->strDirector), str(c->strWriter)});
  r->epg.back().strTitle = nullptr;
  r->epg.back().strPlot = nullptr;
  r->epg.back().strPlotOutline = nullptr;
  r->epg.back().strOriginalTitle = nullptr;
  r->epg.back().strCast = nullptr;
  r->epg.back().strDirector = nullptr;
  r->epg.back().strWriter = nullptr;
  r->epg.back().strIMDBNumber = nullptr;
  r->epg.back().strIconPath = nullptr;
  r->epg.back().strGenreDescription = nullptr;
  r->epg.back().strEpisodeName = nullptr;
  r->epg.back().strSeriesLink = nullptr;
  r->epg.back().strFirstAired = nullptr;
  r->epg.back().strParentalRatingCode = nullptr;
}
static void t_rec(void*, const PVR_HANDLE h, const PVR_RECORDING* c)
{
  if (g_throwInRecordingTransfer)
    throw std::bad_alloc();
  if (g_onRecordingTransfer)
    g_onRecordingTransfer();
  auto* r = (Collected*)h;
  std::lock_guard<std::mutex> g(r->mu);
  r->recordings.push_back(*c);
  PVR_RECORDING& o = r->recordings.back();
  o.strRecordingId = r->Own(o.strRecordingId);
  o.strTitle = r->Own(o.strTitle);
  o.strTitleExtraInfo = r->Own(o.strTitleExtraInfo);
  o.strEpisodeName = r->Own(o.strEpisodeName);
  o.strDirectory = r->Own(o.strDirectory);
  o.strPlotOutline = r->Own(o.strPlotOutline);
  o.strPlot = r->Own(o.strPlot);
  o.strGenreDescription = r->Own(o.strGenreDescription);
  o.strChannelName = r->Own(o.strChannelName);
  o.strIconPath = r->Own(o.strIconPath);
  o.strThumbnailPath = r->Own(o.strThumbnailPath);
  o.strFanartPath = r->Own(o.strFanartPath);
  o.strFirstAired = r->Own(o.strFirstAired);
  o.strProviderName = r->Own(o.strProviderName);
  o.strParentalRatingCode = r->Own(o.strParentalRatingCode);
  o.strParentalRatingIcon = r->Own(o.strParentalRatingIcon);
  o.strParentalRatingSource = r->Own(o.strParentalRatingSource);
}
static void t_timer(void*, const PVR_HANDLE h, const PVR_TIMER* c)
{
  auto* r = (Collected*)h;
  std::lock_guard<std::mutex> g(r->mu);
  r->timers.push_back(*c);
  PVR_TIMER& o = r->timers.back();
  o.strTitle = r->Own(o.strTitle);
  o.strEpgSearchString = r->Own(o.strEpgSearchString);
  o.strDirectory = r->Own(o.strDirectory);
  o.strSummary = r->Own(o.strSummary);
  o.strSeriesLink = r->Own(o.strSeriesLink);
}
static void t_trigger(void*)
{
  g_triggerCount++;
}
// The channels the addon asked Kodi to import the guide of again, in order.
std::mutex g_epgTriggerMu;
std::vector<unsigned int> g_epgTriggers;
static void t_trigger_epg(void*, unsigned int channelUid)
{
  g_triggerCount++;
  std::lock_guard<std::mutex> lock(g_epgTriggerMu);
  g_epgTriggers.push_back(channelUid);
}
// Every ConnectionStateChange the addon made, in order, for the connection_state scenario.
std::mutex g_connMu;
std::vector<int> g_connCalls;
std::vector<std::string> g_connMessages;
// While set, a report is dropped (counted, not recorded), as Kodi drops one while the client's calls are blocked.
std::atomic<bool> g_connDrop{false};
std::atomic<int> g_connDropped{0};
static void t_conn(void*, const char*, PVR_CONNECTION_STATE state, const char* message)
{
  std::lock_guard<std::mutex> lock(g_connMu);
  if (g_connDrop)
  {
    ++g_connDropped;
    return;
  }
  g_connCalls.push_back(static_cast<int>(state));
  g_connMessages.push_back(message ? message : "");
}
static void t_menu(void*, const PVR_MENUHOOK*)
{
}
static void t_recnote(void*, const char*, const char*, bool)
{
}
static void t_epgstate(void*, EPG_TAG*, EPG_EVENT_STATE)
{
}

AddonToKodiFuncTable_PVR g_pvrToKodi;
KodiToAddonFuncTable_PVR g_pvrToAddon;
AddonProperties_PVR g_pvrProps;
AddonInstance_PVR g_pvr;
KODI_ADDON_INSTANCE_INFO g_info;
KODI_ADDON_INSTANCE_FUNC g_instFuncs;
KODI_ADDON_INSTANCE_FUNC_CB g_instFuncsCb;
KODI_ADDON_INSTANCE_STRUCT g_inst;

KODI_ADDON_INSTANCE_STRUCT* MakePvrInstanceStruct()
{
  memset(&g_pvrToKodi, 0, sizeof g_pvrToKodi);
  g_pvrToKodi.TransferChannelEntry = t_chan;
  g_pvrToKodi.TransferChannelGroup = t_group;
  g_pvrToKodi.TransferChannelGroupMember = t_member;
  g_pvrToKodi.TransferEpgEntry = t_epg;
  g_pvrToKodi.TransferRecordingEntry = t_rec;
  g_pvrToKodi.TransferTimerEntry = t_timer;
  g_pvrToKodi.TriggerChannelUpdate = t_trigger;
  g_pvrToKodi.TriggerChannelGroupsUpdate = t_trigger;
  g_pvrToKodi.TriggerProvidersUpdate = t_trigger;
  g_pvrToKodi.TriggerRecordingUpdate = t_trigger;
  g_pvrToKodi.TriggerTimerUpdate = t_trigger;
  g_pvrToKodi.TriggerEpgUpdate = t_trigger_epg;
  g_pvrToKodi.ConnectionStateChange = t_conn;
  g_pvrToKodi.AddMenuHook = t_menu;
  g_pvrToKodi.RecordingNotification = t_recnote;
  g_pvrToKodi.EpgEventStateChange = t_epgstate;
  memset(&g_pvrToAddon, 0, sizeof g_pvrToAddon);
  g_pvrProps.strUserPath = g_userPath.c_str();
  g_pvrProps.strClientPath = g_userPath.c_str();
  g_pvrProps.iEpgMaxFutureDays = 7;
  g_pvrProps.iEpgMaxPastDays = 3;
  g_pvr.props = &g_pvrProps;
  g_pvr.toKodi = &g_pvrToKodi;
  g_pvr.toAddon = &g_pvrToAddon;
  memset(&g_info, 0, sizeof g_info);
  g_info.type = ADDON_INSTANCE_PVR;
  g_info.id = "pvr";
  g_info.version = ADDON_INSTANCE_VERSION_PVR;
  g_info.first_instance = true;
  memset(&g_instFuncsCb, 0, sizeof g_instFuncsCb);
  g_info.functions = &g_instFuncsCb;
  memset(&g_instFuncs, 0, sizeof g_instFuncs);
  memset(&g_inst, 0, sizeof g_inst);
  g_inst.info = &g_info;
  g_inst.functions = &g_instFuncs;
  g_inst.pvr = &g_pvr;
  return &g_inst;
}
