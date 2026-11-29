*(The project's running punch-list -- not part of the "confirmed live" API_NOTES.md family of docs. New items go under **Open**, in whichever category fits; when one is resolved, move it to [CLOSED_ITEMS.md](CLOSED_ITEMS.md) with a short note of how it was confirmed, rather than deleting it -- the closed entries are the record of what was tried and why. This file holds only what is still open, so it stays readable in one sitting; the history is there. A citation of this file for an item that is resolved (`docs/OPEN_ITEMS.md` in a code comment or an older doc) means that item's entry in `CLOSED_ITEMS.md`. The 1.0-era release-checklist history this file used to keep was removed once `1.0` stopped being a near-term target (see `CLAUDE.md`'s versioning note); it's preserved in git history.)*

# Open items

## Status at a glance

**48 open, 482 closed.** The closed entries are in [CLOSED_ITEMS.md](CLOSED_ITEMS.md), each with when and how it was
confirmed. The open ones came from:

- Two from the 2026-10-10 Tvheadend addon comparison ([PVR_HTS_COMPARISON.md](PVR_HTS_COMPARISON.md)); nothing is left
  from the same day's review of Dispatcharr and its plugin catalogue ([DISPATCHARR_SOURCE_REVIEW.md](DISPATCHARR_SOURCE_REVIEW.md)).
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
- Eleven from the 2026-11-28 bug and hardening sweep (six read-only reviews by area against Dispatcharr 0.34.1's source,
  every finding checked against the code before it was filed, all LOW).
- Eleven from the 2026-11-28 security audit sweep (five read-only reviews by attack surface against Dispatcharr
  0.34.1's source, every finding checked against the code before it was filed, all LOW).
- Two from the 2026-11-29 documentation sweep, neither a documentation finding (those were all fixed the same day): a
  tooling hazard a reviewer ran into, and a lock in `timeshift_buffer` that its follow-up on Dispatcharr 0.34's workers
  found held across file reads.
- One from the 2026-11-29 live check of a Streamer-role account: the addon reports it connected and shows nothing.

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
2026-11-24 as well, and the CI speed sweeps of 2026-11-27 and 2026-11-28 left nothing open either, and the 2026-11-29 documentation sweep left only its two non-documentation items
(six read-only reviews by area, 68 findings, all LOW or MEDIUM, fixed the same day).

| Section | Entries |
|---|---|
| Open: Needs a live check | 2 |
| Open: Fix known, not yet done | 15 |
| Open: Architectural / concurrency | 0 |
| Open: Design decision needed | 1 |
| Open: Release, CI and manual testing | 4 |
| Open: Upstream (Dispatcharr) or documentation accuracy | 6 |
| Open: Known gaps, deliberately deferred | 2 |
| Open: Tooling (tools/) | 4 |
| Open: Refactoring and optimization | 14 |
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
below). Server-side mode already reads the way the reporter describes: every read is its own request to the plugin's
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

#### Dispatcharr 0.34 answers HEAD on a live stream with 200, and the Kodi 22 warm-up was designed around 405

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW; needs a wire capture on Kodi 22; `Piers` only.**
The warm-up in `StreamWarmUp.h` (Off and Local modes) answers the sequence captured on 0.33: Kodi 22 sends a HEAD (405),
then a probe GET with `?mimetype=` that starts the channel, then the real GET, which was answered 503. Since 0.34.0 the
live proxy answers HEAD with 200 and the output container's Content-Type, without registering a client or opening
upstream (`stream_ts()` in `apps/proxy/live_proxy/views.py` in 0.34.1; its changelog says "previously returned 405").
Whether Kodi 22 still sends the probe GET after a 200 HEAD, and so whether the warm-up is still needed and still enough,
is unknown. The comment in `StreamWarmUp.h`, the glue fake's `proxy_stream` (HEAD 405 "as measured") and the closed
entry "Kodi 22: the first attempt to play a channel nobody is watching failed in Off mode (HTTP 503)" still describe
0.33; the fake is stricter than the server here, so no scenario passes that would fail live. Also, `API_NOTES.md` has
sections for 0.32.0 and 0.33.0 but none for 0.34, though the README says the addon is verified against 0.34.1. To do:
capture a cold first play on Kodi 22 against 0.34.1, then correct the comment and the fake (HEAD 200 `video/mp2t`), and
add a 0.34 section to `API_NOTES.md`. Material for that section, read in 0.34.1's source during the 2026-11-29
documentation sweep: list and retrieve on channels, channel groups and core settings need `IsStandardUser`
(`user_level >= 1`, `apps/accounts/permissions.py`), so a Streamer account gets nothing with any credential; the XMLTV
export's past-days cap and defaults are a server policy (`epg_settings.epg_history_max_days`, `epg_default_prev_days`,
`epg_default_days`); the `updates` socket withholds `ADMIN_ONLY_UPDATE_TYPES` (stats and plugin-task messages,
`dispatcharr/consumers.py`) from non-admins, none of them the recording or refresh events the addon follows;
recordings list and retrieve need `IsDVRViewer` and are scoped to the channels the user may reach
(`recordings_queryset_for_user()`, `apps/channels/dvr_access.py`); `/swagger/` is a permanent redirect to
`/api/swagger/`; and, from the other 2026-11-28 entries, HEAD 200 on the live proxy, the `api_key_auth` failed-key
throttle, and plugin actions running as Celery tasks with a 500 for a plugin's own error.

