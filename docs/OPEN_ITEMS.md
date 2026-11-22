*(The project's running punch-list -- not part of the "confirmed live" API_NOTES.md family of docs. New items go under **Open**, in whichever category fits; when one is resolved, move it to [CLOSED_ITEMS.md](CLOSED_ITEMS.md) with a short note of how it was confirmed, rather than deleting it -- the closed entries are the record of what was tried and why. This file holds only what is still open, so it stays readable in one sitting; the history is there. A citation of this file for an item that is resolved (`docs/OPEN_ITEMS.md` in a code comment or an older doc) means that item's entry in `CLOSED_ITEMS.md`. The 1.0-era release-checklist history this file used to keep was removed once `1.0` stopped being a near-term target (see `CLAUDE.md`'s versioning note); it's preserved in git history.)*

# Open items

## Status at a glance

**43 open, 444 closed.** The closed entries are in [CLOSED_ITEMS.md](CLOSED_ITEMS.md), each with when and how it was
confirmed. The open ones came from:

- Two from the 2026-10-10 source reviews: the Tvheadend addon ([PVR_HTS_COMPARISON.md](PVR_HTS_COMPARISON.md)) and
  Dispatcharr with its plugin catalogue ([DISPATCHARR_SOURCE_REVIEW.md](DISPATCHARR_SOURCE_REVIEW.md)).
- One from the Kodi 22 work on `Piers`: what remains of Kodi 22 support.
- One upstream note from the 2026-10-25 review of Dispatcharr 0.33.0, and one from the 2026-11-01 live check of a
  recurring rule on a spring-forward day.
- One upstream note on Kodi from the 2026-11-16 live check of the settings re-delivery: a GUI deadlock after a PVR
  client restart.
- One user report from 2026-11-14: Off-mode live TV ending by itself on an Android tablet.
- Two from the 2026-11-18 live checks: Dispatcharr 0.34 leaking each plugin action's Redis connections, and Dispatcharr
  giving two overlapping recordings of one programme the same file.
- Fourteen from the 2026-11-21 bug-hunting sweep (six read-only reviews by area against Dispatcharr 0.34.1's source,
  each finding checked against the code before it was filed): one MEDIUM (a cold open of an in-progress recording
  blocking while segment probes hang) and thirteen LOW, in "Fix known" (seven), "Release, CI and manual testing"
  (one), "Upstream ... or documentation accuracy" (one) and "Tooling" (five).
- Twenty from the 2026-11-22 refactoring and optimization sweep (five read-only reviews by area, each proposal checked
  against the code): nineteen proposals in a section of their own at the end of the list, and one negligible leak
  in "Fix known".

Nothing is left from the 2026-10-18 read-only audit of the whole project (28 findings), from the 2026-10-23 sweep
(five read-only reviews by area, 17 findings, the last fixed on 2026-11-04), from the 2026-10-24 sweep
(one reviewer over the whole project, seven findings), from the 2026-10-31 sweep (eleven findings: nine fixed, two
closed without a change, the last on 2026-11-04 by keeping a recording's 20 s retry budget) or from the 2026-11-10
sweep (eleven findings, all fixed: the release gate, the CI path filter and a `timeshift_buffer` regression on
2026-11-10, the addon's three, the glue fake and the `BRANCHES.md` table on 2026-11-12) or from the 2026-11-14 sweep
(six read-only reviews by area, seventeen findings, all fixed: the documentation and tooling findings, the MEDIUM and
the design question on 2026-11-15, the other seven on 2026-11-16).

| Section | Entries |
|---|---|
| Open: Needs a live check | 1 |
| Open: Fix known, not yet done | 8 |
| Open: Architectural / concurrency | 0 |
| Open: Design decision needed | 0 |
| Open: Release, CI and manual testing | 2 |
| Open: Upstream (Dispatcharr) or documentation accuracy | 6 |
| Open: Known gaps, deliberately deferred | 2 |
| Open: Tooling (tools/) | 5 |
| Open: Refactoring and optimization | 19 |
| Closed (in CLOSED_ITEMS.md): Fixed | 389 |
| Closed (in CLOSED_ITEMS.md): Closed without a change (refuted, explained or harmless) | 45 |
| Closed (in CLOSED_ITEMS.md): Project history and test infrastructure | 10 |

## Open

### Needs a live check

#### Off-mode live TV ends by itself on an Android tablet; an HLS output option was suggested

**Opened 2026-11-14, from a user report in the community chat; not reproduced. The reporter answered on 2026-11-17
(below); still waiting on their Kodi log and on a try of Server-side mode.**
Two Android tablets on Kodi 21.3, Off mode, the same channel: one plays for hours, the other stops every so often and
the channel has to be reopened. The reporter traced it to Android power saving (changing the power settings did not
help) and found that another client's "Force HLS" option seemed to help, then pointed at a community fork's commit
(on top of `Omega` 0.13.3). That commit adds a "Streaming format" setting
(MPEG-TS, fMP4, HLS) for Off and Local mode: the URL asks for that `output_format`, Kodi is given the matching
mimetype, and fMP4 and HLS go through `inputstream.ffmpegdirect`. Server-side mode was suggested to the reporter.

**The reporter's answer (2026-11-17, asked for everything that fails and everything tried).** Not specific to this
addon: a second IPTV client app on the same tablet stops the same way after a few minutes, and switching that app to
HLS ended the drops. The reporter's explanation is that the tablet's power saving briefly turns off its Wi-Fi, which
breaks a single long-lived MPEG-TS connection, while HLS and fMP4 make a fresh request for each chunk and get past the
gap; the fork commit is meant to give this addon the same format choice that app has. The answer did not include a
Kodi log or say whether Server-side mode was tried.

**What that means here.** HLS helps only if each gap is shorter than Dispatcharr's HLS ghost timeout (about 12 s,
above). Server-side mode already reads the way the reporter describes: every read is its own request to the plugin's
file server, a failed fetch is retried until four have failed and 30 s have passed (`ReadLiveTimeshiftStream()`,
`docs/TIMESHIFT.md`), and meanwhile the buffer's ffmpeg keeps taking the channel from Dispatcharr on the server, so
nothing is lost. Server outages of 8 s and 20 s were measured to resume there (a Wi-Fi gap on the client was not
tested); a gap long enough for the plugin's 30 s idle reaper is not covered. It needs `timeshift_buffer` on the server.

**What Dispatcharr does with a client that stops reading (confirmed live 2026-11-14, Dispatcharr 0.33.0, one test
client on an otherwise idle channel).** An MPEG-TS client that stopped reading, its connection left open, kept its
stream through a 20 s and a 45 s pause and caught up afterwards; a 75 s pause was dropped about 50 s in as a ghost
client, after which the channel stopped (it had no other client) and the connection reached EOF once the buffered data
was read. An HLS client that stopped polling survived 8 s; after 15 s and 30 s it had been dropped about 12 s in, and
its next playlist request got 410 `Session expired`. Both match the source (`apps/proxy/live_proxy/client_manager.py`,
`_ghost_timeout_for_client()`): TS and fMP4 clients get `CLIENT_HEARTBEAT_INTERVAL` x `GHOST_CLIENT_MULTIPLIER`
(5 s x 10), HLS clients `HLS_SEGMENT_DURATION` x `HLS_CLIENT_GHOST_SEGMENTS` (4 s x 3), and the 410 expects the player
to come back through `/proxy/ts/stream/` (`apps/proxy/live_proxy/output/hls/views.py`), which ffmpeg's HLS reader does
not do. So Dispatcharr's HLS output tolerates a paused client a quarter as long as MPEG-TS does. It could still help
where the failure is a short loss of the *connection* rather than a pause: an MPEG-TS stream handed to Kodi is one
connection and ends with it, while an HLS reader opens a new one for every request.

**Next:** read the reporter's Kodi debug log for how playback ends (curl's low-speed abort with no data arriving, a
connection reset, or EOF from the proxy), and whether Server-side mode gets past the drops. If it does, that is the
answer for such a device. Only if the reporter cannot install the plugin, or it does not help, decide whether to add the
format setting; if it is added, the fork commit needs the tests updated (the signatures change), the Kodi 22 warm-up
taught about HLS (it takes the 302 as a final answer), the setting hidden in Server-side mode, and a decision on making
`inputstream.ffmpegdirect` (an optional import) required in Off mode. If the log shows a dropped connection, ffmpeg's
own HTTP reconnect options through `inputstream.ffmpegdirect` are worth comparing with HLS.

### Fix known, not yet done

#### A cold open of an in-progress recording can block for many minutes while segment probes hang

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep (six read-only reviews by area, each finding checked against
the code before it was filed); MEDIUM, reproduced in the glue harness.** On a cold start
`RefreshInProgressRecordingManifest()` gives each segment HEAD the configured timeout (`requestTimeoutMs` is 0 unless
`IsInProgressSteadyState()`), and `RunInBoundedBatches()` probes every pending segment 16 at a time with no deadline
and no early stop. `OpenInProgressRecordingStream()` checks `ColdStartWallClockBudgetMs()` (about 50 s at the default
timeout) only between refreshes, so one refresh is unbounded. If the server stops answering after the lookup and the
playlist succeeded (a Wi-Fi gap, a host going dark, a saturated server), the open blocks for ceil(backlog / 16) x the
timeout. Dispatcharr writes 4 s segments (`-hls_time 4`, `hls_list_size 0`, `apps/channels/tasks.py` in 0.34.1), so a
recording an hour in has about 900 and blocks for about 28 minutes at the default 30 s timeout, then fails with the
misleading "recording hasn't produced any segments yet". The probes after the first failed batch are wasted anyway:
`CountMergeableSegments()` merges only up to the first failure. A reopen seeded from the segment cache probes only
what the cache does not have. Repro: a fake knob that makes segment HEADs sleep, 200 segments of backlog and a 5 s
timeout: the open failed after 65.4 s against a 50 s budget, with all 200 HEADs sent, and the overshoot grows with the
backlog. Fix: stop dispatching batches once one has failed and/or pass a deadline into `RunInBoundedBatches()`;
possibly give cold-start HEADs the short bound, since a HEAD of a file on disk is cheap even on a slow server.

#### Fetching a recording's EDL uses the full request timeout, so a busy 0.34 task pool stalls playback start

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW (more for `recording_edl` users), timing reproduced
against a slow fake server.** `DispatcharrClient::GetRecordingEdl()` calls `EnsureAuthenticated()` and
`RequestPluginRun()` with no short bound, so the wait is `CURLOPT_TIMEOUT` (30 s by default, up to 180). Kodi calls
`GetRecordingEdl` from `CVideoPlayer::OpenVideoStream()`, before the video opens. From Dispatcharr 0.34 every plugin
`run/` is a Celery task on the pool shared with the `celery` queue, which CLOSED_ITEMS' busy-pool entry measured
waiting about 40 s. So opening a finished recording during such a stall shows a spinner for the whole timeout, then
plays without the EDL; on 0.33 the action answered at once. The real client against a server answering `run/` after
40 s took 30004 ms and failed with "Timeout was reached". Every other wait in front of playback start already uses
`ShortRequestTimeoutMs()` (`RequestTimeout.h`). Fix: pass the short bound to both calls; note in `RECORDING_EDL.md`
that the EDL is best-effort.

#### Series-rule text matching follows Dispatcharr 0.31's query parser; 0.34 changed two of its rules

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep (found by two reviewers independently); LOW, reproduced
against Dispatcharr 0.34.1's own `parse_text_query()`.** `SeriesRuleTextMatch` was ported from 0.31.0 and checked with
zero disagreements then (CLOSED_ITEMS' "Series rules with non-exact title_mode never link to their recordings").
0.34.1's `apps/epg/query_utils.py` differs in two ways: an unclosed `(` returns `match_none()` (the rule matches
nothing), where `ParseGrouped()` returns a neutral condition (matches everything); and `_expand_placeholders()` expands
a quoted phrase sitting next to other text (`"late news" tonight` searches `late news tonight`), where `Leaf()` expands
a token only when it is a whole placeholder and otherwise never matches. For a rule in contains or search mode
(exact, the default, is not affected), `MatchRecordingsToSeriesRules()` then makes such a rule the parent of other
rules' recordings, or fails to link its own, and the rule's next-occurrence time is wrong; display and grouping only,
deletion is unaffected. Differential (the real 0.34.1 parser under Django with a small Q evaluator, against the C++
under ASan/UBSan): 4879 of 20000 random query/text pairs disagreed, all from an unclosed `(`; with that fixed 16-19 per
30-60k remained, all from a quote next to text; with both fixed, none in 60k. Fix: return a hard false for an unclosed
group, expand every placeholder inside a token, and update `SeriesRuleTextMatch.h`'s comments, the four affected rows
of `tests/test_series_rule_text_match.cpp` and the CLOSED_ITEMS note to 0.34.1.

#### A DVR padding edit saved while the instance is being constructed is still lost

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW, reproduced in the glue harness.** The fix for
CLOSED_ITEMS' "A settings save delivered while the PVR instance is still being constructed is dropped" relies on Kodi
re-delivering the stored value, but for padding the constructor has already overwritten or absorbed the user's edit by
then. Server reachable: the save (pre 1 -> 7) lands before `SyncDvrPaddingFromDispatcharr()` reads Kodi's setting, the
sync writes the server's 1 back, and the re-delivery delivers 1 (a no-op). Server not answering (the case the fix was
built for): the sync fails, `m_lastApplied*` is seeded from Kodi's storage, which already holds 7, so the re-delivery of
7 compares equal and nothing is pushed or parked; once the server answers, the background retry of
`SyncDvrPaddingFromDispatcharr()` writes the server's 1 over it. The fix works only when the save lands after the sync's
read. A `pvr_harness` scenario emulating Kodi's re-delivery after registration fails both ways (stored and server pre
end at 1); its control, saving after construction, passes. Fix: in `CAddonDispatcharr::SetSetting()`, capture padding
values delivered during construction and, after registration, replay them as user edits (`BeginPaddingEdit()`, push,
write back to Kodi's storage) instead of relying on the re-delivery.

#### Changing the server and the DVR padding in one save writes the padding to the server being left

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW, the first half reproduced in the glue harness, the
second by the same mechanism as the entry above.** One dialog save changes `host` from server A to server B and
`recording_pre_offset_minutes` to 7. Kodi delivers every setting to the old instance before it acts on
`ADDON_STATUS_NEED_RESTART` (`TransferSettings()` handles the status after its loop), so `OnAddonSettingChanged()`'s
padding branch pushes 7 through `m_client`, still server A. After the restart the new instance's constructor sync reads
B's value and overwrites Kodi's 7: an unintended change on the old server, none on the new one, and the user's edit
silently reverted. Related to, but not the same as, CLOSED_ITEMS' "Failed DVR-padding push isn't retried on restart".
Fix: once a connection setting has changed in this instance's life, do not push padding; keep it as a pending edit
(for example in a hidden setting) that the next instance pushes to the new server before, or instead of, syncing from
it.

#### The elected `timeshift_buffer` reaper and the other workers' file servers never see a settings change

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW, the mechanism reproduced in a script running one real
reaper tick.** `_ensure_reaper_running()` gives the reaper `lambda: _latest_settings_dict`, a per-process copy that only
`run()` updates; the reaper reads `idle_timeout_seconds` and the orphan scrub's `storage_path` from it. Each file-server
listener's `storage_path` (and port) is likewise set only from `run()` in its own process. Since 0.8.19 the addon polls
the manifest route, so `run/` actions are rare (start, stop, the odd fallback), and reaper leadership is sticky. After
an admin changes `idle_timeout_seconds` (say, raised to ride out a busy Celery pool), the elected reaper keeps the old
value until its process happens to run an action, and keeps scrubbing the old `storage_path`. After a `storage_path`
change, every Celery child that has not run an action since serves the old root, and since SO_REUSEPORT spreads segment
GETs and keep-alive HEADs across listeners, that share of reads answers 404, which the addon takes as "segment gone".
`_route_settings()` fixed this for the manifest route only; `docs/TIMESHIFT.md` says the listener case is covered by
"the README's restart after a change", but the plugin README asks for a restart only after updating the plugin.
Dispatcharr's `update_settings()` only saves the row. Fix: give the reaper `_route_settings()` as its getter (falling
back to the local copy), and have the reaper tick or the handler compare its listener's path and port with
`_route_settings()` and restart it when they differ; or, at least, tell users in the README to restart Dispatcharr
after changing these settings.

