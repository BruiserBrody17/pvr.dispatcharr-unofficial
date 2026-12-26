// Drives PVRDispatcharr through Kodi's real C function table (the KodiToAddonFuncTable_PVR the
// dev-kit's CInstancePVRClient fills in), against fake_dispatcharr.py, from several threads.
#include "PVRDispatcharr.h"
#include "collected.h"
#include "driver_common.h"
#include "pvr_stub.h"
#include "kodi_abi.h"
#include "TimerIdentity.h"
#include <kodi/addon-instance/PVR.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <curl/curl.h>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <functional>
#include <thread>
#include <vector>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sys/wait.h>
#include <unistd.h>

static void set(const std::string& k, const std::string& v)
{
  std::lock_guard<std::mutex> g(g_setMu);
  g_settings[k] = v;
}

static std::string stored(const char* key)
{
  std::lock_guard<std::mutex> g(g_setMu);
  return g_settings[key];
}

// What Kodi does after each addon-side write (CAddonDll::SaveSettings() then TransferSettings()): deliver every setting
// again, on the writing thread, to the registered instance. Counts the deliveries that answered NEED_RESTART. For
// g_afterSet; clear it before the instance goes.
static std::function<void()> RedeliverAfterEachWrite(PVRDispatcharr* pvr, std::atomic<int>& restarts)
{
  return [pvr, &restarts]
  {
    std::map<std::string, std::string> all;
    {
      std::lock_guard<std::mutex> g(g_setMu);
      all = g_settings;
    }
    for (const auto& [id, value] : all)
      if (pvr->OnAddonSettingChanged(id, kodi::addon::CSettingValue(value)) == ADDON_STATUS_NEED_RESTART)
      {
        INFO("the re-delivery of '%s' asked for a restart", id.c_str());
        restarts++;
      }
  };
}

// The DVR padding scenarios: a fake's pre padding, and how many padding PATCHes it has had.
static int ServerPre(int port = 0)
{
  auto j = nlohmann::json::parse(http("/api/core/settings/", port), nullptr, false);
  if (j.is_array())
    for (auto& row : j)
      if (row.value("key", "") == "dvr_settings")
        return row["value"].value("pre_offset_minutes", -1);
  return -1;
}
// How many requests the fake has counted under `key` ("GET /api/core/settings/"), counted on arrival.
static int StatCount(const std::string& key)
{
  const std::string stats = http("/__stats");
  const std::string needle = "\"" + key + "\": ";
  const size_t at = stats.find(needle);
  return at == std::string::npos ? 0 : atoi(stats.c_str() + at + needle.size());
}
// redelivery_destroy: g_setLog's size when the destroy starts.
static std::size_t g_setLogAtDestroy = std::string::npos;
static int PaddingPatches(int port = 0)
{
  const std::string stats = http("/__stats", port);
  const std::string needle = "\"PATCH /api/core/settings/1/\": ";
  const size_t at = stats.find(needle);
  return at == std::string::npos ? 0 : atoi(stats.c_str() + at + needle.size());
}

// A second fake Dispatcharr, for the scenarios that move the addon to another server: started from this binary's own
// tree, on a port it takes from the OS and names in a file (as run.sh starts the first; its comment says why the port
// is not picked here). Holds pre 1 and post 2, like the first.
struct SecondFake
{
  int port = 0;
  pid_t pid = -1;
};
static SecondFake StartSecondFake(const char* argv0)
{
  SecondFake fake;
  char exe[4096] = {};
  if (!realpath(argv0, exe))
  {
    FAIL("cannot resolve %s", argv0);
    return fake;
  }
  const std::string script =
      std::string(exe).substr(0, std::string(exe).rfind("/build-glue/")) + "/tests/glue/fake_dispatcharr.py";
  const std::string portFile = g_userPath + "/second_fake_port";
  fake.pid = fork();
  if (fake.pid == 0)
  {
    execlp("python3", "python3", script.c_str(), "0", portFile.c_str(), (char*)nullptr);
    _exit(127);
  }
  for (int i = 0; i < 100 && fake.port == 0; ++i)
  {
    if (FILE* f = fopen(portFile.c_str(), "r"))
    {
      if (fscanf(f, "%d", &fake.port) != 1)
        fake.port = 0;
      fclose(f);
    }
    else
      sleep_ms(100);
  }
  remove(portFile.c_str());
  if (fake.port == 0)
  {
    FAIL("the second server never named its port");
    return fake;
  }
  INFO("second server on port %d, padding pre=%d", fake.port, ServerPre(fake.port));
  return fake;
}
static void StopSecondFake(SecondFake& fake)
{
  if (fake.pid > 0)
  {
    kill(fake.pid, SIGTERM);
    waitpid(fake.pid, nullptr, 0);
  }
  fake.pid = -1;
}

static const AddonInstance_PVR* I()
{
  return &g_pvr;
}
static KodiToAddonFuncTable_PVR* A()
{
  return g_pvr.toAddon;
}

static PVR_ERROR all_lists(Collected& c, bool withEpg)
{
  int n = 0;
  PVR_ERROR e;
  abi::ReadCaps(I());
  abi::BackendName(I());
  abi::BackendVersion(I());
  abi::ConnectionString(I());
  A()->GetChannelGroupsAmount(I(), &n);
  e = A()->GetChannelGroups(I(), (PVR_HANDLE)&c, false);
  std::vector<PVR_CHANNEL_GROUP> groups;
  {
    std::lock_guard<std::mutex> g(c.mu);
    groups = c.groups;
  }
  for (auto& gr : groups)
    A()->GetChannelGroupMembers(I(), (PVR_HANDLE)&c, &gr);
  A()->GetChannelsAmount(I(), &n);
  e = A()->GetChannels(I(), (PVR_HANDLE)&c, false);
  std::vector<PVR_CHANNEL> chans;
  {
    std::lock_guard<std::mutex> g(c.mu);
    chans = c.channels;
  }
  if (withEpg)
    for (auto& ch : chans)
      A()->GetEPGForChannel(I(), (PVR_HANDLE)&c, (int)ch.iUniqueId, time(nullptr) - 86400, time(nullptr) + 2 * 86400);
  abi::TimerTypeCount(I());
  A()->GetTimersAmount(I(), &n);
  A()->GetTimers(I(), (PVR_HANDLE)&c);
  A()->GetRecordingsAmount(I(), false, &n);
  A()->GetRecordings(I(), (PVR_HANDLE)&c, false);
  return e;
}

// The states the addon told Kodi through ConnectionStateChange, as the names the connection scenarios use.
static std::string ConnName(int state)
{
  switch (state)
  {
  case PVR_CONNECTION_STATE_CONNECTED:
    return "connected";
  case PVR_CONNECTION_STATE_ACCESS_DENIED:
    return "denied";
  case PVR_CONNECTION_STATE_SERVER_UNREACHABLE:
    return "unreachable";
  case PVR_CONNECTION_STATE_DISCONNECTED:
    return "lost";
  case PVR_CONNECTION_STATE_SERVER_MISMATCH:
    return "mismatch";
  default:
    return "state" + std::to_string(state);
  }
}

static std::vector<std::string> ConnSnapshot()
{
  std::lock_guard<std::mutex> lock(g_connMu);
  std::vector<std::string> out;
  for (int state : g_connCalls)
    out.push_back(ConnName(state));
  return out;
}

static std::string Joined(const std::vector<std::string>& v)
{
  std::string out;
  for (const auto& e : v)
    out += (out.empty() ? "" : ",") + e;
  return out;
}

// One manual timer request, the steady traffic the mid-session connection scenarios need (a failed one is a failed
// request).
static PVR_ERROR ConnTraffic(const std::vector<PVR_CHANNEL>& chans)
{
  PVR_TIMER t{};
  t.iTimerType = 1;
  t.iClientChannelUid = (int)chans[0].iUniqueId;
  t.state = PVR_TIMER_STATE_SCHEDULED;
  t.startTime = time(nullptr) + 7200;
  t.endTime = t.startTime + 1800;
  t.iEpgUid = PVR_TIMER_NO_EPG_UID;
  abi::setf(t.strTitle, "loss probe");
  return A()->AddTimer(I(), &t);
}

static int timer_cycle(std::mt19937& rng, const std::vector<PVR_CHANNEL>& chans, const std::vector<EPG_TAG>& epg)
{
  int fails = 0;
  time_t now = time(nullptr);
  const PVR_CHANNEL& ch = chans[rng() % chans.size()];
  // one-time EPG-based on a future programme of that channel
  PVR_TIMER t{};
  t.iTimerType = 3;
  t.iClientChannelUid = (int)ch.iUniqueId;
  t.state = PVR_TIMER_STATE_SCHEDULED;
  for (auto& e : epg)
    if (e.iUniqueChannelId == ch.iUniqueId && e.startTime > now + 3600)
    {
      t.startTime = e.startTime;
      t.endTime = e.endTime;
      t.iEpgUid = e.iUniqueBroadcastId;
      break;
    }
  if (!t.startTime)
  {
    t.startTime = now + 7200;
    t.endTime = now + 9000;
    t.iTimerType = 1;
    t.iEpgUid = PVR_TIMER_NO_EPG_UID;
  }
  abi::setf(t.strTitle, "T%u", (unsigned)rng());
  if (A()->AddTimer(I(), &t) != PVR_ERROR_NO_ERROR)
    fails++;
  // series
  PVR_TIMER s{};
  s.iTimerType = 2;
  s.iClientChannelUid = (int)ch.iUniqueId;
  abi::setf(s.strTitle, "Show %u-1", ch.iChannelNumber);
  abi::setf(s.strEpgSearchString, "Show %u-1", ch.iChannelNumber);
  s.state = PVR_TIMER_STATE_SCHEDULED;
  s.bStartAnyTime = true;
  s.bEndAnyTime = true;
  if (A()->AddTimer(I(), &s) != PVR_ERROR_NO_ERROR)
    fails++;
  // recurring
  PVR_TIMER r{};
  r.iTimerType = 4;
  r.iClientChannelUid = (int)ch.iUniqueId;
  abi::setf(r.strTitle, "Rec %u", (unsigned)rng());
  r.startTime = now + 3600;
  r.endTime = now + 5400;
  r.firstDay = now;
  r.iWeekdays = 0x7F;
  r.state = PVR_TIMER_STATE_SCHEDULED;
  if (A()->AddTimer(I(), &r) != PVR_ERROR_NO_ERROR)
    fails++;
  // read back, update, delete everything this cycle created
  Collected c;
  A()->GetTimers(I(), (PVR_HANDLE)&c);
  for (auto& x : c.timers)
  {
    if (x.state != PVR_TIMER_STATE_SCHEDULED)
      continue;
    PVR_TIMER u = x;
    abi::setf(u.strTitle, "%s!", abi::str(x.strTitle).c_str());
    if (u.iTimerType == 1 || u.iTimerType == 3)
    {
      u.startTime += 60;
      u.endTime += 120;
    }
    A()->UpdateTimer(I(), &u);
    A()->DeleteTimer(I(), &u, false);
  }
  return fails;
}

static void stream_cycle(std::mt19937& rng, const std::vector<PVR_CHANNEL>& chans,
                         const std::vector<PVR_RECORDING>& recs)
{
  std::vector<unsigned char> buf(256 * 1024);
  if (rng() % 2 && !chans.empty())
  {
    PVR_CHANNEL ch = chans[rng() % chans.size()];
    abi::ChannelStreamPropertyCount(I(), &ch);
    if (A()->OpenLiveStream(I(), &ch))
    {
      std::atomic<bool> stop{false};
      std::thread times(
          [&]
          {
            while (!stop)
            {
              PVR_STREAM_TIMES st{};
              A()->GetStreamTimes(I(), &st);
              A()->LengthLiveStream(I());
              A()->CanPauseStream(I());
              A()->IsRealTimeStream(I());
              sleep_ms(50);
            }
          });
      for (int i = 0; i < 20; i++)
      {
        A()->ReadLiveStream(I(), buf.data(), (unsigned)buf.size());
        if (i == 10)
          A()->SeekLiveStream(I(), 0, SEEK_SET);
      }
      stop = true;
      times.join();
      A()->CloseLiveStream(I());
    }
  }
  else if (!recs.empty())
  {
    PVR_RECORDING r = recs[rng() % recs.size()];
    abi::RecordingStreamPropertyCount(I(), &r);
    abi::RecordedStream stream;
    if (abi::OpenRecorded(I(), &r, stream))
    {
      std::atomic<bool> stop{false};
      std::thread times(
          [&]
          {
            while (!stop)
            {
              PVR_STREAM_TIMES st{};
              abi::RecordedStreamTimes(I(), stream, st);
              abi::LengthRecorded(I(), stream);
              sleep_ms(50);
            }
          });
      for (int i = 0; i < 15; i++)
      {
        abi::ReadRecorded(I(), stream, buf.data(), (unsigned)buf.size());
        if (i == 7)
          abi::SeekRecorded(I(), stream, 0, SEEK_SET);
      }
      stop = true;
      times.join();
      abi::CloseRecorded(I(), stream);
    }
    abi::RecordingEdl(I(), &r);
  }
}

static const char* kSettingsCycle[][2] = {
    {"recording_pre_offset_minutes", "3"},
    {"recording_post_offset_minutes", "4"},
    {"recording_refresh_minutes", "1"},
    {"channel_refresh_hours", "6"},
    {"epg_refresh_hours", "2"},
    {"live_timeshift_mode", "0"},
    {"live_timeshift_mode", "2"},
    {"recurring_rule_timezone", "Europe/London"},
    {"recurring_rule_utc_offset_minutes", "60"},
    {"recurring_rule_timezone", "manual"},
    {"debug_logging", "true"},
    {"debug_logging", "false"},
    {"enable_catchup_ffmpegdirect_seek", "true"},
    {"enable_realtime_updates", "true"},
    {"enable_realtime_updates", "false"},
    {"timeout", "7"},
};

// A realtime message, URL-encoded for /__ctl?ws_push=: an M3U refresh finished and created two channels.
static const std::string kM3uChanged =
    "%7B%22type%22%3A%22update%22%2C%22data%22%3A%7B%22type%22%3A%22m3u_refresh%22%2C%22account%22%3A5%2C%22action%"
    "22%3A%22parsing%22%2C%22status%22%3A%22success%22%2C%22progress%22%3A100%2C%22channels_created%22%3A2%2C%"
    "22channels_updated%22%3A0%2C%22channels_deleted%22%3A0%7D%7D";

// The same for a guide source whose programmes have been parsed, which schedules a guide refetch.
static const std::string kGuideParsed =
    "%7B%22type%22%3A%22update%22%2C%22data%22%3A%7B%22type%22%3A%22epg_refresh%22%2C%22source%22%3A1%2C%22action%"
    "22%3A%22parsing_programs%22%2C%22status%22%3A%22success%22%2C%22progress%22%3A100%7D%7D";