### Fix known, not yet done

#### The glue stream driver reads the first available byte offset without the client's state lock

**Opened 2026-11-28, from the 2026-11-28 refactoring and optimization sweep; LOW, test harness only.** The chaos
seeker in `tests/glue/stream_driver.cpp` calls `cl.FirstAvailableLiveByteOffset()`, which walks
`m_liveTimeshiftStream.segments` and is documented as needing `m_liveStateMutex` held, a private member no outside
caller can take. A manifest refresh on another thread appends to and prunes that list, so the call is a data race in
the harness (not in the addon, whose two callers hold the lock). Not run under the glue harness's TSan build. Fix: make
the method private and give the driver a locked accessor (see the DispatcharrClient tidy entry under "Refactoring and
optimization").

#### A background thread can write `settings_redelivery` while the PVR instance is being destroyed

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW; untested side, reproduced in the glue harness.**
The task `RequestSettingsRedelivery()` starts checks `m_shuttingDown` only inside its wait loop. Once Kodi has asked for
the backend properties it runs `RunSettingsSyncs()` (network requests, when a sync is still owed) and then writes
`settings_redelivery`, checking only `m_restartRequested`. A destroy that starts in that window (Kodi exiting, the addon
disabled or updated, the PVR manager stopping the client) aborts the requests, so `RunSettingsSyncs()` returns at once
and the write lands on a thread the destructor is joining. That breaks `PVRDispatcharr.h`'s promise that no setting is
written once the instance is being replaced or shut down, and it is the same kind of write as the one behind the closed
entry "Kodi 22 crashes when the addon restarts after a change of server address" (`CLOSED_ITEMS.md`): Kodi's
`set_setting_string()` checks the active settings dialog first. It needs a save missed during construction, and the
window is as long as the syncs take: milliseconds against a fast server, up to the request timeouts against a slow one.
Reproduced with a scratch glue scenario under TSan (instance created with its writes held, re-delivery requested, the
fake slowed so the zone sync makes a real request, the instance deleted 1.6 s later): the setting was written during the
destroy. `Omega`'s task writes straight after its wait loop with no request in between, so this is `Piers` only. Fix:
check `m_shuttingDown` immediately before the write, and add the scenario to `tests/glue`.

#### A 429 from Dispatcharr's failed-API-key limit ends a recording read, and a refused key can trip the limit

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW; the classification is unit-testable, the pacing
needs a glue scenario.** Since 0.33.0 Dispatcharr counts each refused `X-API-Key` against the client IP
(`apps/accounts/authentication.py` and `throttling.py`, `api_key_auth` at 10/minute, read in the 0.34.1 source). Once
ten are on record within a minute, every request from that IP that carries an `X-API-Key` answers 429 until the window
clears, a valid key included, since the limit is checked before the key is looked up; the failure that trips the limit
writes one `login_failed` system event and an admin notice. The addon does not know about it. (a) `IsTransientReadFailure()` does not count 429, and
`ClassifyRecordingReadResponse()`/`ClassifyInProgressSegmentResponse()` class it as permanent, so a recording or
in-progress read from an affected IP ends with "This recording can't be read from Dispatcharr any more" after about 3 s,
though the limit lifts within a minute. (b) When the stored key is refused and `ObtainApiKey()` cannot recover it
because the account's login is refused too (the account deactivated, or the password and key changed together), each
read sends the stale key once, gets 401 and answers -1, and Kodi retries at once (about 7.8 a second, measured live
earlier): ten failures in under 2 s, locking out every API-key client behind the same source IP, such as other Kodi
boxes behind one router. A scratch glue scenario sent 74 refused requests in 3 s; the lockout itself is from the source,
since the glue fake does not implement the limit. Fix: treat 429 on the `X-API-Key` paths as transient within the
existing in-call budget; after a 401 whose key recovery failed, do not send the same key again for a short cooldown;
record the limit in `API_NOTES.md`.

#### `recording_edl` 0.2.4's sidecar scrub can delete a new recording's EDL

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW; unit-testable.** 0.2.4 made
`_scrub_orphaned_recording_sidecars()` list each directory once and judge every sidecar from that listing (the closed
entry "`recording_edl`'s orphaned-sidecar scrub re-lists the directory for every sidecar"), but it now removes the
orphans only after walking the whole root and re-checks nothing but `path.is_file()`; 0.2.3 listed the sidecar's
directory again just before each removal. When a deleted recording left `S01E05.edl` and a new recording of the same
episode reuses the name, the walk can list the directory before the new `.mkv` exists (it appears only at the
post-recording remux), and if the remux and comskip finish before the removal pass, the new recording's fresh EDL is
deleted: mark mode loses its markers, and cut mode can fail with `edl_not_found`. It needs a stale same-named sidecar
and a walk slower than a comskip run (0.07-0.1 s on a local disk), so realistically a slow network share. Confirmed with
a scratch repro: 0.2.4 removes the live recording's EDL, 0.2.3 does not. Fix: list a directory again and re-apply
`_orphaned_sidecar_names()` just before removing its orphans, which keeps the scan linear.

#### `timeshift_buffer`'s file server drops the connection on an over-long file name

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW; unit-testable (the `served` fixture in
`tests/test_http_handler.py`).** For a request carrying the buffer's valid token and a path component too long for the
file system (`/<uuid>/<300 characters>`, or the same under a segment path), `_resolve_and_authorize()` calls
`target.is_file()`, which raises `OSError` (ENAMETOOLONG). Nothing catches it, so the handler's `handle_error()` logs a
full traceback at error level and the client gets no response instead of a 404. Without a valid token the request is
refused before that line, so this is log noise and a missing 404 for an authenticated viewer only. Found by a fuzzer
driving the real handler over a loopback socket, under Python 3.12 (Dispatcharr 0.34.1 ships 3.13, not checked). Fix:
check `_is_servable_name(target.name)` before `target.is_file()`, and answer 404 on an `OSError` there.

#### `timeshift_buffer` leaves a new ffmpeg untracked when the state write after its spawn fails

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW; unit-testable; from reading the code, not
reproduced.** `_start_buffer_locked()` re-checks the start locks after spawning ffmpeg and stops it if the check raises
or the locks are gone (its comment says a failing check is treated that way because the state write would most likely
fail too), but the `_set_buffer_state()` call after it is unguarded: a Redis error there propagates out of the action
with ffmpeg still running, holding its upstream connection, and no Redis state for it. Bounded: the owner file exists,
so the next `start_buffer` for that channel reaps it, or the orphan scrub does after 300 s if a reaper is alive; until
then it writes segments that nothing sweeps. No test makes the write raise on this path. Fix: wrap the write like the
check above it, stopping ffmpeg and re-raising.

#### `timeshift_buffer`'s stream-switch restart thread never closes its database connection

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW; the effect is live-only, the call can be pinned
by a unit test; from reading the code.** The thread `_start_stream_switch_restart()` starts reads the database (the
account's stream limit, the redirect check and a `User` lookup on the way to `_start_ffmpeg()`) and never calls
`_close_thread_db_connections()`, which the file server's request threads were given for exactly this reason. On 0.34.1,
whose Celery workers use Django's standard PostgreSQL backend, each restart leaves one idle Postgres connection until
the finished thread's connection is garbage collected: one per stream switch, so small. Fix:
`_close_thread_db_connections()` in a `finally` in the thread's `run()`.

#### Four behaviours in the series-rule, staleness and time zone helpers are not pinned by a test

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW, test coverage only; no bug.** Mutation testing of
the pure-logic code changed since the 2026-11-21 sweep (71 mutants, each run against the whole Catch2 suite: 60 killed,
7 of the 11 survivors equivalent) left four changes no test notices. In `SeriesRuleTextMatch.cpp`: accepting only
one-digit placeholder keys (no test has more than ten quoted phrases, so the eleventh phrase onward could stop expanding
unnoticed), and dropping the leading-zero rule (a `P01` after a phrase would then be declined, though the server
evaluates it). In `Staleness.h`: `ChooseInProgressRefreshInterval()`'s 30,000 ms near-the-end threshold changed from `<`
to `<=` (`TEST_COVERAGE.md` says both sides of the threshold are pinned, but the boundary itself is not). In
`TimeZoneUtil.cpp`: `NthWeekdayOfMonth()` broken for years after 2037 (`WeekdayOfCivilDate()` is pinned past 2038, but
no `ComputeKnownZoneOffsetMinutes()` case uses a later date, the path the shared-helpers refactor moved off `timegm()`).
The code itself is right: 0 disagreements with 0.34.1's `parse_text_query` in 180,000 random pairs of up to 22 phrases.
Fix: four test rows (an eleven-phrase query, a `P01` control, the exact 30,000 ms boundary, and a US/Canada zone's
offsets in summer and winter of a year after 2037).

#### A deeply nested core-settings or current-user answer overflows the stack again

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; unit-testable, plus a glue scenario.** The closed entry "Deeply nested
`custom_properties` could overflow the stack on Android" (2026-10-19) removed every deep copy of a server subtree,
because nlohmann parses and destroys any depth iteratively but its copy constructor recurses once per level. It left
only the copy of a settings row's `value`, which only a Dispatcharr admin can write. `GetReusableAnswer()`, added when
the core settings and the current user were first read once at startup, deep-copies the whole parsed answer into its
`ReusableJson` memo and copies it out again on reuse, so the copy is back for `FindCoreSettingsRow()` and the three
`/api/accounts/users/me/` readers, and for any nesting, not just a value Dispatcharr can store. A server or a MITM on a
plain-HTTP setup that answers either endpoint with `[[[[...]]]]` crashes Kodi on every connect until the addon is
disabled. Reproduced in a scratch glue scenario with a hostile fake: depth 200,000 gave an AddressSanitizer
stack-overflow in nlohmann's copy constructor for both endpoints, and a plain -O1 build crashed at depth 20,000 on a
1 MiB stack (about 40 KB of body), while the same body on the channel and recording lists ran clean. The 2026-10-19
regression tests do not reach `GetReusableAnswer()`. Fix: move the parsed answer into the `shared_ptr` and give callers
the pointer or a const reference, and bound the depth at parse time in `ParseJsonResponseBody()` with nlohmann's parser
callback, discarding only a too-deep subtree (so one deep value does not empty a whole list, the 2026-10-19 entry's
objection to a cap), since the DVR settings PATCH still copies and dumps a row's value. Test with `RunOnSmallStack`.

#### A guide programme's icon reaches Kodi with any scheme

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; unit-testable (`tests/test_xmltv_parser.cpp`).** `XmlTvParser::Parse()` copies a
programme's `<icon src>` unchanged into `iconPath`, which `GetEPGForChannel()` hands to Kodi as the guide entry's
artwork, while a recording's `poster_url` is kept only when it is an `http(s)` address (the closed entry on the
recording artwork fields). Dispatcharr 0.34.1 stores the XMLTV provider's value verbatim (`apps/epg/tasks.py`) and
re-emits it in `/output/epg` with only HTML escaping (`apps/output/epg.py`), so a hostile or compromised EPG source, or a
MITM on a plain-HTTP XMLTV feed upstream of Dispatcharr, chooses the path. Kodi wraps it as an image URL and opens it
through its own file layer, which also serves `smb://`, `nfs://`, `ftp://`, `dav://`, `zip://`, `special://` and local
paths, so showing the guide makes the Kodi machine connect to a host and protocol the provider chose. On Windows,
`smb://` and UNC paths go through the system's SMB client, which can offer the logged-in user's NTLM credentials to the
attacker's host. Confirmed: a scratch repro shows the real parser returning six such paths unchanged; the Dispatcharr
side from its source; the Kodi side read from its source only (`PVRCachedImage.cpp`, `TextureCacheJob.cpp`,
`FileFactory.cpp`), not run on a device. `plugin://` paths are not executed this way. Fix: keep `iconPath` only when it
starts with `http://` or `https://`, as for posters.

#### `recording_edl`'s sidecar scrub follows a symlinked scan root, and a directory swapped for a symlink mid-scrub

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; upper end; unit-testable.** `_resolve_scan_root()` refuses the recordings root and its
ancestors by comparing normalized path text, never the real path, and the walks follow a scan root that is a symlink.
`_scrub_orphaned_recording_sidecars()` lists the whole root before removing anything, and both removal passes remove
by path name, so every parent component is resolved again at removal time. Someone who can write to the recordings
library but has no Dispatcharr account (a shared NFS/SMB export, another container mounting it) can (a) replace a
show's top-level directory with a symlink to elsewhere, including back to the recordings root itself, which gets past
the "never the bare root" rule the README states; or (b) plant same-named directories or orphan sidecars plus decoys,
and swap a directory for a symlink once the decoys start disappearing. The next "Scrub Orphaned EDL/Logo Files" an admin
runs then removes empty directories and sidecars with no same-stem sibling wherever the link points, as Dispatcharr's
user, which in the all-in-one image is also Postgres's (`/data/db` sits beside `/data/recordings`). Removal only; no
read or code execution. Confirmed with four scratch repros (the symlinked root, the symlink to the bare root, and both
swaps). The open entry "`recording_edl` 0.2.4's sidecar scrub can delete a new recording's EDL" is the same window
without an attacker; listing again before removing narrows both but closes neither. Fix: resolve each scan root once
with `os.path.realpath()` and apply the root and ancestor refusal to the result, then walk and remove through directory
file descriptors (`O_DIRECTORY | O_NOFOLLOW` per component, `unlink`/`rmdir` with `dir_fd`), listing the open directory
again just before removing from it. The `get_edl` check-then-open has the same shape (only lines that parse as numbers
come back, so nothing leaks in practice); open what `realpath()` returned with `O_NOFOLLOW` in the same change. Then
correct the README's scrub row.

#### A DVR-manage account can point `get_edl` at another recording's EDL and write lines into the log

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; unit-testable.** On 0.34.1 a recording's update serializer
(`apps/channels/serializers.py`) strips only `file_path`, `_hls_dir`, `file_name`, `file_url` and `output_file_url`
from a client's `custom_properties`, so a non-admin account with DVR manage access can still set `comskip.edl` on a
recording it can edit. `_edl_path_for()` accepts any `*.edl` name without a separator or `..`, so (a) naming a sibling
episode's EDL in the same directory makes an admin's Kodi skip, or in cut mode cut, by another recording's markers, and
(b) a name with a newline in it is written raw into Dispatcharr's log by the `get_edl` warnings and echoed in the
action's message, forging log lines. Confirmed with a scratch repro and the serializer source, not against a live
server. The comment above `_MAX_EDL_BYTES` and the closed entry on `get_edl` reading whatever file `custom_properties`
named say a DVR-manage account can also write the recording's file path; on 0.34.1 only the EDL name is writable (the
confinement is still right for older servers). Fix: require the name to equal the recording file's stem plus `.edl`,
which is all comskip writes; log names with `%r`; correct the comment.

