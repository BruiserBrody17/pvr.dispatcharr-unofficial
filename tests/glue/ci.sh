#!/bin/bash
# The scenarios CI runs (the "glue-harness" job in .github/workflows/build.yml): every stream path and the Kodi-facing
# PVR surface under ASan + UBSan, each against a fresh fake Dispatcharr. Build first with tests/glue/build.sh asan.
# Exits non-zero when any scenario reports a failure or a non-zero exit status, and names which. The scenarios not
# listed (ip_chaos, the TSan variants, the plugin integration run, the longer fault matrices) stay by-hand; see README.md.
HERE=$(cd "$(dirname "$0")" && pwd)
# The scenarios are mostly waiting (120 of them on 2026-11-27: ~26 minutes one at a time for under a minute of CPU),
# and each gets its own fake on a port the OS assigns, so JOBS of them run at once (JOBS=1 is one at a time). Results
# print in list order.
# 16 wide, with the run_long scenarios first: ~106 s against 401 s at 4 in list order, with the same ~50 s of CPU at
# every width and ~1.3 GB of memory at 16 (2026-11-27). A clean -j8 ASan build beside it took 63 s against 62 s alone,
# so the job sharing the runner loses next to nothing; a scenario that cannot take 16 at once should get its own fix,
# not a lower JOBS.
JOBS=${JOBS:-16}
# Unchecked, a failed mktemp left RES empty: every result went to /N.tmp and the script passed whatever failed.
RES=$(mktemp -d) || { echo "ci.sh: cannot create a results directory" >&2; exit 1; }
trap 'rm -rf "$RES"' EXIT
n=0; shown=0
scenario() {  # scenario <index> <label> <env assignments...> -- <run.sh args...>
  local idx=$1 label=$2; shift 2
  local envs=(); while [ "$1" != "--" ]; do envs+=("$1"); shift; done; shift
  local out; out=$(env LINES_MAX=100000 "${envs[@]}" "$HERE/run.sh" "$@" 2>&1)
  # A sanitizer report that did not stop the run (UBSan prints "runtime error:" and carries on, run.sh sets
  # halt_on_error=0 for by-hand exploring) is still a failure here.
  if echo "$out" | grep -q '^RESULT fails=0$' && echo "$out" | grep -q '^rc=0$' && ! echo "$out" | grep -q 'runtime error:'; then
    echo "ok    $label" > "$RES/$idx.tmp"
  else
    { echo "FAIL  $label"; echo "$out" | tail -n 25 | sed 's/^/        /'; } > "$RES/$idx.tmp"
  fi
  mv "$RES/$idx.tmp" "$RES/$idx"
}
show_finished() {  # prints the results that are complete, in list order, up to the first still running
  while [ -f "$RES/$((shown + 1))" ]; do shown=$((shown + 1)); cat "$RES/$shown"; done
}
# The list is only recorded here; `start_all` starts the run_long scenarios first, then the rest in list order. The
# run_long scenarios take 60-100 s each, and started where they are listed (two of them near the end) they ran on after
# everything else had finished: 16 wide, 143 s in list order, 106 s with them first (the floor is the longest, ~101 s).
# Mark a new scenario run_long when it takes a minute or more.
entries=(); first=()
run() {  # run <label> <env assignments...> -- <run.sh args...>
  n=$((n + 1)); entries[n]=$(printf '%q ' "$@")
}
run_long() {  # run_long <same as run>: one of the slowest, started before the rest
  run "$@"; first+=("$n")
}
start_all() {
  local idx rest=() started=" ${first[*]} "
  for idx in "${!entries[@]}"; do case "$started" in *" $idx "*) ;; *) rest+=("$idx") ;; esac; done
  for idx in "${first[@]}" "${rest[@]}"; do
    while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n; show_finished; done
    eval "scenario $idx ${entries[idx]}" &
  done
}
run "live"                       TMO=30 T=120 -- live 1500
run "live (chaos seeker)"        TMO=30 T=120 -- live_chaos
run "live (reopen x5)"           TMO=30 T=120 -- live_reopen
run "live (close at the tail)"   TMO=30 T=120 -- live_tail_close
run "live (tail wait in slices)"  TMO=30 T=120 -- live_tail_bound
run "live (stalled buffer, ffmpeg gone)" TMO=30 T=120 -- live_tail_ended
run "live (seek probe at the tail)"   TMO=30 T=120 -- live_seek_probe
run "live (stop sends the buffer token, reads name the viewer)" TMO=30 T=120 -- live_stop_token
run "live (paused viewer whose buffer was replaced)" TMO=30 T=120 -- live_paused_replaced
run "live (paused through a busy task pool)" TMO=30 T=120 -- live_paused_queue_stall
run "live (at the live edge through a busy task pool)" TMO=30 T=120 -- live_edge_queue_stall
run "live (buffer dies at the tail)" TMO=30 T=120 -- live_fatal_ends tail
run "live (buffer dies behind the tail)" TMO=30 T=120 -- live_fatal_ends behind
run "live (hung API, close)"     TMO=30 T=120 -- live_blackhole_close
run "live (hung API, 60 s timeout)" TMO=60 T=200 -- live_blackhole_close
run "live (silent server at open)" TMO=5 T=120 -- live_silent_open
run "live (silent server, 30 s timeout)" TMO=30 T=120 -- live_silent_open
run "live (file server unreachable)" TMO=30 T=120 -- live_fileserver_unreachable
run "live (first segment after 25 s)" TMO=30 T=120 -- live_late_start
# The same plugin answers sent the way Dispatcharr 0.34 sends a plugin's own error (an HTTP 500 with the result).
run "live (start retried while the plugin answers retryable)" TMO=30 T=60 -- live_start_retryable
run "live (start retried while the plugin answers retryable, 0.34 error replies)" TMO=30 T=60 EXPECT_STATS="plugin error as 0.34>=1" CTL="plugin_v034_errors=1" -- live_start_retryable
run "live (first segment after 25 s, 0.34 error replies)" TMO=30 T=120 EXPECT_STATS="plugin error as 0.34>=1" CTL="plugin_v034_errors=1" -- live_late_start
run "live (buffer dies at the tail, 0.34 error replies)" TMO=30 T=120 EXPECT_STATS="plugin error as 0.34>=1" CTL="plugin_v034_errors=1" -- live_fatal_ends tail
run "live (paused viewer whose buffer was replaced, 0.34 error replies)" TMO=30 T=120 EXPECT_STATS="plugin error as 0.34>=1" CTL="plugin_v034_errors=1" -- live_paused_replaced
run "live (refresh throttle on 429)" TMO=30 T=120 -- live_refresh_throttle
run "live (stream times while Close lands mid-poll)" TMO=30 T=60 -- live_times_close
run "live (stream times while Close and a new Open land mid-poll)" TMO=30 T=60 -- live_times_close reopen
# timeshift_buffer 0.8.19's manifest route: polled instead of the action, and the action again while it fails.
run "live (manifest from the file server)" TMO=30 T=120 -- live_manifest_route
run "live (manifest route with ETags, 304 while unchanged)" TMO=30 T=120 -- live_manifest_route_etag
run "live (buffer dies at the tail, manifest route)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1" CTL="manifest_route=1" -- live_fatal_ends tail
run "live (buffer dies at the tail, manifest route with ETags)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1" CTL="manifest_route=1&route_etag=1" -- live_fatal_ends tail
run "live (buffer dies behind the tail, manifest route)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1" CTL="manifest_route=1" -- live_fatal_ends behind
run "live (paused viewer whose buffer was replaced, manifest route)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1" CTL="manifest_route=1" -- live_paused_replaced
run "live (buffer dies behind the tail, manifest route, 0.34 error replies)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1|plugin error as 0.34>=1" CTL="manifest_route=1&plugin_v034_errors=1" -- live_fatal_ends behind
run "live (paused viewer whose buffer was replaced, manifest route, 0.34 error replies)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1|plugin error as 0.34>=1" CTL="manifest_route=1&plugin_v034_errors=1" -- live_paused_replaced
run "live (paused through a busy task pool, manifest route)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1" CTL="manifest_route=1" -- live_paused_queue_stall
run "live (first segment after 6 s, manifest route)" TMO=30 T=120 -- live_route_cold_start
run "live (first segment after 8 s, manifest route lost after 2 s)" TMO=30 T=120 -- live_route_lost_cold_start
run "live (first segment after 25 s, manifest route)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1" CTL="manifest_route=1" -- live_late_start
run "live (file server unreachable, manifest route)" TMO=30 T=120 CTL="manifest_route=1" -- live_fileserver_unreachable
# 2 s segments, as by default: most polls bring the same manifest back, which is not parsed again.
run "live (manifest route, 2 s segments)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1" CTL="manifest_route=1&seg_ms=2000" -- live
run "live (chaos seeker, manifest route, 2 s segments)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1" CTL="manifest_route=1&seg_ms=2000" -- live_chaos
run "live (chaos seeker, manifest route with ETags, 2 s segments)" TMO=30 T=120 EXPECT_STATS="GET /tsbuf/manifest>=1" CTL="manifest_route=1&route_etag=1&seg_ms=2000" -- live_chaos
run "live (6 s API latency)"     TMO=30 T=300 -- live_slow_open
run "live (recycled segment, then 404s)" TMO=30 T=120 -- live_segment_recycled
run "live (a read in a gap)"     TMO=30 T=60 -- live_read_gap
run "live (failed fetches handed back)" TMO=30 T=120 -- live_outage_handback
run_long "live (which notice ends a lost stream)" TMO=30 T=180 -- live_lost_notice
run "rotated refresh tokens"     TMO=30 T=60 -- auth_refresh_rotated
run "failed re-authentication, failed groups" TMO=30 T=60 -- auth_reauth_failed
run "refused token, refresh answers 500"  TMO=30 T=60 -- auth_refresh_500
run "lapsed token, refresh answers 500"  TMO=30 T=60 -- auth_refresh_500 lapsed
run "refresh and probe both failing"      TMO=30 T=60 -- auth_refresh_500 outage
run "refresh 500, held token still taken" TMO=30 T=60 -- auth_refresh_500 works
run_long "held token refused, logins failing" TMO=30 T=120 -- auth_refresh_500 expired
run "short-bounded stop behind a hung login" TMO=30 T=90 -- auth_flow_wait close
run "short-bounded catch-up behind a hung login" TMO=30 T=90 -- auth_flow_wait catchup
run "short-bounded stop after a slow refresh" TMO=30 T=60 -- auth_flow_wait handoff
run "short-bounded give-up reports no response" TMO=30 T=90 -- auth_flow_wait status
run "short-bounded give-up, first refresh since a login" TMO=30 T=90 -- auth_flow_wait status_fresh
run "completed recording"        TMO=30 T=120 -- rec
run "recording, Range dropped"   TMO=30 T=120 -- rec_range_dropped
run "recording with no file"     TMO=30 T=120 -- rec_open_missing
run "recording, key refused"    TMO=30 T=120 -- rec_refused_key
run "in-progress, new key while paused" TMO=30 T=60 -- ip_paused_new_key
run "in-progress, new key while paused, first lookup fails" TMO=30 T=60 EXPECT_STATS="fault apikeys>=1" -- ip_paused_new_key lookup_fails
run "recording, new key, first lookup fails" TMO=30 T=60 EXPECT_STATS="fault apikeys>=1" -- rec_new_key_lookup_fails
run "recording, key and login refused" TMO=30 T=90 -- rec_dead_account 5
run "in-progress, key and login refused" TMO=30 T=90 -- rec_dead_account 7
run "recording, two streams across a new key" TMO=30 T=60 -- rec_two_new_key
run "recording, key limit hit"  TMO=30 T=120 -- rec_key_throttled
run "in-progress recording"      TMO=30 T=120 -- ip 6000
run "in-progress (tail wait in one read)" TMO=30 T=120 -- ip_tail_bound
run "in-progress, probe cascade" TMO=30 T=120 -- ip_cascade
run "in-progress, cold open, server silent after the playlist" TMO=5 T=120 -- ip_cold_probe_stall hang
run_long "in-progress, cold open while segment HEADs are slow" TMO=5 T=120 -- ip_cold_probe_stall slow
run "in-progress, hung API"      TMO=30 T=300 -- ip_blackhole_close
run "in-progress, 500 blip"      TMO=30 T=120 IP_EXPECT_RESUME=1 -- ip 9000 "2000:ip_seg_status=500;5500:ip_seg_status=0"
run "two completed recordings, same file" TMO=30 T=120 -- rec_two_same
run "two completed recordings, different files" TMO=30 T=120 -- rec_two_distinct
run "two in-progress streams, same recording" TMO=30 T=120 -- ip_two_same
run "two in-progress recordings"  TMO=30 T=120 -- ip_two_distinct
run "completed and in-progress at once" TMO=30 T=120 -- mixed
run "in-progress stream while another opens" TMO=30 T=120 -- ip_open_while_playing
run "two in-progress streams share the manifest" TMO=30 T=150 -- ip_two_share
run "in-progress, reader far behind the tail" TMO=30 T=120 -- ip_far_poll
run "reopening a just-finished recording" TMO=30 T=120 -- ip_finished_reopen
run "two in-progress streams disagree on a segment" TMO=30 T=120 -- ip_cache_diverge
run "close racing reads, four streams" TMO=30 T=120 -- multi_close_race
run "destroy with recorded streams open" TMO=30 T=120 -- multi_dtor
run "destroy with streams open"  TMO=30 T=120 -- dtor_inflight
run "PVR surface: functional"    BIN=pvr_harness T=180 -- functional
run "PVR: timer ids out of range" BIN=pvr_harness T=60 -- timer_id_range
run "PVR: several recorded streams" BIN=pvr_harness T=60 -- streams2
run "PVR: finished recording, playlist gone" BIN=pvr_harness T=60 -- finished_hls_gone
run "PVR: no-file notice only on Play" BIN=pvr_harness T=60 -- no_file_notice
run "PVR: watched marks and resume points kept by the addon" BIN=pvr_harness T=60 -- play_state
run "PVR: EDL through a busy task pool" BIN=pvr_harness T=90 TMO=30 -- edl_slow
run "PVR: Off mode starts the channel first" BIN=pvr_harness T=90 TMO=5 -- warm_up
run "PVR: guide redirect loop"     BIN=pvr_harness T=60 CTL="epg_redirect=loop" -- epg_redirect
run "PVR: guide redirect to FTP"   BIN=pvr_harness T=60 CTL="epg_redirect=ftp" -- epg_redirect
run "PVR: owner stamps, address form changed" BIN=pvr_harness T=60 -- owner_stamps
run "PVR: owner stamps, confirmed on a recording open" BIN=pvr_harness T=120 CTL="api_down=1" -- owner_stamps 8000 late
run "PVR: owner stamps, new key on a recording open" BIN=pvr_harness T=120 CTL="api_down=1&require_key=K2" -- owner_stamps 8000 late newkey
run "PVR: startup reads the settings and the user once" BIN=pvr_harness T=60 -- startup_fetches
run "PVR: refresh skips the recordings with no rule due" BIN=pvr_harness T=60 -- refresh_fetches
run "PVR: refresh reads the recordings for a rule due" BIN=pvr_harness T=60 -- refresh_fetches 0 due
run "PVR: settings written only after registration" BIN=pvr_harness T=60 CTL="channels_slow_ms=8000&epg_slow_ms=8000" -- held_writes
run "PVR: held settings wait for Kodi after a missed save" BIN=pvr_harness T=60 -- held_writes 0 missed
run "PVR: held API key leaves a key the user entered" BIN=pvr_harness T=60 -- held_writes 0 typed
run "PVR: held API key leaves a key Kodi stored first" BIN=pvr_harness T=60 -- held_writes 0 stored_typed
run "PVR: M3U refresh event"       BIN=pvr_harness T=60 -- refresh_events
run "PVR: guide loads tell Kodi of changed channels only" BIN=pvr_harness T=60 -- guide_triggers
run "PVR: a guide loaded before Kodi's PVR manager is asked for again" BIN=pvr_harness T=90 -- guide_before_manager
run "PVR: server offset vs table"   BIN=pvr_harness T=60 -- offset_cross_check
run "PVR: URLs handed to Kodi with verification off" BIN=pvr_harness T=60 -- tls_urls
run "PVR: unlisted server zone, first start" BIN=pvr_harness T=60 -- zone_unlisted 0 unset
run "PVR: unlisted server zone, its write dropped by an open settings dialog" BIN=pvr_harness T=60 -- zone_unlisted 0 dropped
run "PVR: unlisted server zone, the server's zone moved" BIN=pvr_harness T=60 -- zone_unlisted 0 moved
run "PVR: unlisted server zone, the user's pick is kept" BIN=pvr_harness T=60 -- zone_unlisted 0 pick
run "PVR surface: threads"       BIN=pvr_harness T=180 -- surface 6000
run "PVR: an exception inside an override" BIN=pvr_harness T=60 -- escaped_exception
run "PVR: an exception in the constructor" BIN=pvr_harness T=60 -- escaped_exception_ctor
run "PVR: settings delivered again after construction" BIN=pvr_harness T=60 -- settings_redelivery
run "PVR: no settings re-delivery written during a destroy" BIN=pvr_harness T=60 -- redelivery_destroy
run "PVR: deeply nested settings and user answers" BIN=pvr_harness T=60 CTL="deep_answers=200000" -- deep_answers
run "PVR: deeply nested settings after a refused token" BIN=pvr_harness T=60 CTL="deep_answers=200000" EXPECT_STATS="fault settings>=1" -- deep_answers 0 refused
run_long "PVR: Streamer account reported as access denied" BIN=pvr_harness T=240 CTL="user_level=0&streamer=1" -- streamer_account
run "PVR: padding saved during construction, slow server" BIN=pvr_harness T=60 TMO=5 -- padding_ctor 20000 reachable
run_long "PVR: padding saved during construction, server not answering" BIN=pvr_harness T=150 TMO=5 -- padding_ctor 120000 hang
run "PVR: padding and server saved during construction" BIN=pvr_harness T=60 TMO=5 -- padding_ctor 0 moved
run "PVR: padding and server saved during a held construction" BIN=pvr_harness T=60 TMO=5 -- padding_ctor 0 moved_held
run "PVR: padding saved again right after construction" BIN=pvr_harness T=60 TMO=5 -- padding_ctor 20000 early
run "PVR: padding changed during construction, never saved" BIN=pvr_harness T=60 TMO=5 -- padding_ctor 10000 unsaved
run "PVR: stale padding, no save during construction" BIN=pvr_harness T=60 TMO=5 -- padding_ctor 10000 nosave
run "PVR: no padding stored, no save during construction" BIN=pvr_harness T=60 TMO=5 -- padding_ctor 10000 unset
run "PVR: server and padding changed in one save" BIN=pvr_harness T=60 -- host_and_padding 0
run_long "PVR: server and padding changed in one save, restart a minute later" BIN=pvr_harness T=150 -- host_and_padding 0 late
run "PVR: connection, healthy"    BIN=pvr_harness T=60 -- connection_state 4000 connected
run "PVR: connection, rejected"   BIN=pvr_harness T=60 CTL="login_status=401" -- connection_state 4000 denied
run "PVR: connection, throttled"  BIN=pvr_harness T=60 CTL="login_status=429" -- connection_state 4000 ""
run "PVR: connection, down at start" BIN=pvr_harness T=60 CTL="api_down=1" -- connection_state 4000 unreachable
run "PVR: connection, proxy error at login" BIN=pvr_harness T=60 CTL="login_status=502" -- connection_state 4000 unreachable
run "PVR: connection, no such route at login" BIN=pvr_harness T=60 CTL="login_status=404" -- connection_state 4000 mismatch
run "PVR: connection, no POST at login" BIN=pvr_harness T=60 CTL="login_status=405" -- connection_state 4000 mismatch
run "PVR: connection, login answers without a token" BIN=pvr_harness T=60 CTL="login_status=200" -- connection_state 4000 mismatch
run "PVR: connection, account details without a level" BIN=pvr_harness T=60 CTL="me_no_level=1" -- connection_state 4000 connected
run "PVR: connection, report dropped by Kodi, sent again on wake" BIN=pvr_harness T=60 -- connection_resend 10000
run "PVR: view-only account, known at start" BIN=pvr_harness T=60 CTL="user_level=1" -- dvr_access 8000
run_long "PVR: view-only account, learned late" BIN=pvr_harness T=150 CTL="user_level=1&api_down=1" -- dvr_access 120000 late
run "PVR: connection report scheduled during destroy" BIN=pvr_harness T=60 CTL="me_status=500" -- dtor_late_report
run "PVR: connection, lost mid-session" BIN=pvr_harness T=120 -- connection_loss
run "PVR: connection, five-second blip" BIN=pvr_harness T=60 -- connection_blip
# The PVR data surface under answer faults (fault_probe, the fake's f_<alias>=<mode> knobs): a proxy's error or login
# page, a cut-off or wrong-shaped body or a page with more to come must leave Kodi the lists and guide it had.
run "PVR faults: channel lists and guide keep what Kodi had" BIN=pvr_harness T=90 FP_PRE=add FP_EXPECT_KEEP=1 FP_EXPECT_IDS=1 -- fault_probe 0 lists "f_channels=200html&f_groups=login302&f_epg=trunc"
run "PVR faults: recordings and rules keep what Kodi had" BIN=pvr_harness T=90 FP_PRE=add FP_EXPECT_KEEP=1 FP_EXPECT_IDS=1 -- fault_probe 0 lists "f_recs=trunc&f_series=s502html&f_recurring=object"
run "PVR faults: unfinished pages, a dropped body, an empty 200" BIN=pvr_harness T=90 FP_PRE=add FP_EXPECT_KEEP=1 -- fault_probe 0 lists "f_channels=paged_next&f_recs=paged_next&f_recurring=drop&f_series=empty200"
run "PVR faults: a proxy's 502 page on every path reports the connection lost" BIN=pvr_harness T=120 FP_EXPECT_KEEP=1 FP_EXPECT_CONN_LAST=lost FP_EXPECT_NOTIFY=0 -- fault_probe 0 lists,sleep25000,relist "proxy_page=502"
run "PVR faults: channels whose ids are strings are a failed fetch" BIN=pvr_harness T=90 FP_PRE=add FP_EXPECT_KEEP=1 FP_EXPECT_IDS=1 -- fault_probe 0 lists "f_channels=strids"
run "PVR faults: recordings without ids are a failed fetch" BIN=pvr_harness T=90 FP_PRE=add FP_EXPECT_KEEP=1 FP_EXPECT_IDS=1 -- fault_probe 0 lists "f_recs=noids"
run "PVR catch-up: session created" BIN=pvr_harness T=60 FP_EXPECT_CATCHUP=ok -- fault_probe 0 catchup
run "PVR catch-up: an HTML page for the session" BIN=pvr_harness T=60 FP_EXPECT_CATCHUP=fail -- fault_probe 0 catchup "f_catchup=200html"
run "PVR catch-up: session request never answered" BIN=pvr_harness T=90 TMO=30 FP_EXPECT_CATCHUP=fail FP_EXPECT_MAX_MS=9000 -- fault_probe 0 catchup "f_catchup=hang"
run "PVR faults: an empty guide does not replace a full one" BIN=pvr_harness T=90 FP_EXPECT_KEEP=1 -- fault_probe 0 lists "f_epg=emptytv"
run "PVR faults: one empty channel list does not replace a full one" BIN=pvr_harness T=90 FP_PRE=add FP_EXPECT_KEEP=1 -- fault_probe 0 lists "f_channels=empty"
run "PVR faults: one empty group list does not replace a full one" BIN=pvr_harness T=90 FP_EXPECT_KEEP=1 -- fault_probe 0 lists "f_groups=empty"
run_long "PVR faults: an outage between two empty group lists starts the wait again" BIN=pvr_harness T=150 FP_EXPECT_KEEP=1 -- fault_probe 0 lists,set:f_channels=s502html,lists,set:f_channels=off,sleep50000,lists "f_groups=empty"
run_long "PVR faults: a channel list still empty a minute later is believed" BIN=pvr_harness T=150 FP_EXPECT_CHANNELS=0 FP_EXPECT_MAX="GET /api/channels/channels/=2" -- fault_probe 0 lists,sleep60000,relist "f_channels=empty"
# No call from Kodi after the first empty answer: the background thread takes the second look itself.
run_long "PVR faults: the second look at an empty channel list comes by itself, also after a longer refresh interval" BIN=pvr_harness T=150 RT=1 EXPECT_STATS="GET /api/channels/channels/>=2" FP_EXPECT_MAX="GET /api/channels/channels/=2" -- fault_probe 0 sleep3000,m3u,setting:channel_refresh_hours=72,sleep70000 "f_channels=empty"
# The empty answer goes to one of Kodi's threads while the background one is in its long wait.
run_long "PVR faults: an empty channel list seen by a Kodi thread gets its second look" BIN=pvr_harness T=150 EXPECT_STATS="GET /api/channels/channels/>=2" -- fault_probe 0 setting:channel_refresh_hours=0,relist,setting:channel_refresh_hours=12,sleep70000 "f_channels=empty"
run_long "PVR faults: the second look at an empty group list comes by itself" BIN=pvr_harness T=150 EXPECT_STATS="GET /api/channels/groups/>=2" -- fault_probe 0 lists,sleep70000 "f_groups=empty"
# Empty from the start: Kodi's database may hold a lineup the new instance knows nothing of, so Kodi is given an error
# (it keeps what it has) until the answer has stood for a minute. The second look comes from the background thread.
run_long "PVR faults: an empty first channel list is refused, then believed a minute later" BIN=pvr_harness T=150 CTL=f_channels=empty FP_NO_EPG_WAIT=1 FP_EXPECT_REFUSED=1100 FP_EXPECT_CHANNELS=0 EXPECT_STATS="GET /api/channels/channels/>=1" FP_EXPECT_MAX="GET /api/channels/channels/=1;GET /api/channels/groups/=0" -- fault_probe 0 sleep62000,relist
run_long "PVR faults: channels that come back within a minute of an empty first list load by themselves" BIN=pvr_harness T=150 CTL=f_channels=empty FP_NO_EPG_WAIT=1 FP_EXPECT_REFUSED=1100 FP_EXPECT_CHANNELS=6 FP_EXPECT_EPG=1 -- fault_probe 0 set:f_channels=off,sleep64000,relist
run_long "PVR faults: an empty first group list is refused, then believed and Kodi told" BIN=pvr_harness T=150 CTL=f_groups=empty FP_EXPECT_REFUSED=0100 FP_EXPECT_SLEEP_TRIGGERS=2 EXPECT_STATS="GET /api/channels/groups/>=1" -- fault_probe 0 sleep62000,relist
# The guide loaded beside the empty list has nothing in it; it must not count as fresh once the channels are back. The
# triggers: 2 at the start, 2 for the believed list, 2 for its guide, 2 for the channels, and 2 for the timers and
# recordings, which had no guide to link to.
run_long "PVR faults: channels that come back after a believed empty list get their guide" BIN=pvr_harness T=150 CTL="f_channels=empty&f_epg=emptytv" FP_NO_EPG_WAIT=1 FP_EXPECT_REFUSED=1100 FP_EXPECT_CHANNELS=6 FP_EXPECT_EPG=1 FP_EXPECT_LIST_TRIGGERS=10 -- fault_probe 0 sleep64000,set:f_channels=off,set:f_epg=off,setting:channel_refresh_hours=0,relist,setting:channel_refresh_hours=12,sleep5000,relist
run_long "PVR faults: an empty group list beside channels that just came back gets its second look" BIN=pvr_harness T=190 CTL="f_channels=empty&f_epg=emptytv" FP_NO_EPG_WAIT=1 FP_EXPECT_REFUSED=1100 FP_EXPECT_CHANNELS=6 FP_EXPECT_GROUPS=2 -- fault_probe 0 sleep64000,set:f_groups=empty,set:f_channels=off,set:f_epg=off,setting:channel_refresh_hours=0,relist,setting:channel_refresh_hours=12,set:f_groups=off,sleep64000,relist
run_long "PVR faults: an empty channel list does not use up a padding edit's retries" BIN=pvr_harness T=150 EXPECT_STATS="PATCH /api/core/settings/1/>=2" FP_EXPECT_NOTIFY=0 FP_EXPECT_MAX="PATCH /api/core/settings/1/=2" -- fault_probe 0 pad,lists,sleep75000 "f_settings_patch=s502html&f_channels=empty"
run_long "PVR faults: a pending guide refetch does not use up a padding edit's retries" BIN=pvr_harness T=150 RT=1 EXPECT_STATS="PATCH /api/core/settings/1/>=2" FP_EXPECT_NOTIFY=0 FP_EXPECT_MAX="PATCH /api/core/settings/1/=2" -- fault_probe 0 sleep3000,guide,pad,lists,sleep75000 "f_settings_patch=s502html&f_epg=s502html"
run "PVR faults: a failing recordings list is not asked for on every call" BIN=pvr_harness T=90 FP_EXPECT_KEEP=1 FP_EXPECT_MAX="GET /api/channels/recordings/=3" -- fault_probe 0 lists "f_recs=s502html"
run "PVR faults: failing rule lists are not asked for on every call" BIN=pvr_harness T=90 FP_PRE=add FP_EXPECT_KEEP=1 FP_EXPECT_MAX="GET /api/channels/series-rules/=3;GET /api/channels/recurring-rules/=3" -- fault_probe 0 lists "f_series=s502html&f_recurring=s502html"
run "PVR faults: a server that never answers is waited for once" BIN=pvr_harness T=90 TMO=12 FP_EXPECT_MAX="GET /api/channels/recordings/=1;GET /api/channels/series-rules/=0;GET /api/channels/recurring-rules/=0" -- fault_probe 0 lists "f_recs=hang&f_series=hang&f_recurring=hang"
run "PVR faults: an unanswered rules request holds back the rest" BIN=pvr_harness T=90 TMO=12 FP_EXPECT_MAX="GET /api/channels/series-rules/=1;GET /api/channels/recurring-rules/=0" -- fault_probe 0 lists "f_series=hang&f_recurring=hang"
run "PVR faults: failing lists get one early retry, not a loop" BIN=pvr_harness T=90 FP_EXPECT_SLEEP_TRIGGERS=2 -- fault_probe 0 lists,sleep9000,relist,sleep13000 "f_recs=s502html"
run "PVR timers: recurring rules whose first fetch failed come back by themselves" BIN=pvr_harness T=90 CTL="seed_offset_check=1&f_recurring=s502html" FP_CLEAR="f_recurring=off" FP_EXPECT_TIMERS=2,3 FP_EXPECT_SLEEP_TRIGGERS=2 -- fault_probe 0 sleep5000,lift,sleep7000,relist
run "PVR timers: a skipped series evaluation is asked for again" BIN=pvr_harness T=90 EXPECT_STATS="POST /api/channels/series-rules/evaluate/>=2" FP_EXPECT_MAX="POST /api/channels/series-rules/evaluate/=2" -- fault_probe 0 add,sleep34000 "eval_busy=1"
run "PVR timers: a programme search never answered" BIN=pvr_harness T=90 TMO=30 FP_EXPECT_MAX_MS=9000 -- fault_probe 0 add "f_search=hang"
run "PVR timers: a guide-data lookup never answered" BIN=pvr_harness T=90 TMO=30 FP_EXPECT_MAX_MS=9000 -- fault_probe 0 add "f_epgdata=hang"
run "PVR timers: a series evaluation never answered" BIN=pvr_harness T=90 TMO=30 FP_EXPECT_MAX_MS=9000 -- fault_probe 0 add "f_series_eval=hang"
run "PVR: the Host setting holds a whole address" BIN=pvr_harness T=60 HOST_SETTING=" http://127.0.0.1:%PORT%/ " -- connection_state 4000 connected
run "PVR: no username set" BIN=pvr_harness T=60 -- no_username 3000
run "PVR realtime: a socket closed after each upgrade is not retried in a loop" BIN=pvr_harness T=90 RT=1 CTL="ws_mode=close" FP_EXPECT_KEEP=1 FP_EXPECT_MAX="GET /ws/=6" -- fault_probe 0 sleep30000,relist
start_all; wait; show_finished
# A scenario whose shell died before its mv (killed, or a full temp directory) leaves no file. Counting FAIL lines in the
# files that exist passed such a run, and show_finished stops at the gap, so every result after it went unprinted.
failed=0
for ((idx = shown + 1; idx <= n; idx++)); do
  if [ -f "$RES/$idx" ]; then
    cat "$RES/$idx"
  else
    eval "set -- ${entries[idx]}"
    echo "FAIL  $1"; echo "        (left no result: its shell died before writing one)"
  fi
done
for ((idx = 1; idx <= n; idx++)); do
  if [ ! -f "$RES/$idx" ] || grep -q '^FAIL  ' "$RES/$idx"; then failed=$((failed + 1)); fi
done
if [ "$failed" -ne 0 ]; then
  echo "$failed of $n glue scenario(s) failed"
  exit 1
fi
echo "all glue scenarios passed"