#### `timeshift_buffer`: a buffer started while a disable is in progress can be left with no reaper, and its disk use grows without bound

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW (a narrow race, but unbounded disk use and a held
provider connection), traced through both codebases, not run.** `stop()` writes stop token T1, runs `_stop_all()` and
the scrub, then writes T2. Dispatcharr's `stop_plugin(reason="disable")` commits `enabled=False` only after `stop()`
returns, and the Celery `_run_action` checks `enabled` without a lock, so a `start_buffer` can run in another Celery
child during the teardown. If it lands after `_stop_all()`'s key scan and before the T2 write, that child adopts T1 and
starts buffer B; T2 then stops every reaper, that child's included, since none adopted it. B's ffmpeg runs on, and
with the `segment` muxer (0.8.19) nothing deletes old segments but the reaper's `_sweep_stray_segments()`, so it writes
the stream to disk without limit (about 4.5 GB/h at 10 Mbit/s) while holding its provider connection. Reads and
`stop_buffer` fail (no listeners; plugin disabled). It lasts until Dispatcharr restarts, or until a re-enable within the
token's 24 h TTL starts a reaper whose scrub kills B. Before 0.8.19 the `hls` muxer kept disk bounded. Fix: run
`_stop_all()` and the scrub again after the second `_mark_plugin_stopped()` (any start after that scan has adopted T2,
so its reaper lives), or have a reaper that stops on a new token first tear down the buffers its own worker started.