#### The response size caps bound the bytes read, not the memory the parse builds

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; unit-testable.** `kMaxJsonResponseBytes` (128 MiB on 64-bit) and
`kMaxXmlTvResponseBytes` (512 MiB) were sized against body size only. Measured in a scratch build: a 32 MiB JSON body of
empty arrays parses to 548 MiB resident (17 times), and a 64 MiB guide of minimal entries peaks at 612 MiB (about 10
times, pugixml's nodes plus a 352-byte `EpgEntry` each). At the caps that extrapolates to about 2.2 GiB and 4.8 GiB, more
than many Kodi boxes have, repeatable at every refresh. `std::bad_alloc` is caught on both paths, but on 64-bit Linux and
Android with overcommit the out-of-memory killer is likely to act first (not run). It needs the server or a MITM on a
plain-HTTP setup to send the full bytes, since compressed answers are not accepted. Fix: cap what is built, not only
what is read: stop the XMLTV loop at an entry count, and/or lower the 64-bit caps to a small multiple of the largest
real answer measured; for JSON the depth callback above can also count elements.

#### The API key setting is shown in clear text

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; the look is live-only, the settings cross-file test could pin it.** `api_key` in
`resources/settings.xml` is an edit control without `<hidden>true</hidden>`, while `password` is masked. On 0.34.1 an
API key authenticates the whole API for its user, is stored in plain text on the server and stays valid until
regenerated (`apps/accounts/authentication.py`, `api_views.py`), and Server-side timeshift needs an admin account, so the
key on that settings page (Advanced level) and in any screenshot of it is an admin credential that does not expire.
Confirmed by reading the file. Fix: add `<hidden>true</hidden>`; the cost is that a pasted key can no longer be checked
by eye.

#### A Streamer-role account is reported as connected and shows an empty channel list with no explanation

**Opened 2026-11-29, from a live check of a disposable Streamer-role account against Dispatcharr 0.34.1; LOW; the
classification is unit-testable, the user-facing result needs a live check.** On 0.34.1 a Streamer (`user_level` 0)
logs in normally (`/api/accounts/token/` answers 200 with tokens), but every list the addon needs is refused: channels,
channel groups and core settings need `IsStandardUser` (`apps/accounts/permissions.py`, `permission_classes_by_action`,
level 1 or above) whichever credential is sent, and the recordings list answers 403 too; only `users/me`, `api-keys` and
`version` answer. The addon reads the login as success, generates an API key for the account (it has none, and the
Streamer may create one), tells Kodi the connection is connected, and logs `failed to load channels: Dispatcharr returned
HTTP 403` (plus 403s for recordings, DVR padding, the system time zone and the catch-up switch) on every one-minute
retry. Kodi shows no channels, no recordings and no notice, so the user cannot tell an unusable account from an empty
server. Seen on the Kodi 21 build (0.13.5); `Piers` has the same path: `PVR_CONNECTION_STATE_ACCESS_DENIED` is reported
only for a refused login or token refresh (`ReportForAuthFailure()`, `src/ConnectionReport.cpp`), never for a 403 on a
data endpoint after a good login. Fix: treat a 403 on the channel list after a successful login (or `users/me`'s
`user_level` 0, read at startup already for the admin check) as access denied, report `ACCESS_DENIED` to Kodi, queue
one notification saying the account's role cannot read channels and to use a regular or admin account, and skip the API
key generation for such an account. README's account paragraph says the same in user terms since this check.

### Architectural / concurrency

None open.

### Design decision needed

#### The file server's access token travels in the query string

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; design trade-off; the change would be on the untested side.** `timeshift_buffer`'s
per-buffer token is strong (`secrets.token_urlsafe(24)`, compared with `secrets.compare_digest()`) and the plugin writes
`token=REDACTED` in its own logs, but it rides as `?token=` on every request (`_check_access_token()`), and the addon's
leg to the file server is always plain HTTP, even with HTTPS on (`docs/TIMESHIFT.md`). A reverse proxy's access log in
front of the port, or a MITM on the LAN, therefore sees it, which gives read-only access to that one channel's segments
for the life of the buffer; there is no path escape and buffer A's token does not open buffer B. Confirmed from the code
and a scratch run of the server. Decide whether to move the token to a request header (the addon controls both ends, so
it is a coordinated plugin and addon change, verified live) or keep the query string and say so in the README.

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

#### The glue CI script reports "all glue scenarios passed" when a scenario left no result

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW; CI logic, a pytest with a stub `run.sh` could pin
it.** `tests/glue/ci.sh` counts `FAIL` lines in the result files that exist and never compares their number with the
scenarios started, and `RES=$(mktemp -d)` is unchecked. A scenario whose background shell dies before its `mv` (killed,
or a full temp directory) leaves no file: the script exits 0, and `show_finished` stops printing at the gap, so later
results, FAIL details included, are never shown. If `mktemp` fails, every write goes to `/N.tmp` and the script exits 0
whatever failed. Confirmed on a copy with a stub `run.sh`: one shell killed gave exit 0 with 47 of 120 results printed;
a missing `TMPDIR` with every scenario failing gave exit 0. Fix: `RES=$(mktemp -d) || exit 1`; after `wait`, fail unless
the number of result files equals the number started, and print every result that exists.

#### The Kodi repository checks nothing per zip, so its index alone decides what Kodi installs

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; the tool side is unit-testable, Kodi's behaviour is live-only.** All three `<dir>`
entries in the repository addon's `addon.xml.in` set `<hashes>false</hashes>`, and the index's `.sha256` comes from the
same site as the index, so it catches corruption, not tampering. Read in the Kodi 22 source (`addons/Repository.cpp`,
`AddonInstaller.cpp`, `AddonInfoBuilder.cpp`): with hashes off a downloaded zip gets no digest check, a zip's URL is the
datadir joined with the index's `<path>`, and the only containment check is a string prefix against the datadir, which
a `..` in the path gets past once libcurl collapses it. So whoever can push the `gh-pages` branch, or serve the
`github.io` name after an account rename, can publish a higher version whose path points at any zip, including a new
repository addon, and Kodi's default auto-update installs it; and a swapped release asset alone goes unnoticed because
no hash is published. Today `gh-pages` write and release write are the same GitHub permission, so this adds no new
attacker. The `..` step is from reading the source, not run. Fix (hardening): `<hashes>sha256</hashes>` with a
`.sha256` per zip written by `build_kodi_repo.py` (catches a swapped asset, not a `gh-pages` writer), refuse `..` in any
path it writes, and protect `gh-pages` on GitHub (no force-push, restricted pushers).

#### Unchecked: whether the forge honours the workflow's read-only `permissions:` block

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; needs a check on the forge; from reading the workflow.** `build.yml` sets `contents:
read` and `actions: read` for every job, which makes the job token read-only on GitHub. Whether the primary forge's
Actions honours a workflow `permissions:` block depends on its version; if it does not, the token the `changes` step
gets as `CI_TOKEN` is write-capable for runs of this repository's own branches. The exposure is small (that step runs
only standard-library Python and git, and every checkout sets `persist-credentials: false`), but worth one look at the
token's real scope, for example by having a throwaway branch's run try a harmless write with it.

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

