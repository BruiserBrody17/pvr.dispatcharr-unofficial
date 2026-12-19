// What both glue drivers (stream_driver.cpp, pvr_driver.cpp) start with: the fake's port, the failure count and the
// FAIL/INFO lines every scenario prints, and a plain HTTP GET to the fake for its /__ctl knobs and /__last* reports.
// Each driver is its own program, so the statics here are one copy per driver.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdio>
#include <curl/curl.h>
#include <string>
#include <thread>

static int g_port;
static std::atomic<int> g_fail{0};
static auto T0 = std::chrono::steady_clock::now();
static long ms()
{
  return (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - T0).count();
}
#define FAIL(...)                                                                                                      \
  do                                                                                                                   \
  {                                                                                                                    \
    g_fail++;                                                                                                          \
    printf("FAIL t=%ld: ", ms());                                                                                      \
    printf(__VA_ARGS__);                                                                                               \
    printf("\n");                                                                                                      \
    fflush(stdout);                                                                                                    \
  } while (0)
#define INFO(...)                                                                                                      \
  do                                                                                                                   \
  {                                                                                                                    \
    printf("t=%ld: ", ms());                                                                                           \
    printf(__VA_ARGS__);                                                                                               \
    printf("\n");                                                                                                      \
    fflush(stdout);                                                                                                    \
  } while (0)

static void sleep_ms(int m)
{
  std::this_thread::sleep_for(std::chrono::milliseconds(m));
}
static size_t sinkcb(char* p, size_t s, size_t n, void* u)
{
  ((std::string*)u)->append(p, s * n);
  return s * n;
}
// A GET to the fake on g_port, or on `port` (a second fake, in the PVR scenarios that change servers).
static std::string http(const std::string& path, int port = 0)
{
  CURL* c = curl_easy_init();
  std::string out;
  std::string url = "http://127.0.0.1:" + std::to_string(port ? port : g_port) + path;
  curl_easy_setopt(c, CURLOPT_URL, url.c_str());
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, sinkcb);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &out);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 5L);
  curl_easy_perform(c);
  curl_easy_cleanup(c);
  return out;
}
// The fake answers a knob it never reads with a 400 naming it, so a misspelt knob fails the scenario instead of running
// it with no fault set.
static void ctl(const std::string& kv)
{
  std::string answer = http("/__ctl?" + kv);
  if (answer.find("unknown knob") != std::string::npos)
    FAIL("the fake refused /__ctl?%s: %s", kv.c_str(), answer.c_str());
}
