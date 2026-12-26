# Glue harness: the real client and PVR code, outside Kodi

`DispatcharrClient.cpp` and `PVRDispatcharr.cpp` are where this project's real bugs have lived, and the Catch2
suite cannot reach them: they need Kodi's SDK and a Dispatcharr to talk to. This harness compiles the **real
`src/*.cpp`** against Kodi's real dev-kit headers, replaces only the Kodi runtime with small stubs, and drives
the result against a **fake Dispatcharr** (one Python process that plays the API, the `timeshift_buffer`
plugin's `run/` endpoint and file server, completed recordings with `Range`, and a growing in-progress HLS
recording). Every byte the fake serves encodes its own position, so the drivers verify each byte they read,
across seeks, from several threads, under AddressSanitizer + UndefinedBehaviorSanitizer (or ThreadSanitizer).

The scenarios in `ci.sh` (every stream path and the PVR surface, about two minutes under ASan + UBSan, sixteen at a
time, the slowest (`run_long` in `ci.sh`) first; `JOBS=N` sets how many, `JOBS=1` runs them one by one) run in CI as
the `glue-harness` job, which fetches only the dev-kit headers of the pinned Kodi commit. The rest stays by hand: the
TSan variant, `ip_chaos`, the plugin integration run and the longer fault matrices. The harness is not part of the
Catch2 build. It is also for running after touching the stream paths, the auth code or the shared curl handles, and
by hardening sweeps. It found the shared-connection-cache libcurl crash (`docs/CLOSED_ITEMS.md`, "Concurrent requests
could crash libcurl...") and the blackhole, probe-storm and retry-storm findings of the fourteenth sweep.

## Build and run

```bash
cmake -S tests -B build-tests          # once: fetches nlohmann-json and pugixml into build-tests/_deps
tests/glue/build.sh asan               # or tsan, or plain; output in build-glue/<variant>/
tests/glue/run.sh live 1500            # the live-timeshift stream path, 1.5 s of playback
BIN=pvr_harness tests/glue/run.sh functional
tests/glue/run_tsan.sh ip 5000         # after build.sh tsan; retries while TSan's runtime refuses the layout
```

`KODI_INCLUDE` points at `kodi-dev-kit/include` of a Kodi source checkout (default
`~/kodi-build/kodi-source/xbmc/addons/kodi-dev-kit/include`, the tree `docs/BUILDING.md` sets up). The checkout must
match the branch's Kodi (`KODI_BRANCH` in `.github/workflows/build.yml`): on `Omega`, Kodi 21; `build.sh` stops with a
message naming the headers' PVR API when they are not Kodi 21's (8.x).
`run.sh` takes `BIN` (`stream_harness` or `pvr_harness`), `VARIANT`, `T` (seconds before it is killed), `TMO` (the
client's request timeout, seconds) and `CTL="knob=value&knob=value"` (faults set on the fake before the run).
A run prints `RESULT fails=N` and `rc=0` when it passed. It fails without running the scenario when the fake never
answers or refuses a `CTL` knob: the fake answers 400 for a name it never reads (the drivers' own `ctl()` calls fail
the same way), so a misspelt knob is not a fault-free pass. `EXPECT_STATS="<stats key>>=<n>|..."` fails a run whose
fake counters stay below those values: the variants that differ from their base scenario only by a knob
(`manifest_route=1`, `plugin_v034_errors=1`) use it to prove the knob was used. `run.sh` also makes the PVR driver's
userdata folder (`GLUE_USERDATA`) and removes it afterwards. The fake is started with port 0 and a file name: it takes a
port from the OS and writes it there. Never pick a port and pass it in, or two scenarios can end up on one fake.

Both drivers start from `driver_common.h` (the fake's port, `FAIL`/`INFO`, the GET to the fake's `/__ctl` and
`/__last*`). What a stub gives its driver is declared in the stub's header (`kodi_stub.h`, `pvr_stub.h`), which the
stub includes too, so a declaration that drifts from its definition fails to compile.

## Scenarios

`stream_harness` (`stream_driver.cpp`'s `main()`):

| Scenario | What it does |
|---|---|
| `live [ms]`, `live_chaos`, `live_reopen`, `live_tail_close`, `live_tail_bound`, `live_tail_ended`, `live_tail_giveup` | live timeshift: play, seek, a `GetStreamTimes` poller, a chaos seeker, five reopens, Close racing a Read at the tail; `live_tail_bound` freezes the buffer for 20 s (no 0, every read under 1.8 s, a clean resume), `live_tail_ended` marks the ffmpeg ended mid-wait (the wait must stop within four seconds), `live_tail_giveup` (by hand, about 70 s) the first 0 between 60 and 90 s; `live_stop_token` checks Close sends the buffer's start token with `stop_buffer`, that the segment reads carry the same `viewer_id` it does, and that `start_buffer` carries the Kodi version; `live_paused_replaced` checks the heartbeat sends it too, and that a resume after the polls of a pause were answered `fatal` ends the stream at once (a 0, one notice, no overdue heartbeat); `live_fatal_ends tail|behind` turns the buffer fatal with the reader at the live edge (`live_fatal=1`: ffmpeg died, the state is still there), or with it behind the edge and the buffer gone (`live_gone=1`: reaped or replaced, so the whole file server, the manifest route included, answers 403 and only the `get_live_manifest` action says fatal, as `live_paused_replaced` uses too) (the stream must end with a 0 within 5 s, every later read must answer 0 at once, and the viewer is told once); `live_segment_recycled` shrinks the fake's window under an idle reader so its next segment answers 404 (no read may answer 0, the stream must move on), then answers 404 for every listed segment (no 0 for 20 s, the stream ends with one notice, at most 40 segment requests); `live_read_gap` holds a read's heartbeat (`heartbeat_delay_ms`) while a `GetStreamTimes` poller's refresh prunes the segment being read, so the read lands in a gap (it must be hit, no read may answer 0, and the stream must move on) |
| `live_fault <ms> "<at_ms>:<knob>=<v>[\|<knob>=<v>]"` | the same with a fault injected mid-playback (outage, hung API, dropped Range, bad size, ended, fatal) |
| `rec "<at_ms>:<knob>=<v>"` | a completed recording: random seeks, outages, a file that shrinks, a 404 |
| `ip [ms] "<at_ms>:<knob>=<v>"`, `ip_chaos` | an in-progress recording: cold open (`IP_AGE` segments of backlog), natural finish, user stop, deleted mid-play, an unsizeable segment, 403 segments, key rotation, foreign host |
| `live_seek_probe` | Kodi's seek probe at a frozen live tail: a read right after `SEEK_END` that finds nothing must answer -1 at once (a 0 leaves Kodi at end of file), the next read at the same position is the ordinary tail wait, and the stream resumes when the buffer grows |
| `live_outage_handback` | every segment answers 503 for 12 s: no read may block for more than about 2.6 s (a Stop waits for the read in progress), none may answer 0, the reads are handed back as -1, and the stream resumes when the segments answer again |
| `live_lost_notice` | the notice a lost live stream ends with: the whole server out of reach (`all_down`) must say so without naming the port, also with the access token lapsing as the outage starts; a file server on a port nothing listens on, with the API answering, must name the port |
| `auth_refresh_rotated` | a server that rotates refresh tokens and blacklists the old one (`rotate_refresh`): four lapsed tokens must cost four refreshes, no 401 and no password login |
| `auth_flow_wait` | a short-bounded call that needs a token while a background `GetRecordings()` holds the auth flow lock across its refresh: with the API hung (`api_hang`), Close (`close`) and `CreateCatchupSession()` (`catchup`) must give up within the 5 s bound, not wait out the 30 s refresh; with a 2.5 s refresh (`api_delay_ms`, `handoff`) the Close must wait for it and send its stop with that token, with no refresh of its own; after a short refresh of its own got no response (`status`), or with the hung refresh the first since the open's login (`status_fresh`), the give-up must report 0, not -1, so the live give-up says the server is out of reach |
| `auth_reauth_failed` | a groups request answered 500 (`groups_status`) must not be retried on the old `/api/channels/channel-groups/` guess; a lookup answered 401 (`refuse_token`, the token refused on every path) whose re-authentication fails (`refresh_status`, `login_status`) must report -1, not the 401 |
| `auth_refresh_500` | every path refuses the current access token (`refuse_token=A`), the refresh answers 500 (`refresh_status=500`), as Dispatcharr 0.34.1 does for a deleted user: the request must log in once (`login_access=A2`) and succeed, and the next request must carry the new token. `lapsed` drops the token's expiry hint first, so the pre-flight check refreshes before any 401; `outage` makes the refresh 500 and the probe 503 (`me_status`): no login; `works` makes the refresh 500 with the token still taken: the call goes ahead with no login; `expired` refuses the token and makes the login 500 too: three cycles 31 s apart must make one login |
| `live_blackhole_close`, `live_blackhole_read` | a hung API with the token hint lapsed: Close and a tail-wait read must stay bounded (run with `TMO=30`) |
| `ip_tail_bound` | an in-progress recording whose tail stops growing: one read waits out the whole budget and returns `0`, with no `-1` before it (Kodi ends a recording's playback after a `-1` once its queue drains), and the stream resumes when segments arrive |
| `ip_blackhole_close` | Stop while a reader waits at the tail of an in-progress recording and the API hangs: the longest blocked `Read()` is how long Stop waits |
| `rec_open_missing` | a completed recording whose file answers 404 (`rec_status=404`): `OpenRecordingStream()` must fail |
| `rec_range_dropped` | a proxy starts dropping `Range` and sends the whole file slowly: the read must end the stream at once |
| `rec_refused_key` | the recording's key is refused and the account still reports it (`require_key=K2&api_keys_answer=K1`), with the fake keeping Dispatcharr's failed-key limit (`api_key_limit=1`): 3 s of back-to-back reads must put at most two refusals on record, trip no 429 and look the account's key up at most three times (the fake answers a keyless request 403, as Dispatcharr does); then the account reports the new key (`api_keys_answer=K2`) and the recording must open again within 8 s |
| `ip_paused_new_key` | an in-progress recording paused while the account's key is regenerated, the keep-alive HEAD being the first request refused (the scenario checks that): a resume right after must deliver within 1.5 s, with no notification; with `lookup_fails` the first key lookup is answered 503 and the limit is 2.5 s. The first read that fails is a lost stream, as in Kodi |
| `rec_new_key_lookup_fails` | the same key change under a finished recording being played, the first key lookup answered 503: the read must wait for the next one and return data within 2.5 s |
| `rec_dead_account <recording id> [close]` | the key and the login both refused, so no key lookup can answer: a read may wait up to 4.5 s once, later ones fail at once, and the stream ends with its message; with `close` (in-progress only: Kodi never overlaps a finished recording's Read and Close, and that stream has no lock for it), a Close during the waiting read is not held up longer than that |
| `rec_key_throttled` | the next four key-carrying requests answer 429 (`key_throttle_left=4`): the read must ride them out and return data |
| `live_silent_open`, `ip_silent_open` | a server that answers the start request and then never answers the first manifest (live), or answers a missing playlist slowly (in-progress, by hand, about a minute): the open must end once its wall-clock budget has passed, not after every try has taken the full timeout (run with `TMO=5`) |
| `live_fileserver_unreachable` | the buffer starts but the plugin's file server port is not reachable: the open must fail at once with an error naming the port (and queue a notification), and open fine once the port is reachable again |
| `live_start_retryable` | the plugin answers `start_buffer` with `retryable` (another start of the channel holds its lock, or its buffer is still stopping) for 2 s (`start_retryable_ms`): the open must retry until it is let in, and send no `stop_buffer` for the refused starts |
| `live_paused_queue_stall` | a 22 s pause while every API answer is held for 18 s (`api_delay_ms`), as a busy Dispatcharr 0.34 task pool holds plugin actions, and the fake ends a buffer after 14 s with no file-server request or action handled (`idle_reap_ms`, the plugin's reaper): the addon's keep-alive must reach the file server naming the viewer, nothing may be reaped, and the resume must play (the keep-alive's viewer is recorded apart from the segment reads', `/__lastkeepaliveviewer`) |
| `live_edge_queue_stall` | the same held API answers for 25 s under a reader at the live edge: the tail wait must take the file server's answer as a stall, so no read may answer 0, nothing may be reaped, and data must flow again afterwards |
| `live_late_start` | a channel whose plugin answers "live playlist not found" (no `fatal`) for 25 s after the buffer starts: the open must wait it out, not give up at 15 s, with at most 55 polls on the action or 140 on the route. CI runs it, `live_start_retryable`, `live_fatal_ends tail` and `live_paused_replaced` a second time with `CTL="plugin_v034_errors=1"`, which makes the fake send the plugin's error results as Dispatcharr 0.34 does (HTTP 500, `"success": false`, the result alongside) |
| `live_manifest_route` | a `timeshift_buffer` 0.8.19 that names its file server's manifest route (`manifest_route=1`, in `start_buffer`'s answer and the manifest's): the open must not poll the action; 12 s playing at the live edge and 12 s paused must poll only the route (no `get_live_manifest`, no heartbeat action, no keep-alive HEAD) with the route naming the viewer; with the route answering 503 (`route_status=503`) the action must answer, the route be tried at most once in 5 s and reads go on; once it answers again the polls go back to it. The open must send no HEAD to the file server (the route has just answered), and a buffer that stops growing for 4 s (`live_freeze`: the route answers the same bytes) must keep being polled, with all but the first of those answers left unparsed (`UnchangedLiveManifestPolls()`), and play on once it grows. With no ETag from the route, no poll may send `If-None-Match`. CI also runs `live` and `live_chaos` with `CTL="manifest_route=1&seg_ms=2000"` (most polls bring the same answer back), `live_chaos` again with `route_etag=1` added (the same answers as 304s), `live_fatal_ends tail` with `CTL="manifest_route=1"` and again with `route_etag=1`, `live_fatal_ends behind`, `live_paused_replaced`, `live_paused_queue_stall`, `live_late_start` and `live_fileserver_unreachable` with `CTL="manifest_route=1"`, and `live_fatal_ends behind` and `live_paused_replaced` with `CTL="manifest_route=1&plugin_v034_errors=1"` (the route's 403, then the action's fatal answer as a 0.34 HTTP 500) |
| `live_manifest_route_etag` | a `timeshift_buffer` 0.8.21, whose route tags its answer with an ETag and answers a poll naming the current one with a 304 and no body (`route_etag=1`): once an answer is applied every route poll must carry its tag in `If-None-Match`, every poll during a 4 s stall (`live_freeze`) must come back 304 with no body and be counted unchanged (`UnchangedLiveManifestPolls()`), and play must carry on once the buffer grows |
| `live_route_cold_start` | the same plugin with a first segment 6 s late (`manifest_not_ready_ms=6000`): the cold start's "not ready" polls must all go to the route (at least 25, no `get_live_manifest`), the open must wait for the segment and succeed, and a read must return data |
| `live_route_lost_cold_start` | a first segment 8 s late with the route answering 503 from 2 s on: the action must answer the rest of the wait, asked every half second (4 to 15 calls), and the open must succeed |
| `live_refresh_throttle` | polls the stream's length and times every 20 ms, as Kodi's `GetStreamTimes()` does, for 3 s healthy and 3 s with the manifest answering 429 (`manifest_status=429`): each phase may cost at most seven `get_live_manifest` calls (280 under 429 before a failed refresh armed the throttle) |
| `live_times_close [reopen]` | the stream times (`GetLiveTimeshiftStreamTimes()`) while a Close lands mid-poll: the fake holds only the `get_live_manifest` action (`manifest_delay_ms`), so the Close's own `stop_buffer` is not held behind it, and the held poll must answer "not open", not the open stream's anchor with an empty range; `reopen` also starts a new open right after the Close, still in its cold start (open, no anchor) when the poll returns, which must answer "not open" too, and the reopened stream must then report times; an open stream's times must have a start, and begin at or before end (the `live` poller checks the same shape throughout) |
| `live_slow_open` | an API answering every request in 6 s: Open must still succeed (its cold-start wait uses the configured timeout) |
| `ip_cascade` | a 400-segment backlog with one transient probe failure: the whole backlog must merge within 3 s (it takes about one; without the unmerged-segments case of `ChooseInProgressRefreshInterval()` it took about 10) |
| `ip_far_poll` | an in-progress recording with ten minutes of 2 s segments, read from the start and polled as Kodi polls `GetStreamTimes()`: at most 8 manifest requests in 12 s (`ChooseInProgressRefreshInterval()`; about 46 without it) while the length still grows; at least 16 in 6 s after a seek to near the tail; then, far behind again, the recording is deleted and the next read must end the stream as gone (0, no notification), not with "can't be read" |
| `ip_cold_probe_stall hang\|heads\|slow` | a cold open of a 400-segment backlog (run with `TMO=5`) where, once the lookup and the playlist have answered, the server goes silent (`hang`: segment HEADs, then the whole API from the first HEAD on), only the segment HEADs never answer (`heads`, by hand) or each HEAD takes 4 s (`slow`, `ip_head_delay_ms`): the open must end within its budget plus one timeout (at `TMO=5` the retry allowance dominates; at the default a try can overrun by its lookup, playlist and first batch), failing for `hang` with at most 100 HEADs sent, opening for `slow` with what it sized, after which `slow` keeps the HEADs slow and polls the length: the rest must merge within 120 s, no call taking more than one short bound plus one batch. On the code before, each open took 25 batches of the timeout (100 to 125 s against a 50 s budget, all 400 HEADs); with the open bounded but steady-state refreshes not, the first length call took 48 s |
| `dtor_inflight` | destroying the client with a request in flight (run.sh turns leak detection off for it: the leak is the documented limit below) |

`IP_EXPECT_RESUME=1` makes `ip` fail when playback has not resumed after its faults clear (the other drivers only check bytes and miss an early end). `ip_chaos` verifies bytes from a position it reads back while its own seeker thread moves it, so it reports
false mismatches (identical on builds before and after any change); run it with `IP_NOVERIFY=1` as a crash and
hang stress. The fake's fault knobs (`api_down`, `api_hang`, `api_delay_ms`, about seventy in all) are set through
`/__ctl` and its counters read through `/__stats`. Only a few are described at the top of `fake_dispatcharr.py`;
each is read as `CTL["<knob>"]` or `ctl_int("<knob>")` where it takes effect, so grep the fake for the name, and
`ci.sh` and the drivers' `ctl(...)` calls show the ones a scenario uses. Some exist only for faults injected by hand.

`pvr_harness` (`pvr_driver.cpp`, `pvr_stub.cpp`) builds a real `CInstancePVRClient` from a hand-made instance
struct and drives it as Kodi's PVR manager does (everything in the driver that depends on the shape of Kodi's PVR C ABI -- struct string fields, backend strings, properties, EDL and timer-type out-parameters, the recorded-stream calls -- lives in `kodi_abi.h`, so a branch built against another Kodi release swaps that one header): `ctor_dtor`, `dtor_busy`, `functional` (the radio lists, EPG on six channels
including a 5.1, each guide tag's icon and credits exactly as the fake gave them, all four timer types; an EPG-based timer's recording must carry the programme the fake's search returned, and still be created when the search answers 404; series rules created under each `series_rule_title_mode` must reach the server with the matching `title_mode`, or none for Exact and for a value outside the list; four seeded rules sharing a title (two `tvg_id`s, and one `tvg_id` pinned to two sources) must each delete without taking its sibling, against a fake that keys rules by (`tvg_id`, `title`, `epg_source_id`) as Dispatcharr's delete and upsert do; a manual timer's typed name must be stored on the server, and one carrying the channel's name must not), `surface <ms>` (four threads on lists and EPG, timer add/update/delete
cycles, stream cycles with a `GetStreamTimes` thread, settings changes including the dialog-open dropped-write
case, `OnSystemWake`), and `connection_state <ms> <states>`: what the addon tells Kodi through `ConnectionStateChange`, in order, as a
comma-separated list of `connected`, `denied`, `unreachable`, `mismatch` (empty for none), against a fault set with `CTL` before the constructor
runs (`login_status=401` a rejected login, `429` a throttled one, `502` a proxy error, `404` or `405` no such route, `200` an answer with no token; `api_down=1` a server down at start; `me_no_level=1` account details with no `user_level`, which must still end `connected`). In CI for
healthy, 401, 429, down at start, 502, 404, 405 or a 200 without a token (`mismatch`), and account details without a level. With `CONN_RECOVER=1` it clears the fault after the first report and waits for the rest
(`CTL="api_down=1" CONN_RECOVER=1 ... connection_state 170000 unreachable,connected`, about a minute: the login cooldown plus the
background thread's one-minute retry). `HOST_SETTING="<text>"` puts that text in the Host setting for any scenario,
`%PORT%` standing for the fake's port (the Port setting is then the unused 9191); in CI with a pasted
`http://127.0.0.1:%PORT%/`. `no_username <ms>` starts with no username: no login may be sent, no connection state is reported, and
exactly one notification says what to enter. In CI.
`fault_probe <ms> <ops> [<fault>]` is the PVR data surface under answer faults: it takes the lists Kodi would have (channels, groups, members, guide, timers, recordings), sets a fault on the fake, runs the ops (`lists` after a wake, `add`, `update`, `delete`, `catchup`, `rec`, `pad`, `clear`, `sleep<ms>`, `relist`, `set:<knob>=<v>`, `setting:<id>=<v>`, `m3u`, `guide`) and prints what each call answered, how long it took, the notifications, the connection states and the fake's request counts. The faults are the fake's `f_<alias>=<mode>[,<mode>]` knobs, one alias per endpoint and method (`FAULT_ROUTES` in `fake_dispatcharr.py`: `channels`, `groups`, `epg`, `recs`, `rec_create`, `series`, `recurring`, `settings`, `settings_patch`, `me`, `catchup` ...), with modes for an HTML error or login page, a cut-off or dropped body, a held or never-answered request, and wrong shapes (`empty`, `null`, `object`, `paged_next`, `nullitems`, `strids`, `noids`, `dupids`, `strnums`, `big<N>` ...; the comment above `FAULT_ROUTES` lists them); `f_<alias>_n=N` limits a fault to N requests, `proxy_page=<code>` answers every path with a proxy's page, and `eval_busy=N` has the next N series evaluations skipped as Dispatcharr does while another runs, and `ws_mode` faults the realtime socket (run with `RT=1`). It judges only through `FP_EXPECT_*` (`KEEP` nothing wiped or invented, `CHANNELS=<n>` how many channels the last lists hold, `IDS` no entry with id 0, `CATCHUP=ok|fail`, `MAX_MS`, `MAX="<stats key>=<n>"`, `CONN_LAST`, `NOTIFY`, `SLEEP_TRIGGERS` for the list refreshes asked of Kodi during the `sleep` ops), so the same scenario explores by hand and pins a result in CI (the entries under "The PVR data surface under answer faults" in `ci.sh`, which also give catch-up session creation its only harness coverage). The three `hang` runs of `add` need `TMO=30`, or
the configured timeout would be as short as the bound they check.
`escaped_exception` has the stub's recording transfer throw `std::bad_alloc` (`g_throwInRecordingTransfer`) inside `GetRecordings()`: the call must answer `PVR_ERROR_FAILED`, log the override's name and work on the next call. `escaped_exception_ctor` has the read of `recurring_rule_timezone` throw (`g_throwOnSetting`) while the constructor runs, after the startup login: the exception must reach the caller, as it reaches `CreateInstance()`, with no `std::terminate` from a thread the constructor had started. Both are in CI.
`connection_resend` has the stub drop every `ConnectionStateChange()` (`g_connDrop`, as Kodi does while the client's calls are blocked by a PVR manager restart or a sleep) until the startup report has been attempted, then calls `OnSystemWake()`: Kodi must get `connected`, which the addon sends again on a wake. In CI.
`connection_loss` is a server that goes away mid-session with the token still valid (so only `LinkHealth`'s run of failed requests can notice): connected, then `lost` about eleven seconds after the fake starts dropping connections, nothing more while it stays down, `connected` again when a request succeeds. `connection_blip` is five seconds of failures, which must report nothing. Both use `AddTimer` once a second as their traffic and are in CI.
`stream_times` (`Omega` only; `streams2` checks it on `Piers`) opens a live buffer and then an in-progress recording: the live start time must be real, the recording's 0. In CI.

`finished_hls_gone` is a recording the server ended long ago whose `_hls_dir` key was never cleared (`CTL` `ip_state=interrupted`, `ip_hls_key=1`), so the addon opens it on the HLS path: with the playlist redirecting to the file (`ip_dir_gone=1`, `ip_file=1`) the open must fall back to the finished file (its bytes, not real-time); with no playlist and no file (`ip_nodir=1`) it must fail without a notification. In CI.
`play_state` is a recording's watched mark and resume point, which the addon keeps: set with the server down, they must outlive a restart and a rename (`rec908_title`), not pass to another recording under the same id (`rec908_start`), go with a delete, an unreadable file must be set aside, one that cannot be opened (`g_refuseOpenOf`) must be read later and not written over, and one left as `.tmp` must be used; the recording must also carry its channel's name. In CI.
`edl_slow` (run with `TMO=30`) is a recording's EDL asked for while the `recording_edl` action is held 40 s (`edl_delay_ms`, Dispatcharr 0.34's busy task pool): the request must give up with no entries at the short bound (5 s), not the configured timeout, and an answer after 1.5 s must still give its break. In CI.
`epg_redirect` is the guide download behind a redirect, run with `CTL="epg_redirect=loop"` (to itself, forever: exactly six requests for the first fetch, 31 before the limit) and `CTL="epg_redirect=ftp"` (to an `ftp://` URL on a listener the fake counts connections to: none, and the redirect the only answer). Each mode must find its redirect served on the fake's counters (`epg redirect loop`, `epg redirect ftp`), so a run without the knob fails. Both are in CI.
`owner_stamps` starts the client with the fake's own key but `api_key_host` naming the server as `localhost` while the addon is set to `127.0.0.1`: the constructor must look the key up once, rewrite `api_key_host`, and a second start must not look it up again. With `late` (`CTL="api_down=1"`, about 30 s) the server is unreachable while the constructor runs and the first recording open confirms the key instead. Both fail on the code before the fix (the stamp kept, a lookup at every start) and both are in CI. `late newkey` (`CTL="api_down=1&require_key=K2"`) starts with another account's key, so the recording open fetches a new one: `api_key_host` must never be written while the old key is still stored (in CI).
`padding_ctor <ms> <mode>` (run with `TMO=5`) changes the DVR padding (pre 1 to 7) in Kodi's store while the instance is being constructed, so no instance gets a delivery, then emulates `CreateInstance()`'s `OnRegistered()` call and Kodi's re-delivery. `reachable` (a slow server; one PATCH, 7 on the server and in Kodi; `SAVE_AT_MS` moves the save, default 1500) and `hang` (no answer until the constructor is done; 7 on the server at the first background retry, a minute later) both fail on the code before the fix. `moved` saves a port change to a second fake in the same save, then restarts the instance: the first server must keep its 1 with no PATCH, and the second must get the 7. `early` delivers a newer save (8) right after registration, before `OnRegistered()`: one PATCH, 8 on the server. `unsaved` changes the value with no save (a settings dialog still open, then cancelled): no PATCH. `nosave` (Kodi holds a stale 9) and `unset` (no padding stored) are the controls: the server's 1 must win with no PATCH. `host_and_padding 0` starts a second fake and moves the addon to it (a port change) with a padding edit in the same delivery batch, then restarts the instance: the server left must keep its 1 and the new one must get the 7 (the handoff in `PaddingHandoff.h`). `host_and_padding 0 late` starts with the first server down and waits 75 s, past a background cycle, before the restart: that cycle must not sync the first server's padding over the user's. All nine are in CI.
`startup_fetches` counts the constructor's syncs: one GET each of `/api/core/settings/` and `/api/accounts/users/me/`,
the rest answered from the reusable answer (`ReusableAnswer.h`), also after the background thread's first cycle; a
padding edit's push then reads the settings once afresh for its merge. `refresh_fetches` is the recording refresh
worker's first pass with the one-time rule adoption already done: it reads the recurring rules but not the recordings;
with `due` (a seeded rule five days from its end) it reads the recordings once and renews the rule with one PATCH.
`refresh_events` (realtime updates on) pushes two M3U-refresh events over the fake's socket (`ws_push`): one that
changed no channel must cost no channel fetch, one that created channels must fetch the channel list again within
moments. `guide_triggers` loads the guide eight times (`guide_now` holds the fake's guide still, `guide_edit` changes one
channel's): Kodi must be told of every channel in lineup order at first and after a wake, of the edited one after the
edit, of those it has not come for since they were told (or whose answer failed), and otherwise of none. `guide_before_manager`
makes Kodi's first `GetChannels()` come after the guide round: nothing may be asked for again until
its first `GetChannelsAmount()` shows that it has loaded, and then the channels its first pass does not take, once, after
10 s of quiet. `offset_cross_check` seeds a server in a fixed UTC+9 table zone whose occurrence of a 19:30 rule implies
UTC+8 (`seed_offset_check=1`): the zone setting must be selected from the server's zone, and the rule's displayed start
must follow the server's offset (`ServerOffsetCrossCheck.h`). `zone_unlisted 0 unset|dropped|moved|pick` gives the server a zone
the table lacks (`server_zone=<name>`): a first start and one after the server's zone moved must end on "manual" and show
one notice for two saved recurring timers and none for disabling a rule, also when Kodi dropped the first sync's write (`dropped`); a zone the user picked for that same server zone must survive with none. `tls_urls` runs the addon against the fake over
HTTPS (`tls_port=<port>`, a certificate made with the `openssl` command) with verification off: every logo, live,
catch-up, guide icon and poster URL on that server must carry Kodi's `verifypeer=false`, and one on another host must
not. `settings_redelivery` checks that a save no instance got
during construction is asked for again (`RequestSettingsRedelivery()`, `SettingsDuringConstruction.h`) only at Kodi's
first amounts call, not during the PVR manager's load of groups, channels, timers and recordings, and that destroying an
instance whose re-delivery still waits returns at once and writes nothing. `deep_answers` (`CTL="deep_answers=200000"`)
answers core settings and users/me with a value 200,000 levels deep inside real rows: the constructor must sync the
admin flag, the zone and the padding from them without copying the answer (AddressSanitizer reports a stack overflow on
the code before the fix), and a padding edit must make no PATCH;
with `refused` the edit's settings read is answered 401 first, and its retry's answer must not be written back either.
All six are in CI.
`dvr_access` is a view-only account (`CTL="user_level=1"`): after the connection report, the capabilities Kodi re-reads must hide timers, recording delete and rename and keep the recordings list. With `late` (`CTL="user_level=1&api_down=1"`, about a minute) the fake is unreachable until after Kodi's first read, so the level is learned on the background thread's retry; the addon must not tell the user to restart Kodi. Both are in CI.
`streamer_account` is a Streamer account (`CTL="user_level=0&streamer=1"`, the fake refusing it the channel and group
lists, core settings and the DVR lists, as 0.34.1 does): Kodi must be told access is denied, with one notice naming the
role and no API key looked up at startup; with `streamer_settings=1` (core settings answering 200, an authenticated
success) through the next background cycle no "connected" may be reported and the notice must not repeat; after
`streamer=0&user_level=10` the next channel retry must load channels and tell Kodi connected (about two minutes; in CI).
`timer_id_range` seeds, before the constructor, a one-off recording 0x20000005 and a recurring rule 0x20000006 (with an ordinary-id occurrence) beside an ordinary rule 5 and recording: `GetTimersAmount()` must equal what `GetTimers()` lists, neither huge id may be listed (a one-off timer with ClientIndex 0x20000005, rule 5's own index, is the collision), the occurrence must have no parent, and the "out of the Timers list" warning must come once per kind.
`dtor_late_report` destroys the client while the channel/EPG thread is about to schedule a connection report: the fake fails `/api/accounts/users/me/` (`CTL="me_status=500"`) until the thread's first cycle is past its retry, then answers view-only; a wake makes the thread retry, and the stub's log gate (`g_logGate` in `pvr_stub.cpp`, which parks the first thread that logs a matching line) holds it between learning the level and scheduling the report until the destroy has drained the detached-thread list. Before the fix the report's thread was left joinable in that list (`std::terminate`); the scenario also requires the refused task's log line. In CI, under a second.

## Plugin integration (`plugin_integration/`)

`python3 tests/glue/plugin_integration/driver.py race|reload|crash|workerdeath|viewers|many` runs two simulated
Dispatcharr workers (separate processes importing the real `timeshift_buffer/plugin.py`) against a fake Redis
(`redis_server.py`, a small RESP server that runs the plugin's two Lua scripts), a **real ffmpeg** reading a
real-time lavfi source (so `ffmpeg` with libx264 must be installed), and the plugin's own file server: racing
`start_buffer`s, a plugin reload in one worker, a killed ffmpeg, a dead worker, `Range` reads checked against
the file. It exercises the same code the unit tests mock around. The fake Redis client (`core/utils.py`) shares one
connection under a lock, as redis-py shares a pool; with a connection per thread, every file-server request left a
socket behind, which looked like a plugin leak in a soak.

## Limits

* Run it on Linux with GNU `g++` and a Kodi checkout; ThreadSanitizer needs a no-PIE build and aborts with
  "unexpected memory mapping" on roughly half of all starts on kernels with high mmap randomisation, or now and
  then segfaults inside its own start-up with no output (`run_tsan.sh` retries both), `setarch -R` was not
  permitted where it was tried.
* GCC 13's TSan runtime does not intercept `pthread_mutex_clocklock()`, which libstdc++'s
  `std::timed_mutex::try_lock_for()` uses, so it sees the unlock of `DispatcharrClient`'s auth flow lock
  (`m_authFlowMutex`) but not the lock. A TSan run in which a short-bounded caller takes that lock (for example
  `auth_flow_wait handoff`) reports "unlock of an unlocked mutex" in `EnsureAuthenticated()`: a false positive.
  CI's `unit-tests-tsan` job does not build `DispatcharrClient.cpp`, so only a by-hand run here shows it.
* The fake is faithful to what this project has measured of Dispatcharr, not to Dispatcharr itself; a scenario
  passing here is not a substitute for the live checks in `docs/MANUAL_TESTING.md`.
* Destroying the client with a stream still open leaks three curl handles and the share (LSan); Kodi's
  `StopClient()` stops playback first, so it is not reachable.