#### Dispatcharr's own DVR and M3U output follow a non-MPEG-TS Default Output Format

**Opened 2026-10-25, from the review of Dispatcharr 0.33.0; read in the `v0.33.0` source, not run.** For a request that
names no `output_format` and has no per-user override, `_resolve_output_format()` (`apps/proxy/live_proxy/views.py`)
falls back to Settings → Stream Settings → Default Output Format. Dispatcharr's own DVR builds its capture URL without
one (`_dvr_capture_url()`, `apps/channels/tasks.py`: `/proxy/ts/stream/<uuid>`, plus `?output_profile=` when set), and
the M3U output adds `output_format` to its stream URLs only
when the playlist request itself carried one (`apps/output/views.py`). So a server set to HLS hands its own recorder a
redirect to an HLS playlist and set to fMP4 hands it MP4 fragments; what ffmpeg then records was not checked. (The HDHR lineup did the
same in 0.33.0; 0.34.0 gave it its own HDHR Default Output Format, MPEG-TS unless set to System Default,
`apps/hdhr/api_views.py` and `CoreSettings.get_hdhr_output_format()`. The DVR and M3U halves were re-read in the
0.34.1 source on 2026-11-29 and still hold.) Not this addon's bug: the addon and `timeshift_buffer` ask for `mpegts` since
`CLOSED_ITEMS.md`'s "Pin the live proxy's output format to MPEG-TS". Worth reporting to Dispatcharr (the DVR half) once seen: on a
server nobody else uses (the setting is server-wide), set Default Output Format to HLS, record a
short programme, and check the file.

