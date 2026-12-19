#!/bin/bash
# Runs one scenario against a fresh fake Dispatcharr.
#
#   [BIN=pvr_harness] [VARIANT=asan] [T=90] [TMO=30] [CTL="knob=value&knob=value"] tests/glue/run.sh <scenario> [args...]
#
# BIN is stream_harness (default; scenarios live, live_fault, rec, ip, ... see stream_driver.cpp's main()) or
# pvr_harness (ctor_dtor, functional, surface, ...). CTL sets fault knobs on the fake server before the run
# (see fake_dispatcharr.py's /__ctl handler), TMO is the client's request timeout in seconds. Under tsan the
# sanitizer runtime refuses the address-space layout on roughly half of all starts; use run_tsan.sh.
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
BIN=${BIN:-stream_harness}; V=${VARIANT:-asan}
# A port the OS has just confirmed is free, and a retry if the fake still dies at start-up. A fixed random range overlapped
# the ephemeral client ports of the earlier scenarios' connections, so the fake sometimes failed to bind ("Address already
# in use") and the scenario then ran against nothing, which one scenario (connection_state) reports as an unreachable server.
UP=0
for attempt in 1 2 3 4 5 6; do
  PORT=$(python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
  python3 "$HERE/fake_dispatcharr.py" "$PORT" & SPID=$!
  for _ in $(seq 50); do
    kill -0 "$SPID" 2>/dev/null || break
    curl -s -o /dev/null "http://127.0.0.1:$PORT/__stats" && { UP=1; break; }
    sleep 0.1
  done
  [ "$UP" = 1 ] && break
  kill "$SPID" 2>/dev/null; wait "$SPID" 2>/dev/null
  echo "fake_dispatcharr.py did not answer on port $PORT (attempt $attempt), retrying" >&2
done
# A scenario run against a fake that never answered, or with its knobs refused (the fake answers 400 for a name it
# never reads), tested nothing: both used to go ahead, and some such runs passed (2026-12-19 test-robustness sweep,
# ROB-3). Either one fails the run here.
if [ "$UP" != 1 ]; then
  echo "FAIL: fake_dispatcharr.py never answered; the scenario did not run"
  echo "rc=98"
  exit 0
fi
if [ -n "$CTL" ] && ! ANSWER=$(curl -sS -f "http://127.0.0.1:$PORT/__ctl?$CTL" 2>&1); then
  echo "FAIL: the fake refused CTL=$CTL: $ANSWER $(curl -s "http://127.0.0.1:$PORT/__ctl?$CTL")"
  echo "rc=99"
  kill "$SPID"; wait "$SPID" 2>/dev/null
  exit 0
fi
echo "== $BIN $* (port $PORT) CTL=$CTL"
# The PVR driver's userdata folder, made here so it goes even when timeout kills the driver.
GLUE_USERDATA=$(mktemp -d "${TMPDIR:-/tmp}/pvr_glue_userdata_XXXXXX"); export GLUE_USERDATA
LEAKS=1; [ "$2" = dtor_inflight ] || [ "$1" = dtor_inflight ] && LEAKS=0
ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=$LEAKS} UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=0 \
  timeout "${T:-90}" "$ROOT/build-glue/$V/$BIN" "$PORT" "$@" 2>&1 | grep -v -E "${HIDE:-^\[kodi}" | head -n "${LINES_MAX:-80}"
RC=${PIPESTATUS[0]}
# EXPECT_STATS="<stats key>>=<n>|...": counters the run must have reached on the fake, so a variant that differs from
# its base scenario only by a knob proves the knob was used (the manifest-route and 0.34-reply variants passed with
# their knob removed: 2026-12-19 test-robustness sweep, ROB-3).
if [ -n "$EXPECT_STATS" ]; then
  if ! STATS_CHECK=$(curl -s "http://127.0.0.1:$PORT/__stats" | EXPECT_STATS="$EXPECT_STATS" python3 -c '
import json, os, sys
stats = json.load(sys.stdin)
bad = []
for want in os.environ["EXPECT_STATS"].split("|"):
    key, _, least = want.rpartition(">=")
    if stats.get(key, 0) < int(least):
        bad.append("%s is %d, expected at least %s" % (key, stats.get(key, 0), least))
print("; ".join(bad))
sys.exit(1 if bad else 0)
' 2>&1); then
    echo "FAIL: EXPECT_STATS not met: $STATS_CHECK"
    RC=97
  fi
fi
echo "rc=$RC"
kill "$SPID"; wait "$SPID" 2>/dev/null; rm -rf -- "$GLUE_USERDATA"; true
