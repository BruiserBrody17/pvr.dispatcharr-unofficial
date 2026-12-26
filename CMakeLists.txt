cmake_minimum_required(VERSION 3.15)

# The oldest macOS this library may be loaded on, matching Kodi's own minimum (tools/depends/configure.ac in the Kodi
# tree: 11.0 for arm64, 10.14 for x86_64). It has to be set before project(). Left unset, the compiler defaults to
# the build machine's own OS, and the first 0.12.0 macOS zip carried a minimum equal to its build machine's version
# (found 2026-10-07 in its Mach-O build record): it would not load on any older macOS, and the number also told
# whoever read it which OS the build machine ran.
if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
  if(CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "x86_64")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.14" CACHE STRING "Minimum macOS version" FORCE)
  else()
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version" FORCE)
  endif()
endif()

project(pvr.dispatcharr-unofficial)

# ---------------------------------------------------------------------------
# This follows the standard out-of-tree Kodi binary-addon layout: it expects
# to be built via Kodi's own addon build harness
# (<kodi-source>/tools/depends/target/binary-addons), which supplies
# find_package(Kodi ...) and the build_addon() macro. See docs/BUILDING.md.
# ---------------------------------------------------------------------------

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}")

find_package(Kodi REQUIRED)

# Skip FindCURL's config-mode delegation: some prebuilt curl packages (e.g.
# Kodi's own Windows dependency) ship a CURLConfig.cmake whose transitive
# link dependencies (nghttp2) bake in an absolute path from the machine that
# built the package, which doesn't exist here. Plain module-mode find_path/
# find_library discovery avoids that.
set(CURL_NO_CURL_CMAKE ON)
find_package(CURL REQUIRED)

include(FetchContent)

# Header-only JSON library (vendored at configure time, not committed to
# this repo, to avoid bundling/redistributing third-party source).
#
# The release's own source archive, not a clone (2026-11-28): the json repository is 314 MB with its test data, about
# 21 s of every configure, and those test files' long names are what broke the Windows build past MAX_PATH
# (docs/BUILDING.md). It is the v3.11.3 tag (commit 9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03) less upstream's CI and
# test helpers, which a non-top-level build never reads; include/, single_include/ and CMakeLists.txt are byte-identical
# to that commit. The hash pins it as the SHA pinned the clone. Fetched, hash-checked and built with the system,
# Android (Kodi 21 and 22) and CoreELEC (Kodi 21 and 22) toolchains' CMake, 3.26 to 4.4.
FetchContent_Declare(
  json
  URL      https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  # A download that stops sending fails after 60 s instead of hanging the build (CMake has no limit by default).
  INACTIVITY_TIMEOUT 60
)
FetchContent_MakeAvailable(json)

# Small XML parser used to read the XMLTV EPG document Dispatcharr serves
# at /output/epg.
FetchContent_Declare(
  pugixml
  GIT_REPOSITORY https://github.com/zeux/pugixml.git
  GIT_TAG        db78afc2b7d8f043b4bc6b185635d949ea2ed2a8 # v1.14
)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(pugixml)

# BUILD_SHARED_LIBS is a CACHE variable, so the OFF forced above for pugixml
# would otherwise also apply to build_addon()'s own add_library() call below,
# silently producing a static pvr.dispatcharr-unofficial.a instead of the shared object
# Kodi actually loads.
set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)

include_directories(
  ${KODI_INCLUDE_DIR}/.. # KODI_INCLUDE_DIR already ends in "kodi", but addon sources
                         # #include <kodi/...>; pvr.hts's CMakeLists does the same.
  ${CURL_INCLUDE_DIRS}
)