#### `SECURITY.md` and the plugin docs understate what the plugins expose

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; documentation only.** `SECURITY.md`'s scope says the two plugins are "exposed over
Dispatcharr's own plugin `run/` HTTP API" and frames the attacker as a caller with API access. `timeshift_buffer` also
listens on its own published port (9192 by default), reachable with no Dispatcharr account, and `recording_edl`'s real
exposure is the recordings library it walks (see the scrub entry under "Fix known"). Also, on 0.34.1 any Standard
(non-admin) user can read both plugins' saved settings through `GET /api/plugins/plugins/` (the plugin views' read
permission, `apps/plugins/api_views.py`); nothing secret is stored there today (storage path, port, internal URL, test
channel and recording), while running, configuring and importing a plugin are admin-only, as the READMEs say. And the
`timeshift_buffer` README does not say that the addon's leg to the file server stays plain HTTP when the addon's HTTPS
setting is on. Confirmed from the Dispatcharr 0.34.1 source and the docs. Fix: name the file server port and the
filesystem in `SECURITY.md`'s scope, note in `docs/TIMESHIFT.md` that plugin settings are readable by Standard users
(so a credential must never go in one, such as in `internal_base_url`), and add the plain-HTTP note to the README.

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
assumption: partially hardened, not fully" section covers the instance tracking and the recorded-stream slot; the API-key
persistence settings and the recurring rule tag assume one instance too. Worth doing only if someone runs two Dispatcharr servers, or wants two accounts (admin for the companion
plugins, non-admin otherwise) against one server from one Kodi; the migration step and the per-instance settings
handling in `OnAddonSettingChanged()` are the work. Not started.