#### An out-of-memory in-progress segment read leaks its request header list

**Opened 2026-11-22, from the 2026-11-22 refactoring and optimization sweep; LOW (negligible).**
`ReadInProgressRecordingStreamImpl()` builds the `X-API-Key` header list before allocating the segment buffer, and the
`bad_alloc` return in between skips the one `curl_slist_free_all()`, so each out-of-memory segment read leaks one
small list when an API key is set. Fix: free it on that return (or an RAII holder, as the HEAD refactor below proposes).

### Architectural / concurrency

None open.

### Design decision needed

None open.

### Release, CI and manual testing

#### Kodi 22 (`Piers`): the pinned Kodi commit, checks still missing, and the pre-release mark

**Opened 2026-10-15, what is left of the Kodi 22 port once the addon was confirmed on Kodi 22.0-RC1** (the closed entry "Kodi 22 (Piers) refused the addon" in `CLOSED_ITEMS.md` has what was done and how it was checked, including the other platforms' builds, their device runs and the first release). (1) Raise the pinned Kodi commit (`KODI_COMMIT`) from the `22.0rc1-Piers` tag to 22.0 final when it ships, and repeat the smoke run. (2) Not checked on Kodi 22: audio passthrough, a long soak and HEVC. (3) When Kodi 22.0 final ships and (1) is done: cut the next `Piers` release from the final without the pre-release mark (`0.14.0-Piers` to `0.14.5-Piers` were cut from RC1 and all carry it) so the newest-release badge can follow Kodi 22, and decide whether the repository's default branch should move from `Omega` to `Piers` (it stays on `Omega` while most users are on Kodi 21: the badge and the front-page README should send a Kodi 21 user to a build that works).

**Kodi 22.0 RC2 (`22.0rc2-Piers`, `d686683`), read and checked live 2026-11-21: the pin stays on RC1.** Between the two
tags the PVR instance headers are unchanged, but `kodi.binary.global.main` goes from 2.0.3 to 2.0.4 and
`kodi.binary.global.general` from 1.0.5 to 1.0.6 (`versions.h`), with the minimums still 2.0.3 and 1.0.4. A build
against RC1 therefore loads on both RCs, while a build against RC2 would declare 2.0.4 and RC1 would refuse it, as the
note on `KODI_COMMIT` in `.github/workflows/build.yml` says of the branch head. RC2 reports `ADDON_API` 21.90.902,
inside the repository addon's Kodi 22 `<dir>` range. Live on the Linux test VM (the Flathub beta build of RC2, the
released `0.14.4` Linux zip): Kodi listed the addon as compatible and enabled it under the 2.0.4/1.0.6 APIs, the lab's
Dispatcharr 0.34.1 lineup and guide loaded, a live channel played in Server-side mode, and a finished recording with
several comskip breaks from `recording_edl` played with every break handed to Kodi. Playing into the first break skipped
it, and a seek into the middle of a later break landed at its end (RC2's new "seek target is in commercial break"
path in `VideoPlayer`). The start-of-playback "Skipped commercial" pop-up's wrong time (`docs/RECORDING_EDL.md`) has the
same line in RC2. Against a throwaway all-in-one Dispatcharr 0.34.1 with `timeshift_buffer` 0.8.19 and a generated
channel carrying two audio languages, DVB subtitles and teletext: Server-side mode showed both audio streams, the
subtitle and teletext, drew the subtitle, and kept it through a 20 s pause, the resume and a 30 s seek back; Off mode
showed the same streams and drew the subtitle. The burst of "GetEPGForChannel ... server error" lines in the first
seconds after start is the addon's deliberate answer before the guide has loaded once, and RC1 logs the same.

