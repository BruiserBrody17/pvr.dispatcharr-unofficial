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
# The fake takes its port from the OS, keeps it and names it in PORT_FILE. A port picked here and handed over could be
# taken in between: another scenario's fake then had it, answered the check below in this one's place, and went away
# with its own scenario in the middle of this one (CI, 2026-12-25; before that, a fixed random range overlapped the
# ephemeral client ports of earlier connections).
UP=0
PORT_DIR=$(mktemp -d "${TMPDIR:-/tmp}/pvr_glue_port_XXXXXX") || { echo "FAIL: no temporary directory"; echo "rc=98"; exit 0; }
PORT_FILE=$PORT_DIR/port
for attempt in 1 2 3 4 5 6; do
  python3 "$HERE/fake_dispatcharr.py" 0 "$PORT_FILE" & SPID=$!
  for _ in $(seq 50); do
    kill -0 "$SPID" 2>/dev/null || break
    if [ -f "$PORT_FILE" ]; then
      PORT=$(cat "$PORT_FILE")
      curl -s -o /dev/null "http://127.0.0.1:$PORT/__stats" && { UP=1; break; }
    fi
    sleep 0.1
  done
  [ "$UP" = 1 ] && break
  kill "$SPID" 2>/dev/null; wait "$SPID" 2>/dev/null; rm -f -- "$PORT_FILE"
  echo "fake_dispatcharr.py did not answer (attempt $attempt), retrying" >&2
done
rm -rf -- "$PORT_DIR"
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