set(DISPATCHARR_SOURCES
    src/addon.cpp
    src/PVRDispatcharr.cpp
    src/DispatcharrClient.cpp
    src/XmlTvParser.cpp
    src/WebSocketClient.cpp
    src/SocketWait.cpp
    src/TimeZoneUtil.cpp
    src/EpgTagUtil.cpp
    src/RedirectPolicy.cpp
    src/Sha1.cpp
    src/StringUtil.cpp
    src/DateTimeFormat.cpp
    src/UrlEncode.cpp
    src/CurlCallbacks.cpp
    src/RecurringRuleUtil.cpp
    src/RefreshEvents.cpp
    src/ServerOffsetCrossCheck.cpp
    src/RecordingParser.cpp
    src/PluginRunResult.cpp
    src/ApiKeyRecovery.cpp
    src/RealtimeUpdateParser.cpp
    src/JsonResponse.cpp
    src/BoundedParallel.cpp
    src/M3u8SegmentParser.cpp
    src/UnprobeableSegment.cpp
    src/ChannelParser.cpp
    src/ChannelNumber.cpp
    src/TimerRuleParser.cpp
    src/LiveManifestParser.cpp
    src/RecurringRuleRenewal.cpp
    src/RecurringRuleEdit.cpp
    src/ManagedRecurringRule.cpp
    src/DvrAccess.cpp
    src/RecordingEpgLinks.cpp
    src/RecordingPlayState.cpp
    src/WebSocketFrame.cpp
    src/SeriesRuleMatching.cpp
    src/SeriesRuleTextMatch.cpp
    src/UnicodeText.cpp
    src/AuthBackoff.cpp
    src/ChannelAccess.cpp
    src/ConnectionReport.cpp
    src/StreamSeek.cpp
    src/RecordingVisibility.cpp
    src/PluginUrlUtil.cpp
    src/StreamPropertyUtil.cpp
    src/RecordingHttpUtil.cpp
    src/EpgProgramMatch.cpp
    src/TimerRequestBuilder.cpp
)

set(DISPATCHARR_HEADERS
    src/PVRDispatcharr.h
    src/DispatcharrClient.h
    src/DispatcharrTypes.h
    src/XmlTvParser.h
    src/WebSocketClient.h
    src/SocketWait.h
    src/CatchupSessionCache.h
    src/CatchupSessionRequest.h
    src/ChannelLineupChange.h
    src/PaddingHandoff.h
    src/PaddingPush.h
    src/SegmentFetchFailure.h
    src/TimeUtil.h
    src/TimeZoneUtil.h
    src/EpgTagUtil.h
    src/EdlDecision.h
    src/RedirectPolicy.h
    src/Sha1.h
    src/StringUtil.h
    src/CurlCallbacks.h
    src/CatchUpUtil.h
    src/DateTimeFormat.h
    src/UrlEncode.h
    src/JsonFieldUtil.h
    src/RecurringRuleUtil.h
    src/RecordingParser.h
    src/PluginRunResult.h
    src/ApiKeyRecovery.h
    src/ApiKeyRefusal.h
    src/RealtimeUpdateParser.h
    src/JsonResponse.h
    src/BoundedParallel.h
    src/M3u8SegmentParser.h
    src/UnprobeableSegment.h
    src/SegmentLookup.h
    src/ChannelParser.h
    src/ChannelNumber.h
    src/TimerRuleParser.h
    src/TimerIdentity.h
    src/LiveManifestParser.h
    src/LiveEdgeMargin.h
    src/RecurringRuleRenewal.h
    src/RecurringRuleEdit.h
    src/ManagedRecurringRule.h
    src/DvrAccess.h
    src/ExceptionGuard.h
    src/RecordingEpgLinks.h
    src/RecordingPlayState.h
    src/WebSocketFrame.h
    src/SeriesRuleMatching.h
    src/SeriesRuleTextMatch.h
    src/UnicodeText.h
    src/RecurringRuleWeekdays.h
    src/ChannelGroupFilter.h
    src/AuthBackoff.h
    src/ChannelAccess.h
    src/ConnectionReport.h
    src/WebSocketHandshake.h
    src/StreamSeek.h
    src/SegmentAppendOffsets.h
    src/SettingsDuringConstruction.h
    src/PendingTitleLookup.h
    src/RecordingVisibility.h
    src/Staleness.h
    src/RequestTimeout.h
    src/ReusableAnswer.h
    src/ServerOffsetCrossCheck.h
    src/RefreshEvents.h
    src/PluginUrlUtil.h
    src/StreamPropertyUtil.h
    src/RecordingHttpUtil.h
    src/RecordingDirectory.h
    src/ChannelRenumbering.h
    src/GuideLoad.h
    src/HostSetting.h
    src/InProgressSegmentCache.h
    src/RecordedStreamRegistry.h
    src/StreamWarmUp.h
    src/HlsViewerKeepAlive.h
    src/TimeshiftFileServerKeepAlive.h
    src/EpgProgramMatch.h
    src/TimerRequestBuilder.h
)