int main(int argc, char** argv)
{
  g_port = atoi(argv[1]);
  std::string what = argv[2];
  int dur = argc > 3 ? atoi(argv[3]) : 10000;
  // The addon's userdata folder. run.sh makes it and removes it after the run (a timeout's kill skips any cleanup
  // here); run by hand, the driver makes its own and removes it at a normal exit. Every scenario used to leave one in
  // /tmp (2026-12-19 test-robustness sweep, ROB-5).
  if (const char* given = getenv("GLUE_USERDATA"); given && *given)
  {
    g_userPath = given;
  }
  else
  {
    char tmpl[] = "/tmp/pvr_glue_userdata_XXXXXX";
    g_userPath = mkdtemp(tmpl);
    std::atexit(
        []
        {
          std::error_code ignored;
          std::filesystem::remove_all(g_userPath, ignored);
        });
  }
  InitKodiStub();
  curl_global_init(CURL_GLOBAL_ALL);
  set("host", "127.0.0.1");
  set("port", std::to_string(g_port));
  set("username", what == "no_username" ? "" : "u");
  set("password", what == "no_username" ? "" : "p");
  // HOST_SETTING: the Host field as a user might type it, "%PORT%" standing for the fake's port. The Port setting is
  // then the unused 9191, so only the typed port reaches the fake.
  if (const char* typedHost = getenv("HOST_SETTING"))
  {
    std::string typed = typedHost;
    if (const size_t at = typed.find("%PORT%"); at != std::string::npos)
    {
      typed.replace(at, 6, std::to_string(g_port));
      set("port", "9191");
    }
    set("host", typed);
  }
  set("timeout", getenv("TMO") ? getenv("TMO") : "5");
  set("live_timeshift_mode", what == "warm_up" ? "0" : "2");
  set("api_key", "");
  // owner_stamps ... late newkey (run with CTL="api_down=1&require_key=K2"): the stored key is another account's, so
  // the lookup brings a new one and the stamps must not reach disk before it does.
  const bool ownerStampsNewKey = what == "owner_stamps" && argc > 5 && std::string(argv[5]) == "newkey";
  const std::string ownerStampsKey = ownerStampsNewKey ? "K2" : "K1";
  if (what == "owner_stamps")
  {
    // The account's own key (the fake's), stamped for the same server under another form of its address.
    set("api_key", ownerStampsNewKey ? "K0" : "K1");
    set("api_key_host", "http://localhost:" + std::to_string(g_port));
    set("api_key_username", "u");
  }
  set("enable_realtime_updates", getenv("RT") || what == "refresh_events" ? "true" : "false");
  if (what == "offset_cross_check")
  {
    // The fake server's zone (a fixed-offset one, so the scenario does not depend on the time of year) and the rule and
    // occurrence it materialized; the constructor's zone sync then selects the same zone in the setting.
    ctl("seed_offset_check=1");
  }
  // tls_urls: the addon talks to the fake over HTTPS with a self-signed certificate, verification off.
  if (what == "tls_urls")
  {
    ctl("tls_port=0");
    const std::string port = std::to_string(StatCount("tls_port"));
    set("port", port);
    set("use_https", "true");
    set("verify_ssl", "false");
    set("live_timeshift_mode", "0");
  }
  // zone_unlisted <unset|dropped|moved|pick>: a server zone the table lacks, over what an earlier start left in the
  // settings.
  const std::string zoneMode = what == "zone_unlisted" && argc > 4 ? argv[4] : "unset";
  if (what == "zone_unlisted")
  {
    ctl("server_zone=Asia/Manila&seed_due_rule=1");
    // unset, dropped: settings.xml's default, which a real Kodi always answers with (the stub's settings start out
    // empty).
    set("recurring_rule_timezone", zoneMode == "pick"    ? "Asia/Singapore"
                                   : zoneMode == "moved" ? "America/Chicago"
                                                         : "manual");
    if (zoneMode == "pick" || zoneMode == "moved")
      set("dispatcharr_timezone_info", zoneMode == "pick" ? "Asia/Manila" : "America/Chicago");
  }
  if (what == "timer_id_range")
    ctl("seed_huge_ids=1");
  if (what == "guide_triggers" || what == "guide_before_manager")
  {
    ctl("guide_now=" + std::to_string(time(nullptr)));
    set("debug_logging", "true");
    g_logWatch = "asked Kodi to update";
    g_logWatchCount = 0;
  }
  // refresh_fetches [due]: the one-time adoption of existing rules is already done, as at every start but the first.
  if (what == "refresh_fetches")
  {
    FILE* f = fopen((g_userPath + "/recurring_rule_adoption.json").c_str(), "w");
    if (f)
    {
      fputs("{\"version\": 1, \"done\": true, \"pending\": []}", f);
      fclose(f);
    }
    if (argc > 4 && std::string(argv[4]) == "due")
      ctl("seed_due_rule=1");
  }
  if (what == "connection_resend")
    g_connDrop = true;
  // padding_ctor <ms> <mode>: the user's padding save (pre 1 to 7) lands while the instance is being constructed
  // (SAVE_AT_MS after the start, default 1500), so Kodi stores the value and delivers it to no instance (addon.cpp's
  // m_instances is still empty); CreateInstance()'s OnRegistered() call and Kodi's re-delivery are emulated after it.
  //   reachable  the server answers slowly. hang: not at all until the constructor is done.
  //   moved      the same save also moves the addon to a second server (a port change), so the padding is the next
  //              instance's to push.
  //   early      a newer save (8) is delivered right after registration, before CreateInstance()'s OnRegistered()
  //              call: it settles the side, and 7 is never pushed after it.
  //   unsaved    the value changes but no save comes in (a settings dialog still open, then cancelled): no push.
  //   nosave     the control: no change, Kodi's stored value is stale, so the server's must win, with no push.
  //   unset      no change and no stored padding at all (an unreadable setting), which must not be pushed either.
  std::thread paddingSaver;
  const std::string paddingMode = argc > 4 ? argv[4] : "hang";
  SecondFake secondFake;
  //   moved_held the same save, with the instance created as CreateInstance() creates it (holdSettingsWrites): the save
  //              reaches it through RequestSettingsRedelivery()'s write, once Kodi has asked for the backend's amounts.
  if (what == "padding_ctor" && (paddingMode == "moved" || paddingMode == "moved_held"))
    secondFake = StartSecondFake(argv[0]);
  if (what == "padding_ctor")
  {
    if (paddingMode != "unset")
    {
      set("recording_pre_offset_minutes", paddingMode == "nosave" ? "9" : "1"); // the server holds 1
      set("recording_post_offset_minutes", "2");
    }
    ctl(paddingMode == "hang" ? "api_hang=1" : "api_delay_ms=1000");
    if (paddingMode != "nosave" && paddingMode != "unset")
      paddingSaver = std::thread(
          [&secondFake]
          {
            sleep_ms(getenv("SAVE_AT_MS") ? atoi(getenv("SAVE_AT_MS")) : 1500);
            if (secondFake.port)
              set("port", std::to_string(secondFake.port));
            set("recording_pre_offset_minutes", "7");
            INFO("recording_pre_offset_minutes=7 during construction");
          });
  }
  // host_and_padding [late]: see the scenario. late: the server is down while the constructor runs, so the padding was
  // never synced from it, and the background thread would sync it while the restart is pending.
  // held_writes: Kodi creates the instance (addon.cpp's CreateInstance(), holdSettingsWrites) with every setting the
  // constructor syncs out of date: no API key or owner stamps yet, the admin flag, the padding (the server holds 1) and
  // the zone. On Kodi 22 a write from the thread creating the instance can abort Kodi (m_settingsWritesHeld).
  // redelivery_destroy: the same instance, its zone sync still owed when its re-delivery is released (the server's
  // settings list refused during construction, so no answer is kept for reuse).
  if (what == "redelivery_destroy")
    ctl("settings_status=503");
  // deep_answers (run with CTL="deep_answers=200000"): the constructor syncs the admin flag, the zone and the padding
  // (the server holds 1) from answers that each carry a value 200,000 levels deep.
  if (what == "deep_answers")
  {
    set("dispatcharr_is_admin", "false");
    set("recording_pre_offset_minutes", "9");
    set("recording_post_offset_minutes", "2");
  }
  if (what == "held_writes")
  {
    set("dispatcharr_is_admin", "false");
    set("recording_pre_offset_minutes", "9");
    set("recording_post_offset_minutes", "2");
  }
  if (what == "host_and_padding")
  {
    set("recording_pre_offset_minutes", "1"); // what the server holds, synced at an earlier start
    set("recording_post_offset_minutes", "2");
    if (argc > 4 && std::string(argv[4]) == "late")
      ctl("api_down=1");
  }
  if (what == "zone_unlisted" && zoneMode == "dropped")
    g_dropSetSetting = true;
  KODI_ADDON_INSTANCE_STRUCT* inst = MakePvrInstanceStruct();
  long c0 = ms();
  PVRDispatcharr* pvr;
  if (what == "escaped_exception_ctor")
  {
    // The constructor throws after the startup login has scheduled a connection report on a detached thread: reading
    // recurring_rule_timezone (the zone sync, after the API key) throws std::bad_alloc. The exception must reach the
    // caller, as it reaches CreateInstance() (addon.cpp), with that thread joined. Before Initialise()/Shutdown() the
    // members were destroyed with the thread still joinable, which is std::terminate (no RESULT line).
    g_throwOnSetting = "recurring_rule_timezone";
    bool threw = false;
    try
    {
      kodi::addon::IInstanceInfo info(inst);
      pvr = new PVRDispatcharr(info);
    }
    catch (const std::bad_alloc&)
    {
      threw = true;
    }
    g_throwOnSetting = nullptr;
    INFO("constructor %s after %ld ms", threw ? "threw" : "returned", ms() - c0);
    if (!threw)
    {
      FAIL("the constructor did not throw, so the scenario did not run");
      delete pvr;
    }
    curl_global_cleanup();
    printf("RESULT fails=%d\n", g_fail.load());
    return g_fail.load() ? 1 : 0;
  }
  {
    kodi::addon::IInstanceInfo info(inst);
    pvr = new PVRDispatcharr(info, what == "held_writes" || what == "redelivery_destroy" ||
                                       (what == "padding_ctor" && paddingMode == "moved_held"));
  }
  INFO("constructed in %ld ms; api_key now '%s'", ms() - c0, g_settings["api_key"].c_str());
  std::thread faultT;
  if (getenv("PVR_FAULTS"))
    faultT = std::thread(
        []
        {
          std::string spec = getenv("PVR_FAULTS");
          long base = ms();
          size_t p = 0;
          while (p < spec.size())
          {
            size_t semi = spec.find(';', p);
            std::string item = spec.substr(p, semi == std::string::npos ? std::string::npos : semi - p);
            size_t colon = item.find(':');
            long at = atol(item.substr(0, colon).c_str());
            while (ms() - base < at)
              sleep_ms(10);
            INFO("fault %s", item.substr(colon + 1).c_str());
            ctl(item.substr(colon + 1));
            if (semi == std::string::npos)
              break;
            p = semi + 1;
          }
        });
  if (what == "ctor_dtor")
  {
    sleep_ms(dur);
  }
  else if (what == "surface")
  {
    // wait for the background thread's first channel/EPG load the way Kodi would poll
    for (int i = 0; i < 100; i++)
    {
      int n = 0;
      if (A()->GetChannelsAmount(I(), &n) == PVR_ERROR_NO_ERROR && n > 0)
        break;
      sleep_ms(100);
    }
    Collected c0c;
    all_lists(c0c, true);
    INFO("channels=%zu groups=%zu members=%zu epg=%zu timers=%zu recs=%zu", c0c.channels.size(), c0c.groups.size(),
         c0c.members.size(), c0c.epg.size(), c0c.timers.size(), c0c.recordings.size());
    // The scenario's own premise: without channels every cycle below runs on nothing and passes.
    if (c0c.channels.empty())
      FAIL("the surface scenario loaded no channels");
    for (auto& ch : c0c.channels)
      INFO(" ch uid=%u num=%u.%u name=%s archive=%d", ch.iUniqueId, ch.iChannelNumber, ch.iSubChannelNumber,
           ch.strChannelName, ch.bHasArchive);
    for (auto& r : c0c.recordings)
      INFO(" rec id=%s title=%s dir=%s", r.strRecordingId, r.strTitle, r.strDirectory);
    std::atomic<bool> stop{false};
    std::atomic<long> cycles{0}, tfails{0};
    std::vector<std::thread> th;
    int nThreads = getenv("NTH") ? atoi(getenv("NTH")) : 4;
    for (int k = 0; k < nThreads; k++)
      th.emplace_back(
          [&, k]
          {
            std::mt19937 rng(k);
            while (!stop)
            {
              Collected c;
              all_lists(c, k % 2 == 0);
              if (!c.channels.empty() && k == 0)
                tfails += timer_cycle(rng, c.channels, c0c.epg);
              cycles++;
            }
          });
    th.emplace_back(
        [&]
        {
          std::mt19937 rng(77);
          while (!stop)
          {
            stream_cycle(rng, c0c.channels, c0c.recordings);
          }
        });
    th.emplace_back(
        [&]
        {
          std::mt19937 rng(5);
          size_t i = 0;
          while (!stop)
          {
            auto& kv = kSettingsCycle[i++ % (sizeof kSettingsCycle / sizeof kSettingsCycle[0])];
            set(kv[0], kv[1]);
            if (rng() % 7 == 0)
              g_dropSetSetting = !g_dropSetSetting;
            pvr->OnAddonSettingChanged(kv[0], kodi::addon::CSettingValue(kv[1]));
            if (rng() % 5 == 0)
              A()->OnSystemWake(I());
            sleep_ms(150);
          }
        });
    sleep_ms(dur);
    stop = true;
    for (auto& t : th)
      t.join();
    g_dropSetSetting = false;
    INFO("surface: cycles=%ld timer-add-fails=%ld sets=%ld notifies=%ld triggers=%ld", (long)cycles, (long)tfails,
         (long)g_setCount, (long)g_notifyCount, (long)g_triggerCount);
    if (cycles == 0)
      FAIL("no list cycle completed");
  }
  else if (what == "functional")
  {
    for (int i = 0; i < 100; i++)
    {
      int n = 0;
      if (A()->GetChannelsAmount(I(), &n) == PVR_ERROR_NO_ERROR && n > 0)
        break;
      sleep_ms(100);
    }
    Collected c;
    A()->GetChannels(I(), (PVR_HANDLE)&c, false);
    if (c.channels.empty())
      FAIL("no channels were listed");
    // The backend hostname is the configured host alone: no scheme, port or brackets (the connection string has those).
    {
      std::string host;
      PVR_ERROR he = abi::BackendHostname(I(), host);
      if (he != PVR_ERROR_NO_ERROR || host != "127.0.0.1")
        FAIL("the backend hostname was '%s' (err %d), expected the bare configured host", host.c_str(), (int)he);
      // A saved change the instance has not restarted for: both still name the server in use, not the new setting
      // (the 2026-11-14 sweep). Nothing else in the addon reads host or port after construction.
      set("host", "other.invalid");
      set("port", "1");
      const std::string inUse = "127.0.0.1:" + std::to_string(g_port);
      const std::string conn = abi::ConnectionString(I());
      std::string hostAfter;
      abi::BackendHostname(I(), hostAfter);
      set("host", "127.0.0.1");
      set("port", std::to_string(g_port));
      if (conn != inUse || hostAfter != "127.0.0.1")
        FAIL("after a saved host change the addon named '%s' / '%s', expected the server in use '%s'", conn.c_str(),
             hostAfter.c_str(), inUse.c_str());
    }
    // Radio: the fake's one radio channel (id 7, group 2, which also holds TV channels) is in the radio list only,
    // and the group is listed under both kinds with the members split the same way.
    {
      if (!abi::ReadCaps(I()).radio)
        FAIL("radio support was not declared");
      Collected r;
      A()->GetChannels(I(), (PVR_HANDLE)&r, true);
      if (r.channels.size() != 1 || r.channels[0].iUniqueId != 7 || !r.channels[0].bIsRadio)
        FAIL("the radio list holds %zu channels, expected only channel 7", r.channels.size());
      for (auto& ch : c.channels)
        if (ch.iUniqueId == 7 || ch.bIsRadio)
          FAIL("the TV list holds radio channel %u", ch.iUniqueId);
      for (bool radio : {false, true})
      {
        Collected gs;
        A()->GetChannelGroups(I(), (PVR_HANDLE)&gs, radio);
        bool found = false;
        for (auto& gr : gs.groups)
        {
          if (gr.bIsRadio != radio)
            FAIL("a group listed with radio=%d is flagged radio=%d", (int)radio, (int)gr.bIsRadio);
          Collected mem;
          A()->GetChannelGroupMembers(I(), (PVR_HANDLE)&mem, &gr);
          for (auto& m : mem.members)
            if ((m.iChannelUniqueId == 7) != radio)
              FAIL("group member %u is in the wrong kind of group (radio=%d)", m.iChannelUniqueId, (int)radio);
          if (!mem.members.empty())
            found = true;
        }
        if (!found)
          FAIL("no group with members was listed for radio=%d", (int)radio);
      }
    }
    // EPG: first call may answer "not loaded yet" -- retry like Kodi
    for (auto& ch : c.channels)
    {
      Collected e;
      PVR_ERROR err = PVR_ERROR_SERVER_ERROR;
      for (int i = 0; i < 50 && err != PVR_ERROR_NO_ERROR; i++)
      {
        e.epg.clear();
        e.epgTitles.clear();
        e.epgExtras.clear();
        err = A()->GetEPGForChannel(I(), (PVR_HANDLE)&e, (int)ch.iUniqueId, time(nullptr) - 86400,
                                    time(nullptr) + 2 * 86400);
        if (err != PVR_ERROR_NO_ERROR)
          sleep_ms(200);
      }
      std::map<unsigned, int> ids;
      int dup = 0;
      for (auto& t : e.epg)
        if (ids[t.iUniqueBroadcastId]++)
          dup++;
      INFO("epg ch %u (%u.%u): err=%d tags=%zu dupIds=%d first='%s' last='%s'", ch.iUniqueId, ch.iChannelNumber,
           ch.iSubChannelNumber, err, e.epg.size(), dup, e.epgTitles.empty() ? "" : e.epgTitles.front().c_str(),
           e.epgTitles.empty() ? "" : e.epgTitles.back().c_str());
      if (err != PVR_ERROR_NO_ERROR)
        FAIL("the guide of channel %u never loaded (err=%d)", ch.iUniqueId, err);
      else if (e.epg.empty())
        FAIL("channel %u has no guide entries", ch.iUniqueId);
      if (dup)
        FAIL("channel %u lists %d guide entries with a duplicate id", ch.iUniqueId, dup);
      // Every programme of the fake is in the category "News": the type colours Kodi's grid, the sub-type makes Kodi
      // show the category text rather than its own name for the type.
      for (auto& t : e.epg)
        if (t.iGenreType != EPG_EVENT_CONTENTMASK_NEWSCURRENTAFFAIRS || t.iGenreSubType != EPG_GENRE_USE_STRING)
        {
          FAIL("channel %u: a guide entry has genre type 0x%x, sub-type 0x%x", ch.iUniqueId, (unsigned)t.iGenreType,
               (unsigned)t.iGenreSubType);
          break;
        }
      // The icon and credits the fake gives by the title's last digit (fake_dispatcharr.py's xmltv()) reach Kodi, and
      // only on those programmes: EpgEntry keeps them in a side struct allocated only when one is set.
      {
        int seen[5] = {};
        for (size_t i = 0; i < e.epgTitles.size() && i < e.epgExtras.size(); i++)
        {
          const std::string& title = e.epgTitles[i];
          const Collected::EpgExtras& x = e.epgExtras[i];
          const size_t dash = title.rfind('-');
          if (title.rfind("Show ", 0) != 0 || dash == std::string::npos || dash + 2 != title.size() ||
              title[dash + 1] < '0' || title[dash + 1] > '4')
          {
            FAIL("channel %u: unexpected guide title '%s'", ch.iUniqueId, title.c_str());
            continue;
          }
          const int kind = title[dash + 1] - '0';
          seen[kind]++;
          const std::string icon = kind == 0 ? "https://example.invalid/art/" + title.substr(5) + ".png" : "";
          const bool credits = kind == 1;
          if (x.icon != icon || x.director != (credits ? "Dee Director" : "") ||
              x.writer != (credits ? "Wes Writer,Al Adapter" : "") ||
              x.cast != (credits ? "Ann Actor,Pat Presenter" : ""))
            FAIL("channel %u '%s': icon='%s' cast='%s' director='%s' writer='%s'", ch.iUniqueId, title.c_str(),
                 x.icon.c_str(), x.cast.c_str(), x.director.c_str(), x.writer.c_str());
        }
        if (!e.epg.empty() && (!seen[0] || !seen[1] || !seen[2] || !seen[3]))
          FAIL("channel %u: the guide lacks a programme of each extras kind (%d %d %d %d)", ch.iUniqueId, seen[0],
               seen[1], seen[2], seen[3]);
      }
      {
        std::lock_guard<std::mutex> g(c.mu);
        for (size_t i = 0; i < e.epg.size(); i++)
        {
          c.epg.push_back(e.epg[i]);
          c.epgTitles.push_back(e.epgTitles[i]);
        }
      }
    }
    // The guide fetch names the channel-id source and the catch-up depth of the fake's channels (3), and no forward
    // window.
    {
      std::string q = http("/__epgquery");
      if (q.find("\"tvg_id_source\": \"channel_number\"") == std::string::npos ||
          q.find("\"prev_days\": \"3\"") == std::string::npos || q.find("\"days\": ") != std::string::npos)
        FAIL("the guide was fetched with the query %s", q.c_str());
    }
    // Recording artwork and numbering: a recording whose programme had a poster gets it (the cached copy on the server,
    // by logo id) and its season and episode; one that only carries the channel's own logo as poster_logo_id gets no
    // artwork and no numbers.
    {
      Collected artRecs;
      A()->GetRecordings(I(), (PVR_HANDLE)&artRecs, false);
      const PVR_RECORDING* enriched = nullptr;
      const PVR_RECORDING* plain = nullptr;
      for (const auto& rec : artRecs.recordings)
      {
        if (abi::str(rec.strRecordingId) == "908")
          enriched = &rec;
        else if (abi::str(rec.strRecordingId) == "909")
          plain = &rec;
      }
      if (!enriched || !plain)
        FAIL("the enriched or the plain recording is missing from the list");
      else
      {
        const std::string thumb = abi::str(enriched->strThumbnailPath);
        if (thumb.find("/api/channels/logos/31/cache/") == std::string::npos)
          FAIL("a recording with a poster has the thumbnail '%s'", thumb.c_str());
        if (enriched->iSeriesNumber != 4 || enriched->iEpisodeNumber != 44)
          FAIL("a recording with season 4 episode 44 shows %d / %d", enriched->iSeriesNumber, enriched->iEpisodeNumber);
        if (!abi::str(plain->strThumbnailPath).empty())
          FAIL("a recording with only the channel's logo has the thumbnail '%s'", plain->strThumbnailPath);
        if (plain->iSeriesNumber != PVR_RECORDING_INVALID_SERIES_EPISODE ||
            plain->iEpisodeNumber != PVR_RECORDING_INVALID_SERIES_EPISODE)
          FAIL("a recording with no numbers shows %d / %d", plain->iSeriesNumber, plain->iEpisodeNumber);
      }
    }
    // A recording nothing titled shows its channel's name, not "Recording <id>"; one with a title keeps it.
    {
      Collected titleRecs;
      A()->GetRecordings(I(), (PVR_HANDLE)&titleRecs, false);
      std::string untitled, titled;
      for (const auto& rec : titleRecs.recordings)
      {
        if (abi::str(rec.strRecordingId) == "910")
          untitled = abi::str(rec.strTitle);
        else if (abi::str(rec.strRecordingId) == "908")
          titled = abi::str(rec.strTitle);
      }
      if (untitled != "Channel 1")
        FAIL("a recording with no title shows '%s', expected its channel's name", untitled.c_str());
      if (titled != "Enriched show")
        FAIL("a recording with a title shows '%s'", titled.c_str());
    }
    // The EDL: what comskip left decides whether the plugin is asked at all, and a break over the whole recording is
    // dropped. Three hour-long recordings in the fake: no commercials found (905), an ordinary break (906), one break
    // over the whole hour (907). The fake's plugin answers with a break for each whatever the metadata says.
    {
      Collected edlRecs;
      A()->GetRecordings(I(), (PVR_HANDLE)&edlRecs, false);
      auto edlCalls = [&](int rid) -> bool
      { return http("/__stats").find("\"edl " + std::to_string(rid) + "\"") != std::string::npos; };
      auto edlFor = [&](int rid, int& n) -> PVR_EDL_ENTRY
      {
        PVR_RECORDING rec{};
        abi::setf(rec.strRecordingId, "%d", rid);
        const std::vector<PVR_EDL_ENTRY> entries = abi::RecordingEdl(I(), &rec);
        n = (int)entries.size();
        return n > 0 ? entries[0] : PVR_EDL_ENTRY{};
      };
      int n905 = -1, n906 = -1, n907 = -1;
      edlFor(905, n905);
      PVR_EDL_ENTRY e906 = edlFor(906, n906);
      edlFor(907, n907);
      if (n905 != 0 || edlCalls(905))
        FAIL("a recording comskip found no commercials in gave %d EDL entries and the plugin %s asked", n905,
             edlCalls(905) ? "was" : "was not");
      if (n906 != 1 || e906.start != 300000 || !edlCalls(906))
        FAIL("an ordinary break was not passed on (%d entries, start %lld)", n906, (long long)e906.start);
      if (n907 != 0 || !edlCalls(907))
        FAIL("a break over the whole recording gave %d entries (plugin asked: %d), expected none after asking", n907,
             (int)edlCalls(907));
    }
    time_t now = time(nullptr);
    // EPG-based one-time on channel 6 (5.1), next programme
    PVR_TIMER t{};
    t.iTimerType = 3;
    t.iClientChannelUid = 6;
    t.state = PVR_TIMER_STATE_SCHEDULED;
    for (size_t i = 0; i < c.epg.size(); i++)
      if (c.epg[i].iUniqueChannelId == 6 && c.epg[i].startTime > now)
      {
        t.startTime = c.epg[i].startTime;
        t.endTime = c.epg[i].endTime;
        t.iEpgUid = c.epg[i].iUniqueBroadcastId;
        abi::setf(t.strTitle, "%s", c.epgTitles[i].c_str());
        break;
      }
    auto mustAdd = [&](const char* what2, PVR_TIMER* timer)
    {
      PVR_ERROR rc = A()->AddTimer(I(), timer);
      INFO("AddTimer %s: %d (epguid %u title %s)", what2, rc, timer->iEpgUid, timer->strTitle);
      if (rc != PVR_ERROR_NO_ERROR)
        FAIL("AddTimer %s failed (%d)", what2, rc);
    };
    if (!t.startTime)
      FAIL("no upcoming guide entry on channel 6 to record");
    mustAdd("epg-based", &t);
    // The recording it created carries the guide programme the search found (its id and title, the way Dispatcharr's
    // own guide posts it), so the server's 80% time-slot match has nothing left to fail at. Without the search endpoint
    // (an older Dispatcharr) the timer still gets created, with only the window, as before.
    {
      std::string db = http("/__db");
      if (db.find("\"title\": \"Guide programme\"") == std::string::npos ||
          db.find("\"id\": 4242") == std::string::npos || db.find("From the programme search") == std::string::npos)
        FAIL("the EPG-based recording did not carry the looked-up programme: %s", db.c_str());
      http("/__ctl?program_search=off");
      PVR_TIMER later{};
      later.iTimerType = 3;
      later.iClientChannelUid = 6;
      later.state = PVR_TIMER_STATE_SCHEDULED;
      for (size_t i = 0; i < c.epg.size(); i++)
        if (c.epg[i].iUniqueChannelId == 6 && c.epg[i].startTime > t.startTime)
        {
          later.startTime = c.epg[i].startTime;
          later.endTime = c.epg[i].endTime;
          later.iEpgUid = c.epg[i].iUniqueBroadcastId;
          abi::setf(later.strTitle, "%s", c.epgTitles[i].c_str());
          break;
        }
      if (!later.startTime)
        FAIL("no second upcoming guide entry on channel 6");
      mustAdd("epg-based, no programme search", &later);
      http("/__ctl?program_search=");
      std::string db2 = http("/__db");
      size_t guide = 0, n = 0;
      while ((guide = db2.find("Guide programme", guide)) != std::string::npos)
      {
        n++;
        guide++;
      }
      if (n != 1)
        FAIL("a timer made without the programme search still carried a looked-up programme (%zu)", n);
    }
    // instant recording: start 0, and named after the channel, which is what Kodi sends for one
    PVR_TIMER inst{};
    inst.iTimerType = 1;
    inst.iClientChannelUid = 2;
    inst.startTime = 0;
    inst.endTime = now + 1800;
    inst.iEpgUid = PVR_TIMER_NO_EPG_UID;
    abi::setf(inst.strTitle, "Channel 2");
    mustAdd("instant", &inst);
    PVR_TIMER r{};
    r.iTimerType = 4;
    r.iClientChannelUid = 1;
    abi::setf(r.strTitle, "Daily");
    r.startTime = now + 3600;
    r.endTime = now + 5400;
    r.firstDay = now;
    r.iWeekdays = 0x1F;
    mustAdd("recurring", &r);
    PVR_TIMER s{};
    s.iTimerType = 2;
    s.iClientChannelUid = 3;
    abi::setf(s.strTitle, "Show 3-1");
    abi::setf(s.strEpgSearchString, "Show 3-1");
    s.bStartAnyTime = s.bEndAnyTime = true;
    mustAdd("series", &s);
    // series_rule_title_mode: a rule created under the default (Exact) sends no title_mode at all, which is exactly
    // what it sent before the setting existed; Contains and Whole words send that mode; a value outside the list sends
    // none. The setting is read when a rule is created, so it is changed between the adds, as the settings dialog does.
    {
      auto ruleBody = [&](const std::string& db, const char* title) -> std::string
      {
        const size_t at = db.find(std::string("\"title\": \"") + title + "\"");
        if (at == std::string::npos)
          return "";
        return db.substr(at, db.find('}', at) - at);
      };
      auto addSeriesUnder = [&](const char* mode, const char* title)
      {
        set("series_rule_title_mode", mode);
        pvr->OnAddonSettingChanged("series_rule_title_mode", kodi::addon::CSettingValue(mode));
        PVR_TIMER x{};
        x.iTimerType = 2;
        x.iClientChannelUid = 3;
        abi::setf(x.strTitle, "%s", title);
        abi::setf(x.strEpgSearchString, "%s", title);
        x.bStartAnyTime = x.bEndAnyTime = true;
        mustAdd(title, &x);
      };
      addSeriesUnder("1", "Show 3-2");
      addSeriesUnder("2", "Show 3-3");
      addSeriesUnder("7", "Show 3-4");
      addSeriesUnder("0", "Show 3-5");
      const std::string dbRules = http("/__db");
      auto check = [&](const char* title, const char* wanted)
      {
        const std::string body = ruleBody(dbRules, title);
        if (body.empty())
          FAIL("the series rule '%s' never reached the server: %s", title, dbRules.c_str());
        else if (wanted[0] == 0 && body.find("title_mode") != std::string::npos)
          FAIL("series rule '%s' sent a title_mode it should not have: %s", title, body.c_str());
        else if (wanted[0] != 0 && body.find(std::string("\"title_mode\": \"") + wanted + "\"") == std::string::npos)
          FAIL("series rule '%s' should carry title_mode '%s': %s", title, wanted, body.c_str());
      };
      check("Show 3-1", "");
      check("Show 3-2", "contains");
      check("Show 3-3", "search");
      check("Show 3-4", "");
      check("Show 3-5", "");
    }
    // A series rule with no title (a description-only rule) must never be deleted from Kodi, nor re-keyed by an edit
    // that would have to delete it afterwards: Dispatcharr's delete of such a rule also removes every upcoming
    // recording on its channel (every one, for a channel-less rule), confirmed live. The rule is seeded straight into
    // the fake, as Dispatcharr's web interface can make one. A titled rule still deletes, and an edit that keeps the
    // rule's identity still goes through.
    {
      auto stat = [&](const char* key) -> long
      {
        const std::string s = http("/__stats");
        const std::string k = std::string("\"") + key + "\": ";
        const size_t at = s.find(k);
        return at == std::string::npos ? 0 : atol(s.c_str() + at + k.size());
      };
      ctl("seed_empty_title_rule=1");
      Collected got;
      A()->GetTimers(I(), (PVR_HANDLE)&got);
      const PVR_TIMER* bare = nullptr;
      const PVR_TIMER* titled = nullptr;
      for (const auto& x : got.timers)
      {
        if (x.iTimerType != 2)
          continue;
        if (abi::str(x.strTitle).empty())
          bare = &x;
        else if (abi::str(x.strTitle) == "Show 3-5")
          titled = &x;
      }
      if (!bare)
        FAIL("the seeded series rule with no title was not listed as a timer");
      else
      {
        const long deletes = stat("DELETE /api/channels/series-rules/");
        const long posts = stat("POST /api/channels/series-rules/");
        PVR_TIMER rekey = *bare;
        abi::setf(rekey.strTitle, "Re-keyed");
        abi::setf(rekey.strEpgSearchString, "Re-keyed");
        if (A()->UpdateTimer(I(), &rekey) == PVR_ERROR_NO_ERROR)
          FAIL("an edit that re-keys a series rule with no title was accepted");
        PVR_TIMER del = *bare;
        if (A()->DeleteTimer(I(), &del, false) == PVR_ERROR_NO_ERROR)
          FAIL("a series rule with no title was deleted from Kodi");
        if (stat("DELETE /api/channels/series-rules/") != deletes)
          FAIL("a DELETE for the series rule with no title reached the server (it purges the channel's recordings)");
        if (stat("POST /api/channels/series-rules/") != posts)
          FAIL("the refused re-keying still posted a series rule");
        const std::string db = http("/__db");
        if (db.find("zzz description filter") == std::string::npos)
          FAIL("the series rule with no title is gone from the server: %s", db.c_str());
        if (db.find("Re-keyed") != std::string::npos)
          FAIL("the refused re-keying left a rule behind: %s", db.c_str());
        // An edit that keeps the rule's identity (same empty title, same channel) is an in-place upsert.
        PVR_TIMER same = *bare;
        same.iPreventDuplicateEpisodes = 1;
        if (A()->UpdateTimer(I(), &same) != PVR_ERROR_NO_ERROR)
          FAIL("an edit that keeps a series rule's identity was refused");
        if (stat("POST /api/channels/series-rules/") != posts + 1)
          FAIL("the identity-keeping edit of a series rule with no title was not posted");
      }
      if (!titled)
        FAIL("the control series rule 'Show 3-5' was not listed as a timer");
      else
      {
        const long deletes = stat("DELETE /api/channels/series-rules/");
        PVR_TIMER del = *titled;
        if (A()->DeleteTimer(I(), &del, false) != PVR_ERROR_NO_ERROR)
          FAIL("a titled series rule could not be deleted");
        if (stat("DELETE /api/channels/series-rules/") != deletes + 1)
          FAIL("deleting a titled series rule did not reach the server");
        if (http("/__db").find("Show 3-5") != std::string::npos)
          FAIL("the deleted series rule 'Show 3-5' is still on the server");
      }
    }
    // Two rules sharing one ClientIndex (a 30-bit hash with no collision handling, the 2026-11-14 sweep): an edit or
    // delete of either is refused before any request, since which one Kodi means is unknown. Before, both acted on the
    // first rule listed.
    {
      auto stat = [&](const char* key) -> long
      {
        const std::string s = http("/__stats");
        const std::string k = std::string("\"") + key + "\": ";
        const size_t at = s.find(k);
        return at == std::string::npos ? 0 : atol(s.c_str() + at + k.size());
      };
      std::unordered_map<unsigned int, int> seen;
      int a = -1, b = -1;
      for (int i = 0; i < 400000 && b < 0; ++i)
      {
        auto ins = seen.emplace(dispatcharr::ComputeSeriesRuleClientIndex("Show " + std::to_string(i), "", 0), i);
        if (!ins.second)
        {
          a = ins.first->second;
          b = i;
        }
      }
      if (b < 0)
        FAIL("no colliding pair of series-rule titles was found");
      else
      {
        ctl("seed_colliding_rules=" + std::to_string(a) + "," + std::to_string(b));
        const unsigned int index = dispatcharr::ComputeSeriesRuleClientIndex("Show " + std::to_string(b), "", 0);
        Collected got;
        A()->GetTimers(I(), (PVR_HANDLE)&got);
        const PVR_TIMER* second = nullptr;
        for (const auto& x : got.timers)
          if (x.iTimerType == 2 && x.iClientIndex == index && abi::str(x.strTitle) == "Show " + std::to_string(b))
            second = &x;
        if (!second)
          FAIL("the second of the colliding series rules was not listed as a timer");
        else
        {
          const long deletes = stat("DELETE /api/channels/series-rules/");
          const long posts = stat("POST /api/channels/series-rules/");
          PVR_TIMER edit = *second;
          edit.iPreventDuplicateEpisodes = 1;
          if (A()->UpdateTimer(I(), &edit) == PVR_ERROR_NO_ERROR)
            FAIL("an edit of a series rule whose index another rule shares was accepted");
          PVR_TIMER del = *second;
          if (A()->DeleteTimer(I(), &del, false) == PVR_ERROR_NO_ERROR)
            FAIL("a series rule whose index another rule shares was deleted");
          if (stat("DELETE /api/channels/series-rules/") != deletes ||
              stat("POST /api/channels/series-rules/") != posts)
            FAIL("a refused edit or delete of a colliding series rule still reached the server");
          const std::string db = http("/__db");
          for (int n : {a, b})
            if (db.find("\"Show " + std::to_string(n) + "\"") == std::string::npos)
              FAIL("the colliding series rule 'Show %d' is gone from the server", n);
        }
      }
    }
    // A series rule delete names the rule exactly: Dispatcharr keys a rule by (tvg_id, title, epg_source_id), and the
    // fake now matches as it does, so a delete with a wrong or missing tvg_id or source removes nothing or the wrong
    // rule. Four channel-less rules share a title: two tvg_ids, and one tvg_id pinned to sources 5 and 7. Deleting one
    // of each pair from Kodi must leave its sibling.
    {
      ctl("seed_sibling_rules=1");
      struct Sibling
      {
        const char* tvgId;
        int source;
      };
      const Sibling siblings[] = {{"sib.one", 0}, {"sib.two", 0}, {"sib.three", 5}, {"sib.three", 7}};
      Collected got;
      A()->GetTimers(I(), (PVR_HANDLE)&got);
      auto find = [&](const Sibling& sib) -> const PVR_TIMER*
      {
        const unsigned int index = dispatcharr::ComputeSeriesRuleClientIndex("Sibling Show", sib.tvgId, sib.source);
        for (const auto& x : got.timers)
          if (x.iTimerType == 2 && x.iClientIndex == index)
            return &x;
        return nullptr;
      };
      auto onServer = [&](const Sibling& sib)
      {
        const auto db = nlohmann::json::parse(http("/__db"), nullptr, false);
        if (!db.is_object() || !db.contains("series"))
          return false;
        for (const auto& r : db["series"])
          if (r.value("title", "") == "Sibling Show" && r.value("tvg_id", "") == sib.tvgId &&
              r.value("epg_source_id", 0) == sib.source)
            return true;
        return false;
      };
      bool listed = true;
      for (const auto& sib : siblings)
        if (!find(sib))
        {
          FAIL("the seeded series rule (%s, source %d) was not listed as a timer", sib.tvgId, sib.source);
          listed = false;
        }
      if (listed)
      {
        // Each delete is followed by the check that its sibling is still there and that it is gone.
        for (int pair : {0, 2})
        {
          const Sibling& gone = siblings[pair];
          const Sibling& kept = siblings[pair + 1];
          PVR_TIMER del = *find(gone);
          if (A()->DeleteTimer(I(), &del, false) != PVR_ERROR_NO_ERROR)
            FAIL("deleting the series rule (%s, source %d) failed", gone.tvgId, gone.source);
          if (onServer(gone))
            FAIL("the deleted series rule (%s, source %d) is still on the server", gone.tvgId, gone.source);
          if (!onServer(kept))
            FAIL("deleting (%s, source %d) also removed (%s, source %d)", gone.tvgId, gone.source, kept.tvgId,
                 kept.source);
        }
        for (int pair : {1, 3})
        {
          PVR_TIMER del = *find(siblings[pair]);
          A()->DeleteTimer(I(), &del, false);
        }
        if (http("/__db").find("Sibling Show") != std::string::npos)
          FAIL("the sibling series rules were not all deleted");
      }
    }
    // A pinned rule and an unpinned one with the same title and tvg_id: Dispatcharr's delete of either removes both
    // (unscoped, it takes every source; scoped, it takes the unpinned rule too; confirmed live 2026-11-12), so neither
    // may be deleted from Kodi, and an edit that re-keys the pinned one keeps the old rule rather than delete it.
    {
      auto stat = [&](const char* key) -> long
      {
        const std::string st = http("/__stats");
        const std::string k = std::string("\"") + key + "\": ";
        const size_t at = st.find(k);
        return at == std::string::npos ? 0 : atol(st.c_str() + at + k.size());
      };
      auto pairCount = [&]()
      {
        int n = 0;
        const auto db = nlohmann::json::parse(http("/__db"), nullptr, false);
        if (db.is_object() && db.contains("series"))
          for (const auto& r : db["series"])
            if (r.value("title", "") == "Pair Show" && r.value("tvg_id", "") == "pair.tvg")
              n++;
        return n;
      };
      ctl("seed_pinned_pair=1");
      Collected got;
      A()->GetTimers(I(), (PVR_HANDLE)&got);
      const PVR_TIMER* pinned = nullptr;
      const PVR_TIMER* unpinned = nullptr;
      for (const auto& x : got.timers)
      {
        if (x.iTimerType != 2)
          continue;
        if (x.iClientIndex == dispatcharr::ComputeSeriesRuleClientIndex("Pair Show", "pair.tvg", 5))
          pinned = &x;
        else if (x.iClientIndex == dispatcharr::ComputeSeriesRuleClientIndex("Pair Show", "pair.tvg", 0))
          unpinned = &x;
      }
      if (!pinned || !unpinned)
        FAIL("the seeded pinned/unpinned pair was not listed (pinned %d, unpinned %d)", pinned != nullptr,
             unpinned != nullptr);
      else
      {
        const long deletes = stat("DELETE /api/channels/series-rules/");
        for (const PVR_TIMER* t : {pinned, unpinned})
        {
          PVR_TIMER del = *t;
          if (A()->DeleteTimer(I(), &del, false) == PVR_ERROR_NO_ERROR)
            FAIL("deleting the %s rule of a pinned/unpinned pair was accepted", t == pinned ? "pinned" : "unpinned");
        }
        if (stat("DELETE /api/channels/series-rules/") != deletes)
          FAIL("a DELETE for a rule of a pinned/unpinned pair reached the server (it removes both)");
        if (pairCount() != 2)
          FAIL("the pinned/unpinned pair is no longer both on the server (%d left)", pairCount());
        // Re-keying the pinned rule (a new search text) saves the new rule and leaves the old one.
        PVR_TIMER rekey = *pinned;
        abi::setf(rekey.strTitle, "Pair Show Renamed");
        abi::setf(rekey.strEpgSearchString, "Pair Show Renamed");
        if (A()->UpdateTimer(I(), &rekey) != PVR_ERROR_NO_ERROR)
          FAIL("re-keying the pinned rule of a pair failed");
        if (stat("DELETE /api/channels/series-rules/") != deletes)
          FAIL("re-keying the pinned rule of a pair deleted the old rule (the delete removes the unpinned one too)");
        if (pairCount() != 2)
          FAIL("re-keying the pinned rule of a pair left %d of the pair on the server", pairCount());
        if (http("/__db").find("Pair Show Renamed") == std::string::npos)
          FAIL("the re-keyed rule was not saved");
      }
    }
    // A manual timer's typed name is written to the server (it would otherwise give way to the channel's name once the
    // pending-title cache expires); a manual timer that carries the channel's name, which is what Kodi's dialog sends
    // for an empty or default name, and a guide timer are not (writing marks the recording user_edited, which stops
    // Dispatcharr's own enrichment).
    {
      auto addManual = [&](const char* title)
      {
        PVR_TIMER m{};
        m.iTimerType = 1;
        m.iClientChannelUid = 4;
        m.state = PVR_TIMER_STATE_SCHEDULED;
        m.startTime = now + 10800;
        m.endTime = m.startTime + 1800;
        m.iEpgUid = PVR_TIMER_NO_EPG_UID;
        abi::setf(m.strTitle, "%s", title);
        mustAdd(title, &m);
      };
      addManual("Typed manual name");
      addManual("Channel 4");
      const std::string dbTitles = http("/__db");
      const size_t typedAt = dbTitles.find("\"title\": \"Typed manual name\"");
      if (typedAt == std::string::npos)
        FAIL("a manual timer's typed name was not stored on the server: %s", dbTitles.c_str());
      else if (dbTitles.find("\"user_edited\": true", typedAt > 200 ? typedAt - 200 : 0) == std::string::npos)
        FAIL("the stored typed name is not marked user_edited: %s", dbTitles.c_str());
      // The one with the channel's name stored nothing, and the guide timer added earlier stored no rename either: the
      // only user_edited recording is the typed one.
      size_t edited = 0, at = 0;
      while ((at = dbTitles.find("\"user_edited\"", at)) != std::string::npos)
      {
        edited++;
        at++;
      }
      if (edited != 1)
        FAIL("expected exactly one recording renamed by AddTimer, found %d: %s", (int)edited, dbTitles.c_str());
    }
    sleep_ms(1500);
    Collected tt;
    PVR_ERROR timersRc = A()->GetTimers(I(), (PVR_HANDLE)&tt);
    INFO("GetTimers: %d", timersRc);
    if (timersRc != PVR_ERROR_NO_ERROR)
      FAIL("GetTimers failed (%d)", timersRc);
    // The four timers just added (a recurring rule is listed with its occurrences, so at least those four).
    if (tt.timers.size() < 4)
      FAIL("GetTimers listed %zu timers after four were added", tt.timers.size());
    for (auto& x : tt.timers)
      INFO(" timer idx=%u parent=%u type=%u ch=%d state=%d start=%ld end=%ld epg=%u title='%s' days=%u first=%ld",
           x.iClientIndex, x.iParentClientIndex, x.iTimerType, x.iClientChannelUid, x.state, (long)x.startTime - now,
           (long)x.endTime - now, x.iEpgUid, x.strTitle, x.iWeekdays, (long)x.firstDay);
    // Kodi's timer dialog edits a copy of the rule taken when it opened. Another client renames the rule and a refresh
    // reports that while the dialog is still open; the user then changes only the days. The rename must survive: the
    // edit is diffed against what the dialog was filled from, found by the series link Kodi hands back.
    {
      const PVR_TIMER* daily = nullptr;
      for (const auto& x : tt.timers)
        if (x.iTimerType == 4 && abi::str(x.strTitle) == "Daily")
          daily = &x;
      if (!daily)
        FAIL("the recurring rule 'Daily' was not listed as a timer");
      else if (abi::str(daily->strSeriesLink).empty())
        FAIL("the recurring rule was listed with no series link");
      else
      {
        const PVR_TIMER opened = *daily;
        ctl("recurring_rename=Daily:Renamed%20Elsewhere");
        // Any change the addon makes invalidates its timer cache, as the realtime event or the periodic refresh would.
        PVR_TIMER poke{};
        poke.iTimerType = 1;
        poke.iClientChannelUid = 4;
        poke.state = PVR_TIMER_STATE_SCHEDULED;
        poke.startTime = now + 14400;
        poke.endTime = poke.startTime + 1800;
        poke.iEpgUid = PVR_TIMER_NO_EPG_UID;
        abi::setf(poke.strTitle, "Refresh poke");
        mustAdd("refresh poke", &poke);
        Collected refreshed;
        A()->GetTimers(I(), (PVR_HANDLE)&refreshed);
        bool sawRename = false;
        for (const auto& x : refreshed.timers)
          if (x.iTimerType == 4 && x.iClientIndex == opened.iClientIndex)
          {
            sawRename = abi::str(x.strTitle) == "Renamed Elsewhere";
            if (abi::str(x.strSeriesLink) == abi::str(opened.strSeriesLink))
              FAIL("the renamed rule kept the series link of the report before it");
          }
        if (!sawRename)
          FAIL("the refresh did not report the rename made elsewhere");
        // Only that the days changed: the harness's zones shift which server days Kodi's weekdays become.
        auto ruleDays = [&]() -> std::string
        {
          const std::string db = http("/__db");
          const size_t at = db.find("\"days_of_week\": ", db.find("\"recurring\": "));
          return at == std::string::npos ? "" : db.substr(at, db.find(']', at) - at);
        };
        const std::string daysBefore = ruleDays();
        PVR_TIMER edited = opened;
        edited.iWeekdays = 0x60; // Saturday and Sunday
        if (A()->UpdateTimer(I(), &edited) != PVR_ERROR_NO_ERROR)
          FAIL("the days-only edit of the recurring rule was refused");
        const std::string db = http("/__db");
        if (db.find("Renamed Elsewhere") == std::string::npos)
          FAIL("the edit from the dialog opened before the rename sent the old name back: %s", db.c_str());
        if (daysBefore.empty() || ruleDays() == daysBefore)
          FAIL("the days-only edit did not reach the server (%s): %s", daysBefore.c_str(), db.c_str());
      }
    }
    Collected rr;
    A()->GetRecordings(I(), (PVR_HANDLE)&rr, false);
    for (auto& x : rr.recordings)
      INFO(" rec id=%s title='%s' ch=%d dur=%d epg=%u", x.strRecordingId, x.strTitle, x.iChannelUid, x.iDuration,
           x.iEpgEventId);
    printf("serverdb=%s\n", http("/__db").c_str());
  }
  else if (what == "refresh_events")
  {
    // The realtime socket tells the addon an M3U refresh finished: one that changed channels makes it fetch the channel
    // list again within moments; one that changed none (the usual scheduled refresh) costs nothing. (The EPG case
    // schedules a fetch a minute out, which is unit-tested but too slow for this harness.)
    auto stat = [&](const char* key) -> long
    {
      const std::string all = http("/__stats");
      const size_t at = all.find(std::string("\"") + key + "\": ");
      return at == std::string::npos ? 0 : atol(all.c_str() + at + strlen(key) + 4);
    };
    for (int i = 0; i < 100 && stat("GET /ws/") < 1; i++)
      sleep_ms(100);
    if (stat("GET /ws/") < 1)
      FAIL("the realtime socket never connected");
    // let the startup fetches settle before counting
    sleep_ms(3000);
    const char* kChannels = "GET /api/channels/channels/";
    const std::string kUnchanged =
        "%7B%22type%22%3A%22update%22%2C%22data%22%3A%7B%22type%22%3A%22m3u_refresh%22%2C%22account%22%3A5%2C%22action%"
        "22%3A%22parsing%22%2C%22status%22%3A%22success%22%2C%22progress%22%3A100%2C%22channels_created%22%3A0%2C%"
        "22channels_updated%22%3A0%2C%22channels_deleted%22%3A0%7D%7D";
    const long before = stat(kChannels);
    ctl("ws_push=" + kUnchanged);
    sleep_ms(4000);
    INFO("channel fetches: %ld before, %ld after an M3U refresh that changed nothing", before, stat(kChannels));
    if (stat(kChannels) != before)
      FAIL("an M3U refresh that changed no channel made the addon fetch the channel list");
    ctl("ws_push=" + kM3uChanged);
    long after = before;
    for (int i = 0; i < 100 && after == before; i++)
    {
      sleep_ms(200);
      after = stat(kChannels);
    }
    INFO("channel fetches: %ld before, %ld after an M3U refresh that created channels", before, after);
    if (after == before)
      FAIL("an M3U refresh that created channels did not make the addon fetch the channel list again");
  }
  else if (what == "guide_triggers")
  {
    // Which channels Kodi is asked to import the guide of again after a load (TellKodiOfChangedGuides()): all after the
    // first; none after the same guide, once Kodi has come for what it was told of, and again those it has not come
    // for; the edited one alone; all after a wake. Each load is waited for by the line logged once its triggers are
    // out, so "none" is not a load that never came.
    long loads = 0;
    auto told = [&]() -> std::vector<unsigned int>
    {
      ++loads;
      for (int i = 0; i < 150 && g_logWatchCount < loads; i++)
        sleep_ms(100);
      if (g_logWatchCount != loads)
        FAIL("%d guide loads, expected %ld", g_logWatchCount.load(), loads);
      std::lock_guard<std::mutex> lock(g_epgTriggerMu);
      return std::exchange(g_epgTriggers, {});
    };
    auto ask = [&](unsigned int uid, time_t span)
    {
      Collected c;
      const time_t now = time(nullptr);
      A()->GetEPGForChannel(I(), (PVR_HANDLE)&c, uid, now, now + span);
    };
    auto reload = [&]() -> std::vector<unsigned int>
    {
      // No refresh interval, so the request below finds the guide stale and wakes the background thread. It spans half
      // an hour, a lookup of one programme, which must not count as Kodi having come for the channel.
      pvr->OnAddonSettingChanged("epg_refresh_hours", kodi::addon::CSettingValue("0"));
      ask(1, 1800);
      auto channels = told();
      pvr->OnAddonSettingChanged("epg_refresh_hours", kodi::addon::CSettingValue("4"));
      return channels;
    };
    auto expect = [&](const char* step, const std::vector<unsigned int>& got, const std::vector<unsigned int>& want)
    {
      INFO("%s: %zu channel(s) told", step, got.size());
      if (got != want)
        FAIL("%s: Kodi was told of %zu channel(s), expected %zu (or others, or in another order)", step, got.size(),
             want.size());
    };
    const std::vector<unsigned int> all = {1, 2, 3, 4, 5, 6, 7};
    expect("first load", told(), all);
    expect("same guide, Kodi has not come for any", reload(), all);
    for (unsigned int uid : all)
      if (uid != 3)
        ask(uid, 86400);
    expect("same guide, Kodi has not come for one", reload(), {3});
    g_throwInEpgTransfer = true;
    ask(3, 86400);
    g_throwInEpgTransfer = false;
    expect("same guide, the answer to the one failed", reload(), {3});
    ask(3, 86400);
    expect("same guide, Kodi has come for all", reload(), {});
    ctl("guide_edit=5.1"); // channel id 6
    expect("one channel edited", reload(), {6});
    ask(6, 86400);
    expect("same guide after the edit", reload(), {});
    A()->OnSystemWake(I());
    ask(1, 1800);
    expect("after a wake", told(), all);
  }
  else if (what == "guide_before_manager")
  {
    // The guide is loaded, and every channel asked for, before Kodi's PVR manager starts, which discards what was asked
    // (CPVREpgContainer::Unload()). Its first GetChannels() is the sign of that; the channels its own first pass does
    // not come for must then be asked for again, once, after it has gone quiet, and the ones it takes must not.
    for (int i = 0; i < 150 && !g_logWatchCount; i++)
      sleep_ms(100);
    auto told = []
    {
      std::lock_guard<std::mutex> lock(g_epgTriggerMu);
      return std::exchange(g_epgTriggers, {});
    };
    auto pass = [&](unsigned int uid)
    {
      Collected c;
      const time_t now = time(nullptr);
      A()->GetEPGForChannel(I(), (PVR_HANDLE)&c, uid, now, now + 86400);
    };
    const size_t first = told().size();
    if (first != 7)
      FAIL("the premise: %zu channels asked for before the manager started, expected 7", first);
    Collected c;
    A()->GetChannels(I(), (PVR_HANDLE)&c, false);
    // Kodi still loads timers and recordings: however long that takes, its first pass has not begun.
    sleep_ms(12000);
    if (const size_t early = told().size())
      FAIL("%zu channels asked for again before Kodi had finished loading", early);
    int amount = 0;
    A()->GetChannelsAmount(I(), &amount); // its GUI info thread, started right before the guide's
    pass(1);
    sleep_ms(6000);
    pass(2);
    const long quietFrom = ms();
    // Ten seconds of quiet from the pass's last channel, not from GetChannels(), and the thread looks once a second.
    std::vector<unsigned int> again;
    while (again.empty() && ms() - quietFrom < 20000)
    {
      sleep_ms(50);
      again = told();
    }
    const long took = ms() - quietFrom;
    sleep_ms(300);
    for (unsigned int uid : told())
      again.push_back(uid);
    INFO("%zu channel(s) asked for again after %ld ms", again.size(), took);
    if (again != std::vector<unsigned int>{3, 4, 5, 6, 7})
      FAIL("%zu channels asked for again, expected 3 to 7 in order", again.size());
    if (took < 9900 || took > 13000)
      FAIL("asked again after %ld ms of quiet, expected about 10 s", took);
    // A later channel update is no manager start.
    A()->GetChannels(I(), (PVR_HANDLE)&c, false);
    sleep_ms(12500);
    if (const size_t more = told().size())
      FAIL("%zu channels asked for a third time", more);
  }
  else if (what == "offset_cross_check")
  {
    // The server's zone is a fixed UTC+9 in the table; the occurrence the fake server materialized for a 19:30 rule
    // starts at 11:30 UTC, which is UTC+8. The rule's displayed start must follow the server, not the table
    // (ServerOffsetCrossCheck.h), once two evaluations in a row have said so.
    // (the zone, the rule and its occurrence are set up before the instance is constructed, see above)
    auto ruleStart = [&]() -> long
    {
      Collected tt;
      A()->GetTimers(I(), (PVR_HANDLE)&tt);
      for (auto& x : tt.timers)
        // the rule itself (a repeating timer), not the occurrence listed under it, which has the same title
        if (x.iTimerType == 4 && abi::str(x.strTitle) == "ZZZ offset rule")
          return (long)x.startTime;
      return -1;
    };
    // Only the time of day is compared: the date is today's, whenever the scenario runs.
    constexpr long kServerTimeOfDay = 11 * 3600 + 1800; // 19:30 at UTC+8
    constexpr long kTableTimeOfDay = 10 * 3600 + 1800;  // 19:30 at UTC+9
    long start = -1, first = -1;
    for (int i = 0; i < 60; i++)
    {
      start = ruleStart();
      if (first < 0 && start >= 0)
        first = start;
      if (start >= 0 && ((start % 86400) + 86400) % 86400 == kServerTimeOfDay)
        break;
      sleep_ms(250);
    }
    INFO("zone setting now '%s', manual offset '%s'", g_settings["recurring_rule_timezone"].c_str(),
         g_settings["recurring_rule_utc_offset_minutes"].c_str());
    INFO("rule start %ld (first seen %ld), time of day %ld; the server's is %ld, the table's %ld", start, first,
         ((start % 86400) + 86400) % 86400, kServerTimeOfDay, kTableTimeOfDay);
    if (g_settings["recurring_rule_timezone"] != "Asia/Tokyo")
      FAIL("the zone setting was not selected from the server's zone, so the check did not run against the table");
    if (((start % 86400) + 86400) % 86400 != kServerTimeOfDay)
      FAIL("the rule's start does not follow the offset the server applied");
    // One evaluation is not enough to move every rule: the first start seen is the table's, whatever it settles on.
    if (first >= 0 && ((first % 86400) + 86400) % 86400 != kTableTimeOfDay)
      FAIL("the offset was adopted on a single evaluation (the first start seen was already the server's)");
  }
  else if (what == "tls_urls")
  {
    // Every URL Kodi fetches itself from this server must carry verifypeer=false, and no other host's may.
    const std::string own = "https://127.0.0.1:" + stored("port") + "/", option = "verifypeer=false";
    int checked[5] = {};
    enum
    {
      LOGO,
      LIVE,
      ICON,
      POSTER,
      CATCHUP
    };
    auto check = [&](int kind, const char* name, const std::string& url)
    {
      const bool ownUrl = url.rfind(own, 0) == 0;
      const size_t at = url.find(option);
      if (ownUrl != (at != std::string::npos && at + option.size() == url.size()))
        FAIL("%s: '%s'", name, url.c_str());
      if (ownUrl && !checked[kind]++)
        INFO("%s: '%s'", name, url.c_str());
    };
    Collected c;
    for (int i = 0; i < 100 && (c.channels.empty() || c.epg.empty()); i++)
    {
      sleep_ms(100);
      if (c.channels.empty())
        A()->GetChannels(I(), (PVR_HANDLE)&c, false);
      for (auto& ch : c.channels)
        A()->GetEPGForChannel(I(), (PVR_HANDLE)&c, (int)ch.iUniqueId, time(nullptr) - 86400, time(nullptr) + 86400);
    }
    A()->GetRecordings(I(), (PVR_HANDLE)&c, false);
    for (auto& ch : c.channels)
      if (!abi::str(ch.strIconPath).empty())
        check(LOGO, "channel logo", ch.strIconPath);
    if (!c.channels.empty())
      for (const auto& [name, value] : abi::ChannelStreamProperties(I(), &c.channels[0]))
        if (name == "streamurl")
          check(LIVE, "live stream", value);
    bool otherHost = false;
    for (auto& x : c.epgExtras)
      if (!x.icon.empty())
      {
        check(ICON, "guide icon", x.icon);
        otherHost = otherHost || x.icon.rfind(own, 0) != 0;
      }
    for (auto& r : c.recordings)
      if (!abi::str(r.strThumbnailPath).empty())
        check(POSTER, "recording poster", r.strThumbnailPath);
    for (auto& g : c.epg)
      if (g.iUniqueChannelId % 2 == 0 && g.endTime < time(nullptr) - 600)
      {
        std::vector<std::pair<std::string, std::string>> props;
        abi::EpgTagStreamProperties(I(), &g, props);
        for (const auto& [name, value] : props)
          if (name == "streamurl")
            check(CATCHUP, "catch-up", value);
        break;
      }
    const char* names[] = {"channel logo", "live stream", "guide icon", "recording poster", "catch-up"};
    for (int i = 0; i < 5; i++)
      if (!checked[i])
        FAIL("no %s URL on this server was handed over, so it was not checked", names[i]);
    if (!otherHost)
      FAIL("no guide icon on another host was handed over, so that it stays verified was not checked");
  }
  else if (what == "zone_unlisted")
  {
    // unset: a first start; moved: the setting was selected for the zone the server had before; both end on "manual"
    // with an offset of 0, and saving a recurring timer must say so, once. pick: the user chose a listed zone for this
    // same server zone, which must survive the start and needs no notice.
    const bool pick = zoneMode == "pick";
    const std::string zone = stored("recurring_rule_timezone");
    INFO("zone setting '%s', server zone '%s'", zone.c_str(), stored("dispatcharr_timezone_info").c_str());
    if (zone != (pick ? "Asia/Singapore" : "manual"))
      FAIL("the zone setting is '%s' after the sync", zone.c_str());
    if (zoneMode == "dropped")
    {
      // The settings dialog was open during the start and is cancelled now: the sync must be owed, not done.
      if (!stored("dispatcharr_timezone_info").empty())
        FAIL("the scenario's premise: the write was not dropped");
      g_dropSetSetting = false;
      // The retry is the refresh thread's next pass, which a wake alone does not start: the wake ages the guide, and
      // Kodi's guide request right after it wakes the thread. Without the request the scenario passed only when the
      // thread's first pass, at the end of the constructor, came after the line above (it failed in about 1 run in 20).
      A()->OnSystemWake(I());
      {
        Collected c;
        A()->GetEPGForChannel(I(), (PVR_HANDLE)&c, 1, time(nullptr) - 86400, time(nullptr) + 86400);
      }
      for (int i = 0; i < 100 && stored("dispatcharr_timezone_info").empty(); i++)
        sleep_ms(100);
    }
    if (stored("dispatcharr_timezone_info") != "Asia/Manila")
      FAIL("the server's zone was not stored");
    auto notices = [&]
    {
      std::lock_guard<std::mutex> lock(g_notifyMu);
      return (int)std::count_if(g_notifyMessages.begin(), g_notifyMessages.end(), [](const std::string& m)
                                { return m.find("may record at the wrong time") != std::string::npos; });
    };
    if (notices() != 0)
      FAIL("the notice was shown before any recurring timer was saved");
    // Disabling a rule sends no times, so it is neither a reason for the notice nor what uses it up.
    Collected existing;
    A()->GetTimers(I(), (PVR_HANDLE)&existing);
    const auto rule = std::find_if(existing.timers.begin(), existing.timers.end(), [](const PVR_TIMER& t)
                                   { return t.iTimerType == 4 && abi::str(t.strTitle) == "ZZZ due rule"; });
    if (rule == existing.timers.end())
      FAIL("the scenario's premise: the seeded rule is not listed");
    else
    {
      rule->state = PVR_TIMER_STATE_DISABLED;
      if (A()->UpdateTimer(I(), &*rule) != PVR_ERROR_NO_ERROR)
        FAIL("the rule could not be disabled");
      if (notices() != 0)
        FAIL("disabling a rule showed the notice");
    }
    for (int i = 0; i < 2; i++)
    {
      PVR_TIMER r{};
      r.iTimerType = 4;
      r.iClientChannelUid = 1;
      abi::setf(r.strTitle, "Zone probe %d", i);
      r.startTime = time(nullptr) + 3600;
      r.endTime = r.startTime + 1800;
      r.firstDay = time(nullptr);
      r.iWeekdays = 0x7F;
      r.state = PVR_TIMER_STATE_SCHEDULED;
      const int e = (int)A()->AddTimer(I(), &r);
      INFO("AddTimer %d: err=%d, notices=%d", i, e, notices());
      if (e != PVR_ERROR_NO_ERROR)
        FAIL("the recurring timer was not created");
      if (notices() != (pick ? 0 : 1))
        FAIL("%d notice(s) after recurring timer %d", notices(), i + 1);
    }
  }
  else if (what == "escaped_exception")
  {
    // An exception from inside an override (here std::bad_alloc from Kodi's recording transfer) must not reach Kodi:
    // the call answers PVR_ERROR_FAILED, the log names the override, and nothing is left held (the next call works).
    g_logWatch = "GetRecordings failed with an exception";
    g_throwInRecordingTransfer = true;
    PVR_ERROR err = PVR_ERROR_NO_ERROR;
    {
      Collected c;
      err = A()->GetRecordings(I(), (PVR_HANDLE)&c, false);
    }
    g_throwInRecordingTransfer = false;
    INFO("GetRecordings with a throwing transfer answered %d", (int)err);
    if (err != PVR_ERROR_FAILED)
      FAIL("GetRecordings answered %d with a throwing transfer, expected PVR_ERROR_FAILED", (int)err);
    if (g_logWatchCount < 1)
      FAIL("no log line named GetRecordings as having failed with an exception");
    Collected c;
    err = A()->GetRecordings(I(), (PVR_HANDLE)&c, false);
    INFO("then %d with %zu recording(s)", (int)err, c.recordings.size());
    if (err != PVR_ERROR_NO_ERROR || c.recordings.empty())
      FAIL("GetRecordings did not work again after the exception (answered %d, %zu recordings)", (int)err,
           c.recordings.size());
  }
  else if (what == "connection_state")
  {
    // What the addon tells Kodi about the link (ConnectionStateChange), in order. argv[4] is the expected sequence, a
    // comma-separated list of connected, denied, unreachable, mismatch (empty: none). The fake's faults come from CTL
    // (login_status=401, api_down=1), set before the constructor ran. With CONN_RECOVER=1 the scenario clears api_down
    // after the first report and waits (up to `dur`) for the rest; otherwise it waits the whole `dur` so a spurious
    // extra report is caught too.
    const std::string expectArg = argc > 4 ? argv[4] : "";
    std::vector<std::string> expected;
    for (size_t p = 0; !expectArg.empty() && p <= expectArg.size();)
    {
      size_t comma = expectArg.find(',', p);
      expected.push_back(expectArg.substr(p, comma == std::string::npos ? std::string::npos : comma - p));
      if (comma == std::string::npos)
        break;
      p = comma + 1;
    }
    const bool recover = getenv("CONN_RECOVER") != nullptr;
    bool cleared = false;
    const long began = ms();
    while (ms() - began < dur)
    {
      const auto now = ConnSnapshot();
      if (recover && !cleared && !now.empty())
      {
        INFO("first report %s; clearing the fault", now.front().c_str());
        ctl("api_down=0&login_status=");
        cleared = true;
      }
      if (recover && now.size() >= expected.size())
        break;
      sleep_ms(100);
    }
    const auto got = ConnSnapshot();
    const std::string gotText = Joined(got), wantText = Joined(expected);
    INFO("reported to Kodi after %ld ms: [%s], expected [%s]", ms() - began, gotText.c_str(), wantText.c_str());
    if (got != expected)
      FAIL("the addon reported [%s] to Kodi, expected [%s]", gotText.c_str(), wantText.c_str());
    {
      std::lock_guard<std::mutex> lock(g_connMu);
      for (const auto& m : g_connMessages)
        if (!m.empty())
          FAIL("a report carried the message '%s'; an empty one makes Kodi use its own localized text", m.c_str());
    }
  }
  else if (what == "no_username")
  {
    // The state after an install: no login may be sent (Dispatcharr throttles them per address), and the user must be
    // told once what is missing.
    sleep_ms(dur);
    int n = -1;
    A()->GetChannelsAmount(I(), &n);
    const int logins = StatCount("POST /api/accounts/token/");
    const std::string states = Joined(ConnSnapshot());
    INFO("logins %d, notifications %ld, conn=[%s]", logins, g_notifyCount.load(), states.c_str());
    if (logins != 0)
      FAIL("%d logins were sent with no username", logins);
    if (g_notifyCount != 1)
      FAIL("%ld notifications, expected exactly one", g_notifyCount.load());
    if (!states.empty()) // Kodi shows "access denied" as a notice of its own beside the addon's
      FAIL("the connection states reported were [%s], expected none", states.c_str());
  }
  else if (what == "connection_resend")
  {
    // Kodi drops a ConnectionStateChange() made while the client's calls are blocked (a system sleep, a PVR manager
    // restart), and the call returns nothing. The stub drops every report until the startup CONNECTED has been
    // attempted, then a wake (the end of a sleep) must bring it to Kodi: before the fix the latch counted the dropped
    // one as delivered and never sent it again.
    long began = ms();
    while (ms() - began < dur && g_connDropped.load() == 0)
      sleep_ms(50);
    if (g_connDropped.load() == 0)
      FAIL("the addon never tried to report the connection, so nothing was dropped");
    sleep_ms(500);
    g_connDrop = false;
    if (!ConnSnapshot().empty())
      FAIL("a report reached Kodi while the stub was dropping them");
    A()->OnSystemWake(I());
    began = ms();
    std::vector<std::string> got;
    while (ms() - began < dur && (got = ConnSnapshot()).empty())
      sleep_ms(50);
    INFO("dropped %d report(s), then after the wake [%s] in %ld ms", g_connDropped.load(), Joined(got).c_str(),
         ms() - began);
    if (got != std::vector<std::string>{"connected"})
      FAIL("after the wake the addon reported [%s] to Kodi, expected [connected]", Joined(got).c_str());
  }
  else if (what == "dvr_access")
  {
    // A view-only account (the fake's user_level=1, set through CTL before the constructor ran) must lose the Record,
    // delete and rename actions, and the addon must not tell the user to restart Kodi. argv[4] "late" starts the fake
    // with api_down=1 (CTL) and lifts it after the first capabilities read, which is a server that is unreachable when
    // Kodi starts: Kodi's first read sees the fail-open answer, and the level is learned on the background thread's
    // retry (about a minute later). The addon reports CONNECTED only once the level is known, and Kodi re-reads the
    // capabilities on that report (CPVRClient::SetConnectionState), which this scenario does by hand; the second read
    // must be the restricted one.
    const bool late = argc > 4 && std::string(argv[4]) == "late";
    auto readCaps = [] { return abi::ReadCaps(I()); };
    const abi::Caps first = readCaps();
    if (late && !first.timers)
      FAIL("the first capabilities read, taken before the level was known, already hid the timers; the late path was "
           "not exercised");
    if (!first.recordings)
      FAIL("the first capabilities read did not offer recordings");
    if (late)
      ctl("api_down=0");
    const long began = ms();
    bool connected = false;
    while (ms() - began < dur && !connected)
    {
      for (const auto& state : ConnSnapshot())
        connected = connected || state == "connected";
      if (!connected)
        sleep_ms(100);
    }
    INFO("connected=%d after %ld ms", connected ? 1 : 0, ms() - began);
    if (!connected)
      FAIL("the addon never reported CONNECTED, so Kodi would never re-read the capabilities");
    const abi::Caps second = readCaps();
    if (second.timers || second.recordingsDelete || second.recordingsRename)
      FAIL("a view-only account is still offered timers=%d delete=%d rename=%d after CONNECTED", second.timers,
           second.recordingsDelete, second.recordingsRename);
    if (!second.recordings)
      FAIL("a view-only account lost the recordings list");
    {
      // Other notifications are legitimate here (the harness runs Server-side live mode, which a non-admin account
      // cannot use); only the old "restart Kodi" advice is wrong.
      std::lock_guard<std::mutex> lock(g_notifyMu);
      for (const auto& m : g_notifyMessages)
        if (m.find("Restart Kodi") != std::string::npos || m.find("view-only") != std::string::npos)
          FAIL("the addon told the user '%s'; Kodi re-reads the capabilities on CONNECTED, so no restart is needed",
               m.c_str());
    }
  }
  else if (what == "connection_loss")
  {
    // A server that goes away mid-session, with the token still valid: no login happens, so only the run of failed
    // requests (LinkHealth) can say so. Expects connected, then lost once the failures span about ten seconds, then
    // connected again when a request succeeds after the server is back. AddTimer is the traffic, one call a second.
    auto waitFor = [](size_t count, long limitMs)
    {
      const long began = ms();
      while (ms() - began < limitMs && ConnSnapshot().size() < count)
        sleep_ms(100);
      return ConnSnapshot();
    };
    waitFor(1, 6000);
    Collected c0;
    all_lists(c0, false);
    if (c0.channels.empty())
      FAIL("the connection_loss scenario loaded no channels");
    else
    {
      if (ConnSnapshot() != std::vector<std::string>{"connected"})
        FAIL("expected [connected] before the outage, got [%s]", Joined(ConnSnapshot()).c_str());
      ctl("api_down=1");
      const long outageAt = ms();
      std::vector<std::string> now;
      while (ms() - outageAt < 40000 && (now = ConnSnapshot()).size() < 2)
      {
        ConnTraffic(c0.channels);
        sleep_ms(1000);
      }
      INFO("%ld ms after the server went away: [%s]", ms() - outageAt, Joined(now).c_str());
      const long lostAfter = ms() - outageAt;
      if (now != std::vector<std::string>{"connected", "lost"})
        FAIL("expected [connected,lost] after the outage, got [%s]", Joined(now).c_str());
      else if (lostAfter < 9000)
        FAIL("the loss was reported after %ld ms, before the failures could span ten seconds", lostAfter);
      // More failures while it is still down must not say anything else (never "unreachable" after "lost").
      for (int i = 0; i < 4; i++)
      {
        ConnTraffic(c0.channels);
        sleep_ms(1000);
      }
      if (ConnSnapshot().size() != 2)
        FAIL("more was reported while the server was still down: [%s]", Joined(ConnSnapshot()).c_str());
      ctl("api_down=0");
      const long backAt = ms();
      while (ms() - backAt < 20000 && ConnSnapshot().size() < 3)
      {
        ConnTraffic(c0.channels);
        sleep_ms(500);
      }
      INFO("%ld ms after the server came back: [%s]", ms() - backAt, Joined(ConnSnapshot()).c_str());
      if (ConnSnapshot() != std::vector<std::string>{"connected", "lost", "connected"})
        FAIL("expected [connected,lost,connected], got [%s]", Joined(ConnSnapshot()).c_str());
    }
  }
  else if (what == "connection_blip")
  {
    // A short outage (five seconds of failed requests) is not a lost connection: nothing may be reported beyond the
    // first connected, neither during the outage nor when the server returns.
    const long began = ms();
    while (ms() - began < 6000 && ConnSnapshot().empty())
      sleep_ms(100);
    Collected c0;
    all_lists(c0, false);
    if (c0.channels.empty())
      FAIL("the connection_blip scenario loaded no channels");
    else
    {
      ctl("api_down=1");
      for (int i = 0; i < 5; i++)
      {
        ConnTraffic(c0.channels);
        sleep_ms(1000);
      }
      ctl("api_down=0");
      for (int i = 0; i < 6; i++)
      {
        ConnTraffic(c0.channels);
        sleep_ms(500);
      }
      if (ConnSnapshot() != std::vector<std::string>{"connected"})
        FAIL("a five-second outage reported [%s], expected only [connected]", Joined(ConnSnapshot()).c_str());
    }
  }
  else if (what == "streams2")
  {
    // Kodi 22 with SetSupportsMultipleRecordedStreams(): several recorded streams open at once, each under its own id,
    // driven through the C function table as the PVR manager does.
    if (!abi::ReadCaps(I()).multipleRecordedStreams)
      FAIL("the addon does not declare support for several recorded streams");
    ctl("ip_reset=20");
    auto make = [](int rid)
    {
      PVR_RECORDING r{};
      abi::setf(r.strRecordingId, "%d", rid);
      r.recordingTime = time(nullptr) - 600;
      return r;
    };
    auto be32 = [](const unsigned char* p) -> uint32_t
    { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; };
    // Opens without closing anything, as Kodi does with the capability set.
    auto open = [&](int rid) -> abi::RecordedStream
    {
      PVR_RECORDING r = make(rid);
      abi::RecordedStream st;
      if (!abi::OpenRecorded(I(), &r, st))
        FAIL("open of recording %d failed", rid);
      return st;
    };
    std::vector<unsigned char> buf(4096);
    // The first word of a completed recording's bytes is its recording's tag, of an in-progress one's, 0x1B/0x2C and a
    // segment number: another recording's data on a stream shows here.
    auto readsAs = [&](abi::RecordedStream& st, uint32_t tag, uint32_t mask, const char* label)
    {
      const int n = abi::ReadRecorded(I(), st, buf.data(), (unsigned)buf.size());
      if (n <= 0)
        FAIL("%s: read returned %d", label, n);
      else if ((be32(buf.data()) & mask) != tag)
        FAIL("%s: first word %08x is not this recording's (%08x)", label, be32(buf.data()), tag);
    };

    abi::RecordedStream a = open(5), b = open(7);
    if (a.id == b.id || a.id <= 0 || b.id <= 0)
      FAIL("two open streams have ids %lld and %lld", (long long)a.id, (long long)b.id);
    bool rt = true;
    if (abi::RecordedStreamRealTime(I(), a, rt) != PVR_ERROR_NO_ERROR || rt)
      FAIL("a completed recording reports real-time=%d", (int)rt);
    rt = false;
    if (abi::RecordedStreamRealTime(I(), b, rt) != PVR_ERROR_NO_ERROR || !rt)
      FAIL("an in-progress recording reports real-time=%d", (int)rt);
    PVR_STREAM_TIMES ta{}, tb{};
    if (abi::RecordedStreamTimes(I(), a, ta) != PVR_ERROR_NOT_IMPLEMENTED)
      FAIL("a completed recording offered stream times (Kodi derives them from the container)");
    // Start time 0: Kodi saves no resume point for a stream that reports another one.
    if (abi::RecordedStreamTimes(I(), b, tb) != PVR_ERROR_NO_ERROR || tb.startTime != 0 || tb.ptsEnd <= 0)
      FAIL("in-progress stream times: start %lld, ptsEnd %lld", (long long)tb.startTime, (long long)tb.ptsEnd);
    if (abi::PauseRecorded(I(), a, true) != PVR_ERROR_NO_ERROR ||
        abi::PauseRecorded(I(), b, true) != PVR_ERROR_NO_ERROR)
      FAIL("pausing a known stream failed");
    abi::PauseRecorded(I(), a, false);
    abi::PauseRecorded(I(), b, false);
    // Neither is a live channel, so the legacy per-addon answers stay "no".
    if (A()->CanPauseStream(I()) || A()->CanSeekStream(I()) || A()->IsRealTimeStream(I()))
      FAIL("the live-stream callbacks answered yes with no live stream open");
    readsAs(a, 0xC0FFEE00u, 0xFFFFFF00u, "completed stream");
    readsAs(b, 0x1B000000u, 0xFFFF0000u, "in-progress stream");

    // An id that is not open (never issued, then closed) answers like the single-slot code did with nothing open.
    abi::RecordedStream bogus{999};
    if (abi::ReadRecorded(I(), bogus, buf.data(), (unsigned)buf.size()) != 0)
      FAIL("a read on an unknown id did not return 0");
    if (abi::SeekRecorded(I(), bogus, 0, SEEK_SET) != -1 || abi::LengthRecorded(I(), bogus) != -1)
      FAIL("seek or length on an unknown id did not return -1");
    PVR_STREAM_TIMES tx{};
    bool rx = false;
    if (abi::RecordedStreamTimes(I(), bogus, tx) != PVR_ERROR_INVALID_PARAMETERS ||
        abi::RecordedStreamRealTime(I(), bogus, rx) != PVR_ERROR_INVALID_PARAMETERS ||
        abi::PauseRecorded(I(), bogus, true) != PVR_ERROR_INVALID_PARAMETERS)
      FAIL("times, real-time or pause on an unknown id did not report INVALID_PARAMETERS");
    abi::CloseRecorded(I(), bogus);

    // Close of the first, after the second is open: the second is unaffected, the first's id is dead and a repeat
    // Close is harmless.
    abi::CloseRecorded(I(), a);
    abi::CloseRecorded(I(), a);
    if (abi::ReadRecorded(I(), a, buf.data(), (unsigned)buf.size()) != 0)
      FAIL("a read on a closed id did not return 0");
    readsAs(b, 0x1B000000u, 0xFFFF0000u, "in-progress stream after the other closed");

    // Open / close / open interleaved; ids only ever count up.
    abi::RecordedStream c = open(5);
    abi::CloseRecorded(I(), b);
    abi::RecordedStream d = open(8);
    abi::RecordedStream e = open(6);
    if (!(a.id < b.id && b.id < c.id && c.id < d.id && d.id < e.id))
      FAIL("ids %lld %lld %lld %lld %lld are not strictly increasing", (long long)a.id, (long long)b.id,
           (long long)c.id, (long long)d.id, (long long)e.id);
    readsAs(c, 0xC0FFEE00u, 0xFFFFFF00u, "third stream");
    readsAs(d, 0x2C000000u, 0xFFFF0000u, "fourth stream");
    readsAs(e, 0xDEADBE00u, 0xFFFFFF00u, "fifth stream");
    abi::CloseRecorded(I(), c);
    abi::CloseRecorded(I(), e);
    abi::CloseRecorded(I(), d);
    INFO("streams2: ids %lld..%lld", (long long)a.id, (long long)e.id);
  }
  else if (what == "fault_probe")
  {
    // fault_probe <ms> <ops> [<fault ctl>]: what Kodi is left with when one PVR data endpoint misbehaves (the fake's
    // f_<alias>=<mode> knobs, see FAULT_ROUTES in fake_dispatcharr.py). Prints, and judges only with the FP_EXPECT_*
    // environment checks at the end, so it serves both exploring and (with those) a regression. FP_DUMP=1 lists every
    // entry Kodi got, FP_DB=1 prints the fake's stored recordings, rules and settings.
    //   ops    a comma list, run in order after the baseline lists:
    //            lists    a wake (which ages every cache), then every list three times, 2.5 s apart
    //            add      one timer of each type      mutate  update, then delete, every scheduled timer made before
    //                     (FP_PRE=add); update and delete are its halves
    //            catchup  the stream properties of a past programme on a catch-up channel
    //            rec      rename, then delete, a recording     pad  a padding change pushed to the server
    //            clear    the fault lifted, a wake, 2.5 s (what comes back by itself)
    //            lift     the fault lifted and nothing else
    //            set:<knob>=<v>  another knob set on the fake     setting:<id>=<v>  a changed Kodi setting, delivered
    //            m3u      a realtime M3U refresh event that changed channels (run with RT=1), 1.5 s
    //            guide    the same for a guide source that finished parsing
    //   fault  set on the fake after the baseline; a fault from the start is run.sh's CTL instead.
    const std::string ops = argc > 4 ? argv[4] : "lists";
    const std::string fault = argc > 5 ? argv[5] : "";
    for (int i = 0; i < 80; i++)
    {
      int n = 0;
      if (A()->GetChannelsAmount(I(), &n) == PVR_ERROR_NO_ERROR && n > 0)
        break;
      sleep_ms(100);
    }
    long slowestMs = 0;
    std::string slowestName;
    auto timed = [&](const char* name, const std::function<int()>& call)
    {
      const long t0 = ms();
      const int e = call();
      const long took = ms() - t0;
      INFO("  %-22s err=%d %ld ms", name, e, took);
      if (took > slowestMs)
      {
        slowestMs = took;
        slowestName = name;
      }
      return e;
    };
    int zeroIds = 0, catchupErr = 1;
    std::string catchupUrl;
    struct Seen
    {
      size_t channels, groups, members, epg, timers, recs;
      int eChannels, eGroups, eEpg, eTimers, eRecs;
      int nChannels, nGroups, nTimers, nRecs;
    };
    unsigned epgChannel = 0;
    auto lists = [&](const char* label)
    {
      Collected c;
      Seen s{};
      s.nChannels = s.nGroups = s.nTimers = s.nRecs = -99;
      INFO("%s:", label);
      timed("GetChannelGroupsAmount", [&] { return (int)A()->GetChannelGroupsAmount(I(), &s.nGroups); });
      s.eGroups = timed("GetChannelGroups", [&] { return (int)A()->GetChannelGroups(I(), (PVR_HANDLE)&c, false); });
      std::vector<PVR_CHANNEL_GROUP> groups;
      {
        std::lock_guard<std::mutex> g(c.mu);
        groups = c.groups;
      }
      for (auto& gr : groups)
        A()->GetChannelGroupMembers(I(), (PVR_HANDLE)&c, &gr);
      timed("GetChannelsAmount", [&] { return (int)A()->GetChannelsAmount(I(), &s.nChannels); });
      s.eChannels = timed("GetChannels", [&] { return (int)A()->GetChannels(I(), (PVR_HANDLE)&c, false); });
      if (!epgChannel && !c.channels.empty())
        epgChannel = c.channels[0].iUniqueId;
      s.eEpg = timed("GetEPGForChannel",
                     [&]
                     {
                       return (int)A()->GetEPGForChannel(I(), (PVR_HANDLE)&c, (int)epgChannel, time(nullptr) - 86400,
                                                         time(nullptr) + 2 * 86400);
                     });
      timed("GetTimersAmount", [&] { return (int)A()->GetTimersAmount(I(), &s.nTimers); });
      s.eTimers = timed("GetTimers", [&] { return (int)A()->GetTimers(I(), (PVR_HANDLE)&c); });
      timed("GetRecordingsAmount", [&] { return (int)A()->GetRecordingsAmount(I(), false, &s.nRecs); });
      s.eRecs = timed("GetRecordings", [&] { return (int)A()->GetRecordings(I(), (PVR_HANDLE)&c, false); });
      // An id the addon could not read must not reach Kodi as channel 0 or recording "0" (FP_EXPECT_IDS).
      for (auto& ch : c.channels)
        if (ch.iUniqueId == 0 || ch.iUniqueId > 0x7FFFFFFFu)
          zeroIds++;
      for (auto& r : c.recordings)
        if (abi::str(r.strRecordingId) == "0")
          zeroIds++;
      s.channels = c.channels.size();
      s.groups = c.groups.size();
      s.members = c.members.size();
      s.epg = c.epg.size();
      s.timers = c.timers.size();
      s.recs = c.recordings.size();
      INFO("%s: channels=%zu(amount %d, err %d) groups=%zu(amount %d, err %d) members=%zu epg=%zu(err %d) "
           "timers=%zu(amount %d, err %d) recs=%zu(amount %d, err %d) triggers=%ld notifications=%ld conn=[%s]",
           label, s.channels, s.nChannels, s.eChannels, s.groups, s.nGroups, s.eGroups, s.members, s.epg, s.eEpg,
           s.timers, s.nTimers, s.eTimers, s.recs, s.nRecs, s.eRecs, g_triggerCount.load(), g_notifyCount.load(),
           Joined(ConnSnapshot()).c_str());
      if (getenv("FP_DUMP"))
      {
        for (auto& ch : c.channels)
          INFO("   ch uid=%u num=%u.%u name=%s radio=%d", ch.iUniqueId, ch.iChannelNumber, ch.iSubChannelNumber,
               ch.strChannelName, ch.bIsRadio);
        for (auto& x : c.timers)
          INFO("   timer idx=%08x type=%u state=%d title=%s parent=%08x", x.iClientIndex, x.iTimerType, x.state,
               x.strTitle, x.iParentClientIndex);
        for (auto& r : c.recordings)
          INFO("   rec id=%s title=%s", r.strRecordingId, r.strTitle);
      }
      return s;
    };
    // The first guide load runs on the background thread; the baseline waits for it (not when it never comes).
    for (int i = 0; i < (getenv("FP_NO_EPG_WAIT") ? 0 : 50); i++)
    {
      Collected c;
      int n = 0;
      A()->GetChannelsAmount(I(), &n);
      A()->GetChannels(I(), (PVR_HANDLE)&c, false);
      if (!c.channels.empty() &&
          A()->GetEPGForChannel(I(), (PVR_HANDLE)&c, (int)c.channels[0].iUniqueId, time(nullptr) - 86400,
                                time(nullptr) + 2 * 86400) == PVR_ERROR_NO_ERROR)
        break;
      sleep_ms(100);
    }
    const Seen base = lists("baseline");
    Collected baseC;
    all_lists(baseC, true);
    std::vector<PVR_TIMER> made;
    auto add_timers = [&]
    {
      time_t now = time(nullptr);
      if (baseC.channels.empty())
      {
        INFO("  add: no channels to make a timer on");
        return;
      }
      const PVR_CHANNEL& ch = baseC.channels[0];
      PVR_TIMER t{};
      t.iTimerType = 1;
      t.iClientChannelUid = (int)ch.iUniqueId;
      t.state = PVR_TIMER_STATE_SCHEDULED;
      t.startTime = now + 7200;
      t.endTime = now + 9000;
      t.iEpgUid = PVR_TIMER_NO_EPG_UID;
      abi::setf(t.strTitle, "Probe manual");
      timed("AddTimer manual", [&] { return (int)A()->AddTimer(I(), &t); });
      PVR_TIMER e{};
      e.iTimerType = 3;
      e.iClientChannelUid = (int)ch.iUniqueId;
      e.state = PVR_TIMER_STATE_SCHEDULED;
      for (auto& g : baseC.epg)
        if (g.iUniqueChannelId == ch.iUniqueId && g.startTime > now + 10800)
        {
          e.startTime = g.startTime;
          e.endTime = g.endTime;
          e.iEpgUid = g.iUniqueBroadcastId;
          break;
        }
      abi::setf(e.strTitle, "Probe epg");
      if (e.startTime)
        timed("AddTimer epg", [&] { return (int)A()->AddTimer(I(), &e); });
      PVR_TIMER s{};
      s.iTimerType = 2;
      s.iClientChannelUid = (int)ch.iUniqueId;
      abi::setf(s.strTitle, "Show %u-1", ch.iChannelNumber);
      abi::setf(s.strEpgSearchString, "Show %u-1", ch.iChannelNumber);
      s.state = PVR_TIMER_STATE_SCHEDULED;
      s.bStartAnyTime = true;
      s.bEndAnyTime = true;
      timed("AddTimer series", [&] { return (int)A()->AddTimer(I(), &s); });
      PVR_TIMER r{};
      r.iTimerType = 4;
      r.iClientChannelUid = (int)ch.iUniqueId;
      abi::setf(r.strTitle, "Probe recurring");
      r.startTime = now + 3600;
      r.endTime = now + 5400;
      r.firstDay = now;
      r.iWeekdays = 0x7F;
      r.state = PVR_TIMER_STATE_SCHEDULED;
      timed("AddTimer recurring", [&] { return (int)A()->AddTimer(I(), &r); });
    };
    // FP_PRE=add: timers made before the fault, for mutate to work on.
    static Collected madeC;
    if (getenv("FP_PRE"))
    {
      add_timers();
      sleep_ms(2500);
      A()->GetTimers(I(), (PVR_HANDLE)&madeC);
      for (auto& x : madeC.timers)
        if (x.state == PVR_TIMER_STATE_SCHEDULED)
          made.push_back(x);
      INFO("made %zu scheduled timers before the fault", made.size());
    }
    // What the fault must not shrink (FP_EXPECT_KEEP): the lists as they stand right before it.
    const Seen before = getenv("FP_PRE") ? lists("before the fault") : base;
    zeroIds = 0;
    if (!fault.empty())
    {
      INFO("fault: %s", fault.c_str());
      ctl(fault);
    }
    http("/__reset");
    Seen last = base;
    long sleepTriggers = 0;
    size_t p = 0;
    while (p <= ops.size())
    {
      size_t comma = ops.find(',', p);
      const std::string op = ops.substr(p, comma == std::string::npos ? std::string::npos : comma - p);
      p = comma == std::string::npos ? ops.size() + 1 : comma + 1;
      if (op == "lists")
      {
        A()->OnSystemWake(I());
        for (int round = 1; round <= 3; round++)
        {
          sleep_ms(2500);
          last = lists(("faulted round " + std::to_string(round)).c_str());
        }
      }
      else if (op == "add")
        add_timers();
      else if (op == "mutate" || op == "update" || op == "delete")
      {
        for (auto& x : made)
        {
          if (op == "delete")
            break;
          PVR_TIMER u = x;
          abi::setf(u.strTitle, "%s!", abi::str(x.strTitle).c_str());
          if (u.iTimerType == 1 || u.iTimerType == 3)
          {
            u.startTime += 60;
            u.endTime += 120;
          }
          char name[64];
          snprintf(name, sizeof name, "UpdateTimer type %u", u.iTimerType);
          timed(name, [&] { return (int)A()->UpdateTimer(I(), &u); });
        }
        for (auto& x : made)
        {
          if (op == "update")
            break;
          char name[64];
          snprintf(name, sizeof name, "DeleteTimer type %u", x.iTimerType);
          timed(name, [&] { return (int)A()->DeleteTimer(I(), &x, false); });
        }
      }
      else if (op == "catchup")
      {
        const EPG_TAG* tag = nullptr;
        time_t now = time(nullptr);
        for (auto& g : baseC.epg)
          if (g.iUniqueChannelId % 2 == 0 && g.endTime < now - 600 && g.startTime > now - 20000)
          {
            tag = &g;
            break;
          }
        if (!tag)
          INFO("  catchup: no past programme on a catch-up channel");
        else
        {
          bool playable = false;
          A()->IsEPGTagPlayable(I(), tag, &playable);
          std::vector<std::pair<std::string, std::string>> props;
          const long t0 = ms();
          const int e = abi::EpgTagStreamProperties(I(), tag, props);
          INFO("  catchup: playable=%d GetEPGTagStreamProperties err=%d props=%zu %ld ms", playable, e, props.size(),
               ms() - t0);
          catchupErr = e;
          if (ms() - t0 > slowestMs)
          {
            slowestMs = ms() - t0;
            slowestName = "GetEPGTagStreamProperties";
          }
          for (const auto& [name, value] : props)
          {
            INFO("     %s=%s", name.c_str(), value.c_str());
            if (name == "streamurl")
              catchupUrl = value;
          }
        }
      }
      else if (op == "rec")
      {
        PVR_RECORDING rec{};
        abi::setf(rec.strRecordingId, "%d", 908);
        abi::setf(rec.strTitle, "Renamed");
        timed("RenameRecording", [&] { return (int)A()->RenameRecording(I(), &rec); });
        timed("DeleteRecording", [&] { return (int)A()->DeleteRecording(I(), &rec); });
      }
      else if (op == "pad")
      {
        const long t0 = ms();
        pvr->OnAddonSettingChanged("recording_pre_offset_minutes", kodi::addon::CSettingValue("8"));
        INFO("  padding change delivered in %ld ms", ms() - t0);
        sleep_ms(3000);
        // From /__db, not the settings route: that one may be the faulted endpoint.
        auto db = nlohmann::json::parse(http("/__db"), nullptr, false);
        int pre = -1;
        if (db.is_object() && db.contains("settings") && db["settings"].contains("1"))
          pre = db["settings"]["1"]["value"].value("pre_offset_minutes", -1);
        INFO("  server pre padding now %d, stored setting '%s'", pre, stored("recording_pre_offset_minutes").c_str());
      }
      else if (op == "clear" || op == "lift")
      {
        size_t q = 0;
        while (q < fault.size())
        {
          size_t amp = fault.find('&', q);
          const std::string kv = fault.substr(q, amp == std::string::npos ? std::string::npos : amp - q);
          ctl(kv.substr(0, kv.find('=')) + "=off");
          q = amp == std::string::npos ? fault.size() : amp + 1;
        }
        if (const char* startFault = getenv("FP_CLEAR"))
          ctl(startFault);
        INFO("fault cleared");
        if (op == "lift")
          continue;
        A()->OnSystemWake(I());
        sleep_ms(2500);
        last = lists("after clear");
      }
      else if (op.rfind("sleep", 0) == 0)
      {
        // Not the requests to import one channel's guide: how many of those fall in here depends on whether the guide
        // loaded before the first GetChannels() (RepeatDiscardedGuideAsks()).
        auto listTriggers = []
        {
          std::lock_guard<std::mutex> lock(g_epgTriggerMu);
          return g_triggerCount - (long)g_epgTriggers.size();
        };
        const long triggersBefore = listTriggers();
        sleep_ms(atoi(op.c_str() + 5));
        sleepTriggers += listTriggers() - triggersBefore;
      }
      else if (op == "relist")
        last = lists("relist");
      else if (op.rfind("set:", 0) == 0)
        ctl(op.substr(4));
      else if (op == "m3u" || op == "guide")
      {
        ctl("ws_push=" + (op == "m3u" ? kM3uChanged : kGuideParsed));
        sleep_ms(1500);
      }
      else if (op.rfind("setting:", 0) == 0)
      {
        const size_t eq = op.find('=');
        pvr->OnAddonSettingChanged(op.substr(8, eq - 8), kodi::addon::CSettingValue(op.substr(eq + 1)));
      }
    }
    {
      std::lock_guard<std::mutex> lock(g_notifyMu);
      for (auto& m : g_notifyMessages)
        INFO("notification: %s", m.c_str());
    }
    INFO("conn=[%s]", Joined(ConnSnapshot()).c_str());
    // FP_EXPECT_KEEP=1: the last lists must hold what Kodi had before the fault (nothing wiped, nothing invented).
    if (getenv("FP_EXPECT_KEEP"))
    {
      if (before.channels == 0 || before.epg == 0)
        FAIL("the scenario's premise: no channels or no guide before the fault");
      if (last.channels != before.channels || last.groups != before.groups || last.members != before.members)
        FAIL("the channel lists changed under the fault: %zu/%zu channels, %zu/%zu groups, %zu/%zu members",
             last.channels, before.channels, last.groups, before.groups, last.members, before.members);
      if (last.epg != before.epg)
        FAIL("the guide changed under the fault: %zu/%zu entries", last.epg, before.epg);
      if (last.timers != before.timers || last.recs != before.recs)
        FAIL("the timer or recording lists changed under the fault: %zu/%zu timers, %zu/%zu recordings", last.timers,
             before.timers, last.recs, before.recs);
    }
    // FP_EXPECT_CHANNELS=<n>: how many channels Kodi has in the last lists.
    if (const char* want = getenv("FP_EXPECT_CHANNELS"))
      if (last.channels != (size_t)atoi(want))
        FAIL("%zu channels in the last lists, expected %s", last.channels, want);
    // FP_EXPECT_GROUPS=<n>: the same for the groups.
    if (const char* want = getenv("FP_EXPECT_GROUPS"))
      if (last.groups != (size_t)atoi(want))
        FAIL("%zu groups in the last lists, expected %s", last.groups, want);
    // FP_EXPECT_REFUSED=<4 digits>: whether Kodi was given an error (1) or an answer (0) for the channels and the
    // groups of the baseline, then for those of the last lists. An error makes Kodi keep what its database has.
    if (const char* want = getenv("FP_EXPECT_REFUSED"))
    {
      std::string seen;
      for (int e : {base.eChannels, base.eGroups, last.eChannels, last.eGroups})
        seen += e == PVR_ERROR_NO_ERROR ? '0' : '1';
      if (seen != want)
        FAIL("the channel and group lists at first and at the end were refused as %s, expected %s", seen.c_str(), want);
    }
    // FP_EXPECT_EPG=1: the last lists have a guide for the first channel.
    if (getenv("FP_EXPECT_EPG") && last.epg == 0)
      FAIL("no guide for channel %u in the last lists", epgChannel);
    // FP_EXPECT_IDS=1: no channel or recording reached Kodi with an id the addon could not read.
    if (getenv("FP_EXPECT_IDS") && zeroIds)
      FAIL("%d channel or recording entries were handed to Kodi with id 0 (or a channel id past INT_MAX)", zeroIds);
    // FP_EXPECT_CATCHUP=ok|fail: the catchup op's outcome; ok also wants the session's URL on this server.
    if (const char* want = getenv("FP_EXPECT_CATCHUP"))
    {
      const bool ok = catchupErr == PVR_ERROR_NO_ERROR;
      if (ok != (std::string(want) == "ok"))
        FAIL("the catch-up properties call answered %d, expected %s", catchupErr, want);
      if (ok && catchupUrl != "http://127.0.0.1:" + std::to_string(g_port) + "/proxy/catchup/s1/index.m3u8")
        FAIL("the catch-up stream URL is '%s'", catchupUrl.c_str());
    }
    // FP_EXPECT_MAX_MS=N: no single call into the addon took longer.
    if (const char* maxMs = getenv("FP_EXPECT_MAX_MS"))
      if (slowestMs > atol(maxMs))
        FAIL("%s took %ld ms, over the %s ms allowed", slowestName.c_str(), slowestMs, maxMs);
    // FP_EXPECT_MAX="<stats key>=<n>;...": the fake counted no more requests under a key since the fault was set.
    if (const char* maxSpec = getenv("FP_EXPECT_MAX"))
    {
      std::string spec = maxSpec;
      size_t q = 0;
      while (q < spec.size())
      {
        size_t semi = spec.find(';', q);
        const std::string item = spec.substr(q, semi == std::string::npos ? std::string::npos : semi - q);
        q = semi == std::string::npos ? spec.size() : semi + 1;
        const size_t eq = item.rfind('=');
        const int seen = StatCount(item.substr(0, eq)), allowed = atoi(item.c_str() + eq + 1);
        INFO("requests under '%s': %d (allowed %d)", item.substr(0, eq).c_str(), seen, allowed);
        if (seen > allowed)
          FAIL("%d requests under '%s', more than the %d allowed", seen, item.substr(0, eq).c_str(), allowed);
      }
    }
    // FP_EXPECT_CONN_LAST=<state>: the last connection state reported to Kodi (connected, lost, mismatch ...).
    if (const char* want = getenv("FP_EXPECT_CONN_LAST"))
    {
      const std::vector<std::string> states = ConnSnapshot();
      if (states.empty() || states.back() != want)
        FAIL("the connection states reported were [%s], expected the last to be %s", Joined(states).c_str(), want);
    }
    // FP_EXPECT_SLEEP_TRIGGERS=N: how often the addon asked Kodi to refresh a list during the sleep ops.
    if (const char* n = getenv("FP_EXPECT_SLEEP_TRIGGERS"))
      if (sleepTriggers != atol(n))
        FAIL("%ld list triggers during the sleep, expected %s", sleepTriggers, n);
    // FP_EXPECT_LIST_TRIGGERS=N: the same over the whole run, where a refresh could fall in or just before a sleep.
    if (const char* n = getenv("FP_EXPECT_LIST_TRIGGERS"))
    {
      std::lock_guard<std::mutex> lock(g_epgTriggerMu);
      const long seen = g_triggerCount - (long)g_epgTriggers.size();
      if (seen != atol(n))
        FAIL("%ld list triggers in all, expected %s", seen, n);
    }
    // FP_EXPECT_TIMERS=<baseline>,<last>: how many timers Kodi had in the baseline and in the last lists.
    if (const char* want = getenv("FP_EXPECT_TIMERS"))
    {
      const std::string seen = std::to_string(base.timers) + "," + std::to_string(last.timers);
      if (seen != want)
        FAIL("timers listed at first and at the end were %s, expected %s", seen.c_str(), want);
    }
    // FP_EXPECT_NOTIFY=N: exactly that many notifications.
    if (const char* n = getenv("FP_EXPECT_NOTIFY"))
      if (g_notifyCount != atol(n))
        FAIL("%ld notifications, expected %s", g_notifyCount.load(), n);
    INFO("db=%s", http("/__db").substr(0, getenv("FP_DB") ? 20000 : 0).c_str());
  }
  else if (what == "timer_id_range")
  {
    // A recording or recurring rule whose id no ClientIndex can carry (dispatcharr::IsEncodableTimerId()) is left out
    // of the Timers list and its count alike, logged once per kind. Before, the recording 0x20000005 was listed with
    // ClientIndex 0x20000005, which DeleteTimer() decoded as recurring rule 5. The seed (before the constructor) has
    // an ordinary recurring rule 5 and recording 902 beside a huge recording, and a huge rule whose occurrence 903
    // has an ordinary id.
    g_logWatch = "out of the Timers list";
    g_logWatchCount = 0;
    int amount = -1;
    A()->GetTimersAmount(I(), &amount);
    Collected got;
    A()->GetTimers(I(), (PVR_HANDLE)&got);
    INFO("timers: amount %d, listed %zu, warnings %d", amount, got.timers.size(), g_logWatchCount.load());
    if (amount != (int)got.timers.size())
      FAIL("GetTimersAmount() says %d, GetTimers() listed %zu", amount, got.timers.size());
    bool ordinaryRule = false, ordinaryRecording = false, orphan = false;
    for (const auto& x : got.timers)
    {
      const unsigned int index = x.iClientIndex, parent = x.iParentClientIndex;
      // 0x20000005 is also rule 5's own ClientIndex, the collision itself: only a one-off timer with it is wrong.
      if ((index == 0x20000005u && x.iTimerType != 4) || index == (0x20000006u | 0x20000000u))
        FAIL("a timer with an out-of-range id was listed (ClientIndex %08x, type %d)", index, x.iTimerType);
      if (index == (5u | 0x20000000u) && x.iTimerType == 4)
        ordinaryRule = true;
      if (index == 902u)
        ordinaryRecording = true;
      // The left-out rule's occurrence stays, as a stand-alone timer: no parent rather than one that decodes to
      // something else.
      if (index == 903u)
      {
        orphan = true;
        if (parent != 0)
          FAIL("the occurrence of the left-out rule was given the parent %08x", parent);
      }
    }
    if (!ordinaryRule || !ordinaryRecording || !orphan)
      FAIL("the ordinary recurring rule 5 (%d), recording 902 (%d) or occurrence 903 (%d) was not listed", ordinaryRule,
           ordinaryRecording, orphan);
    // A recording and a recurring rule were left out: one warning each, and none on the second call.
    A()->GetTimers(I(), (PVR_HANDLE)&got);
    if (g_logWatchCount != 2)
      FAIL("expected one warning per kind left out, got %d", g_logWatchCount.load());
    g_logWatch = nullptr;
  }
  else if (what == "play_state")
  {
    // Watched marks and resume points kept by the addon, asked for the way Kodi does: they outlive a restart and a
    // rename, are not handed to another recording that got the id, and need no server.
    const auto listed = [&](const char* id, PVR_RECORDING& out)
    {
      for (int i = 0; i < 100; i++)
      {
        auto got = std::make_unique<Collected>();
        int channels = 0;
        A()->GetChannelsAmount(I(), &channels);
        A()->GetRecordings(I(), (PVR_HANDLE)got.get(), false);
        for (const PVR_RECORDING& r : got->recordings)
          if (channels > 0 && abi::str(r.strRecordingId) == id)
          {
            out = r;
            static std::vector<std::unique_ptr<Collected>> keep; // owns the strings
            keep.push_back(std::move(got));
            return true;
          }
        sleep_ms(100);
      }
      FAIL("recording %s was not listed", id);
      return false;
    };
    const auto restart = [&]
    {
      delete pvr;
      inst = MakePvrInstanceStruct();
      kodi::addon::IInstanceInfo info(inst);
      pvr = new PVRDispatcharr(info);
      pvr->OnRegistered(false);
    };
    const auto position = [&](const PVR_RECORDING& r)
    {
      int pos = -1;
      if (A()->GetRecordingLastPlayedPosition(I(), &r, &pos) != PVR_ERROR_NO_ERROR)
        FAIL("asking for a position failed");
      return pos;
    };
    const auto expect = [&](const char* when, const PVR_RECORDING& r, int count, int pos)
    {
      INFO("%s: '%s' on '%s', watched %d, at %d s", when, abi::str(r.strTitle).c_str(),
           abi::str(r.strChannelName).c_str(), r.iPlayCount, r.iLastPlayedPosition);
      if (r.iPlayCount != count || r.iLastPlayedPosition != pos || position(r) != pos)
        FAIL("%s: watched %d, listed at %d s, asked %d s; expected %d and %d s", when, r.iPlayCount,
             r.iLastPlayedPosition, position(r), count, pos);
    };
    const auto put = [&](const PVR_RECORDING& r, int count, int pos)
    {
      if (count >= 0 && A()->SetRecordingPlayCount(I(), &r, count) != PVR_ERROR_NO_ERROR)
        FAIL("setting a play count failed");
      if (A()->SetRecordingLastPlayedPosition(I(), &r, pos) != PVR_ERROR_NO_ERROR)
        FAIL("setting a position failed");
    };
    PVR_RECORDING r{};
    PVR_RECORDING other{};
    if (listed("908", r) && listed("909", other))
    {
      expect("untouched", r, 0, 0);
      auto lists = std::make_unique<Collected>();
      A()->GetChannels(I(), (PVR_HANDLE)lists.get(), false);
      for (const PVR_CHANNEL& ch : lists->channels)
        if ((int)ch.iUniqueId == r.iChannelUid && abi::str(ch.strChannelName) != abi::str(r.strChannelName))
          FAIL("the recording names the channel '%s', its channel is '%s'", abi::str(r.strChannelName).c_str(),
               abi::str(ch.strChannelName).c_str());
      if (abi::str(r.strChannelName).empty())
        FAIL("the recording has no channel name");
      ctl("api_down=1");
      const long t0 = ms();
      put(r, -1, 1234);
      put(other, 1, 0);
      if (ms() - t0 > 500 || position(r) != 1234)
        FAIL("with the server down the position read back as %d s after %ld ms", position(r), ms() - t0);
      ctl("api_down=0&rec908_title=Renamed%20show");
      restart();
      if (listed("908", r))
      {
        if (abi::str(r.strTitle) != "Renamed show")
          FAIL("the recording was not renamed, so the scenario did not run");
        expect("renamed, after a restart", r, 0, 1234);
      }
      if (listed("909", other))
        expect("watched, after a restart", other, 1, 0);
      put(r, 1, -1); // what Kodi sends at the end of a recording
      restart();
      if (listed("908", r))
        expect("played to the end, after a restart", r, 1, 0);
      ctl("rec908_start=2026-10-05T10:00:00Z");
      restart();
      if (listed("908", r))
        expect("another recording under the id", r, 0, 0);
    }
    // Deleting a recording forgets its state.
    ctl("seed_huge_ids=1");
    if (http("/__db").find("902") == std::string::npos)
      FAIL("recording 902 was not made");
    PVR_RECORDING gone{};
    abi::setf(gone.strRecordingId, "%d", 902);
    gone.recordingTime = 1767225600;
    put(gone, 1, 60);
    if (A()->DeleteRecording(I(), &gone) != PVR_ERROR_NO_ERROR || position(gone) != 0)
      FAIL("a deleted recording is still remembered at %d s", position(gone));
    // A file nothing can read is set aside, not overwritten.
    const std::string file = g_userPath + "/recording_play_state.json";
    std::ofstream(file) << "{\"version\":1,\"recordings\":[{\"id\":909,";
    restart();
    if (listed("909", other))
      expect("after an unreadable file", other, 0, 0);
    if (!std::filesystem::exists(file + ".unreadable") || std::filesystem::exists(file))
      FAIL("the unreadable file was not set aside");
    put(other, 2, 5);
    restart();
    if (listed("909", other))
      expect("a new file after it", other, 2, 5);
    // A file that is there but held by another program at the start: not taken for none, not written over, and read
    // once it opens, under what was set meanwhile.
    g_refuseOpenOf = "recording_play_state.json";
    restart();
    PVR_RECORDING third{};
    if (listed("909", other) && listed("908", third))
    {
      expect("while the file cannot be opened", other, 0, 0);
      put(third, 1, 0);
    }
    g_refuseOpenOf = nullptr;
    if (listed("909", other) && listed("908", third))
    {
      expect("once it can be", other, 2, 5);
      expect("set meanwhile", third, 1, 0);
    }
    // What a Kodi killed between a save's delete and rename leaves on Windows.
    std::filesystem::rename(file, file + ".tmp");
    restart();
    if (listed("909", other))
      expect("from a save cut short", other, 2, 5);
    if (!std::filesystem::exists(file))
      FAIL("the state read from a save cut short was not written back");

    // From here on as on Windows: no rename over an existing file.
    g_refuseRename = 1;
    const auto noTmp = [&](const char* when)
    {
      if (!std::filesystem::exists(file) || std::filesystem::exists(file + ".tmp"))
        FAIL("%s: the file is %s, the .tmp is %s", when, std::filesystem::exists(file) ? "there" : "gone",
             std::filesystem::exists(file + ".tmp") ? "there" : "gone");
    };
    // A position set while the file was held must not take the watched mark in it along, whether the file opens before
    // the call or only after it.
    for (const bool opensBefore : {true, false})
    {
      put(other, 2, 5);
      g_refuseOpenOf = "recording_play_state.json";
      restart();
      if (!listed("909", other))
        break;
      if (opensBefore)
        g_refuseOpenOf = nullptr;
      put(other, -1, 50);
      g_refuseOpenOf = nullptr;
      if (listed("909", other))
        expect(opensBefore ? "position set once the file opened" : "position set before the file opened", other, 2, 50);
      restart();
      if (listed("909", other))
        expect("the same after a restart", other, 2, 50);
      noTmp("after the merge");
    }
    // The file opens after Kodi was given a list without it: the zeros Kodi then hands back as it starts a recording
    // are not a wish to forget. They bring about a new list, which has what the file holds.
    put(other, 2, 50);
    g_refuseOpenOf = "recording_play_state.json";
    restart();
    if (listed("909", other))
    {
      g_refuseOpenOf = nullptr;
      const long asked = g_triggerCount;
      put(other, 0, 0);
      if (g_triggerCount == asked)
        FAIL("a change while the file was not read yet did not ask Kodi for a new list");
      if (listed("909", other))
        expect("zeros handed back before the new list", other, 2, 50);
    }
    // With no list after the file opened, the end of the session reads and saves it.
    g_refuseOpenOf = "recording_play_state.json";
    restart();
    if (listed("909", other))
    {
      g_refuseOpenOf = nullptr;
      put(other, -1, 55);
      restart();
      if (listed("909", other))
        expect("set before the end of a session without the file", other, 2, 55);
      put(other, -1, 50);
    }
    // The leftover of a save cut short is the only copy, so while it is held nothing may be written over it.
    std::filesystem::rename(file, file + ".tmp");
    g_refuseOpenOf = "recording_play_state.json.tmp";
    restart();
    if (listed("909", other) && listed("908", third))
    {
      expect("while the leftover is held", other, 0, 0);
      put(third, 1, 70);
    }
    g_refuseOpenOf = nullptr;
    if (listed("909", other) && listed("908", third))
    {
      expect("once the leftover opens", other, 2, 50);
      expect("set while the leftover was held", third, 1, 70);
    }
    noTmp("after the leftover");
    // A file that opens but cannot be read is not a damaged one.
    std::filesystem::remove(file + ".unreadable");
    g_failReadOf = "recording_play_state.json";
    restart();
    if (listed("909", other))
      expect("while reading the file fails", other, 0, 0);
    g_failReadOf = nullptr;
    if (listed("909", other))
      expect("once reading it works", other, 2, 50);
    if (std::filesystem::exists(file + ".unreadable"))
      FAIL("a file whose read failed was set aside as damaged");
    // A save that can neither rename nor write the file leaves its complete .tmp for the next start.
    g_refuseRename = 2;
    g_refuseWriteOf = "recording_play_state.json";
    put(other, 3, 50); // one save, the position is the one it has
    // Now the .tmp is the only copy: a full disk must not cost it either, whether or not it can be renamed.
    g_diskFull = true;
    for (const int refuse : {2, 1})
    {
      g_refuseRename = refuse;
      put(other, 4, 60 + refuse);
      if (!std::filesystem::exists(refuse == 2 ? file + ".tmp" : file))
        FAIL("the only copy went with a save on a full disk (renames refused: %d)", refuse);
    }
    g_refuseWriteOf = nullptr;
    restart();
    g_diskFull = false;
    if (listed("909", other))
      expect("after a save that failed every way", other, 3, 50);
    noTmp("after a save that failed every way");
    // Held without letting others replace, delete or write it: the .tmp beside it is the newer one, at the next start.
    g_refuseDeleteOf = "recording_play_state.json";
    g_refuseWriteOf = "recording_play_state.json";
    put(other, 5, 100);
    restart();
    if (listed("909", other))
      expect("after a save on a held file", other, 5, 100);
    // Let go a moment after the session begins to end: one more try finds it free.
    put(other, 5, 110);
    std::thread letGo(
        []
        {
          sleep_ms(200);
          g_refuseDeleteOf = nullptr;
          g_refuseWriteOf = nullptr;
        });
    delete pvr;
    pvr = nullptr;
    letGo.join();
    noTmp("after the end of a session on a held file");
    restart();
    if (listed("909", other))
      expect("let go while the session ended", other, 5, 110);
    put(other, 5, 100);
    noTmp("once the file is let go");
    // The same .tmp beside a file cut short, and a .tmp cut short beside a good file.
    std::filesystem::copy_file(file, file + ".tmp");
    std::ofstream(file) << "{\"version\":1,\"recordings\":[{\"id\":909,";
    restart();
    if (listed("909", other))
      expect("a damaged file beside a complete .tmp", other, 5, 100);
    noTmp("a damaged file beside a complete .tmp");
    std::ofstream(file + ".tmp") << "{\"version\":1,\"recordings\":[{\"id\":909,";
    restart();
    if (listed("909", other))
      expect("a good file beside a .tmp cut short", other, 5, 100);
    if (std::filesystem::exists(file + ".unreadable"))
      FAIL("a good file was set aside");
    put(other, 3, 60);
    noTmp("a good file beside a .tmp cut short");
    // A full disk that refuses the .tmp altogether, then one that takes half of it.
    g_diskFull = true;
    g_refuseWriteOf = "recording_play_state.json.tmp";
    put(other, 4, 70);
    restart();
    g_refuseWriteOf = nullptr;
    if (listed("909", other))
      expect("after a save with no room for the .tmp", other, 3, 60);
    // A full disk: what was saved before stays.
    g_diskFull = true;
    put(other, 4, 80);
    restart();
    g_diskFull = false;
    if (listed("909", other))
      expect("after a save on a full disk", other, 3, 60);
    noTmp("after a save on a full disk");
    g_refuseRename = 0;

    // A mark set while the list is being built must be in it. Once the entry before it is handed over, GetChannels()
    // takes the lock this one's guide lookup waits for, and holds it while the mark is set.
    if (listed("909", other))
    {
      put(other, 1, 0);
      const auto indexOf909 = [](const Collected& got)
      {
        size_t at = 0;
        while (at < got.recordings.size() && abi::str(got.recordings[at].strRecordingId) != "909")
          at++;
        return at;
      };
      Collected before;
      A()->GetRecordings(I(), (PVR_HANDLE)&before, false);
      const size_t at = indexOf909(before);
      std::atomic<bool> held{false};
      std::atomic<size_t> handedOver{0};
      std::thread holder;
      Collected channels;
      g_onChannelTransfer = [&]
      {
        if (held.exchange(true))
          return;
        sleep_ms(300); // for the list to get to that lookup
        put(other, 7, 90);
      };
      g_onRecordingTransfer = [&]
      {
        if (++handedOver != at)
          return;
        holder = std::thread([&] { A()->GetChannels(I(), (PVR_HANDLE)&channels, false); });
        for (int i = 0; i < 100 && !held; i++)
          sleep_ms(10);
      };
      Collected during;
      A()->GetRecordings(I(), (PVR_HANDLE)&during, false);
      if (holder.joinable())
        holder.join();
      g_onChannelTransfer = nullptr;
      g_onRecordingTransfer = nullptr;
      if (!held || at == 0 || at != indexOf909(during) || at >= during.recordings.size())
        FAIL("the scenario did not run: the lock was %s, 909 is entry %zu", held ? "held" : "not held", at);
      else if (during.recordings[at].iPlayCount != 7 || during.recordings[at].iLastPlayedPosition != 90)
        FAIL("a mark set while the list was built is not in it: watched %d, at %d s", during.recordings[at].iPlayCount,
             during.recordings[at].iLastPlayedPosition);
    }
  }
  else if (what == "edl_slow")
  {
    // Kodi asks for a recording's EDL before its video opens, so a slow answer is a spinner. Run at TMO=30: the
    // recording_edl action held for 40 s (Dispatcharr 0.34's busy task pool) must give up at the short bound (5 s), not
    // the configured timeout, and an answer inside the bound is still used.
    PVR_RECORDING rec{};
    abi::setf(rec.strRecordingId, "%d", 906);
    ctl("edl_delay_ms=40000");
    auto t0 = std::chrono::steady_clock::now();
    const size_t held = abi::RecordingEdl(I(), &rec).size();
    const long heldMs =
        (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    ctl("edl_delay_ms=0");
    if (held != 0 || heldMs > 9000)
      FAIL("a held EDL request returned %zu entries after %ld ms, expected none within the 5 s short bound", held,
           heldMs);
    ctl("edl_delay_ms=1500");
    t0 = std::chrono::steady_clock::now();
    const size_t slow = abi::RecordingEdl(I(), &rec).size();
    const long slowMs =
        (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    ctl("edl_delay_ms=0");
    if (slow != 1)
      FAIL("an EDL answered after %ld ms gave %zu entries, expected the one break", slowMs, slow);
  }
  else if (what == "finished_hls_gone")
  {
    // A recording the server ended long ago whose `_hls_dir` key was never cleared (Dispatcharr clears it only after a
    // successful remux; found live 2026-10-18 on an interrupted recording) is opened on the HLS path, whose playlist is
    // gone. The open falls back to the finished file.
    ctl("ip_reset=20&ip_state=interrupted&ip_hls_key=1&ip_dir_gone=1&ip_file=1");
    PVR_RECORDING r{};
    abi::setf(r.strRecordingId, "%d", 7);
    r.recordingTime = time(nullptr) - 600;
    abi::RecordedStream st;
    if (!abi::OpenRecorded(I(), &r, st))
      FAIL("a finished recording whose playlist redirects to its file did not open");
    else
    {
      std::vector<unsigned char> buf(4096);
      const int n = abi::ReadRecorded(I(), st, buf.data(), (unsigned)buf.size());
      const uint32_t first =
          n >= 4 ? (uint32_t(buf[0]) << 24) | (uint32_t(buf[1]) << 16) | (uint32_t(buf[2]) << 8) | buf[3] : 0;
      if (first != 0x1B000000u)
        FAIL("the fallback read returned %d byte(s) starting %08x, not the finished file's", n, first);
      bool realTime = true;
      if (abi::RecordedStreamRealTime(I(), st, realTime) != PVR_ERROR_NO_ERROR || realTime)
        FAIL("the fallback stream is not reported as a finished, non-real-time one");
      abi::CloseRecorded(I(), st);
    }
    // The shape seen live: the HLS directory is there but never got a playlist (404) and there is no file. The open
    // still fails, but without a notification: Kodi 22's thumbnail loader makes opens nobody asked to watch.
    ctl("ip_dir_gone=0&ip_nodir=1&ip_file=0");
    const long notifiesBefore = g_notifyCount;
    abi::RecordedStream empty;
    if (abi::OpenRecorded(I(), &r, empty))
    {
      FAIL("a finished recording with no playlist and no file opened");
      abi::CloseRecorded(I(), empty);
    }
    if (g_notifyCount != notifiesBefore)
      FAIL("the failed fallback showed %ld notification(s)", g_notifyCount - notifiesBefore);
    // Pressed Play on it instead (a properties call first): the viewer is told there is no file.
    abi::RecordingStreamPropertyCount(I(), &r);
    const long playBefore = g_notifyCount;
    if (abi::OpenRecorded(I(), &r, empty))
    {
      FAIL("a finished recording with no playlist and no file opened on Play");
      abi::CloseRecorded(I(), empty);
    }
    if (g_notifyCount - playBefore != 1)
      FAIL("Play on a recording with no file showed %ld notification(s), expected 1", g_notifyCount - playBefore);
    ctl("ip_state=&ip_hls_key=0&ip_nodir=0");
  }
  else if (what == "no_file_notice")
  {
    // A finished recording whose file is gone (rec_status=404). Kodi asks GetRecordingStreamProperties() only before
    // playing a recording; its thumbnail loader opens recordings without it, and on Kodi 22 did so 14 times in about
    // 70 s for five such recordings (found live 2026-10-18), each one showing "Dispatcharr has no file". The notice is
    // for the viewer's own open only, once per properties call.
    ctl("rec_status=404");
    PVR_RECORDING r{};
    abi::setf(r.strRecordingId, "%d", 5);
    PVR_RECORDING other{};
    abi::setf(other.strRecordingId, "%d", 6);
    auto opensWithNotices = [&](const char* label) -> long
    {
      const long before = g_notifyCount;
      abi::RecordedStream st;
      if (abi::OpenRecorded(I(), &r, st))
      {
        FAIL("%s: a recording whose file answers 404 opened", label);
        abi::CloseRecorded(I(), st);
      }
      return g_notifyCount - before;
    };
    if (const long n = opensWithNotices("a thumbnail probe"))
      FAIL("an open with no properties call showed %ld notification(s)", n);
    abi::RecordingStreamPropertyCount(I(), &r);
    if (const long n = opensWithNotices("the viewer's Play"); n != 1)
      FAIL("the viewer's own open showed %ld notification(s), expected 1", n);
    if (const long n = opensWithNotices("a probe right after Play"))
      FAIL("an open after the properties call was used showed %ld notification(s)", n);
    abi::RecordingStreamPropertyCount(I(), &other);
    if (const long n = opensWithNotices("a probe after Play on another recording"))
      FAIL("an open after a properties call for another recording showed %ld notification(s)", n);
    {
      std::lock_guard<std::mutex> lock(g_notifyMu);
      bool said = false;
      for (const auto& m : g_notifyMessages)
        said = said || m.find("no file for this recording") != std::string::npos;
      if (!said)
        FAIL("the viewer's notification did not say the recording has no file");
    }
    ctl("rec_status=0");
  }
  else if (what == "warm_up")
  {
    // Off mode hands Kodi the proxy URL, and Kodi 22.0-RC1 against a 0.33 server plays it while Dispatcharr is still
    // starting a channel nobody is watching, which the proxy answers with 503. The addon therefore starts the channel
    // itself, in the background, and stays attached while Kodi starts (StreamWarmUp.h). It must not wait for the
    // channel: GetChannelStreamProperties() runs on Kodi's main thread. The fake's proxy answers as measured on 0.34.1:
    // HEAD 200, a first GET that waits for the "provider", 503 + Retry-After while a channel comes up, and it reports
    // the clients attached (proxy_open_now).
    for (int i = 0; i < 50; i++)
    {
      Collected probe;
      A()->GetChannels(I(), (PVR_HANDLE)&probe, false);
      if (!probe.channels.empty())
        break;
      sleep_ms(100);
    }
    Collected c;
    A()->GetChannels(I(), (PVR_HANDLE)&c, false);
    if (c.channels.empty())
    {
      FAIL("no channels were listed");
    }
    else
    {
      PVR_CHANNEL ch = c.channels[0];
      auto statValue = [](const char* key, size_t keyLen)
      {
        const std::string stats = http("/__stats");
        const size_t at = stats.find(key);
        return at == std::string::npos ? -1 : atoi(stats.c_str() + at + keyLen);
      };
      auto proxyGets = [&] { return std::max(0, statValue("\"GET /proxy/ts/stream\": ", 24)); };
      auto proxyOpenNow = [&] { return statValue("\"proxy_open_now\": ", 18); };
      // Waits up to `ms` for `fn()` to equal `want`; returns the last value.
      auto settle = [&](auto fn, int want, int ms)
      {
        int v = fn();
        for (int waited = 0; v != want && waited < ms; waited += 100)
        {
          sleep_ms(100);
          v = fn();
        }
        return v;
      };
      auto streamUrl = [](const std::vector<std::pair<std::string, std::string>>& props)
      {
        for (const auto& p : props)
          if (p.first == "streamurl")
            return p.second;
        return std::string();
      };
      auto timed = [&](long& tookMs)
      {
        const long t0 = ms();
        auto props = abi::ChannelStreamProperties(I(), &ch);
        tookMs = ms() - t0;
        return props;
      };
      long took = 0;

      // 1. A channel that takes 1.5 s to deliver its first bytes. The call does NOT wait for them (it runs on Kodi's
      // main thread) and returns the URL, with Kodi's own option suffix, which is not part of what the warm-up asked.
      ctl("proxy_reset=1&proxy_init_ms=1500");
      int before = proxyGets();
      auto props = timed(took);
      const std::string url = streamUrl(props);
      INFO("warm_up: call took %ld ms, url %s", took, url.c_str());
      if (took > 300)
        FAIL("the call took %ld ms: it must not wait for the channel (it runs on Kodi's main thread)", took);
      if (url.find("/proxy/ts/stream/") == std::string::npos ||
          url.find("?output_format=mpegts|Connection=close") == std::string::npos)
        FAIL("the stream URL was '%s'", url.c_str());
      // ...and the channel does get started, and the connection stays attached once it is up.
      if (settle(proxyOpenNow, 1, 4000) != 1)
        FAIL("%d client(s) attached 4 s after the call, expected the warm-up's one", proxyOpenNow());
      if (proxyGets() - before != 1)
        FAIL("the warm-up made %d request(s), expected 1", proxyGets() - before);
      sleep_ms(1500);
      if (proxyOpenNow() != 1)
        FAIL("the warm-up did not stay attached (%d client(s) 1.5 s after the first bytes)", proxyOpenNow());

      // 2. A second call replaces the first connection (one hold at a time), so one client is attached, not two.
      before = proxyGets();
      props = timed(took);
      if (took > 300)
        FAIL("a second call took %ld ms", took);
      if (settle(proxyGets, before + 1, 3000) != before + 1)
        FAIL("a second call made %d request(s)", proxyGets() - before);
      sleep_ms(1000);
      if (proxyOpenNow() != 1)
        FAIL("%d client(s) attached after a second call, expected exactly one (the old hold must be released)",
             proxyOpenNow());

      // 3. A channel the server does not have (404): one request, no retries, the URL still returned at once, and the
      // previous channel's connection released even though the new channel could not be started.
      ctl("proxy_reset=1&proxy_init_ms=0&proxy_status=404");
      before = proxyGets();
      props = timed(took);
      if (took > 300)
        FAIL("a call for a channel that will 404 took %ld ms", took);
      if (streamUrl(props).empty())
        FAIL("no stream URL for a channel that will 404");
      sleep_ms(2500);
      if (proxyGets() - before != 1)
        FAIL("a 404 was asked about %d times, expected once", proxyGets() - before);
      if (settle(proxyOpenNow, 0, 3000) != 0)
        FAIL("%d client(s) still attached after a call for a channel that could not be started", proxyOpenNow());

      // 4. A channel still coming up (two 503s, each with Retry-After: 1): retried in the background until it answers.
      ctl("proxy_reset=1&proxy_status=0&proxy_503_first=2");
      before = proxyGets();
      props = timed(took);
      if (took > 300)
        FAIL("a call for a channel that is coming up took %ld ms", took);
      if (settle(proxyOpenNow, 1, 8000) != 1)
        FAIL("the warm-up never attached after two 503s (%d client(s))", proxyOpenNow());
      INFO("warm_up: two 503s then success took %d request(s)", proxyGets() - before);
      if (proxyGets() - before != 3)
        FAIL("two 503s then success took %d requests, expected 3", proxyGets() - before);

      // 5. A proxy that keeps refusing keeps being asked, one second apart, within the budget; it attaches as soon as
      // the proxy lets it, and the call never waited for any of that.
      ctl("proxy_reset=1&proxy_503_first=0&proxy_status=503");
      before = proxyGets();
      props = timed(took);
      if (took > 300)
        FAIL("a call for a refusing proxy took %ld ms", took);
      if (streamUrl(props).empty())
        FAIL("no stream URL for a refusing proxy");
      sleep_ms(3500);
      if (proxyGets() - before < 3)
        FAIL("a refusing proxy was asked %d time(s) in 3.5 s, expected the retries one second apart",
             proxyGets() - before);
      if (proxyOpenNow() != 0)
        FAIL("%d client(s) attached to a proxy that refuses", proxyOpenNow());
      // A plain 500 (seen once in a live run, answered at once while the proxy set a channel up) is retried the same
      // way.
      ctl("proxy_status=500");
      sleep_ms(500);
      before = proxyGets();
      sleep_ms(2500);
      if (proxyGets() - before < 2)
        FAIL("a proxy answering 500 was asked %d time(s) in 2.5 s, expected the retries one second apart",
             proxyGets() - before);
      ctl("proxy_status=0");
      if (settle(proxyOpenNow, 1, 4000) != 1)
        FAIL("the warm-up did not attach once the proxy stopped refusing (%d client(s))", proxyOpenNow());

      // 6. Server-side timeshift reads through the addon's own callbacks: no URL, and nothing to start.
      ctl("proxy_reset=1&proxy_status=0");
      set("live_timeshift_mode", "2");
      pvr->OnAddonSettingChanged("live_timeshift_mode", kodi::addon::CSettingValue("2"));
      before = proxyGets();
      props = timed(took);
      sleep_ms(500);
      if (proxyGets() != before)
        FAIL("server-side mode made %d proxy request(s)", proxyGets() - before);
      if (!streamUrl(props).empty())
        FAIL("server-side mode returned a stream URL");

      // 7. Off mode again, and the client destroyed while the warm-up is still attached: its destructor must release
      // the connection (checked after the delete below), not leave a thread holding the curl share.
      set("live_timeshift_mode", "0");
      pvr->OnAddonSettingChanged("live_timeshift_mode", kodi::addon::CSettingValue("0"));
      props = timed(took);
      if (settle(proxyOpenNow, 1, 4000) != 1)
        FAIL("%d client(s) attached before the destroy, expected the warm-up's one", proxyOpenNow());
    }
  }
  else if (what == "dtor_late_report")
  {
    // The connection report the channel/EPG thread schedules when it learns the account's DVR access level late
    // (RetryDeferredServerSyncs()) must not be started once the destructor has drained the detached-thread list: that
    // thread is stopped only after the drain, and a task tracked after it was a joinable std::thread destroyed with the
    // list, which is std::terminate. The fake fails /users/me/ (CTL me_status=500) until the first background cycle has
    // gone past the retry (the guide is fetched only by that thread, after it); then the level becomes readable as
    // view-only, which logs a line, a wake makes the thread retry at once, and the log gate parks the thread on that
    // line, between learning the level and scheduling the report. The destroy below starts while it is parked and
    // opens the gate once the drain is done.
    long began = ms();
    auto epgFetches = []
    {
      const std::string stats = http("/__stats");
      const size_t at = stats.find("\"GET /output/epg\": ");
      return at == std::string::npos ? 0 : atoi(stats.c_str() + at + 19);
    };
    while (ms() - began < 20000 && epgFetches() < 1)
      sleep_ms(100);
    if (epgFetches() < 1)
      FAIL("the background thread never fetched the guide, so its first retry of the access level was not seen");
    g_logGate = "DVR access is view-only";
    g_logWatch = "a background task was not started";
    ctl("me_status=0&user_level=1");
    A()->OnSystemWake(I());
    Collected c;
    A()->GetEPGForChannel(I(), (PVR_HANDLE)&c, 1, time(nullptr) - 3600, time(nullptr) + 3600);
    began = ms();
    while (ms() - began < 10000 && !g_logGateHit)
      sleep_ms(50);
    INFO("access level learned on the background thread: %d (after %ld ms)", g_logGateHit ? 1 : 0, ms() - began);
    if (!g_logGateHit)
      FAIL("the background thread did not retry the access level after the wake");
  }
  else if (what == "epg_redirect")
  {
    // The guide download is the one request curl follows redirects for itself (it carries no credentials). Run with
    // CTL="epg_redirect=loop" (a redirect to itself, forever) or "epg_redirect=ftp" (a redirect to an FTP URL): the
    // first must stop after five redirects, the second must never connect (before the limits, curl's default of 30
    // and its default protocols, FTP among them). Waits for the background thread's first guide fetch, which the
    // failure then holds off for a minute, so every request counted is that one fetch's.
    auto stat = [](const char* key)
    {
      const std::string stats = http("/__stats");
      const std::string needle = std::string("\"") + key + "\": ";
      const size_t at = stats.find(needle);
      return at == std::string::npos ? 0 : atoi(stats.c_str() + at + needle.size());
    };
    long began = ms();
    while (ms() - began < 20000 && stat("GET /output/epg") < 1)
      sleep_ms(100);
    sleep_ms(3000);
    const int requests = stat("GET /output/epg");
    const int ftpConnects = stat("ftp_trap_connects");
    const int loopRedirects = stat("epg redirect loop");
    const int ftpRedirects = stat("epg redirect ftp");
    INFO("guide requests %d, redirects served %d (loop) %d (ftp), connections to the FTP target %d", requests,
         loopRedirects, ftpRedirects, ftpConnects);
    // A guide with no redirect met the old bounds (1 to 6 requests, no FTP connection), so a run whose knob was lost
    // passed (2026-12-19 test-robustness sweep, ROB-3): each mode now proves its redirect was served and followed as
    // far as the limit allows.
    if (requests < 1)
      FAIL("the background thread never fetched the guide");
    if (loopRedirects == 0 && ftpRedirects == 0)
      FAIL("no redirect was served: run with CTL=\"epg_redirect=loop\" or \"epg_redirect=ftp\"");
    if (loopRedirects > 0 && requests != 6)
      FAIL("%d guide requests for one fetch: expected the first plus five redirects", requests);
    if (ftpRedirects > 0 && requests != 1)
      FAIL("%d guide requests for one fetch: the redirect to FTP was not the only answer", requests);
    if (ftpConnects != 0)
      FAIL("the guide fetch followed a redirect to FTP (%d connection(s))", ftpConnects);
  }
  else if (what == "owner_stamps")
  {
    // The stored api_key_host names the server as localhost while the addon is set to 127.0.0.1, so the constructor
    // sees an owner mismatch, looks the key up and gets the same key back. Before the fix the unchanged key returned
    // before the stamps were written: api_key_host kept the old form and every later start looked the key up again.
    auto stat = [](const char* key)
    {
      const std::string stats = http("/__stats");
      const std::string needle = std::string("\"") + key + "\": ";
      const size_t at = stats.find(needle);
      return at == std::string::npos ? 0 : atoi(stats.c_str() + at + needle.size());
    };
    auto setting = [](const char* key)
    {
      std::lock_guard<std::mutex> g(g_setMu);
      return g_settings[key];
    };
    const std::string want = "http://127.0.0.1:" + std::to_string(g_port);
    if (argc > 4 && std::string(argv[4]) == "late")
    {
      // Run with CTL="api_down=1": the server is unreachable while the constructor runs, so the key is confirmed by
      // the first recording open instead (OpenRecordedStream()), which had the same gap. Whether that open then plays
      // does not matter; the check comes first. Opened again until the login back-off lets a login through.
      if (stat("GET /api/accounts/api-keys/") != 0)
        FAIL("the key was looked up although the server was unreachable");
      ctl("api_down=0");
      long began = ms();
      while (ms() - began < 60000 && stat("GET /api/accounts/api-keys/") < 1)
      {
        PVR_RECORDING r{};
        abi::setf(r.strRecordingId, "%d", 5);
        r.recordingTime = time(nullptr) - 600;
        abi::RecordedStream st;
        if (abi::OpenRecorded(I(), &r, st))
          abi::CloseRecorded(I(), st);
        sleep_ms(1000);
      }
    }
    const int first = stat("GET /api/accounts/api-keys/");
    INFO("first start: %d key lookup(s), api_key_host '%s'", first, setting("api_key_host").c_str());
    if (first != 1)
      FAIL("expected one key lookup at the first start, got %d", first);
    if (setting("api_key_host") != want)
      FAIL("api_key_host is '%s' after the key was confirmed, not '%s'", setting("api_key_host").c_str(), want.c_str());
    {
      // A crash between the stamps and the key would leave the stamps vouching for the old key at the next start.
      std::lock_guard<std::mutex> g(g_setMu);
      for (const auto& stored : g_apiKeyAtHostStamp)
        if (stored != ownerStampsKey)
          FAIL("api_key_host was written while api_key was still '%s', not '%s'", stored.c_str(),
               ownerStampsKey.c_str());
    }
    delete pvr;
    inst = MakePvrInstanceStruct();
    {
      kodi::addon::IInstanceInfo info(inst);
      pvr = new PVRDispatcharr(info);
    }
    const int second = stat("GET /api/accounts/api-keys/");
    INFO("second start: %d key lookup(s) in all", second);
    if (second != first)
      FAIL("the second start looked the key up again (%d lookups in all)", second);
    if (setting("api_key") != ownerStampsKey)
      FAIL("api_key is '%s', not the account's key", setting("api_key").c_str());
  }
  else if (what == "settings_redelivery")
  {
    // A save that reached no instance during construction is delivered again by an addon-side write
    // (SettingsDuringConstruction.h), but only once Kodi's PVR GUI info thread asks for the backend's amounts: before
    // the PVR manager has finished loading the client, a restart could create a second instance
    // (CPVRClients::UpdateClients()) or, on Kodi 22, leave the new one unloaded (CPVRManager::UpdateComponents()).
    auto written = []
    {
      std::lock_guard<std::mutex> g(g_setMu);
      auto it = g_settings.find("settings_redelivery");
      return it == g_settings.end() ? std::string() : it->second;
    };
    pvr->RequestSettingsRedelivery();
    // Long enough for the addon's own background channel load, which must not count as Kodi's.
    sleep_ms(2500);
    if (!written().empty())
      FAIL("the settings were asked for again before Kodi asked for anything");
    // The PVR manager's own load (groups, channels) comes before its GUI info thread starts, and must not release it.
    Collected loaded;
    A()->GetChannelGroups(I(), (PVR_HANDLE)&loaded, false);
    A()->GetChannels(I(), (PVR_HANDLE)&loaded, false);
    A()->GetTimers(I(), (PVR_HANDLE)&loaded);
    A()->GetRecordings(I(), (PVR_HANDLE)&loaded, false);
    sleep_ms(1500);
    if (!written().empty())
      FAIL("the settings were asked for again during the PVR manager's load");
    int n = 0;
    A()->GetChannelsAmount(I(), &n);
    long w0 = ms();
    while (written().empty() && ms() - w0 < 5000)
      sleep_ms(50);
    INFO("re-delivery write %ld ms after the first amount call: '%s'", ms() - w0, written().c_str());
    if (written() != "1")
      FAIL("Kodi's first amount call did not release the re-delivery");

    // An instance destroyed while its re-delivery still waits ends the wait at once and writes nothing.
    {
      std::lock_guard<std::mutex> g(g_setMu);
      g_settings.erase("settings_redelivery");
    }
    KODI_ADDON_INSTANCE_STRUCT* inst2 = MakePvrInstanceStruct();
    PVRDispatcharr* pvr2;
    {
      kodi::addon::IInstanceInfo info(inst2);
      pvr2 = new PVRDispatcharr(info);
    }
    pvr2->RequestSettingsRedelivery();
    sleep_ms(300);
    long dd0 = ms();
    delete pvr2;
    INFO("second instance destroyed in %ld ms with its re-delivery waiting", ms() - dd0);
    if (ms() - dd0 > 3000)
      FAIL("destroying the instance waited out its re-delivery (%ld ms)", ms() - dd0);
    if (!written().empty())
      FAIL("a destroyed instance's re-delivery wrote the setting");
  }
  else if (what == "padding_ctor")
  {
    if (paddingSaver.joinable())
      paddingSaver.join();
    INFO("after construction: stored pre=%s post=%s", stored("recording_pre_offset_minutes").c_str(),
         stored("recording_post_offset_minutes").c_str());
    const bool saved = paddingMode == "reachable" || paddingMode == "hang" || paddingMode == "moved" ||
                       paddingMode == "early" || paddingMode == "moved_held";
    if (paddingMode == "early")
    {
      set("recording_pre_offset_minutes", "8");
      pvr->OnAddonSettingChanged("recording_pre_offset_minutes", kodi::addon::CSettingValue("8"));
    }
    // CreateInstance() once the instance is registered: whether a save reached no instance during construction.
    pvr->OnRegistered(saved);
    if (paddingMode == "unsaved")
    {
      // The dialog is cancelled: Kodi reloads its stored settings, with no delivery.
      set("recording_pre_offset_minutes", "1");
    }
    if (paddingMode == "moved_held")
    {
      std::atomic<int> restarts{0};
      g_afterSet = RedeliverAfterEachWrite(pvr, restarts);
      pvr->RequestSettingsRedelivery();
      sleep_ms(1500);
      int n = 0;
      A()->GetChannelsAmount(I(), &n);
      long w0 = ms();
      while (restarts.load() == 0 && ms() - w0 < 5000)
        sleep_ms(50);
      g_afterSet = nullptr;
      INFO("settings_redelivery '%s', %d restart(s) asked for", stored("settings_redelivery").c_str(), restarts.load());
      if (restarts.load() == 0)
        FAIL("the port saved during construction was never delivered, so it never asked for a restart");
    }
    else if (saved)
    {
      // What RequestSettingsRedelivery()'s write makes Kodi do once the instance is registered: deliver every setting
      // again, in settings.xml order, now to this instance (addon.cpp SetSetting() -> OnAddonSettingChanged()).
      const ADDON_STATUS st = pvr->OnAddonSettingChanged("port", kodi::addon::CSettingValue(stored("port")));
      if (paddingMode == "moved" && st != ADDON_STATUS_NEED_RESTART)
        FAIL("the port saved during construction did not ask for a restart");
      pvr->OnAddonSettingChanged("recording_pre_offset_minutes",
                                 kodi::addon::CSettingValue(stored("recording_pre_offset_minutes")));
      pvr->OnAddonSettingChanged("recording_post_offset_minutes",
                                 kodi::addon::CSettingValue(stored("recording_post_offset_minutes")));
    }
    ctl("api_hang=0&api_delay_ms=0");
    INFO("server answering again");
    if (paddingMode == "moved" || paddingMode == "moved_held")
    {
      sleep_ms(2000);
      INFO("the server being left: pre=%d, %d padding PATCH(es)", ServerPre(), PaddingPatches());
      if (ServerPre() != 1 || PaddingPatches() != 0)
        FAIL("the server being left was changed (pre %d, %d PATCH(es))", ServerPre(), PaddingPatches());
      // Kodi's restart for the NEED_RESTART: a new instance, which now reads the new port.
      delete pvr;
      inst = MakePvrInstanceStruct();
      {
        kodi::addon::IInstanceInfo info(inst);
        pvr = new PVRDispatcharr(info);
      }
      pvr->OnRegistered(false);
      long w0 = ms();
      while (ServerPre(secondFake.port) != 7 && ms() - w0 < 10000)
        sleep_ms(200);
      INFO("after the restart: new server pre=%d, old server pre=%d, Kodi's setting %s", ServerPre(secondFake.port),
           ServerPre(), stored("recording_pre_offset_minutes").c_str());
      if (ServerPre(secondFake.port) != 7)
        FAIL("the padding saved with the move never reached the new server");
      if (stored("recording_pre_offset_minutes") != "7")
        FAIL("Kodi's padding setting was reverted to %s", stored("recording_pre_offset_minutes").c_str());
      if (ServerPre() != 1 || PaddingPatches() != 0)
        FAIL("the server left was changed (pre %d, %d PATCH(es))", ServerPre(), PaddingPatches());
      StopSecondFake(secondFake);
    }
    else
    {
      const bool noEdit = !saved;
      const int want = noEdit ? 1 : paddingMode == "early" ? 8 : 7;
      long w0 = ms();
      while (ms() - w0 < dur)
      {
        sleep_ms(2000);
        if (ServerPre() == want && stored("recording_pre_offset_minutes") == std::to_string(want))
          break;
      }
      INFO("after %ld ms: server pre=%d, stored pre=%s, %d padding PATCH(es)", ms() - w0, ServerPre(),
           stored("recording_pre_offset_minutes").c_str(), PaddingPatches());
      if (noEdit)
      {
        if (stored("recording_pre_offset_minutes") != "1")
          FAIL("Kodi's padding was not replaced by the server's (Kodi's setting %s)",
               stored("recording_pre_offset_minutes").c_str());
        if (PaddingPatches() != 0 || ServerPre() != 1)
          FAIL("a padding nobody saved was pushed (%d PATCH(es), server %d)", PaddingPatches(), ServerPre());
      }
      else
      {
        if (ServerPre() != want)
          FAIL("the padding saved never reached the server (server %d, not %d; Kodi's setting now %s)", ServerPre(),
               want, stored("recording_pre_offset_minutes").c_str());
        if (stored("recording_pre_offset_minutes") != std::to_string(want))
          FAIL("Kodi's padding setting was reverted to %s", stored("recording_pre_offset_minutes").c_str());
        // One push for the one edit: Kodi's re-delivery finds it already applied.
        if ((paddingMode == "reachable" || paddingMode == "early") && PaddingPatches() != 1)
          FAIL("%d padding PATCH(es) for one edit", PaddingPatches());
      }
    }
  }
  else if (what == "host_and_padding")
  {
    // One dialog save that moves the addon to another server and changes the padding. Kodi delivers every setting, in
    // settings.xml order (the connection settings first), to the instance still connected to the server being left,
    // then restarts it for the NEED_RESTART once the user has dismissed its dialog. The padding belongs on the new
    // server, and the old one keeps its own.
    const bool late = argc > 4 && std::string(argv[4]) == "late";
    if (late)
    {
      ctl("api_down=0");
      INFO("the first server is back; its padding was never synced");
    }
    SecondFake fake = StartSecondFake(argv[0]);
    sleep_ms(1500);
    set("port", std::to_string(fake.port));
    set("recording_pre_offset_minutes", "7");
    ADDON_STATUS st = pvr->OnAddonSettingChanged("port", kodi::addon::CSettingValue(std::to_string(fake.port)));
    INFO("port delivery answered %d (NEED_RESTART is %d)", (int)st, (int)ADDON_STATUS_NEED_RESTART);
    if (st != ADDON_STATUS_NEED_RESTART)
      FAIL("the port change did not ask for a restart");
    pvr->OnAddonSettingChanged("recording_pre_offset_minutes", kodi::addon::CSettingValue("7"));
    // late: past the background thread's next cycle (a minute after its failed first one), which used to sync the
    // first server's padding over Kodi's 7 while the restart dialog was still up.
    sleep_ms(late ? 75000 : 2000);
    INFO("the server being left: pre=%d, %d padding PATCH(es); Kodi's setting %s", ServerPre(), PaddingPatches(),
         stored("recording_pre_offset_minutes").c_str());
    if (ServerPre() != 1 || PaddingPatches() != 0)
      FAIL("the server being left was changed (pre %d, %d PATCH(es))", ServerPre(), PaddingPatches());
    // Kodi's restart for the NEED_RESTART: a new instance, which now reads the new port.
    delete pvr;
    inst = MakePvrInstanceStruct();
    {
      kodi::addon::IInstanceInfo info(inst);
      pvr = new PVRDispatcharr(info);
    }
    pvr->OnRegistered(false);
    long w0 = ms();
    while (ServerPre(fake.port) != 7 && ms() - w0 < 10000)
      sleep_ms(200);
    INFO("after the restart: new server pre=%d, old server pre=%d, Kodi's setting %s", ServerPre(fake.port),
         ServerPre(), stored("recording_pre_offset_minutes").c_str());
    if (ServerPre(fake.port) != 7)
      FAIL("the padding edit never reached the new server");
    if (stored("recording_pre_offset_minutes") != "7")
      FAIL("Kodi's padding setting was reverted to %s", stored("recording_pre_offset_minutes").c_str());
    if (ServerPre() != 1 || PaddingPatches() != 0)
      FAIL("the server the addon left was changed (pre %d, %d PATCH(es))", ServerPre(), PaddingPatches());
    StopSecondFake(fake);
  }
  else if (what == "streamer_account")
  {
    // A Streamer account (run with CTL="user_level=0&streamer=1"): it logs in, and 0.34.1 refuses it the channel list
    // and everything else the addon shows. Kodi was told "connected" and showed nothing, with no word why, and the
    // addon looked up (or generated) an API key for the account (docs/CLOSED_ITEMS.md, "A Streamer-role account is
    // reported as connected and shows an empty channel list with no explanation").
    long w0 = ms();
    auto last = []
    {
      const auto s = ConnSnapshot();
      return s.empty() ? std::string() : s.back();
    };
    while (last() != "denied" && ms() - w0 < 10000)
      sleep_ms(100);
    auto streamerNotices = []
    {
      std::lock_guard<std::mutex> lock(g_notifyMu);
      int n = 0;
      for (const auto& m : g_notifyMessages)
        n += m.find("Streamer") != std::string::npos;
      return n;
    };
    INFO("after the first channel load: reports %s, %d Streamer notice(s), %d key lookup(s)",
         Joined(ConnSnapshot()).c_str(), streamerNotices(), StatCount("GET /api/accounts/api-keys/"));
    if (last() != "denied")
      FAIL("Kodi was not told access is denied (reports %s)", Joined(ConnSnapshot()).c_str());
    if (streamerNotices() != 1)
      FAIL("%d notification(s) naming the Streamer role, not one", streamerNotices());
    if (StatCount("GET /api/accounts/api-keys/") != 0)
      FAIL("the Streamer account's API key was looked up at startup");
    // While the list is still refused, the account gets an authenticated 200 elsewhere (core settings, which the
    // background thread's next cycle reads for the zone it could not sync): that proves the login works and must not
    // turn "denied" back into "connected". The same cycle, a minute on, loads the channels again and is refused again:
    // still one notice.
    ctl("streamer_settings=1");
    const size_t reportsBefore = ConnSnapshot().size();
    const int channelLoads = StatCount("GET /api/channels/channels/");
    const int settingsReads = StatCount("GET /api/core/settings/");
    w0 = ms();
    while ((StatCount("GET /api/channels/channels/") == channelLoads ||
            StatCount("GET /api/core/settings/") == settingsReads) &&
           ms() - w0 < 80000)
      sleep_ms(250);
    sleep_ms(2000);
    INFO("one cycle later (%ld ms): reports %s, %d more channel load(s), %d more settings read(s), %d notice(s)",
         ms() - w0, Joined(ConnSnapshot()).c_str(), StatCount("GET /api/channels/channels/") - channelLoads,
         StatCount("GET /api/core/settings/") - settingsReads, streamerNotices());
    if (StatCount("GET /api/channels/channels/") == channelLoads ||
        StatCount("GET /api/core/settings/") == settingsReads)
      FAIL("the background cycle did not reload the channels and read the settings within 80 s");
    // Not just the last report: a "connected" that a later refusal in the same cycle covers again was still delivered.
    const auto reports = ConnSnapshot();
    bool connectedWhileRefused = false;
    for (size_t k = reportsBefore; k < reports.size(); ++k)
      connectedWhileRefused = connectedWhileRefused || reports[k] == "connected";
    if (last() != "denied" || connectedWhileRefused)
      FAIL("an authenticated answer while the list was refused reported connected (%s)", Joined(reports).c_str());
    if (streamerNotices() != 1)
      FAIL("%d notification(s) after a second refusal, not one", streamerNotices());
    // The account is given a role that reads channels: the next channel load (the failure retry, a minute on) must
    // bring the channels and tell Kodi it is connected again.
    ctl("streamer=0&user_level=10");
    w0 = ms();
    while (last() != "connected" && ms() - w0 < 80000)
      sleep_ms(250);
    Collected after;
    A()->GetChannels(I(), (PVR_HANDLE)&after, false);
    INFO("after the role change: reports %s in %ld ms, %zu channel(s)", Joined(ConnSnapshot()).c_str(), ms() - w0,
         after.channels.size());
    if (last() != "connected")
      FAIL("Kodi was not told connected once the channel list loaded");
    if (after.channels.empty())
      FAIL("no channels after the role change");
  }
  else if (what == "deep_answers")
  {
    // The reusable answer copied the whole parsed document in and out, and nlohmann's copy recurses once per level:
    // AddressSanitizer reported a stack overflow there for both endpoints (docs/CLOSED_ITEMS.md, "A deeply nested
    // core-settings or current-user answer overflows the stack again"). Reaching this line is most of the check.
    INFO("constructed; admin '%s', zone '%s', pre '%s'", stored("dispatcharr_is_admin").c_str(),
         stored("dispatcharr_timezone_info").c_str(), stored("recording_pre_offset_minutes").c_str());
    if (stored("dispatcharr_is_admin") != "true")
      FAIL("the admin flag was not read from the deep users/me answer");
    if (stored("dispatcharr_timezone_info") != "UTC")
      FAIL("the zone was not read from the deep settings answer");
    if (stored("recording_pre_offset_minutes") != "1")
      FAIL("the padding was not read from the deep settings answer");
    // The padding push merges into the dvr_settings value it reads and PATCHes it back whole: with a part of that
    // answer left out, it must refuse rather than delete that part on the server.
    // With "refused", the push's read of the settings is answered 401 first, and the answer to its retry is the deep
    // one.
    if (argc > 4 && std::string(argv[4]) == "refused")
      ctl("f_settings=refuse401&f_settings_n=1");
    set("recording_pre_offset_minutes", "7");
    pvr->OnAddonSettingChanged("recording_pre_offset_minutes", kodi::addon::CSettingValue("7"));
    sleep_ms(3000);
    INFO("after a padding edit: server pre %d, %d PATCH(es)", ServerPre(), PaddingPatches());
    if (PaddingPatches() != 0 || ServerPre() != 1)
      FAIL("the padding was written back from an answer with a part left out (%d PATCH(es), server pre %d)",
           PaddingPatches(), ServerPre());
  }
  else if (what == "redelivery_destroy")
  {
    // Kodi destroys the instance (exits, or disables or updates the addon) while the re-delivery task is in
    // RunSettingsSyncs()'s zone request, released by Kodi's first amount call. The destroy aborts the request, so the
    // task carries on at once, on a thread the destructor is joining: it must not write settings_redelivery then, the
    // same kind of write as the one behind the Kodi 22 crash on a change of server address (docs/CLOSED_ITEMS.md).
    pvr->OnRegistered(true);
    pvr->RequestSettingsRedelivery();
    sleep_ms(1500); // the background thread's first cycle, which writes nothing while the writes are held
    ctl("settings_status=0&api_delay_ms=3000");
    const int settingsBefore = StatCount("GET /api/core/settings/");
    int n = 0;
    A()->GetChannelsAmount(I(), &n);
    long w0 = ms();
    while (StatCount("GET /api/core/settings/") == settingsBefore && ms() - w0 < 5000)
      sleep_ms(20);
    // Without the request in flight the old code writes before the destroy, outside the window checked, and passes.
    if (StatCount("GET /api/core/settings/") == settingsBefore)
      FAIL("the zone sync made no request after the release, so the destroy would not land inside it");
    else
    {
      sleep_ms(500); // the zone request is now in flight, held 3 s by the fake
      std::lock_guard<std::mutex> g(g_setMu);
      g_setLogAtDestroy = g_setLog.size();
    }
    INFO("destroying the instance %ld ms after the first amount call", ms() - w0);
  }
  else if (what == "held_writes")
  {
    // held_writes 0 [missed|typed]; see the setup above. Plain: the held writes are released at registration, and
    // must not wait behind the background thread's first channel and guide download (run with a slow fake). missed: a
    // save came in during construction, so they wait until Kodi asks for the backend's amounts, and a dialog save in
    // that window delivers the empty key Kodi still stores, which is not an edit. typed: the user enters a key in that
    // window instead, which must stay, with no stamps for it and nothing written after the restart it asks for.
    // stored_typed: Kodi has stored that key but not yet delivered it when the held writes run (it saves before it
    // transfers): the held key must not be written over it, nor the stamps beside it, and the restart comes from the
    // key's own delivery.
    const std::string mode = argc > 4 ? argv[4] : "";
    const std::thread::id creator = std::this_thread::get_id();
    auto writes = []
    {
      std::lock_guard<std::mutex> g(g_setMu);
      return g_setLog;
    };
    // One of Kodi's re-deliveries answering NEED_RESTART would restart the instance for a write of its own, as an
    // api_key still holding the old key would.
    std::atomic<int> restarts{0};
    g_afterSet = RedeliverAfterEachWrite(pvr, restarts);
    // Long enough for the background thread's first cycle, which must not write before registration either.
    sleep_ms(1500);
    if (!writes().empty())
      FAIL("%zu setting write(s) before the instance was registered, the first '%s'", writes().size(),
           writes()[0].first.c_str());
    const std::string host = "http://127.0.0.1:" + std::to_string(g_port);
    auto done = [&]
    {
      return stored("api_key") == "K1" && stored("api_key_host") == host && stored("api_key_username") == "u" &&
             stored("dispatcharr_is_admin") == "true" && stored("recording_pre_offset_minutes") == "1" &&
             stored("dispatcharr_timezone_info") == "UTC";
    };
    pvr->OnRegistered(!mode.empty());
    if (!mode.empty())
    {
      pvr->RequestSettingsRedelivery();
      sleep_ms(1500);
      if (!writes().empty())
        FAIL("a held write was made before Kodi finished loading the client: '%s'", writes()[0].first.c_str());
      // A dialog save in this window: Kodi delivers what it stores, the key included.
      const std::string key = mode == "missed" ? stored("api_key") : "KU";
      set("api_key", key);
      if (mode != "stored_typed")
      {
        const ADDON_STATUS st = pvr->OnAddonSettingChanged("api_key", kodi::addon::CSettingValue(key));
        INFO("a save delivering api_key '%s' answered %d", key.c_str(), (int)st);
        if (mode == "typed" && st != ADDON_STATUS_NEED_RESTART)
          FAIL("the key the user entered did not ask for a restart");
        if (mode == "missed" && st == ADDON_STATUS_NEED_RESTART)
          FAIL("the empty key Kodi still stored was taken for the user's edit");
      }
      int n = 0;
      A()->GetChannelsAmount(I(), &n); // Kodi's GUI info thread, once the PVR manager has loaded the client
    }
    long w0 = ms();
    if (mode == "typed" || mode == "stored_typed")
    {
      sleep_ms(3000);
      INFO("after the user's key: key '%s', stamp '%s', %zu write(s), %d restart(s) asked for",
           stored("api_key").c_str(), stored("api_key_host").c_str(), writes().size(), restarts.load());
      if (stored("api_key") != "KU")
        FAIL("the key the user entered was replaced with '%s'", stored("api_key").c_str());
      if (!stored("api_key_host").empty())
        FAIL("the owner stamps were written beside the user's key");
      if (mode == "typed" && !writes().empty())
        FAIL("'%s' was written with a restart pending", writes()[0].first.c_str());
      if (mode == "stored_typed")
      {
        // The first held write after the key brings the user's key in; nothing after the restart it asks for.
        if (restarts.load() != 1)
          FAIL("%d restart(s) asked for, not the one the user's key brings", restarts.load());
        if (writes().size() > 1)
          FAIL("%zu writes, more than the one whose re-delivery brought the user's key in", writes().size());
        restarts = 0;
      }
    }
    else
    {
      // Well inside the background thread's ten-minute cycle, and ahead of its first download (eight seconds a
      // request with the slow fake).
      while (!done() && ms() - w0 < 10000)
        sleep_ms(50);
      INFO("held writes done %ld ms after their release: key '%s', stamp '%s', admin %s, pre %s, zone '%s'/'%s'",
           ms() - w0, stored("api_key").c_str(), stored("api_key_host").c_str(), stored("dispatcharr_is_admin").c_str(),
           stored("recording_pre_offset_minutes").c_str(), stored("dispatcharr_timezone_info").c_str(),
           stored("recurring_rule_timezone").c_str());
      if (!done())
        FAIL("the settings held back during construction were not all written");
      else if (ms() - w0 > 3000)
        FAIL("the held writes took %ld ms, behind the background thread's download", ms() - w0);
    }
    for (const auto& [id, thread] : writes())
      if (thread == creator)
        FAIL("'%s' was written on the thread that created the instance", id.c_str());
    {
      std::lock_guard<std::mutex> g(g_setMu);
      for (const std::string& stampedKey : g_apiKeyAtHostStamp)
        if (stampedKey != "K1")
          FAIL("api_key_host was written while the stored key was '%s'", stampedKey.c_str());
    }
    if (restarts)
      FAIL("%d re-delivered setting(s) asked for a restart", restarts.load());
    g_afterSet = nullptr;
  }
  else if (what == "startup_fetches")
  {
    // The constructor's five syncs read /api/core/settings/ (the padding, the zone, the global catch-up flag) and
    // /api/accounts/users/me/ (the admin flag, the per-user catch-up flag, the DVR access level): one request each,
    // the rest answered from DispatcharrClient's reusable answer (ReusableAnswer.h). Also after the background
    // thread's first cycle, which has nothing left to sync.
    auto stat = [&](const char* key) -> long
    {
      const std::string st = http("/__stats");
      const std::string k = std::string("\"") + key + "\": ";
      const size_t at = st.find(k);
      return at == std::string::npos ? 0 : atol(st.c_str() + at + k.size());
    };
    sleep_ms(2000);
    const long settings = stat("GET /api/core/settings/"), me = stat("GET /api/accounts/users/me/");
    INFO("startup: %ld GET of the core settings, %ld of the current user", settings, me);
    if (settings != 1 || me != 1)
      FAIL("startup fetched the core settings %ld time(s) and the current user %ld time(s), not once each", settings,
           me);
    // A padding edit's push reads the settings afresh for its merge rather than from the memo. (That the memo is
    // dropped after the PATCH is pinned by host_and_padding and padding_ctor moved: without it the new instance's
    // padding sync reads the answer from before the PATCH and reverts Kodi's setting.)
    set("recording_pre_offset_minutes", "6");
    pvr->OnAddonSettingChanged("recording_pre_offset_minutes", kodi::addon::CSettingValue("6"));
    long w0 = ms();
    while (PaddingPatches() < 1 && ms() - w0 < 5000)
      sleep_ms(100);
    sleep_ms(500);
    // Counted before ServerPre(), which reads the same endpoint.
    const long afterPush = stat("GET /api/core/settings/");
    if (PaddingPatches() != 1 || ServerPre() != 6)
      FAIL("the padding edit was not pushed (%d PATCH(es), server pre %d)", PaddingPatches(), ServerPre());
    INFO("after the padding push: %ld GET(s) of the core settings in all", afterPush);
    if (afterPush != settings + 1)
      FAIL("the padding push's merge read %ld fresh GET(s) of the core settings, not one", afterPush - settings);
  }
  else if (what == "refresh_fetches")
  {
    // The recording refresh worker's first pass runs at start. Its renewal reads the recurring rules, and the
    // recordings only when a rule is due (or the one-time adoption is pending): Kodi's GetRecordings() after the cycle
    // is otherwise the one fetch of them. With due, the seeded rule has five days left and is renewed.
    const bool due = argc > 4 && std::string(argv[4]) == "due";
    auto stat = [&](const char* key) -> long
    {
      const std::string st = http("/__stats");
      const std::string k = std::string("\"") + key + "\": ";
      const size_t at = st.find(k);
      return at == std::string::npos ? 0 : atol(st.c_str() + at + k.size());
    };
    // Until the pass has visibly finished (the renewal's PATCH, with due), not one read after a fixed wait, which a
    // slow runner could land between its requests.
    long w0 = ms();
    while (ms() - w0 < 3000 || (due && stat("PATCH /api/channels/recurring-rules/950/") < 1 && ms() - w0 < 15000))
      sleep_ms(100);
    const long rules = stat("GET /api/channels/recurring-rules/"), recs = stat("GET /api/channels/recordings/"),
               renewed = stat("PATCH /api/channels/recurring-rules/950/");
    INFO("first refresh pass: %ld GET of the rules, %ld of the recordings, %ld renewal(s)", rules, recs, renewed);
    if (rules < 1)
      FAIL("the refresh pass did not run");
    if (recs != (due ? 1 : 0))
      FAIL("%ld GET(s) of the recordings, not %d", recs, due ? 1 : 0);
    if (renewed != (due ? 1 : 0))
      FAIL("%ld renewal(s) of the due rule, not %d", renewed, due ? 1 : 0);
  }
  else if (what == "dtor_busy")
  {
    // destroy while Kodi-facing calls are idle but the addon's own threads are mid-fetch (slow server)
    ctl("epg_slow_ms=8000&channels_slow_ms=8000");
    sleep_ms(dur);
  }
  else
    FAIL("unknown scenario %s", what.c_str());
  if (faultT.joinable())
    faultT.join();
  INFO("final api_key setting '%s'", g_settings["api_key"].c_str());
  long d0 = ms();
  std::thread gateOpener;
  if (what == "dtor_late_report")
    gateOpener = std::thread(
        []
        {
          sleep_ms(500);
          g_logGateOpen = true;
        });
  delete pvr;
  INFO("destroyed in %ld ms", ms() - d0);
  if (gateOpener.joinable())
    gateOpener.join();
  if (what == "dtor_late_report" && g_logGateHit && g_logWatchCount < 1)
    FAIL("the connection report scheduled during the destroy was not refused (no 'not started' line), so the late "
         "schedule did not happen inside the shutdown");
  if (what == "redelivery_destroy")
  {
    std::lock_guard<std::mutex> g(g_setMu);
    for (std::size_t i = g_setLogAtDestroy; i < g_setLog.size(); ++i)
    {
      INFO("written during the destroy: %s", g_setLog[i].first.c_str());
      if (g_setLog[i].first == "settings_redelivery")
        FAIL("settings_redelivery was written while the instance was being destroyed");
    }
  }
  if (what == "warm_up")
  {
    int open = -1;
    for (int waited = 0; waited <= 3000; waited += 100)
    {
      const std::string stats = http("/__stats");
      const size_t at = stats.find("\"proxy_open_now\": ");
      open = at == std::string::npos ? -1 : atoi(stats.c_str() + at + 18);
      if (open == 0)
        break;
      sleep_ms(100);
    }
    if (open != 0)
      FAIL("%d client(s) still attached to the proxy after the client was destroyed", open);
  }
  printf("stats=%s\n", http("/__stats").c_str());
  printf("RESULT fails=%d\n", (int)g_fail);
  curl_global_cleanup();
  return g_fail ? 1 : 0;
}