### Tooling (tools/)

#### The release gate does not check which Kodi an addon zip was built against, or its resource files

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW; unit-testable.** `check_release_zip.py`'s
`_addon_contents()` checks only the id, version and library kind of each addon zip. A hand-built zip (macOS, either
Android ABI, CoreELEC) built against a Kodi tree other than the pinned commit and declaring `kodi.binary.global.main`
2.0.4, which Kodi 22 RC1 refuses (the Kodi 22 entry under "Release, CI and manual testing"), passes; so does one built
against the other Kodi line (PVR API 8.x), which `build_kodi_repo.py` catches only after the assets are published; and
so does one whose `resources/settings.xml` or `strings.po` differs from the tag's (a dirty tree, or the export-the-tag
step skipped), while the plugin zips are held to the tag's tree byte for byte. Confirmed with a probe over a full
eight-zip test set built with the repo's own test helpers. A check is feasible: on the `0.14.5-Piers` zips all six addon
zips declare the same four `kodi.binary.*` versions, and the resource files match the tag's in five and differ only by
CRLF in the Windows zip. Fix: with `--expect-release`, require all six addon zips to declare identical `kodi.binary.*`
imports and the branch's PVR major, and compare each file under `pvr.dispatcharr-unofficial/resources/` with the tag's
after folding CRLF.