# Modern FindCURL provides the CURL::libcurl imported target; ${CURL_LIBRARIES}
# isn't reliably populated when CURL is found via a CURLConfig.cmake package
# (e.g. the prebuilt Windows dependency), so prefer the target when available.
if(TARGET CURL::libcurl)
  set(CURL_DEPLIB CURL::libcurl)
else()
  set(CURL_DEPLIB ${CURL_LIBRARIES})
endif()

set(DEPLIBS
    ${CURL_DEPLIB}
    nlohmann_json::nlohmann_json
    pugixml::pugixml
)

# WebSocketClient.cpp calls select()/SOCKET APIs directly (see its own
# header comment for why: curl's native WebSocket support needs curl >=
# 7.86, newer than the prebuilt Windows curl dependency this addon links
# against). curl handles its own Winsock linkage internally and doesn't
# propagate it to consumers, so this addon needs its own explicit link
# against ws2_32 now that it also calls raw Winsock functions itself.
if(WIN32)
  list(APPEND DEPLIBS ws2_32)
endif()

# Android's depends-built curl is static-only (CURL_STATICLIB, confirmed via
# its own libcurl.pc) -- unlike a shared libcurl.so/.dll on every other
# platform, where the dynamic linker resolves curl's own dependencies for
# free, linking a static libcurl.a means this addon must list curl's own
# transitive link deps explicitly, or the final .so fails at link time with
# undefined references into OpenSSL/nghttp2/zlib. Confirmed against the same
# libcurl.pc's own Libs.private line. A bare library name (e.g. just "ssl")
# in target_link_libraries becomes a plain "-lssl" passed straight to the
# linker, which only searches its own default paths, not CMAKE_FIND_ROOT_PATH
# -- confirmed live this fails ("cannot find -lssl") even with the .a symlinked
# into the addon depends dir, since Android's NDK doesn't bundle OpenSSL the
# way it does zlib. find_library() is what actually honors
# CMAKE_FIND_ROOT_PATH_MODE_LIBRARY, matching how FindCURL itself locates curl.
if(ANDROID)
  find_library(DISPATCHARR_NGHTTP2_LIBRARY NAMES nghttp2)
  find_library(DISPATCHARR_SSL_LIBRARY NAMES ssl)
  find_library(DISPATCHARR_CRYPTO_LIBRARY NAMES crypto)
  find_library(DISPATCHARR_Z_LIBRARY NAMES z)
  list(APPEND DEPLIBS ${DISPATCHARR_NGHTTP2_LIBRARY} ${DISPATCHARR_SSL_LIBRARY} ${DISPATCHARR_CRYPTO_LIBRARY}
       ${DISPATCHARR_Z_LIBRARY})
  # Kodi 22's depends build curl with brotli (libcurl.pc: -lbrotlidec -lbrotlicommon); Kodi 21's did not, so these
  # are only listed when present. Without them the link still succeeds (a shared library may leave symbols
  # undefined) and the library then fails to load on a device with unresolved BrotliDecoder* symbols.
  find_library(DISPATCHARR_BROTLIDEC_LIBRARY NAMES brotlidec)
  find_library(DISPATCHARR_BROTLICOMMON_LIBRARY NAMES brotlicommon)
  if(DISPATCHARR_BROTLIDEC_LIBRARY AND DISPATCHARR_BROTLICOMMON_LIBRARY)
    list(APPEND DEPLIBS ${DISPATCHARR_BROTLIDEC_LIBRARY} ${DISPATCHARR_BROTLICOMMON_LIBRARY})
  endif()
endif()

# Unlike Linux (system libcurl.so, resolved against whatever the user's distro
# already has) and Kodi's own Windows build (which bundles libcurl.dll itself,
# so it may already be present), a standalone Windows addon zip can't assume
# the runtime DLLs this was linked against are already on the target machine.
# Ship the exact ones from the same dependency tree Kodi's own headers came
# from, so the addon loads regardless of what the host Kodi install carries.
if(WIN32)
  get_filename_component(DISPATCHARR_DEPENDS_ROOT "${KODI_INCLUDE_DIR}/../.." ABSOLUTE)
  set(DISPATCHARR_ADDITIONAL_BINARY
      ${DISPATCHARR_DEPENDS_ROOT}/bin/libcurl.dll
      ${DISPATCHARR_DEPENDS_ROOT}/bin/zlib.dll
  )
endif()

build_addon(pvr.dispatcharr-unofficial DISPATCHARR DEPLIBS)

include(CPack)