#### The glue fake answers the manifest route with a 200 "fatal" for a reaped or replaced buffer; the real plugin answers 403

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW (test coverage, not runtime), confirmed by reading both
and by the plugin's own test.** `tests/glue/fake_dispatcharr.py` serves the manifest route from `live_manifest_answer()`,
which returns `{"status": "error", "fatal": true}` when `live_fatal` is set or the buffer has been reaped. The real
`_serve_manifest()` calls `_authorize()` first and answers 403 when there is no state or the token is not the current
buffer's (`test_http_handler.py::test_the_manifest_route_needs_the_buffers_token`), so the route can never give the
"replaced" or "no buffer running" fatal answer. `ci.sh`'s "paused viewer whose buffer was replaced, manifest route"
scenario and the reaped case of `live_fatal_ends` therefore pass on a path that cannot happen; the real sequence is a
route 403, the fallback `get_live_manifest` action answering fatal, and the route's 10 s back-off. The fallback itself is
covered (`route_status=503`), so nothing is broken today, but a change that treats a route 403 differently from a 503
would go untested. Fix: make the fake's route answer 403 for a reaped or replaced buffer, keep the 200 fatal only for
the dead-ffmpeg case the real route does produce, and run those two scenarios with `plugin_v034_errors=1` too.

### Upstream (Dispatcharr) or documentation accuracy

#### Kodi: the GUI can deadlock right after a PVR client restart

**Opened 2026-11-16, from the live check of the settings re-delivery (`CLOSED_ITEMS.md`, "A settings save delivered
while the PVR instance is still being constructed is dropped"); reproduced on Kodi 22 RC1, backtrace taken with gdb.**
Right after Kodi's PVR manager reports "Started" again following a client restart (the NEED_RESTART dialog's OK), Kodi's
main thread can stop for good: it holds the GUI lock while drawing a home-screen PVR widget, reaches a channel with no
guide yet, and `CPVREpgContainer::CreateChannelEpg()` waits in `WaitForUpdateFinish()` for the guide update. That update,
finishing, destroys its `CPVRGUIProgressHandler`, whose thread is waiting for the GUI lock in
`CGUIWindowManager::GetWindow()`. No addon code is on any of the three stacks. It took a restart that brings channels
Kodi had not seen (a client that started unreachable and then connected):
an ordinary settings save answered with NEED_RESTART hung it in 2 of 6 runs without the re-delivery code and 5 of 10
with it, and 0 of 6 when no addon was enabled during startup, so the timing around it matters. Kodi 21's
`EpgContainer.cpp` has the same wait; on Kodi 21.3 the same restart did not hang in 4 runs without the re-delivery code
and 4 with it, too few to say it cannot. Not this addon's bug; worth reporting to Kodi with the
three stacks. Nothing here works around it.

#### Dispatcharr gives two overlapping recordings of one programme the same output file

**Opened 2026-11-18, from closing "Kodi 22 reads two finished recordings end to end at start" (`CLOSED_ITEMS.md`); seen
on the lab's server (recorded under 0.33.0) and read in the `v0.34.1` source.** `_build_output_paths()`
(`apps/channels/tasks.py`) renders a recording's path from the DVR templates, and avoids a clash only with an MKV that
already exists and is not empty when the recording starts. The MKV is written by the remux at the end, so two
recordings running at once whose templates render the same path both get it. Here it was one programme on two
channels, started within 2 ms of each other, through the TV fallback template, whose file name is the start time. Both
remuxes reported success, and left one file of tens of GB that ffmpeg reads with structural
errors and two of each stream; both recordings list that one file. Not this addon's bug (it plays what the server
serves), but one of the two recordings is lost outright, and Kodi 22 reads a third of the damaged file to make a
thumbnail. Worth reporting to Dispatcharr: reserve the path when a recording starts (an empty placeholder would not be
enough, since the check skips empty files), or add the recording id to a name that clashes with a running recording's.

#### Dispatcharr 0.34 leaks two Redis connections per plugin action, so Server-side mode stops working after about 2,000 actions