#### The CI skip for a commit that passed a pull-request run accepts any pull request's run

**Opened 2026-11-28, from the 2026-11-28 bug and hardening sweep; LOW; hardening, unit-testable; from reading the
code.** `passed_pull_request_run()` in `tools/ci_build_needed.py` skips a branch push when any successful pull-request
run of the same commit exists, on the premise that it diffed the same base. That holds only when the pull request
targeted the pushed branch and ran every job. A fork's pull request skips `build-windows` by design and still concludes
success, so fast-forwarding its head onto the branch would leave Windows unbuilt until the tag (the hazard `CLAUDE.md`
names for `[skip ci]`); a pull request based on another feature branch diffed only the top of the stack, possibly docs
only. Neither happens in today's workflow (a fork's pull request is squashed to a new commit, and there are no stacked
pull requests). Fix: also require the run's pull request to target the pushed branch and come from this repository
(`pull_requests[].base.ref` and the head repository, where the forge returns them), and otherwise not skip.

#### `build_kodi_repo.py` and the release gate accept plain-HTTP repository URLs

**Opened 2026-11-28, from the 2026-11-28 security audit sweep; LOW; unit-testable.** `fill_template()` accepts `https?://` for the site and download URLs,
and `check_release_zip.py` does not look at the repository addon's URLs, so a `--site-url http://...` left over from a
local test produces a repository zip whose index, checksum and datadir are plain HTTP, and the gate passes it. With
hashes off (the Kodi repository entry under "Release, CI and manual testing") a MITM on a user's network could then
install native code; Kodi only logs a warning. Confirmed: built with `http://` site and download URLs on
`example.invalid`, the zip's `addon.xml` held 11 plain-HTTP URLs and the gate printed "1 zip(s) clean". Fix: require
`https://` in `fill_template()` unless an explicit flag for local tests is passed, and have the gate fail a repository
zip that names an `http://` URL.

