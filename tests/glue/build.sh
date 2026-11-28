#!/bin/bash
# Builds the glue harness: the real src/*.cpp (DispatcharrClient, PVRDispatcharr, ...) against Kodi's real
# dev-kit headers, with the Kodi runtime stubbed (kodi_stub.cpp, pvr_stub.cpp), linked into two drivers.
#
#   tests/glue/build.sh [asan|tsan|plain]      default asan (AddressSanitizer + UBSan)
#
# Needs libcurl dev headers, g++ 13+, and two things the Catch2 suite's own build already fetches:
#   build-tests/_deps/json-src and build-tests/_deps/pugixml-src  (run `cmake -S tests -B build-tests` once)
# and a Kodi source checkout for its dev-kit headers: KODI_INCLUDE, default
#   ~/kodi-build/kodi-source/xbmc/addons/kodi-dev-kit/include   (docs/BUILDING.md describes the checkout).
# Output: build-glue/<variant>/stream_harness and pvr_harness.
set -e
V=${1:-asan}
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
KI=${KODI_INCLUDE:-$HOME/kodi-build/kodi-source/xbmc/addons/kodi-dev-kit/include}
DEPS=$ROOT/build-tests/_deps
[ -f "$KI/kodi/addon-instance/PVR.h" ] || { echo "Kodi dev-kit headers not found in $KI (set KODI_INCLUDE)"; exit 1; }
# Piers builds against Kodi 22 only, and a workspace that also builds Omega often has Kodi 21 at the default path,
# whose headers fail deep in PVRDispatcharr.h (PVR_SOURCE not declared) rather than saying why.
PVR_API=$(sed -n 's/^#define ADDON_INSTANCE_VERSION_PVR  *"\([0-9]*\)\..*/\1/p' "$KI/kodi/versions.h")
[ "${PVR_API:-0}" -ge 9 ] || { echo "$KI has PVR API ${PVR_API:-?}.x (Kodi 21 or older); Piers needs Kodi 22's (9.x): set KODI_INCLUDE"; exit 1; }
[ -d "$DEPS/json-src" ] || { echo "run: cmake -S tests -B build-tests   (fetches nlohmann-json and pugixml)"; exit 1; }
# asan at -O0: CI's glue-harness job builds it, and -O1 took about twice as long (2026-11-28: 52 -> 24 s on 8 cores,
# PVRDispatcharr.cpp alone 38 -> 17 s) with the scenarios' results unchanged.
case $V in
  asan) FLAGS=(-O0 -g "-fsanitize=address,undefined" -fno-omit-frame-pointer) ;;
  tsan) FLAGS=(-O1 -g -fsanitize=thread -fno-pie -no-pie -fno-omit-frame-pointer) ;;
  plain) FLAGS=(-O1 -g) ;;
  *) echo "variant must be asan, tsan or plain"; exit 1 ;;
esac
O=$ROOT/build-glue/$V; mkdir -p "$O/obj"
# A stale object left by an earlier build would be linked in if its source failed to compile this time.
rm -f "$O"/obj/*.o "$O"/*.o
INC=(-I"$KI" -I"$DEPS/json-src/single_include" -I"$DEPS/pugixml-src/src" -I"$ROOT/src")
CXX=(g++ -std=c++17 "${FLAGS[@]}" "${INC[@]}")
# addon.cpp registers the real addon entry point, which the drivers replace. Every object compiles in one parallel
# pool, as source/output pairs; the drivers and stubs go beside obj/, which holds what both harnesses link.
UNITS=()
for f in "$ROOT"/src/*.cpp; do [ "${f##*/}" = addon.cpp ] || UNITS+=("$f" "$O/obj/$(basename "$f" .cpp).o"); done
UNITS+=("$DEPS/pugixml-src/src/pugixml.cpp" "$O/obj/pugixml.o")
for f in stream_driver kodi_stub pvr_driver pvr_stub; do UNITS+=("$HERE/$f.cpp" "$O/$f.o"); done
# shellcheck disable=SC2016 # the inner bash expands them, once per source/output pair
printf '%s\0' "${UNITS[@]}" | xargs -0 -n2 -P"$(nproc)" bash -c \
  'src=${*: -2:1} o=${*: -1}; set -- "${@:1:$#-2}"; "$@" -c "$src" -o "$o" || { echo "FAILED ${src##*/}"; exit 255; }' \
  _ "${CXX[@]}"
OBJS=()
for f in "$O"/obj/*.o; do [ "${f##*/}" = PVRDispatcharr.o ] || OBJS+=("$f"); done
g++ "${FLAGS[@]}" -o "$O/stream_harness" "$O/stream_driver.o" "$O/kodi_stub.o" "${OBJS[@]}" -lcurl -lpthread
g++ "${FLAGS[@]}" -o "$O/pvr_harness" "$O/pvr_driver.o" "$O/pvr_stub.o" "$O"/obj/*.o -lcurl -lpthread
echo "built $O/stream_harness and $O/pvr_harness"
