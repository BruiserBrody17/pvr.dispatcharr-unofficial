*(The project's running punch-list -- not part of the "confirmed live" API_NOTES.md family of docs. New items go under **Open**, in whichever category fits; when one is resolved, move it to [CLOSED_ITEMS.md](CLOSED_ITEMS.md) with a short note of how it was confirmed, rather than deleting it -- the closed entries are the record of what was tried and why. This file holds only what is still open, so it stays readable in one sitting; the history is there. A citation of this file for an item that is resolved (`docs/OPEN_ITEMS.md` in a code comment or an older doc) means that item's entry in `CLOSED_ITEMS.md`. The 1.0-era release-checklist history this file used to keep was removed once `1.0` stopped being a near-term target (see `CLAUDE.md`'s versioning note); it's preserved in git history.)*

# Open items

## Status at a glance

**23 open, 482 closed.** The closed entries are in [CLOSED_ITEMS.md](CLOSED_ITEMS.md), each with when and how it was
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
- Fourteen from the 2026-11-28 refactoring and optimization sweep (five read-only reviews by area, none a bug in the
  addon or plugins): thirteen proposals and one data race in the glue harness's driver.

Nothing is left from the 2026-11-22 refactoring and optimization sweep (five read-only reviews by area: its low-risk
items fixed the same day, the rest by 2026-11-26, and its one lead, the file server's HTTP/1.0, closed without a change
after a capture), from the 2026-10-18 read-only audit of the whole project (28 findings), from the 2026-10-23 sweep
(five read-only reviews by area, 17 findings, the last fixed on 2026-11-04), from the 2026-10-24 sweep
(one reviewer over the whole project, seven findings), from the 2026-10-31 sweep (eleven findings: nine fixed, two
closed without a change, the last on 2026-11-04 by keeping a recording's 20 s retry budget), from the 2026-11-10
sweep (eleven findings, all fixed: the release gate, the CI path filter and a `timeshift_buffer` regression on
2026-11-10, the addon's three, the glue fake and the `BRANCHES.md` table on 2026-11-12), from the 2026-11-14 sweep
(six read-only reviews by area, seventeen findings, all fixed: the documentation and tooling findings, the MEDIUM and
the design question on 2026-11-15, the other seven on 2026-11-16) or from the 2026-11-21 sweep (six read-only reviews
by area against Dispatcharr 0.34.1's source, fourteen findings, all fixed: the MEDIUM, the five tooling findings, the
three `timeshift_buffer` findings, the EDL fetch's timeout, the series-rule parser and the glue fake on 2026-11-23, the
two DVR padding findings on 2026-11-24). The Kodi 22 crash that the DVR padding's live check found was fixed on
2026-11-24 as well, and the CI speed sweeps of 2026-11-27 and 2026-11-28 left nothing open either.

| Section | Entries |
|---|---|
| Open: Needs a live check | 1 |
| Open: Fix known, not yet done | 1 |
| Open: Architectural / concurrency | 0 |
| Open: Design decision needed | 0 |
| Open: Release, CI and manual testing | 1 |
| Open: Upstream (Dispatcharr) or documentation accuracy | 5 |
| Open: Known gaps, deliberately deferred | 2 |
| Open: Tooling (tools/) | 0 |
| Open: Refactoring and optimization | 13 |
| Closed (in CLOSED_ITEMS.md): Fixed | 425 |
| Closed (in CLOSED_ITEMS.md): Closed without a change (refuted, explained or harmless) | 47 |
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

#### The glue stream driver reads the first available byte offset without the client's state lock

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; LOW, test harness only.** The chaos
seeker in `tests/glue/stream_driver.cpp` calls `cl.FirstAvailableLiveByteOffset()`, which walks
`m_liveTimeshiftStream.segments` and is documented as needing `m_liveStateMutex` held, a private member no outside
caller can take. A manifest refresh on another thread appends to and prunes that list, so the call is a data race in
the harness (not in the addon, whose two callers hold the lock). Not run under the glue harness's TSan build. Fix: make
the method private and give the driver a locked accessor (see the DispatcharrClient tidy entry under "Refactoring and
optimization").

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
three stacks. Nothing here works around it. Seen again on Kodi 22 RC2 on 2026-11-24 (the live check of the DVR
padding hand-off), once, after a restart for a change of the real-time updates setting, with the same three stacks. And
once more the same day, in the live check of the fix for the Kodi 22 crash on a change of server address, after the
second restart for a port change, again with the same three stacks.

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

**Opened 2026-11-18, during the live check of `CLOSED_ITEMS.md`'s "Dispatcharr 0.34 runs plugin actions in Celery
workers" (its "Checked live 2026-11-18"); measured against Dispatcharr 0.34.1, the cause read in its source and a server
traceback, not confirmed in Celery's own code.** Partway through that check, with two viewers on one buffer, `run/` calls for every plugin (`timeshift_buffer` and a probe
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

None open.

### Refactoring and optimization

Proposals, not bugs, from the 2026-11-22 refactoring and optimization sweep: five read-only reviews by area
(DispatcharrClient; PVRDispatcharr and WebSocketClient; the other `src/` modules and the Catch2 suite;
`timeshift_buffer`; `recording_edl`, `tools/`, the glue harness's scaffolding, CI and the addon metadata), each
proposal checked against the code before it was filed. None of its entries is open: all were fixed, and the one lead
(the file server's HTTP/1.0) was closed without a change after a capture (`CLOSED_ITEMS.md`). Measurements are from
out-of-tree builds on one Linux machine. Considered and rejected there: a pool of reused curl handles for short requests (a free list of easy handles each
keeping its own connection cache, outside the shared cache that crashed: 0.15 ms saved per request on loopback, medium
risk for a gain that matters only over HTTPS or a WAN), coalescing the plugin's heartbeat writes (idle handling's
incident history), splitting `timeshift_buffer/plugin.py` into several files (the loader allows it, but about 800 test
monkeypatches target the one module and every Omega port would conflict) and trimming comment history wholesale.

The entries below are from the 2026-11-28 refactoring and optimization sweep: five more read-only reviews over the same
areas (CI left out, after the two CI speed sweeps), told not to repeat the 2026-11-22 sweep, each proposal checked
against the code before it was filed. None is a bug. Measurements are from out-of-tree builds and micro-benchmarks on
one x86 Linux machine (g++ -O2, Python 3.12); nothing was measured on an ARM box. "Untested side" means the code is
outside the unit-tested boundary (`CLAUDE.md`), so the change needs the reviewer, a live check and a go-ahead.

#### The addon re-parses an unchanged live manifest on every poll

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; optimization, measured; untested side.**
In Server-side mode `RefreshLiveManifest()` downloads the route's whole manifest, parses it into a JSON DOM, scans every
entry twice under `m_liveStateMutex` (`ParseNewLiveManifestSegments()`, `OldestLiveManifestSequence()`) and frees it,
two to three times a second, paused included. The plugin answers byte-identically until its playlist changes (the
segment JSON is cached per `_SegmentList`; the rest is the sequence, totals and `ended`), so with 2 s segments about
five polls in six apply nothing new. Parse, scans and free per poll: 0.13 ms at 60 segments, 3.6 ms at 1,800 (the
defaults' full buffer, 253 KiB), 16.4 ms at 7,200 (the cap, 1 MiB); about 11 ms of CPU a second at the defaults. A
compare of two equal 253 KiB bodies is about 32 us. Proposal: keep the last successfully applied route body in
`LiveTimeshiftStreamState` (cleared with it), and when a fetched body equals it, do the keep-alive stamps as now and
return without parsing; store it only after a successful apply, so an error answer is always parsed; split
`FetchLiveManifestRoute()` into the transfer and the wrap. It rests on a re-apply of the same manifest being a no-op
(same base URL, port and route; only higher sequences appended; `ended` and the oldest sequence only move one way;
`PruneRolledOffLiveSegments()` idempotent), which the review should try to break. The plugin can still send a new body
with no playlist change, when its re-stat of the newest segment finds a new size; a byte compare stays correct then.
Tests: a Catch2 case for the extracted "same body as last applied" decision, and a glue scenario (unchanged manifest for
several polls, then a new segment, the read carries on).

#### The live manifest carries two per-segment fields no client reads, in non-compact JSON

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; wire size, measured; tested side.** Each
entry of `timeshift_buffer`'s manifest carries `byte_offset` and `time_offset_ms` (`_manifest_offsets()`), but the
addon reads only `sequence`, `filename`, `byte_size` and `duration_ms` plus the top-level `ended`
(`LiveManifestParser.cpp`), on both branches; the glue fake does not emit them and neither the plugin's README nor
`TIMESHIFT.md` documents them. Dropping them (keeping `total_bytes`/`total_duration_ms`) and serializing with
`separators=(",", ":")`: 259 KiB to 151 KiB at 1,800 segments, 1,042 to 605 KiB at 7,200 (compact alone is 8%). The
plugin's `json.dumps` per playlist change goes from 1.97 to 1.17 ms, and the addon parses about 42% less per poll. A
wire change, of two undocumented fields; it could ride in the unreleased 0.8.20. Work: five test sites assert the
offsets, `TEST_COVERAGE.md` cites `_manifest_offsets` twice, the `_get_live_manifest` docstring's byte-addressable
paragraphs, the manifest cache's size comment (re-measure) and `CHANGELOG.md`.

#### The plugin re-encodes the whole manifest body on every poll

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; optimization, measured; tested side.**
`_encode_manifest_answer()` keeps the list's JSON as a `str`, so every poll builds `head + encoded + "}"` and then
`.encode("utf-8")`s 259 KiB to 1 MB. Since the 0.8.20 manifest cache that is most of a warm poll's in-process time.
Keeping `_SegmentList.encoded` as bytes and joining bytes: 174 to 7 us at 1,800 segments, 862 to 29 us at 7,200, with a
byte-identical body. A few lines; best in the same change as the entry above.

#### An unchanged live manifest is still sent in full

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; design decision, computed (not
captured).** The 2026-11-24 manifest-cache entry (`CLOSED_ITEMS.md`) left an ETag/304 answer out because both sides
would change, without a rate. At the roughly three polls a second the 2026-11-26 capture counted at the live edge, a
full default buffer's body is about 6.4 Mbit/s of JSON per viewer, 25.6 at the cap (3.7 and 14.9 after the field drop
above); the capture itself ran two minutes in, with a body of about 9 KiB. Two shapes: `If-None-Match` and a 304 with
no body after the same side effects (heartbeat, stream-switch follow), which needs no version negotiation since an old
peer ignores the header; or a `since=<sequence>` query answered with only newer entries plus an explicit oldest
sequence (the client must then read that field, not compute it from a filtered list, or it prunes the whole buffer).
Harmless on a wired LAN; it matters for a client on Wi-Fi or a WAN with a long buffer. Both sides and both branches
change, with live checks; the parse skip above takes most of the addon's CPU share first.

#### The XMLTV parse leaves each channel's programme vector with spare capacity

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; memory, measured; tested side.**
`XmlTvParser::Parse()` appends each programme to its channel's `std::vector<EpgEntry>` (352 bytes an entry on 64-bit),
which grows by doubling, and `EnsureEpgLoaded()` swaps the result in whole, so the spare capacity stays for the guide's
lifetime: 63,104 slots for 45,103 entries in a synthetic guide. Counting programmes per channel first and reserving
exactly: retained 35.0 to 28.9 MB (45k entries) and 265 to 210 MB (327k), peak lower by 6 and 55 MB, parse 4%
slower; `shrink_to_fit()` after the loop gives the same retained size but no peak gain. Trap, confirmed: reserving every
counted channel up front creates an empty key for a channel whose programmes are all skipped, which the existing
"Skips a programme with an unparseable start/stop time" case catches; keep the counts in a side map and reserve on a
channel's first insert. Test: capacity equals size for every channel after a parse with valid and skipped programmes.

#### `EpgEntry` is 352 bytes, most of it inline strings few programmes use

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; memory, measured; optional.** After the
entry above the structs are about half of a large guide's memory. Step 1: drop `channelXmltvId`, which duplicates the
map key (rejected on 2026-11-22 without a number: 10 MB at 327k entries, 1.4 MB at 45k), 352 to 320 bytes. Step 2:
move `iconPath`, `cast`, `director` and `writer` to a side struct allocated only when one is set, 320 to 200 bytes.
327k entries: 210 to 200 to 176 MB. Data-dependent: the synthetic guide had icons on 30% of entries and no
credits, so a guide with credits on most would gain little. Touches the parser, one consumer block in
`PVRDispatcharr.cpp` (untested side) and about 50 test references; worth it only for large guides on memory-constrained
devices.

#### Dead and duplicated code left after earlier changes

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; dead code, each checked with a grep of
`src/`, `tests/glue/` and `tools/`; tested side.**
- `ReceiveTextMessage()`'s masked-frame branch (reading the mask key, `UnmaskPayload()`) cannot run:
  `IsValidServerFrame()` refuses every masked frame first. Delete the branch and the `maskKey` local; `UnmaskPayload()`
  is then used only by its own three tests (delete it or keep it; `CLOSED_ITEMS.md` cites it).
- `WriteCallback()` (`CurlCallbacks`), the unbounded sink: every caller moved to `BoundedWriteCallback()`, only two test
  cases use it, and removing it removes the one way back to an unbounded body. Comments and docs that cite it need
  rewording (`check_doc_refs.py` lists them).
- `FormatChannelNumberKey()` (`ChannelNumber`): tests only; a comment in `test_channel_renumbering.cpp` still says
  `GetEPGForChannel()` uses it.
- `PortableTimeGmSaturating()` (`TimeUtil.h`), a one-line alias of `SaturatingTimeGm()`; `LowerAscii()`
  (`SeriesRuleTextMatch.cpp`), a private copy of `StringUtil`'s `ToLower()`.
- `tools/build_kodi_repo.py`'s `asset_platform`: no caller anywhere.

About 60 lines of source and 25 of tests.

#### Two drift guards are missing from the cross-file checks

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; tests only.**
`test_settings_ids_sync.py` checks that every `settings.xml` label has a `strings.po` entry, but not the reverse; both
sweeps checked for unused ids by hand (109 defined, 109 used today; `src/` uses no localized string ids, which the test
should say). `test_version_sync.py` pins each plugin's `plugin.json` `version` to its `Plugin` class, but not `name`,
`description`, `author` or `help_url`, which are duplicated by hand and match today; `plugin.json` is the import preview
a user sees before trusting the plugin. Read the class body with `ast.literal_eval`, as the version check avoids
importing the plugin.

#### The live open probes the file server it has just heard from

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; one round trip; untested side.**
`OpenLiveTimeshiftStream()` sends a HEAD (`ProbeTimeshiftFileServer()`) after the first manifest to check the file
server's port is reachable, but with plugin 0.8.19 or later that manifest normally came from the file server's own
route, so the port has just answered. The comment above the probe still says the manifest "came back through
Dispatcharr's own port". Skip the probe when the route answered during this open, keep it on the action fallback, and
correct the comment. One HEAD and one connection fewer per Server-side channel open.

#### DispatcharrClient: finish the curl RAII conversion and narrow its public surface

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; structural; untested side.**
- `CurlEasyHandle` and `CurlHeaderList` are used only by `Head()` and `SendTimeshiftHeartbeat()`. Seven one-shot sites
  still pair init and cleanup by hand (`Request()`, `GetXmlTvGuide()`, `RunWarmHold()`, `FetchRawInProgressPlaylist()`,
  `ProbeSegmentByteSize()`, `OpenRecordingStream()`, `FetchLiveManifestRoute()`), and the in-progress read frees its
  header list on two separate paths. Use the holders there and `CurlHeaderList` at the three persistent-handle reads.
- The bounded-fetch failure text ("ran out of memory" / "exceeded the N MiB limit" / curl's error) is written out three
  times: a pure `DescribeBoundedFetchFailure` function beside `BoundedStringSink`, with a Catch2 case. The messages must
  stay word for word (grep `docs/`).
- `InvalidateAccessTokenIfCurrent()`, `LiveTimeshiftAccessToken()`, `ReleaseWarmHold()` and `SendTimeshiftHeartbeat()`
  are public with no caller outside the class; `FirstAvailableLiveByteOffset()` is public but needs the private
  `m_liveStateMutex` (the glue driver's unlocked call, under "Fix known").

About 25 lines fewer and no early return that can leak a handle or a list.

#### PVRDispatcharr: the per-kind timer methods keep an early-return shape most cannot use

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; structural; untested side.** A follow-up to
the 2026-11-26 move-only `UpdateTimer` split.
- Eight of the nine per-kind methods return `std::optional<PVR_ERROR>` but always `std::nullopt`; only
  `UpdateOneTimeTimer()` answers early. They can return `bool` (today's `ok`), and `AddTimer()`/`DeleteTimer()` lose an
  unreachable `if (early)` and the uninitialised `bool ok;` each override declares.
- Carried over from the 2026-11-22 sweep's split: the channel lookup plus `ResolveSeriesRuleTvgId()` is written twice,
  `ShouldReplaceSeriesRuleOnEdit()` is evaluated twice with the same arguments in `UpdateSeriesTimer()`, and three
  locals copy fields of a rule that is itself copied whole.
- Optional: the series-rule edit and delete decision ladders (`UpdateSeriesTimer()`, `DeleteSeriesTimer()`) compose
  tested predicates inline; `DecideSeriesRuleDelete`/`PlanSeriesRuleEdit` functions in `TimerIdentity.h`, beside
  `DecideDeleteTimerAction()`, would give the order Catch2 tables. The glue `functional` scenarios already cover the
  cases, and each refusal's notification text must map over exactly.

About 25 lines; no speed change.

#### `GetStreamTimes()` builds the live buffer's times from four separately locked calls

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; consistency; untested side; low value.**
`IsLiveTimeshiftStreamOpen()`, `GetLiveTimeshiftStreamWallClockAnchor()`, `GetLiveTimeshiftStreamBeginMs()` and
`GetLiveTimeshiftStreamDurationMs()` each lock on their own, the last after polling the manifest, so `PTSBegin` can lag
one poll behind `PTSEnd`, and a stream closing between the calls gives a real anchor with zero begin and end and
`NO_ERROR`. One `GetLiveTimeshiftStreamTimes` call that polls once and fills all three under one lock, like
`GetRecordedStreamTimes()`. No symptom found; needs a Server-side seek-bar live check.

#### Small leftovers to fold into a later change, not worth a change alone

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; low value.**
- `recording_edl`'s `_prune_empty_directories()` walks with `rglob("*")` and descends into dotted staging directories,
  and `_count_ts_segments()` stats every file: a `scandir` walk that prunes dot directories is about 10x faster
  (0.63 to 0.07 s for a 3,000-recording tree with two 10,000-segment staging dirs; 40,000 segments 0.35 to 0.02 s), but
  linear and sub-second on local disk, on the destructive path, and it needs a version bump. Edge to pin: a symlink to
  an empty directory is an `rmdir` error today and would be skipped silently with `follow_symlinks=False`.
- `ci_build_needed.decide()` has no production caller; `main()` inlines the same expression, so ten test assertions go
  through a copy. A shared `group_needed` helper (keeping "unclear builds everything" pinned).
- `timeshift_buffer`'s `attach` and `drop_viewer` closures are the last viewer-list mutations not extracted as pure
  functions; trap: clear the stop mark before `_apply_heartbeat()`.
- `tests/glue/README.md` says the fake's knobs are documented at the top of `fake_dispatcharr.py`; the header covers 3
  of 63, and 12 are by-hand fault inputs no script uses. Reword the sentence or add a one-line-per-knob table.