#### `gen_unicode_tables.py` rewrites the committed tables when given any argument but `--check`

**Opened 2026-11-29, from the 2026-11-29 documentation sweep; LOW; unit-testable.** `main()` looks only for
`--check` in `sys.argv[1:]` and otherwise regenerates `src/UnicodeTables.inc`, so `--help`, a mistyped `--chek` or any
other argument rewrites a committed source file instead of printing usage or refusing. Found when a reviewer ran
`python3 tools/gen_unicode_tables.py --help` as a help probe: on this workspace's glibc the output was byte-identical,
so only the file's mtime changed, but on a machine whose glibc has different Unicode data it would silently replace the
tables (no message says the file changed). Fix: parse arguments with `argparse` (`--check`, and `--write` or no
argument for the rewrite), so an unknown argument exits 2 with usage and `--help` prints the docstring's usage; a
`tools/tests/` test can pin that `--help` and an unknown flag leave the output path untouched (point `OUTPUT` at a
temporary file).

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
offsets, `TEST_COVERAGE.md` cites `_manifest_offsets` once, the `_get_live_manifest` docstring's byte-addressable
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

#### `timeshift_buffer` reads the playlist and stats segments while holding the one manifest lock

**Opened 2026-11-29, from the 2026-11-29 documentation sweep's follow-up on Dispatcharr 0.34's workers; optimization,
not measured on 0.34; unit-testable.** `_get_live_manifest()` holds the process-wide `_manifest_cache_lock` for its
whole cache check and, on a miss, for the rebuild: it reads `live.m3u8` (`_listed_segments()`) and `stat()`s every
listed segment it has no size for yet, which on a cold rebuild is every one, up to `_MAX_VISIBLE_SEGMENTS` (7,200).
The lock is one per process and shared by every channel, so a cold rebuild for one channel holds up every other
manifest request in that process: the file server's manifest route (`_serve_manifest()`) on its own threads and the
`get_live_manifest` action, both through `_answer_live_manifest_poll()`. Moving the sweep out of the lock would not
have helped on Dispatcharr 0.33 and earlier, where a gevent greenlet's `stat()` held the whole worker anyway (the
comment above `_MAX_VISIBLE_SEGMENTS`). On 0.34 a plugin action runs in a Celery prefork process with no gevent patching (confirmed live
2026-11-29 with a throwaway probe plugin on 0.34.1), so the file server's threads are real OS threads and only the lock
makes them wait. Measured before the cap on 0.33: a worker's first manifest of 43,200 segments took 3.2 s on local disk
(0.6 s cached); 7,200 cached took 0.2 s. The cap keeps it short, so this matters only with several channels buffering
at once on slow storage. Fix: take the cached entry under the lock, do the playlist read and the `stat()`s outside it,
and store the result under the lock again only if the cache entry has not moved on in between (compare the playlist
`mtime`/size and `instance_token` once more); or a lock per channel. A pytest can pin it by making `Path.stat` block on
an event for one channel and checking that a second channel's manifest still answers.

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