**Opened 2026-11-18, during the live check of the Celery item above (its "Checked live 2026-11-18"); measured against
Dispatcharr 0.34.1, the cause read in its source and a server traceback, not confirmed in Celery's own code.** Partway
through that check, with two viewers on one buffer, `run/` calls for every plugin (`timeshift_buffer` and a probe
plugin alike) began failing with Django's bare HTML 500: at first now and then, and within about three minutes every
time. Other API calls kept working, and a plugin import got a 502. The server's log has `OSError: [Errno 24] Too many
open files` in the uwsgi workers, raised while kombu opened a new Redis connection inside
`run_plugin_action_task.apply_async()` (`PluginRunAPIView._run_via_worker()`, `apps/plugins/api_views.py`). That call
sits before the view's `try`, hence HTML rather than the JSON error the view returns for a failed action. After a
container restart the probe plugin counted each uwsgi worker's descriptors through `/proc`: 3 to 7 Redis sockets at
rest, 141 to 167 after 300 `list_buffers` calls (about two per call), and none released after two idle minutes. The
workers' limit is 1024 (the entrypoint's `ulimit -n` does not reach them), so the web workers stop dispatching
plugin actions after about 2,000 calls in all, until Dispatcharr restarts. The likely cause, read in the configuration:
uwsgi runs Django under gevent (`gevent = 400`, `docker/uwsgi.ini`), whose monkey-patching makes Celery's per-thread
producer and result-backend state per greenlet, and every request is a new greenlet. Up to 0.33 an action ran in the
web worker itself and opened no such connection.

Why this addon reaches it quickly: a Kodi 22 viewer at the live edge polls `get_live_manifest` two to three times a
second (1,229 polls and 55 heartbeats in the check's first 9.5 minutes), so one viewer alone can use up a freshly
started server in about a quarter of an hour; a paused viewer's heartbeats would take hours. Once it happens,
Server-side mode can neither start, poll nor stop a buffer. A running buffer still played from the file server, the
addon's `stop_buffer` failed, and the plugin's reaper ended the buffer about 45 s after the viewers stopped.
`recording_edl` fails the same way.

**Decided 2026-11-18 (the user): the addon makes fewer `run/` calls; mitigated on `Piers` and
`Omega`.** `timeshift_buffer` 0.8.19's file server answers the manifest poll itself, and the addon
polls it there once `start_buffer`'s answer or a manifest names the route, skipping the heartbeat action while the file
server answers for the viewer; the action stays the fallback (`docs/TIMESHIFT.md`, "The manifest from the file server
(0.8.19)"). That leaves `start_buffer` and `stop_buffer` per viewer (the cold start's polls went too, before the
release; a cold start took 2 `run/` calls live), so the leak is slowed, not stopped: it stays open as an
upstream report to Dispatcharr (traceback and counts above), and until Dispatcharr fixes it a restart is the only cure.
Confirmed live 2026-11-18 on Kodi 22: 17 minutes at the live edge took 9 `run/` calls instead of about 2,600, and a
5½-minute pause none; on Kodi 21, 19 minutes with a pause took 25, 16 of them during one 10 s fallback after the
file server dropped a request (the TIMESHIFT.md section has both checks).

#### Dispatcharr schedules a recurring rule's occurrence that starts inside a spring-forward gap to end before it starts

**Opened 2026-11-01, from the live check of the display item it closed (`CLOSED_ITEMS.md`, "A recurring rule starting
inside a spring-forward gap on its first day is shown ending before it starts"); confirmed against Dispatcharr 0.33.0.**
`sync_recurring_rule_impl()` (`apps/channels/tasks.py`) builds both times with `timezone.make_aware(datetime.combine(
...), tz)` on a `ZoneInfo` and rolls the end over only `if end_dt <= start_dt`. Two aware datetimes sharing one
`tzinfo` compare by wall clock, so a 02:30 that does not exist is still "before" 03:15 and nothing rolls over; stored,
02:30 takes the offset before the change. A disposable rule from 02:30 to 03:15 on the next spring-forward day of a
zone whose clocks go from 02:00 to 03:00 got an occurrence stored ending 15 minutes before it starts. What the recorder then
does with it
was not run (it is months away). Not this addon's bug, and only a rule whose start falls in the skipped hour on a
change day. Worth reporting to Dispatcharr: compare in UTC, or normalise the start out of the gap first.

#### Dispatcharr's own DVR, HDHR and M3U output follow a non-MPEG-TS Default Output Format

**Opened 2026-10-25, from the review of Dispatcharr 0.33.0; read in the `v0.33.0` source, not run.** For a request that
names no `output_format` and has no per-user override, `_resolve_output_format()` (`apps/proxy/live_proxy/views.py`)
falls back to Settings → Stream Settings → Default Output Format. Dispatcharr's own DVR builds its capture URL without
one (`_dvr_capture_url()`, `apps/channels/tasks.py`: `/proxy/ts/stream/<uuid>`, plus `?output_profile=` when set), the
HDHR lineup does the same (`apps/hdhr/api_views.py`), and the M3U output adds `output_format` to its stream URLs only
when the playlist request itself carried one (`apps/output/views.py`). So a server set to HLS hands its own recorder a
redirect to an HLS playlist and set to fMP4 hands it MP4 fragments; what ffmpeg then records, and what an HDHR client
makes of either, was not checked. Not this addon's bug: the addon and `timeshift_buffer` ask for `mpegts` since
`CLOSED_ITEMS.md`'s "Pin the live proxy's output format to MPEG-TS". Worth reporting to Dispatcharr once seen: on a
server nobody else uses (the setting is server-wide), set Default Output Format to HLS, record a
short programme, and check the file.

#### The `timeshift_buffer` README says `ffmpeg` deletes old segments; since 0.8.19 the plugin's reaper does

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW (stale user-facing doc).** The disk-use paragraph of
`dispatcharr-plugin/timeshift_buffer/README.md` says a buffer holds the window "plus as much again that `ffmpeg` keeps
on disk before deleting old segments". Since the switch to the `segment` muxer in 0.8.19 ffmpeg deletes nothing; the
reaper's `_sweep_stray_segments()` does, once per 15 s tick, so up to a tick's worth more than that is on disk, and only
while a reaper runs (see the disable-race entry under "Fix known"). Fix: say the plugin removes old segments every 15
s, keeping as many again as the window.

### Known gaps, deliberately deferred

#### Wake-on-LAN for a Dispatcharr host that sleeps

**Opened 2026-10-10, from the pvr.hts comparison; deferred.** pvr.hts sends a Wake-on-LAN packet to a configured MAC
address (`kodi::network::WakeOnLan`, part of Kodi's addon API) before its first connect, for a backend that sleeps when
idle. Cheap to add as an optional setting, but Dispatcharr is usually a container on an always-on host and nobody has
asked. Pick it up if a user reports a sleeping server; the whole change is the setting, one call before the first
request, and a note in the README.

#### Multiple Dispatcharr servers from one Kodi

**Opened 2026-10-10, from the pvr.hts comparison; deferred.** Kodi 20 and later let one PVR addon run several backend
instances (`instance-settings.xml` next to `settings.xml`); pvr.hts added it in 20.4.0 with a one-time migration of the
pre-instance settings in its `addon.cpp`. This addon is one instance, and `docs/API_NOTES.md`'s "Single-instance
assumption: partially hardened, not fully" section lists what else assumes that (the API-key persistence, the recurring
rule tag). Worth doing only if someone runs two Dispatcharr servers, or wants two accounts (admin for the companion
plugins, non-admin otherwise) against one server from one Kodi; the migration step and the per-instance settings
handling in `OnAddonSettingChanged()` are the work. Not started.

### Tooling (tools/)

#### The release gate follows a symlink to the library `addon.xml` names, but Kodi installs a symlink entry as a text file

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW, the gate side reproduced with a crafted zip, the Kodi
side read in its source.** `_read()` in `tools/check_release_zip.py` follows up to eight symlink hops, and
`_addon_contents()` checks the named library through it. A zip whose `library_linux` names a symlink entry (to a real
x86-64 ELF further down the chain) passes: the gate reports the library as "ELF64 x86-64". Kodi's zip reader
(`ZipManager.cpp`, `ZipFile.cpp`) has no symlink handling, and `CAddonInstallJob` copies each `zip://` entry's bytes as
they are, so Kodi would install the link text (a few dozen bytes) as the library and fail to load it. Not shipping
today: the shipped Linux tree names the regular `.so.<version>` in `library_linux`. This leaves CLOSED_ITEMS' library
check ("... does not check which addon, plugin or platform binary a zip holds") passing a zip Kodi cannot load. Fix:
require the named library entry itself to be a regular member; re-run the gate on the shipped macOS and Linux zips
first to confirm they name a regular entry.

#### `check_doc_refs.py` ignores citations of a `docs/*.md` file that no longer exists

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW, reproduced.** Both citation passes skip a citation
whose target file is missing (`if not target_path.exists(): continue`), and `tools/tests/test_check_doc_refs.py` pins
that skip. Renaming `docs/RECORDING_EDL.md` in a scratch copy left all 17 mentions of it (three of them heading
citations) dangling, and the checker still printed "no new dangling references" and exited 0. `CLAUDE.md` says it
"flags an outright-removed reference"; it does not when the whole file goes. Fix: report any `docs/X.md` or `](X.md)`
mention whose file is missing, baselined like the other findings.

#### The CI path filter skips the build for a change under a root `depends/` folder

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW (latent), reproduced.** Kodi's addon build harness reads
`<addon source>/depends` (`cmake/addons/CMakeLists.txt` in the Kodi tree), the standard place for an addon's own
dependencies, but `BUILD_RELEVANT` in `tools/ci_build_needed.py` does not list it:
`needs_build(["depends/common/curl/curl.txt"])` is False, so `build-unix`, `build-windows` and `glue-harness` would be
skipped. No `depends/` exists today. The same kind of gap as CLOSED_ITEMS' root `*.cmake`/`.gitattributes` entry. Fix:
add `depends/` with a test.

#### The release gate misses a non-ASCII blocklist term in a member stored in an 8-bit encoding

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW (latent: the blocklist is all ASCII), reproduced.** A
member containing the cp1252/latin-1 bytes of an accented term passes `check_zip()`: the byte view looks only for the
term's UTF-8 bytes, the UTF-8 view turns the byte into U+FFFD, and the UTF-16 views never see it. Realistic sources are
MSVC narrow string literals or `__FILE__` in the Windows code page, or a text file saved as cp1252. A gap left by
CLOSED_ITEMS' "The release gate can miss a non-ASCII blocklist term", which added the UTF-8 and NFC views only. Fix:
where a term encodes in cp1252 or latin-1, also search the byte view for that form.

#### Nothing checks that every `tests/test_*.cpp` is listed in `tests/CMakeLists.txt`

**Opened 2026-11-21, from the 2026-11-21 bug-hunting sweep; LOW (hardening).** `tests/CMakeLists.txt` lists the test
sources explicitly, so a new `tests/test_<module>.cpp` left out of it is never compiled and every `unit-tests*` job
stays green. `CLAUDE.md` asks for the line in the same change, but nothing enforces it; `tools/tests/test_addon_metadata.py`
has the matching guard for `src/*.h` only. All test files are listed today. Fix: a pytest comparing the
`tests/test_*.cpp` files on disk with the ones `tests/CMakeLists.txt` names.

### Refactoring and optimization

Proposals, not bugs, from the 2026-11-22 refactoring and optimization sweep: five read-only reviews by area
(DispatcharrClient; PVRDispatcharr and WebSocketClient; the other `src/` modules and the Catch2 suite;
`timeshift_buffer`; `recording_edl`, `tools/`, the glue harness's scaffolding, CI and the addon metadata), each
proposal checked against the code before it was filed. The first eight entries are low-risk and need no live check;
the next six save server or Redis round trips on the untested side and each needs one; the last five group the
structural, behaviour-preserving refactors by area. Measurements are from out-of-tree builds on one Linux machine.
Considered and rejected there: a pool of reused curl handles for short requests (a free list of easy handles each
keeping its own connection cache, outside the shared cache that crashed: 0.15 ms saved per request on loopback, medium
risk for a gain that matters only over HTTPS or a WAN), coalescing the plugin's heartbeat writes (idle handling's
incident history), splitting `timeshift_buffer/plugin.py` into several files (the loader allows it, but about 800 test
monkeypatches target the one module and every Omega port would conflict) and trimming comment history wholesale.

#### `recording_edl`'s orphaned-sidecar scrub re-lists the directory for every sidecar

**Opened 2026-11-22; optimization, measured.** `_scrub_orphaned_recording_sidecars()` walks each scan root with
`rglob("*")` and, for every sidecar it finds, lists the whole parent directory again and `stat`s each sibling before
the name test, so the cost grows with the square of the directory size. Measured on local disk with nothing orphaned:
2.05 s for 200 flat recordings plus 20 shows of 30 episodes, 41.3 s for 1,000 flat plus 50 x 40, 468.6 s for 3,000
flat plus 50 x 40; on a network share each `stat` is a round trip, and since Dispatcharr 0.34 the action holds a task
pool slot for that long. Proposal: one `os.scandir` pass per directory that prunes dot-directories at descent, with
the orphan rule as a pure helper over one directory's file names (0.005 s against 3.11 s on a tree with orphans, the
same 87 removals). Keep regular files only as owners and sidecars, today's symlinked-directory handling and the
per-path error strings. Plugin version bump.

#### The three `ctest` jobs run 1,587 test processes one at a time

**Opened 2026-11-22; CI time, measured.** `catch_discover_tests` registers every Catch2 case as its own ctest test,
and `unit-tests`, `unit-tests-32bit` and `unit-tests-sanitized` run `ctest` serially. Release: 24.7 s serial, 7.8 s
with `-j4`, 11.0 s for the binary run once. Debug with ASan/UBSan (the sanitized job's flags): 208.8 s serial, 56.5 s
with `-j4`; that job spends longer running its tests than building them. The only socket fixture binds port 0 and no
test writes a fixed path; all 1,587 passed at `-j4` and `-j8`. Proposal: `ctest -j"$(nproc)"` in the three jobs.

#### The glue harness's 97 CI scenarios run one at a time, 19 minutes of a 30-minute job timeout

**Opened 2026-11-22; CI time, measured.** `tests/glue/ci.sh` has grown from 19 scenarios to 97 and runs them in
sequence: 19 min 5 s wall for 45 s of CPU, the rest timers; the `glue-harness` job's `timeout-minutes` is 30. Each
scenario already gets its own fake on an OS-assigned port. A job-limited copy of the same `run` passed 97/97 in
5 min 24 s at 4 wide and 3 min 11 s at 8 wide. Proposal: `run` backgrounds each scenario under `JOBS` (default 4),
keeps each result in a temp file and prints them in list order; `JOBS=1` is today's behaviour. Also correct the
stale duration notes in the workflow ("about three minutes") and `tests/glue/README.md` ("about five minutes").

#### `tests/glue/build.sh` compiles its five non-`src/` objects one after another

**Opened 2026-11-22; CI and by-hand build time, measured.** `src/*.cpp` goes through `xargs -P`, then pugixml,
`stream_driver`, `kodi_stub`, `pvr_driver` and `pvr_stub` compile serially: 68.7 s under the script's ASan flags,
against 27.5 s for the slowest `src/` object. Proposal: compile them in the same parallel pool, then link (about 40 s
per build), keeping the stale-object removal and the FAILED/exit status.

#### The XMLTV parser copies the whole guide before parsing it

**Opened 2026-11-22; memory, measured.** `XmlTvParser::Parse()` uses pugixml's `load_buffer`, which copies the
document before building the DOM, though the caller's string (`EnsureEpgLoaded()`) is a local not read again. That
is the step the comment there names as where a large guide runs out of memory on a constrained or 32-bit address
space. Proposal: a consuming overload using `load_buffer_inplace`, the const one kept as a copying wrapper for the
tests, the caller passing `std::move`. Prototype: peak RSS about 15% lower for a large guide, identical output,
time unchanged. Test: the in-place overload gives the same map for a document with entities and CDATA.

#### `FieldOr()` looks each JSON key up three times

**Opened 2026-11-22; optimization, measured.** `FieldOr()` (`JsonFieldUtil.h`) does `contains(key)`, then
`item[key].is_null()`, then `item[key]` again for every field read. One `find()` (which returns `end()` on a
non-object, as `contains` is false today) halves extraction: `ParseChannelJson()` x5000 11.5 ms to 5.9 ms,
`ParseRecordingFields()` x2000 5.3 ms to 3.7 ms. Small next to the JSON parse and the fetch, but a four-line change.

#### The old guide, channel list and caches are freed while `m_dataMutex` is held

**Opened 2026-11-22; lock scope, measured.** `EnsureEpgLoaded()` replaces `m_epgByChannelNumber` by move-assignment
inside the `m_dataMutex` section, so the old guide's entries are destroyed under the lock every channel switch,
`IsEPGTagPlayable()` and stream open also take; `EnsureChannelsLoaded()` `clear()`s it there on a renumbering. Measured
with the real `EpgEntry`: 11.7 ms at 80,000 entries, 66 ms at 400,000, 312 ms at 1,500,000; a `swap` with a local
declared outside the locked block takes microseconds and readers see the same states. The same shape, smaller, for
the channel, group, recording and rule caches.

#### Dead and duplicated definitions in the addon

**Opened 2026-11-22; dead code.** Each checked with a grep of `src/`:
- `m_recurringRulesCachedAt` is written in `EnsureTimerRulesLoaded()` and `InvalidateAndTriggerTimerUpdate()` and never
  read (staleness is decided from `m_seriesRulesCachedAt`, the Timers list gated on `m_seriesRulesEverLoaded`), and
  `m_recurringRulesGeneration` exists only to guard that write. Both go, with the header comment that presents them
  as load-bearing.
- The live-timeshift mode constants are defined twice, as `PVRDispatcharr` statics and in `StreamPropertyUtil.h`; the
  class copies shadow the namespace ones in member functions that also call helpers using the namespace ones. Keep
  the namespace copy and move the "why value 1 is unused" comment beside it.
- `StartTimeshiftBuffer()` returns a playlist URL its only caller, `OpenLiveTimeshiftStream()`, discards, and
  `CallTimeshiftPluginAction()` takes an action string with one possible value. Fold the second into the first, drop
  the out-parameter, keep the `http_port`/`playlist_route` answer validation.
- Five stream tuning constants are each defined twice as function locals with the same value
  (`kTransientReadBudget`, `kMinRefreshInterval`, `kCatchUpSleepMs`, `kSeekProbeWindow`, `kColdStartSleepMs`), one
  per stream path; one definition each.

#### Startup fetches the core settings and the current user three times each

**Opened 2026-11-22; round trips, needs a live check.** `Initialise()`'s five `Sync*FromDispatcharr()` calls GET
`/api/core/settings/` three times (`FindCoreSettingsRow()`: padding, timezone, global catch-up) and
`/api/accounts/users/me/` three times (`IsCurrentUserAdmin()`, the per-user catch-up flag, `GetCurrentUserDvrAccess()`),
each on a new connection, and the two user readers treat a missing `user_level` differently. Proposal: one pure parser
of the user answer beside `DvrAccessFromAnsweredUserJson()`, one fetch of each endpoint handed to the five syncs (or a
few-second memo that the padding write's read-modify-write bypasses); `RetryDeferredServerSyncs()` must keep working.
Saves four startup round trips.

#### Every recording refresh cycle fetches the recordings list and the recurring rules twice

**Opened 2026-11-22; round trips, needs a live check.** Every `recording_refresh_minutes` the worker's
`RenewRecurringRules()` GETs the recurring rules and the recordings, then invalidates both caches, and Kodi's
`GetTimers()`/`GetRecordings()` fetch them again. `ShouldRenewRecurringRule()` reads the recordings only in its last
step, reached about once per rule per 15 days. Proposal, in two steps: a pure renewal-due predicate and a recordings
fetch only when a rule is due or adoption is pending (5 requests per cycle to 4); optionally, the worker fills the
caches and hands them to the renewal (to 3, cache timing on the untested side). A view-only DVR account's 403 on the
rules could also skip the fetch.

#### `timeshift_buffer`: each file-server request re-reads state it already holds and asks Redis for the time

**Opened 2026-11-22; Redis round trips, prototyped, needs a live check.** A manifest-route poll GETs the buffer state
for the token check, the published settings, the state again in `_answer_live_manifest_poll()` and a third time for
the heartbeat CAS; a segment read GETs it twice. Settings are only used when a stream switch or restart is decided.
Every stamp is `_shared_now()`, a Redis `TIME` round trip (23 call sites, some inside CAS closures that a retry repeats).
Proposal: hand the state already read to the CAS as its first attempt (a lost CAS re-reads as today), resolve settings
only where used, and cache the Redis-to-monotonic clock offset per process with a re-sync every few seconds (the arithmetic
a pure function). Prototype counted against a fake Redis: manifest poll 7 round trips to 3, segment read 4 to 2;
the clock cache notices a step of the Redis host's clock up to one sync interval late.

#### `timeshift_buffer`: an unchanged manifest is rebuilt and re-serialized on every poll

**Opened 2026-11-22; optimization, measured.** On the warm path (playlist mtime and size unchanged)
`_get_live_manifest()` still rebuilds the segment dicts and `_serve_manifest()` serializes them: 2.6 ms per poll at
the default 1,800 segments, 13-16 ms at the 7,200 cap, and a live-edge viewer polls two to three times a second.
Proposal: keep the built list and the encoded body in the `_manifest_cache` entry, recomputing only `ended` on a hit;
extract the offsets loop as a pure function. A larger option, an `ETag`/304 answer to skip the 239-965 KiB body,
changes the protocol on both sides.

#### In-progress recording playback re-fetches the lookup and the whole playlist up to twice a second

**Opened 2026-11-22; round trips, medium risk, needs a live check.** `RefreshInProgressRecordingManifest()` is
throttled to 500 ms regardless of where the viewer is, so `GetStreamTimes()` polls refetch the recording lookup and
the append-only playlist (about 95 KB three hours in) even an hour behind the tail, where nothing learned affects the
next read. Proposal: a pure interval function beside `ShouldThrottleRefresh()`, 500 ms near the tail or just after a
seek and several seconds otherwise, forced refreshes unchanged. Cost: the reported duration and "finished" lag by up
to the longer interval when far behind; the OSD timeline and Stop need a live check.

#### `timeshift_buffer`'s file server answers HTTP/1.0, so every live read is a new connection

**Opened 2026-11-22; lead, not yet captured.** `_BufferRequestHandler` never sets `protocol_version`, so
`BaseHTTPRequestHandler` answers HTTP/1.0 and closes after each response, and the addon's persistent live-read handle
reconnects every read; nothing in `docs/` records this as a choice. Switching to HTTP/1.1 is not free: a stock handler
with keep-alive measured 41 ms per request on a reused handle (headers and body written separately, no
`TCP_NODELAY`: the Nagle/delayed-ACK stall) against 0.24 ms on a fresh connection. Needs a capture first, then a
single write or `TCP_NODELAY` and a live check.

#### Structural refactors in DispatcharrClient

**Opened 2026-11-22; behaviour-preserving, untested side.** Each is a targeted change; Omega's copy of the file
differs enough that each is a hand port.
- The list fetch (`EnsureAuthenticated()`, GET, `IsTruncatedPaginatedResponse()`, `UnwrapListResponse()`, array check,
  two error strings) is written out in `GetChannels()`, `GetChannelGroups()`, `GetRecordings()`, `GetTimerRules()`,
  `GetRecurringRules()` and `FindCoreSettingsRow()`: one pure unwrap-and-check in `JsonFieldUtil.h` plus one private
  fetch, so no new list endpoint can skip the truncation guard (about 60 lines).
- `SendTimeshiftHeartbeat()` hand-builds a POST that `Request()` now covers with `retryOnAuthFailure = 0` and a
  timeout override; differences to settle: `Request()` feeds `NotifyLinkAttempt()` and buffers the body.
- The three HEAD requests (`ProbeTimeshiftFileServer()`, `MaybeSendInProgressHlsKeepAlive()`,
  `SendLiveTimeshiftKeepAlive()`) differ by accident (one has no connect timeout): one HEAD helper plus RAII
  holders for the easy handle and header list.
- The probe planning inside `RefreshInProgressRecordingManifest()` (which pending segments need a HEAD, the failed
  probe count) can move beside `CountMergeableSegments()` as pure functions; the open cold-open item touches it.
- Small duplications: the live-timeshift "stop the buffer, reset the state, bump the session" block (three copies in
  `OpenLiveTimeshiftStream()`), the token store in `Login()`/`RefreshAccessToken()`, the hand-built plugin action
  body (five places), the unused `recordingId` of `FetchRawInProgressPlaylist()`, the forwarding member
  `ComputeKnownZoneOffsetMinutes()`.

#### Structural refactors in PVRDispatcharr and WebSocketClient

**Opened 2026-11-22; behaviour-preserving, untested side.** All port to Omega by cherry-pick, but code motion must land
on both branches close together.
- `UpdateTimer()` is about 700 lines with three unrelated bodies (series, recurring, one-time), and `AddTimer()`/
  `DeleteTimer()` share the shape: one private method per timer kind, the override keeping identity decoding and the
  common tail; a move-only commit.
- The recurring-rule edit patch assembly in `UpdateTimer()` (owned-rename marker, open-ended fallback) composes tested
  functions but is itself untested: a pure builder in `RecurringRuleEdit` with table tests.
- "Timers, then recordings" (`InvalidateAndTriggerTimerUpdate()` then `InvalidateAndTriggerRecordingUpdate()`), an
  ordering the `IsInProgress()` latch depends on, is written out at about eleven sites, locking twice: one method.
- "Write a setting, read it back, see whether it landed" is hand-written five times (timezone, padding, admin flag,
  API key, owner stamps): one helper returning unchanged/written/dropped.
- The two state files repeat the read loop and the save preamble: one read and one write helper.
- Connection-setting change detection in `OnAddonSettingChanged()`'s path is seven copies of compare-and-store, and
  the constructor reads the config twice (two snapshots that could differ).
- The API-key "persist if it changed" wrapper is repeated at five recorded-stream entry points: an RAII scope.
- Every realtime message is JSON-parsed twice (`ClassifyRefreshEvent()`, `ParseRelevantRealtimeUpdateEventType()`):
  one classification from one parse.
- `WebSocketClient::ReceiveTextMessage()` repeats the mid-frame read-and-map-timeout block four times.

#### Structural refactors in the pure-logic modules

**Opened 2026-11-22; tested side.**
- Seven plain structs (`Channel`, `ChannelGroup`, `ComskipInfo`, `Recording`, `TimerRule`, `RecurringRule`,
  `RecordingEdlEntry`) live in the 2,099-line `DispatcharrClient.h`, which eleven pure headers include only for them:
  a `DispatcharrTypes.h`, so a client-declaration edit stops rebuilding 18 test TUs (touches twelve headers; do both
  branches in one sitting).
- The validated civil-fields-to-UTC step is written out in `ParseXmlTvTime()` and `TimeFromIso()` (and reduced in
  `TimeFromDateString()`), and the "+HHMM" offset is parsed twice with different strictness: one of each.
- Day arithmetic: two `FloorDiv` definitions (one `long`, 32 bits on Windows), the floor-mod-by-86400 idiom at about
  ten sites and two days-in-month tables: named primitives in `TimeUtil.h`. Optionally take the weekday in
  `TimeZoneUtil.cpp` from `UtcCivilSeconds()` instead of libc `timegm`, which a 32-bit `time_t` cannot take past 2038.
- `JsonResponse.h` includes the full `json.hpp` for declarations that need `json_fwd.hpp`, and four modules instantiate
  the parser for one call: out-of-line parse/dump wrappers save about 7 CPU-seconds of a clean test build.
- `MatchSeriesText()` re-folds each recording's text per rule; folding once per recording helps only with large
  rule sets.

#### Structural refactors in `timeshift_buffer`

**Opened 2026-11-22; mostly tested side.** The plugin is identical on both branches.
- Settings are resolved, defaulted and clamped at about twenty call sites (`storage_path`, `http_port` and the rest),
  with another copy of every default in `Plugin.fields`: one pure resolver reading one defaults table.
- The start-lock acquire/try/finally/release block is written six times: a context manager, keeping the release before
  `_deferred_removals()`.
- Three parsers of `/proc/<pid>/stat` and three copies of the "is this pid still ours" check; `_is_stopped()` opens
  the file itself, outside the tests' `_read_proc_pid_stat()` stub.
- `_reaper_loop()` carries its own leader election and a hand-rolled log throttle beside `_LogThrottle`: extract the
  election as a testable function (with the open reaper-settings item).
- The request URL is parsed up to five times per request and the token expression is repeated three times.
- Small CAS-helper duplications (`raw` fallback, the no-script fallbacks, the "not stopping and same instance" guard
  opening five closures, which differ deliberately and need a table test if unified).
- Test runtime: 35-42 s, 15 s of it three wall-clock deadline tests; separate processes per file would halve it.

#### Structural refactors in CI, `tools/` and the glue harness

**Opened 2026-11-22; CI and tooling.**
- One `build` flag gates both platform builds and the glue job, and it is set by any change under `tests/` or
  `dispatcharr-plugin/`, which neither platform build reads: 30 of the last 123 building commits on `Piers` built only
  for that. Split it into an addon flag and a glue flag, with the `depends/` item above in the same change.
- The Windows leg re-implements `tools/normalize_zip.py` in untested PowerShell and is the only leg without
  `--check`: run the Python tool there as `build-unix` does.
- "What is in a plugin zip" is defined four times (the workflow's `zip` line, a shell check after it, the
  `docs/BUILDING.md` recipe and the gate's `_plugin_source_files`): one tool both CI and the recipe use.
- The two glue drivers duplicate a 45-line preamble, and `pvr_driver.cpp` hand-mirrors 19 `extern` declarations from
  `pvr_stub.cpp`: a shared header for each.
- `tools/kodi_screenshot.py` has its own JSON-RPC call without the smoke test client's connection and decode handling:
  import `JsonRpcClient`.
- The platform builds fetch the whole Kodi tree where the glue job fetches sparsely (unmeasured; needs a CI trial).
- `build.yml` is about 41% comments, much of it dated audit narrative that belongs in `docs/CLOSED_ITEMS.md`; do both
  branches together or not at all.
