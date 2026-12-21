*(The project's running punch-list -- not part of the "confirmed live" API_NOTES.md family of docs. New items go under **Open**, in whichever category fits; when one is resolved, move it to [CLOSED_ITEMS.md](CLOSED_ITEMS.md) with a short note of how it was confirmed, rather than deleting it -- the closed entries are the record of what was tried and why. This file holds only what is still open, so it stays readable in one sitting; the history is there. A citation of this file for an item that is resolved (`docs/OPEN_ITEMS.md` in a code comment or an older doc) means that item's entry in `CLOSED_ITEMS.md`. The 1.0-era release-checklist history this file used to keep was removed once `1.0` stopped being a near-term target (see `CLAUDE.md`'s versioning note); it's preserved in git history.)*

# Open items

## Status at a glance

**105 open, 523 closed.** The closed entries are in [CLOSED_ITEMS.md](CLOSED_ITEMS.md), each with when and how it was
confirmed. The open ones came from:

- Two from the 2026-10-10 Tvheadend addon comparison ([PVR_HTS_COMPARISON.md](PVR_HTS_COMPARISON.md)); nothing is left
  from the same day's review of Dispatcharr and its plugin catalogue ([DISPATCHARR_SOURCE_REVIEW.md](DISPATCHARR_SOURCE_REVIEW.md)).
- One upstream note from the 2026-10-25 review of Dispatcharr 0.33.0, and one from the 2026-11-01 live check of a
  recurring rule on a spring-forward day.
- One upstream note on Kodi from the 2026-11-16 live check of the settings re-delivery: a GUI deadlock after a PVR
  client restart.
- One from the 2026-11-12 live checks on Kodi 21: timers made on the server showed about 75 s after the realtime event.
- One user report from 2026-11-14: Off-mode live TV ending by itself on an Android tablet.
- One user report from 2026-11-24 (GitHub issue #3): the repository offering nothing to 32-bit CoreELEC on Kodi 21.
- Two from the 2026-11-18 live checks: Dispatcharr 0.34 leaking each plugin action's Redis connections, and Dispatcharr
  giving two overlapping recordings of one programme the same file.
- One from the 2026-11-29 review and live check of `Piers`'s settings re-delivery destroy fix: the half second a
  destroy waits before its abort reaches a request in flight.
- Eighteen from the 2026-12-12 bug, security and hardening sweep (six read-only reviews by area on `Piers` against
  Dispatcharr 0.34.1's source, each finding checked against this branch's code too): fourteen with a known fix, two in
  `tools/` and two on testing (the glue harness's fidelity, the plugins' Python version).
- Sixteen from the 2026-12-17 security sweep (five read-only reviews by attack surface on `Piers` against Dispatcharr
  0.34.1's source, each finding checked against this branch's code too): ten with a known fix, three in `tools/` and two
  on the build and CI (the addon's hardening flags, the Windows runner's guard), and one sweep note (`.gitignore`).
- Fifteen from the 2026-12-17 performance sweep (five read-only reviews by area on `Piers` against Dispatcharr
  0.34.1's source, each proposal checked against this branch's code too), all under Refactoring and
  optimization; two need a design decision first (the guide-fetch skip, the shorter ffmpeg probe).
- Nine from the 2026-12-18 human-facing documentation sweep (five read-only reviews by doc area on `Piers`, each
  checked against this branch's docs too): the restructures of `docs/BUILDING.md`, `CHANGELOG.md` and
  `tests/glue/README.md`, the audit history in `settings.xml`, and five groups of
  improvements (TROUBLESHOOTING coverage, the bug report template, the READMEs, Kodi's release notes, the contributor
  docs). Its inaccuracies and smaller conciseness fixes were made the same day.
- Sixteen from the 2026-12-18 review sweep (eight read-only reviews against Dispatcharr 0.34.1's source and Kodi's
  own source at the CI pins: test effectiveness by mutation, stale claims about Dispatcharr, drift between `Omega` and
  `Piers`, and how Kodi's PVR core really calls the addon): two to check live, a guide id Kodi cannot find, an
  in-progress recording's resume point, the shorter guide refetch and other fixes, lifecycle notes, a Kodi
  limitation and the mutation pass's unfinished part. Its test gaps (on a test-only branch), stale comments and docs,
  and branch drift were fixed the same day; three open entries gained new facts.
- Twenty from the 2026-12-19 eight-part sweep (eight read-only reviews run one after another: fault injection
  through the glue harness, a look ahead at Dispatcharr's `dev` branch, upgrades and saved state, logs against the
  troubleshooting guide, setting text against behaviour, resource buildup over long uptime, test-suite robustness and
  a fuzz run): three to check live, nine fixes known (wrong ids, waits, an empty guide, retries, time zone and host
  settings, logging), two design decisions, five on Dispatcharr's next release (0.35.0, out 2026-12-21; the five
  entries now say what shipped) and a CI fuzz smoke test. Nothing grew
  without bound and the fuzz run found no C++ defect. Its test gaps and its small fixes were fixed the same day;
  four open entries gained new facts.

Every sweep, audit and live check not named above has nothing left open (most were made on `Piers` and checked against
this branch's code); what each one found and how it was resolved here is in [CLOSED_ITEMS.md](CLOSED_ITEMS.md).

| Section | Entries |
|---|---|
| Open: Needs a live check | 7 |
| Open: Fix known, not yet done | 40 |
| Open: Architectural / concurrency | 4 |
| Open: Design decision needed | 4 |
| Open: Release, CI and manual testing | 7 |
| Open: Upstream (Dispatcharr) or documentation accuracy | 20 |
| Open: Known gaps, deliberately deferred | 3 |
| Open: Tooling (tools/) | 5 |
| Open: Refactoring and optimization | 15 |
| Closed (in CLOSED_ITEMS.md): Fixed | 465 |
| Closed (in CLOSED_ITEMS.md): Closed without a change (refuted, explained or harmless) | 48 |
| Closed (in CLOSED_ITEMS.md): Project history and test infrastructure | 10 |

## Open

### Needs a live check

#### Kodi 21 showed timers made on the server about 75 s after the realtime event

**Opened 2026-11-12, seen once during the live check of the 2026-11-10 sweep's timer-id fix; not investigated.** On
Kodi 21.3 with the `Omega` CI build (realtime updates on, no proxy), a recurring rule and a one-off recording created
through Dispatcharr's API were followed within seconds by `recordings_refreshed` and `recording_updated` realtime
events, which the addon logged; `PVR.GetTimers` still had neither 15 s and 35 s later, and the addon's next "recordings
cache refreshed" and "timer-rules cache refreshed" lines came about 75 s after the events, after which Kodi listed
both. On Kodi 22.0-RC1 with the `Piers` build, the same steps showed the timers within 15 s. The handler calls
`InvalidateAndTriggerTimerUpdate()` (caches cleared, then `TriggerTimerUpdate()`), so the addon asked at once; the gap
is in when Kodi 21 next called `GetTimers()`. Unconfirmed lead: it was about a minute after Kodi started, while Kodi was
still importing the guide (its startup log has many `GetEPGForChannel` errors in
the same minute), so Kodi's PVR job queue may simply have been busy. Next step: repeat on Kodi 21 well after startup, with
Kodi's PVR component logging on (`debug.setextraloglevel`, LOGPVR) to see when the timer update job runs; if it is
prompt then, close this as a startup-load effect.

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
format setting; if it is added, the fork commit needs the tests updated (the signatures change), `Piers`'s Kodi 22 warm-up
taught about HLS (it takes the 302 as a final answer), the setting hidden in Server-side mode, and a decision on making
`inputstream.ffmpegdirect` (an optional import) required in Off mode. If the log shows a dropped connection, ffmpeg's
own HTTP reconnect options through `inputstream.ffmpegdirect` are worth comparing with HLS.

#### Disabling or deleting `timeshift_buffer` on a modular Dispatcharr install can leave its ffmpeg running

**Opened 2026-12-18, from the 2026-12-18 review sweep (stale claims about Dispatcharr); MEDIUM; bug lead; untested
side.** In 0.34.1 a disable or delete runs the plugin's `stop()` synchronously in the web process that served the
request (`apps/plugins/api_views.py`, `pm.stop_plugin(key, reason="disable")`, `loader.py`'s `stop_plugin()`). On the
modular compose file that is the `web` container, while the buffers' ffmpeg, file server and reapers run in the `celery`
container, another PID namespace. `_stop_all()` tears each buffer down by pid: `_stop_ffmpeg()` finds no such process
(`ProcessLookupError`, read as already gone) or a different one it declines on the start-ticks check, and signals
nothing; the state is deleted and the directory removed anyway; the stop token then makes the Celery reapers stop only
their file servers (`_stop_for_stop_token()`). So ffmpeg runs on untracked, holding its upstream connection; with
`storage_path` on a volume only the Celery container mounts, it also keeps writing segments nobody sweeps. The comment
on `_REDIS_STOP_TOKEN_KEY` and `TIMESHIFT.md`'s account still describe 0.33.0, and the 2026-11-19 live check of the
modular layout (`CLOSED_ITEMS.md`, "Dispatcharr 0.34 runs plugin actions in Celery workers") covered play, pause, seek
and stop, not a disable or delete. From reading only; first a live disable on a modular stack with a buffer running. Fix
if confirmed: the reaper that can see ffmpeg tears its buffers down when a new stop token arrives (with the host
recorded in the state, so `stop()` skips a pid that is not its own); at the least, tell modular users to mount
`storage_path` in both containers. Plugin behaviour change.

#### Live TV may play without `inputstream.ffmpegdirect` instead of failing, as the settings help says

**Opened 2026-12-18, from the 2026-12-18 review sweep (Kodi's PVR call contract); LOW; documentation accuracy;
live-only.** The help for the Local timeshift mode and the catch-up option (`strings.po`) and `TIMESHIFT.md` say the
addon must be installed or playback fails. Kodi's source says otherwise on both lines: the input-stream factory matches
the `inputstream` property only against enabled inputstream addons and, with no match, falls through to its plain file
stream with the same URL and mime type (`DVDFactoryInputStream.cpp`, `InputStreamAddon.cpp`). So Local mode without the
addon should play like Off (no pause or rewind, no error). Check live with the addon disabled; if confirmed, correct the
two help strings and the doc, and consider a one-time notice when Local is chosen and the addon is absent.

#### With **Verify SSL certificate** off, the URLs Kodi fetches itself still verify the certificate

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (setting text vs behaviour); MEDIUM; bug; the URL helper is
unit-testable, the rest is live-only.** `verify_ssl` reaches only the addon's own curl handles (`DispatcharrClient`'s
request setup and `WebSocketClient`). Off-mode live TV (`BuildLiveStreamUrl()`, whose URL carries only
`|Connection=close`), the default catch-up URL, channel logos and recording posters are handed to Kodi, whose
`CCurlFile` verifies the peer unless the URL carries the `verifypeer=false` protocol option (Kodi 22
`xbmc/filesystem/CurlFile.cpp`; Kodi 21 the same). So with HTTPS and a self-signed certificate the channels, guide and
recordings list load and Server-side timeshift plays, but Off-mode live TV and catch-up fail and logos are missing. From
reading Kodi's source; Local mode and the experimental catch-up option (inputstream.ffmpegdirect opens the URL) not
checked. The help text (strings.po #30012) and TROUBLESHOOTING now say what the setting covers. Fix: when
verification is off, add `verifypeer=false` to the `|` options of every URL given to Kodi (a pure helper beside the
stream property builders, unit-tested), then check each path live against a self-signed server. Behaviour change.

#### A failed catch-up session gives the viewer no notice from the addon

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (fault injection); LOW; lead; live-only.** When
`CreateCatchupSession()` fails, `GetEPGTagStreamProperties()` logs and answers `PVR_ERROR_FAILED`, with no notification,
unlike the "catch-up is disabled" and "recording has no file" paths. Kodi's `ResolveEPG()`
(`xbmc/pvr/PVRPlaybackState.cpp`) just returns false; what Kodi then shows was not checked. Every fault the harness
tried (HTML, 5xx, never answered) ended this way, bounded at 5 s. Check on a real Kodi what the viewer sees; if it is
nothing, add one notification naming the server's answer.

#### `timeshift_buffer` accepts an idle timeout far below the addon's keep-alive cadence

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (setting text vs behaviour); LOW; lead; live-only.**
`idle_timeout_seconds` accepts 1 to 300 (`_SETTING_SPECS`), and its help says short values free a provider slot sooner.
The addon's keep-alive runs every 10 s with a 5 s retry and a 2 s bound (`TimeshiftFileServerKeepAlive.h`), and its
`static_assert` checks only the plugin's default of 30 s; below about 24 s the two-failed-attempts margin is gone, below
10 s the keep-alive alone cannot hold a paused buffer. Manifest polls also refresh the buffer while Kodi asks for stream
times, so a reap was not shown by reading. Check live with the value at 5 and a paused viewer; if it reaps, raise the
minimum to 15 or 20 or state a floor in the help. Plugin behaviour change.

### Fix known, not yet done

#### A Redis failure at a timeshift restart's adoption write leaves the new ffmpeg running untracked

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; bug; unit-testable (`_RestartRig`).**
The same class as the 2026-11-28 sweep's start-path entry (`CLOSED_ITEMS.md`), fixed then for the start only. In
`timeshift_buffer`'s `_restart_ffmpeg_locked()`, the `still_held()` check is wrapped so a Redis error stops the new
ffmpeg, but the adopt write after it (`_update_buffer_state(channel_uuid, adopt)`) is not. A stream-switch or
without-audio-map restart that has spawned its new ffmpeg (and, after a switch, killed the old one) and then meets a
Redis error on that write leaves the new ffmpeg running while the state still names the old pid and keeps
`restarting_since`; the callers swallow the exception. Reproduced with a pytest scenario on a scratch copy (stopped: the
old pid; alive: the new one). From reading plus one real ffmpeg 6.1.1 run: after the 30 s marker the buffer answers
`ended`, nothing reaps the stray by its owner file, and a stray that outlives its directory's removal keeps writing
segments (filling the disk) and holds a provider connection until Dispatcharr restarts. Fix: wrap the adopt write as
`still_held()` is (`_stop_ffmpeg(new)`, `kill_old()` if frozen, `give_up()`, re-raise); optionally reap by owner file
before the "dead"/"stale_config" paths move the directory aside.

#### A live playlist that vanishes between its stat() and its read escapes the manifest build as a raw OSError

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; bug; unit-testable.**
`timeshift_buffer`'s manifest build turns a missing playlist found by its `is_file()`/`stat()` checks into the "live
playlist not found" RuntimeError, but `_listed_segments()`'s `read_text()` a moment later does not. A teardown that
moves the channel directory aside between the two gives an error-level "manifest build failed" traceback and a non-fatal
answer whose message is the errno text, including the server's storage path, to the action caller or the manifest
route's token holder; the next poll gets the normal fatal answer. A 60 s local stress run hit it 283 times in 68,080
answers; also a deterministic pytest scenario. Fix: catch OSError around `_listed_segments()` in the rebuild branch and
raise the same RuntimeError.

#### The timeshift file server's access log passes the request line's control bytes to the logger

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; hardening; unit-testable.** The
handler's `log_message()` override formats the line itself (to redact the token with `_redact_token_query_param()`) and
never calls the base class, so it loses the control-character escaping the standard library's `http.server` applies
there. ESC, BEL, BS, NUL, DEL and the C1 range in a request path reach the plugin logger before any token check (CR/LF
cannot). DEBUG level only, which Dispatcharr's compose files do not enable by default. Confirmed with a local raw-socket
request. Fix: escape `[\x00-\x1f\x7f-\x9f]` before logging.

#### Every timeshift file server answer names the server's Python version

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; hardening; unit-testable.** The handler
sets `server_version` but leaves `sys_version` at the standard library's default, so every response, a 403 or 404 to a
client without the token included, carries `Server: TimeshiftBufferHTTP/0.1 Python/<version>` (captured on a
manifest-route 304 in a local fuzz run). Fix: `sys_version = ""` on the handler.

#### The timeshift manifest cache holds 16 channels while max_concurrent_buffers allows 64

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; hardening (load); unit-testable.**
`timeshift_buffer`'s `_MANIFEST_CACHE_MAX_ENTRIES` is 16 and its comment says that is "well above max_concurrent_buffers
(default 4), so a busy server never evicts a buffer that is in use", which holds only near the default: the setting goes
up to `_MAX_CONCURRENT_BUFFERS` (64). With 17 or more buffers watched at once, the manifest route's polls evict each
other's entries and every poll is a cold rebuild. Measured locally on tmpfs with 1,800 segments per channel: 16 buffers
4 `stat()` calls and 0.08 ms per poll, 17 buffers 1,803 calls and about 29 ms; the answers stay correct. Fix: size the
bound from the setting's ceiling (or the live setting) and correct the comment.

#### recording_edl's scrub does not know Postgres's upgrade backup folder as one of Dispatcharr's own

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; hardening (the 2026-12-01 own-folders
fix is incomplete); unit-testable.** On a major-version upgrade, Dispatcharr 0.34.1's `docker/init/02-postgres.sh` moves
the old data directory to `${POSTGRES_DIR}_backup_${CURRENT_VERSION}_<epoch>` beside `/data/db` and leaves it there.
`_DISPATCHARR_OWN_FOLDERS` matches exact names only, so a DVR path template pointed into that folder is scanned and the
empty-directory sweep removes its empty `pg_*` folders. Reproduced locally: `/data/db/...` refused,
`/data/db_backup_16_<epoch>/...` had `pg_notify`, `pg_replslot` and `pg_tblspc` removed with no error. Fix: also refuse
a sibling of the recordings root named `db_backup_*`, by name in `_dispatcharr_folder_reason()` and by identity in
`_dispatcharr_folder_identities()`.

#### recording_edl refuses every default scan root when /data/recordings is itself a symbolic link, and its advice breaks playback

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; bug and docs; unit-testable (`tmp_path`
symlink).** On an install where `/data/recordings` is a link (to a NAS mount, say), every scan root from the default
relative templates is `/data/recordings/<X>`, whose real path differs, so `_real_scan_root()` refuses each one as
"reached through a symbolic link ... point the DVR path template at the real folder" and the scrub removes nothing.
Dispatcharr 0.34.1 itself supports that layout (`_resolve_recording_storage_path()` resolves the file and the root). The
advice is wrong there: an absolute template at the real folder gives new recordings a path that does not start with
`/data`, which Dispatcharr then neither plays nor deletes (`resolve_safe_local_data_path()`; `RECORDING_EDL.md`,
"Upstream limitations"). The recording_edl README repeats the advice. Not the documented trade-off about links inside
the library: the root's own link sits outside what a library writer can replace. A Docker volume or bind mount at
`/data/recordings` is unaffected. Reproduced locally. Fix: accept a link in the `_RECORDINGS_ROOT` prefix only (map a
root under it to `realpath(_RECORDINGS_ROOT)/<rest>` and require that to be link-free); at minimum stop advising an
absolute template in the error and the README.

#### A 401 answer to the settings read loses the too-deep guard, and the truncated dvr_settings is written back

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; bug (a gap in the 2026-11-30
parse-bound fix); glue-testable.** `Request()`'s 401 retry calls itself again without passing `droppedTooDeepOut`. When
`GET /api/core/settings/` is answered 401, re-authenticates and the retried answer nests deeper than the parse bound,
the inner call logs its warning but the flag never reaches `GetReusableAnswer()`, so the memoized answer says nothing
was dropped and the padding push (`SetDvrOffsetMinutesLocked()`) PATCHes the cut-down value back. Dispatcharr's settings
PATCH replaces the whole value, so the dropped part of `dvr_settings` is lost on the server. Reproduced in a scratch
glue scenario: 100 levels deep with no 401 refused the write; the same with one 401 sent one PATCH and the stored row
was cut at the bound. Needs a hostile or broken server or proxy (0.34.1 does not produce such an answer). Fix: pass
`droppedTooDeepOut` through the recursive call.

#### A refused key on the keep-alive or probe HEAD counts as a recovery attempt, and a resume can end the recording's stream

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; bug (a side effect of the 2026-11-29
failed-key limit fix); the cooldown is unit-testable, the end to end is glue.** `RefusedApiKeyCooldown::NoteRefused()`
stamps `m_lastRecoveryAt` ("the refusal's own recovery attempt counts as the first"), but `ProbeSegmentByteSize()` and
`MaybeSendInProgressHlsKeepAlive()` call `NoteApiKeyRefused()` with no recovery of their own. A paused viewer of an
in-progress recording sends the keep-alive HEAD more often than the playlist fetch, so after the account's key is
regenerated the HEAD can be the first refusal: the key is withheld, the first lookup is deferred 5 s, every request in
between goes out keyless and gets 0.34.1's 403, which is classed permanent, and a resume inside about 2 s reaches 5
failures over 3 s and ends the stream with "This recording can't be read from Dispatcharr any more" although the new key
was there to read. Reproduced in a scratch glue scenario (ended at 3,007 ms, 0 key lookups; without the poll first, 213
good reads and the new key). `tests/test_api_key_refusal.cpp`, "The refusal's own recovery attempt was the first
lookup", pins the wrong assumption for these callers. Fix: let the no-recovery callers start the cooldown without
stamping the recovery time, or have them call `RecoverFromRefusedApiKey()`. Possibly simpler for this entry and the
next: 0.34.1's recording endpoints also accept the bearer token (`RECORDING_PLAYBACK_AUTHENTICATORS`), so a withheld key
could be replaced by it rather than by nothing (from the source, not live-checked).

#### A reactivated account whose key is unchanged stays withheld for the whole 60 s cooldown

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; docs or incomplete fix (the 2026-11-29
failed-key limit's follow-up 1); the decision is unit-testable.** `kWithheldApiKeyRecoveryInterval`'s comment in
`ApiKeyRefusal.h`, the test's comment and `CLOSED_ITEMS.md`'s failed-key entry say a key regenerated or an account
reactivated is picked up within seconds. Only a regenerated (different) key is: `ShouldRetryWithRecoveredApiKey()`
retries only a key other than the held one, so when the same key is accepted again (reactivation, a restore) every 5 s
lookup returns it unchanged and opens fail with "Dispatcharr refused access to this recording" until 60 s after the
refusal. Reproduced in a scratch glue scenario (key accepted again 2 s after the refusal, recording opened 60.1 s after
it, 12 lookups). Fix: correct the wording to "regenerated", or allow one paced retry with the unchanged key after a
successful lookup.

#### A failed first fetch of the recurring rules is answered to Kodi as no recurring rules

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; bug (wrong answer to Kodi); the
decision is unit-testable once extracted, the end to end is glue.** `EnsureTimerRulesLoaded()` commits the series rules
and their timestamp even when the recurring-rules GET failed, and `GetTimersAmount()`/`GetTimers()` gate only on
`m_recordingsEverLoaded` and `m_seriesRulesEverLoaded`. That narrowing was deliberate (2026-09-27: a view-only account
always gets a 403 on recurring rules), but on an account that can read them a transient failure (5xx, 429, a timeout) on
the instance's first load leaves `m_cachedRecurringRules` empty, and Kodi lists no recurring rule, so none can be
edited, disabled or deleted from Kodi, until its next timer update: the recording refresh cycle (5 min by default) or a
realtime event. Only the first load: once loaded, a failed fetch keeps the old cache. Reproduced in a scratch glue
scenario with a fake answering the recurring-rules list 503 (3 timers listed, rule missing; listed after recovery). Fix:
tell a permanent refusal (403, or `m_dvrManageAllowed` false: today's behaviour) from a transient failure, and for the
latter while the recurring rules have never loaded leave the timestamp unstamped and schedule a short delayed
`InvalidateAndTriggerTimerUpdate()`, or answer `PVR_ERROR_SERVER_ERROR` until one load succeeds.

#### A realtime WebSocket message is still parsed with no value or depth bound

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; hardening (the 2026-11-30 parse-bound
fix covered REST answers only); unit-testable.** `ClassifyRealtimeUpdateMessage()` parses each message with
`ParseJsonOrDiscarded()`, a plain `json::parse`; the only bound is the WebSocket client's `kMaxFramePayload`, 10 MiB. A
server, or an on-path attacker on a plain `ws://` connection, sending a 10 MiB `[{},{},...]` makes each message build
about 33 times its size. Measured locally: peak RSS 18 to 343 MiB and about 0.5 s per message; the same body through
`ParseJsonResponseBody()` with a value cap is refused. Fix: parse realtime messages through `ParseJsonResponseBody()`
with a small value cap (real messages are a few hundred bytes), and/or lower `kMaxFramePayload` to about 1 MiB.

**More found 2026-12-19** (the 2026-12-19 eight-part sweep's fuzz run). A message of any depth parses and frees without
recursion, but nlohmann's `dump()` recurses: a 4,645-deep document parsed by `ParseJsonOrDiscarded()` overflowed the
fuzz harness's stack when dumped. No addon path dumps, copies or compares such a document today; the value and depth cap
in the fix would close this too.

#### The live manifest's running byte total can overflow after a handful of hostile answers

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; hardening (a 2026-11-28 security sweep
note filed as "theoretical", more reachable than that); unit-testable.** `AppendSegmentOffsets()` adds each segment's
size to an `int64_t` total with no check, and the 1 TiB per-segment clamp in `LiveManifestParser.cpp` that exists to
prevent the overflow only raises the count needed to 2^23 segments. The response ceilings allow about 1.9 million
segments per answer and the total survives the roll-off prune, so five consecutive hostile answers overflow it (about
ten on 32-bit, from the halved ceilings, by arithmetic). Reproduced locally under UBSan with bodies that each pass
`ParseJsonResponseBody()`'s default ceilings: signed integer overflow in `SegmentAppendOffsets.h` on the fifth. Effect:
undefined behaviour; with wrapping, negative offsets and a stream that stops being read, which the same server could
cause anyway. Fix: refuse or saturate when the total would pass `INT64_MAX` and drop the entry in the merge, or lower
the per-segment clamp to a few GiB.

#### Five pure-logic behaviours the Catch2 suite implies but does not pin

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; test gaps; unit-testable.** Mutation
testing (80 hand-written mutants, whole suite) left these survivors: (1) `XmlTvParser.cpp`'s icon scheme check changed
to "contains `http://`" passes, since no refused row contains `http://` (add `smb://example.invalid/http://x` and a
leading-space `http://` row); (2) removing `UnicodeText.cpp`'s UTF-16 surrogate check passes, since
`FoldCaseForDatabaseMatch()` gives the same bytes either way (pin it through `DecodeUtf8At()`); (3)
`CurlCallbacks.cpp`'s `IsUsableEntityTag()` accepting DEL passes (no ETag row has one); (4) counting object keys inside
a dropped subtree in `JsonResponse.cpp` passes (the test's dropped part has no keys); (5) dropping `+ term.size() / 16`
from `SeriesRuleTextMatch.cpp`'s candidate cost passes (no long-term row). The 2026-11-28 sweep's four survivors are all
killed now.

#### An unauthenticated timeshift file-server request can cost half a second of CPU before its token is checked

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; security (denial of service); unit-testable
(`_resolve_url_path()` is pure).** The 2026-11-28 security sweep's note on the file server's pre-auth work called it
bounded; it was measured on short paths only. `_resolve_url_path()` refuses only fewer than two segments and `..`, then
resolves the path and tests `storage_root not in candidate.parents`, which is quadratic in the segment count. A request
line inside the 16 KiB header budget made of about 8,000 one-letter segments, with no token, costs about 0.4-0.5 s of
CPU with the GIL held and is answered with an ordinary 403 (nothing logged above debug). Reproduced locally with the
real handler over loopback on Python 3.12: a viewer's 2 MiB segment fetch went from a 3 ms median to about 0.85 s with
16 attacker connections and about 3.5 s with 48 (about 30 KiB/s of attacker traffic in all). On 0.34 the listener runs
in a Celery prefork child, so the same starvation slows that child's other tasks (by reading). Python 3.13 timing not
measured. Attacker: any host that can reach the file-server port. Fix: refuse anything that is not exactly
`<segment>/<name>` before touching the filesystem, and test containment with a string or `os.path.commonpath` check
instead of `.parents` (`is_relative_to()` is no faster on 3.12).

**Measured again 2026-12-19** (the 2026-12-19 eight-part sweep's fuzz run). One 64 KiB path of about 16,000 segments
took 1.7 s in `_resolve_url_path()`. The same run found that a servable name in a subfolder of the channel's own folder
is served (`<uuid>/sub/seg_00001.ts` with a valid token), because the check requires at least two path parts, not
exactly two; the `..` guard still keeps other channels out, and the plugin creates no subfolders. The "exactly
`<segment>/<name>`" fix covers both.

#### A timeshift URL-token holder can keep a buffer running after its real viewer has stopped

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; security; unit-testable (`_apply_read_heartbeat()` is
pure).** The 2026-11-28 security sweep recorded the cost of a leaked file-server token (the query-string design, kept on
purpose) as one channel, read-only, for the buffer's lifetime. It is not read-only, and the holder chooses the lifetime:
`_apply_read_heartbeat()` adds any `viewer_id` a GET or HEAD names (capped at 32 for state size only), so one `HEAD
/<uuid>/live.m3u8?token=T&viewer_id=anything` registers a viewer with no Dispatcharr login. When the real viewer stops,
`stop_buffer` answers "viewer removed; buffer still active for other viewers", and one request per idle timeout keeps
the buffer alive: ffmpeg keeps its proxy connection (a provider slot), the disk window stays full and the buffer counts
against `max_concurrent_buffers`, so four pinned channels refuse every other channel's start. A later start on a pinned
channel reattaches and returns the same token. Reproduced locally with the real plugin code, a loopback server, an
in-memory Redis running the plugin's Lua scripts and a stand-in ffmpeg (the control, with the attacker quiet, tore down
on the next reaper tick). Attacker: anyone holding one buffer's token (sniffed on the plain-HTTP leg or read from a
proxy log). Fix: let a read refresh or re-add only viewer ids an authenticated action registered (a known-viewers set
written by `start_buffer`, `heartbeat` and `get_live_manifest`, keeping 0.8.17's pruned-but-still-reading behaviour); an
unknown id on a read refreshes only the buffer-wide stamp.

#### timeshift_buffer follows symbolic links in a channel directory when it trims, writes and reads its own files

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening; unit-testable.** The class fixed in
`recording_edl` 0.2.4 (the 2026-11-28 security sweep), not examined in this plugin until now. Each of these follows a
link planted at its fixed name: `_cap_ffmpeg_log()` (every reaper tick: a target over 16 MiB is truncated and rewritten
to its last 256 KiB), `_write_owner_file()` and `_carry_playlist_over()` (their `.tmp` files written with
`write_text()`), `_start_ffmpeg()` (`ffmpeg.log` opened for append), and the dead-buffer answer of
`_get_live_manifest()`, which quotes the last five lines of whatever `ffmpeg.log` points at to the poll's caller and
reads the whole target to do it. Reproduced with the real functions in temp dirs: a 17.8 MB victim cut to 262 KB, two
victims overwritten, one appended to, and a planted secret line returned in the manifest answer. Attacker: write access
inside the timeshift storage path (a share mapping to Dispatcharr's uid or root, or another container on the volume),
which this turns into reach over any file Dispatcharr's uid can write or read. Fix: open these through a descriptor of
the channel directory with `O_NOFOLLOW`, as `recording_edl` does; create the temp files with
`O_CREAT|O_EXCL|O_NOFOLLOW`; trim with `ftruncate()` after an `fstat()` regular-file check; bound the dead-buffer log
read to a tail. Two more points for the same attacker, from the same review: `_stop_ffmpeg()` signals the process group
of whatever pid and start ticks `ffmpeg.owner.json` names without checking that the process is an ffmpeg (no exploit
seen, since a victim's start ticks are not learnable without `/proc`; a process-name check closes it), and segments and
playlists are created under the process umask, so anyone who can read the storage share reads a buffer without its token
(a sentence in the plugin's README for shared storage).

#### recording_edl's get_edl bounds the file it reads but not the entries it returns

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening; unit-testable (`_parse_edl()`; a pure cap
helper beside `EdlDecision.h`).** `_MAX_EDL_BYTES` (1 MiB) is the only bound: `_parse_edl()` keeps every line and any
finite value. A 1 MiB `.edl` of `1e304 1e305 1e308` lines becomes 58,254 entries of 300-digit integers and a 55.7 MB
result, which Dispatcharr's Celery task stores in the Redis result backend for an hour and sends to every admin
websocket (the addon's own drops the connection on a frame over 10 MiB); 262,144 `0 1` lines give 262,144 entries, all
passed to Kodi by `GetRecordingEdl()` (Kodi 22 has no fixed EDL length; a stall in Kodi's per-entry insert not
confirmed). Runs on every playback of that recording. Reproduced locally (53x and 9.5x the file). Attacker: whoever can
write the recordings library, or a corrupt sidecar. Fix: stop at a few hundred entries and drop values outside 0 <=
start < end <= a few days in ms in `_parse_edl()`; mirror a count cap in the addon so an older plugin cannot flood Kodi.

#### recording_edl's scrub and staging-folder delete still log library paths unescaped

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening; unit-testable.** The 2026-11-28 fix moved
`get_edl`'s two warnings to `%r`; five other log lines still format a library path with `%s`: the removed empty
directory, the removed orphaned sidecar, the alias refusal, the scan-root refusal and the removed `.dvr_*_hls`
directory. Dispatcharr's `_safe_name()` keeps a newline in a programme title, so the show folder's name can carry one,
and the admin's scrub then writes the text after it as a line of its own in Dispatcharr's log (no colon survives, so not
a complete fake timestamp). Reproduced with the real scrub and a real `logging` handler (three forged lines). Attacker:
a non-admin account with DVR access (its own `program.title`, which the recording serializer does not strip), a hostile
EPG source, or a library writer. Fix: `%r` (or one small helper) at all five sites.

#### A folder merely named like a DVR staging folder is deleted with the recordings inside it

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening; unit-testable (a pure listing check feeding the
classification).** `_hls_staging_dir_recording_id()` decides from the name alone, the listing takes every `.dvr_*_hls`
directory `rglob()` finds, and "orphaned" means only that no Recording row has that id. A programme titled
`.dvr_999999_hls` passes `_safe_name()` unchanged, so with the default TV template its finished recordings land in
`TV_Shows/.dvr_999999_hls/`; "List Orphaned DVR HLS Directories" reports it as orphaned with 0 segments, and "Delete
Orphaned DVR HLS Directories" removes it with every recording inside (reproduced with the real actions in temp dirs;
Dispatcharr's title-to-folder step from its source). The folder is dot-prefixed, so the sidecar scrub never looks in it
either. Attacker: a hostile EPG source or a non-admin DVR account naming a programme, then an admin running the delete;
it mostly destroys recordings of that programme. Fix: classify as referenced any such directory holding anything but
`*.ts`/`*.m3u8` files or any subdirectory (optionally also when a Recording's file path lies inside it).

#### A guide icon or recording poster may point Kodi at its own loopback address or a LAN device

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening; unit-testable.** The 2026-11-28 fix made
`XmlTvParser.cpp` and `RecordingParser.cpp` keep only an `http://` or `https://` icon or poster; the destination is
still unchecked, so a guide source can name `http://127.0.0.1:8080/jsonrpc?request=<call>`, `localhost`, `[::1]` or a
LAN address, and Kodi fetches it as artwork with a plain GET from the Kodi machine. Kodi's web server runs a JSON-RPC
call passed in a GET's `request` argument (`HTTPJsonRpcHandler.cpp`, read in the Kodi 21 tree), so a user with the web
server on and its authentication off (not the default) would let the guide source run JSON-RPC on the box; the same icon
reaches any GET-triggered endpoint on the LAN, blind. The parser side was reproduced (all four kept, `smb://` dropped);
that Kodi's texture loader really fetches a PVR guide icon this way was not run live, the same hop the 2026-11-28 entry
rested on. Attacker: a hostile or compromised XMLTV provider (Dispatcharr passes `<icon src>` through). Fix: also drop
an http(s) URL whose host is loopback (`localhost`, 127.0.0.0/8, `[::1]`, `0.0.0.0`) in both parsers, from
`ParseUrlOrigin()`'s host; leave private ranges, which are legitimate artwork servers.

#### A live timeshift manifest's segment file names are not validated

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening; unit-testable
(`tests/test_LiveManifestParser.cpp`).** `ParseNewLiveManifestSegments()` accepts any non-empty `filename`, unlike the
route and route name beside it (`IsValidTimeshiftRoute()`, `IsValidManifestRouteName()`). `BuildTimeshiftSegmentUrl()`
appends it to the request URL and to the redacted copy that is logged at error level when the fetch fails, so a name
with a newline is refused by libcurl and then writes a forged line into kodi.log whatever the debug setting;
`../../other` moves the token-carrying request to another path on the same file server, `x#` keeps the token from being
sent, and `x?token=...&y=` puts a chosen token first. The host and port stay fixed. Reproduced against the real parser
and URL builder (not run end to end in the glue harness). Attacker: on-path on the file server's plain-HTTP leg, which
the manifest comes over since `timeshift_buffer` 0.8.19 (that position already sees the token), or a buggy plugin. Fix:
drop an entry whose filename fails `IsValidManifestRouteName()`'s character set (real names are `seg_<digits>.ts`). The
same unescaped server text reaches kodi.log at two more sites, from the same review:
`RefreshInProgressRecordingManifest()`'s warning for a segment it cannot size (the in-progress playlist's segment URL,
at warning level) and `GetRecordingEdl()`'s no-EDL debug line (`comskip.status`, which whoever can write the recording's
custom properties sets); escape control characters there too.

#### Guide channel ids that collide in the C++ string hash make the XMLTV parse quadratic

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening (denial of service); unit-testable (a Catch2
case with generated colliding keys and a work bound).** `XmlTvParser::Parse()` keys two hash tables on the `channel`
attribute (the per-channel count and the result map). libstdc++'s `std::hash` for strings is unseeded MurmurHash64A, for
which two 16-byte blocks can be built that collide whatever the running state, so n of them give 2^n equal-length ids
with one hash value, all in one bucket. Reproduced with the real parser on 64-bit libstdc++: 65,536 such ids in a 20 MiB
guide took 175 s against 0.2 s for ordinary ids of the same size (about 4-6x per doubling); the guide-load thread spins,
checks no stop request, and repeats on every refresh (by reading). The existing caps (about 4.2 million programmes, 512
MiB) allow far more. libc++ (Android), MSVC and 32-bit libstdc++ are also unseeded but were not attacked. Attacker: the
Dispatcharr server, or on-path on a plain-HTTP setup (Dispatcharr writes the `channel` attribute itself, so not an EPG
provider). Fix: do not key a hash table on these strings (group with `std::map` or sort and group, or skip programmes
whose channel is not a known guide key); a seed does not help and an id cap only lowers the ceiling. The same class, not
demonstrated, applies to the hash containers keyed on channel-number text in `ChannelRenumbering.h` and
`PVRDispatcharr.h` (formatted doubles, much harder to collide).

#### An in-progress recording's playlist is bounded in bytes but not in entries

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening (memory); unit-testable (exactly the cap passes,
one more fails).** The 2026-11-30 fix bounded what the JSON and XMLTV parses build, not only what they read;
`ParseNewM3u8SegmentEntries()`, called from `RefreshInProgressRecordingManifest()`, was not covered. Under
`kMaxPlaylistResponseBytes` (64 MiB on 64-bit, 32 MiB on 32-bit) a body of `a\n` lines makes one entry, with its own
heap string, per two bytes: reproduced locally, 8 MiB built 4.2 million entries and 490 MiB, 64 MiB built 33.5 million
and 3.9 GiB (61x the body); the list is rebuilt on every refresh while the probes fail. On a 2-4 GiB Kodi box the OOM
killer is likely to act first (not run on a device). Attacker: the server, or on-path on plain HTTP, answering the
recording's `hls/index.m3u8` while it is played in progress. Fix: cap the entries the parser returns and fail the
refresh past it (a whole day of recording is tens of thousands of segments, so a few hundred thousand fails nothing
real).

#### Guide broadcast ids at or above 2^31 cannot be found in Kodi's guide database, so Kodi reminders on them are deleted

**Opened 2026-12-18, from the 2026-12-18 review sweep (Kodi's PVR call contract); MEDIUM; bug; unit-testable
(`EpgTagUtil`).** `ComputeBroadcastId()` (`EpgTagUtil.cpp`) uses all 32 bits (`channelUid * 2654435761 + startTime`).
Kodi stores `iBroadcastUid` with a signed `%i` but looks it up with `%u` (`EpgDatabase.cpp`, both Kodi 21 and 22), so
once a guide entry is persisted an id with the top bit set is stored negative and never found by uid again; about half
of all channels produce such ids. From Kodi's source: a Kodi reminder on such an entry is deleted by
`CPVRTimers::UpdateEntries()`'s "epg event no longer present" check within seconds; the guide uid the addon sets on a
timer is ignored and Kodi falls back to the first entry within two minutes of its times, which with padding can be a
neighbour or nothing; the GUI's restores by uid miss. Loading guide data and matching recordings to it are not affected.
Not yet seen live: count `iBroadcastUid < 0` rows in Kodi's `Epg*.db`, then set a reminder on such a channel. Fix: mask
to 31 bits and never return 0, update the pinned value in `test_epg_tag_util.cpp` and add a test that the result is
below 2^31; ids on about half the channels change once, which Kodi absorbs since it matches guide entries by start time.
Both branches.

#### The guide is fetched again 330 s after a server EPG refresh, though the server's cache is already cleared

**Opened 2026-12-18, from the 2026-12-18 review sweep (stale claims about Dispatcharr); LOW; latency; unit-testable
(`RefreshEvents`).** `kGuideRefetchAfterRefreshEvent` was set past Dispatcharr's 300 s cache of the exported guide on
the belief that a refresh does not clear it. In 0.34.1 `parse_programs_for_source()` calls
`invalidate_epg_chunk_cache()` before it sends the final `parsing_programs` success event the addon reacts to
(`apps/epg/tasks.py`; the export's cache key carries the generation it bumps, `apps/output/streaming_chunk_cache.py`),
and Dispatcharr's changelog has the invalidation since 0.29.0; an M3U refresh that changes channels does the same. So
with real-time updates on, Kodi's guide lags a server refresh by five to six minutes for nothing. The comment and docs
were corrected on 2026-12-18. Fix: cut the window to a short debounce (30 to 60 s, which keeps one fetch for several
sources finishing together), update the `RefreshEvents` test constants, and check live that a fetch that soon carries
the new programmes. The renumbering follow-up (`kGuideRefetchAfterRenumber`) keeps its window: a manual renumbering does
not clear the cache.

#### `timeshift_buffer` blames the provider when Dispatcharr's own stream limit refuses a buffer

**Opened 2026-12-18, from the 2026-12-18 review sweep (stale claims about Dispatcharr); LOW; message; unit-testable.**
0.34.1's live proxy answers 429 "Stream limit exceeded" when the Dispatcharr user behind the buffer's request is at its
own `stream_limit` (`apps/proxy/live_proxy/views.py`, `_stream_limit_response()`). `_buffer_failed_message()` has
branches for a 403 and for a failed connection only, so this gets the generic "a provider-side concurrent-stream limit
is the most common cause"; the real line is only in the appended log tail. Fix: a 429 branch naming the user's stream
limit and Dispatcharr's user limit settings, with a test beside the 403 one (ffmpeg's exact wording for a 429 to be
checked). Plugin text, so a plugin version bump.

#### A guide entry whose category maps to a Kodi genre shows the genre's name, not its categories

**Opened 2026-12-18, from the 2026-12-18 review sweep (Kodi's PVR call contract); LOW; display; untested side.**
`GetEPGForChannel()` always sets the joined XMLTV categories as the genre description and sets a genre type when a
keyword matches. Kodi uses the description only when the type or sub-type is `EPG_GENRE_USE_STRING`; otherwise it shows
its own label for the type (`EpgInfoTag.cpp`, both lines), so a programme that maps to Sports shows "Sports" and loses
its own categories. Kodi's comment there names the intended recipe: the real type for the grid colour and sub-type
`EPG_GENRE_USE_STRING` for the text. Fix: `SetGenreSubType(EPG_GENRE_USE_STRING)` when a type was mapped and the
description is not empty; one live look at the guide.

#### A login 429 counts toward the credential backoff, though correct credentials can get one

**Opened 2026-12-18, from the 2026-12-18 review sweep (stale claims about Dispatcharr); LOW; robustness; unit-testable
(`AuthBackoff`).** 0.34.1's `LoginRateThrottle` allows 3 logins a minute per client address and counts successful ones
too (`apps/accounts/throttling.py`, `dispatcharr/settings.py`), so four clients behind one address logging in within a
minute (several Kodi boxes after a power cut) give the fourth a 429 with correct credentials.
`ShouldCountTowardLoginBackoff(429)` is true, so it starts the escalating credential backoff (30 s, doubling to 30 min);
nothing is reported. The throttle records no refused request, so it normally clears after a step or two. The comments
were corrected on 2026-12-18. Option: treat a login 429 as its own bounded wait (the server sends `Retry-After`). No
reported case; worth doing only if one appears.

**Related, 2026-12-19** (the 2026-12-19 eight-part sweep). The backoff itself is never logged, and while it lasts every
call fails with the stored login error as if the server had just answered; see "Seven smaller logging fixes", item (4).

#### Kodi 21's fixed buffers can cut a recording's text mid-character, and its EDL at 64 entries

**Opened 2026-12-18, from the 2026-12-18 review sweep (Kodi's PVR call contract); LOW; Kodi 21 only; unit-testable.**
Kodi 21's recording wrapper copies the title, episode name and description with `strncpy(..., sizeof-1)` into 1024-byte
fields (`kodi-dev-kit` `pvr/Recordings.h`, `pvr_recordings.h`). A longer description (about 500 characters in a two-byte
script) is cut, possibly inside a UTF-8 sequence, which leaves invalid UTF-8 in Kodi's plot and in what JSON-RPC
returns. Kodi 21 also keeps at most 64 EDL entries (`PVR.h`, `PVRClient.cpp`, with a warning). Kodi 22 has neither
limit. Fix: cut these strings on a code-point boundary before handing them over (a pure helper with a test), and note
the EDL cap in `RECORDING_EDL.md`.

#### On Kodi 21 a failed fallback to a finished recording's file shows no notice

**Opened 2026-12-18, from the 2026-12-18 review sweep (branch drift); LOW; behaviour; glue harness
(`finished_hls_gone`).** When a finished recording's leftover HLS playlist is gone, `OpenRecordedStream()` falls back to
the file, passing `notifyViewer=false`, so if the file also fails (404, 403) the viewer gets only a log line. `Piers`
passes `viewerAsked` there (`ef4760b`). The `false` was meant to keep notices from opens the viewer did not ask for, but
Kodi 21 never opens a recording unasked, so it only hides a real failure. Fix: drop the argument (default `true`) and
update `finished_hls_gone`'s expectation on this branch.

#### A channel or recording whose id cannot be read reaches Kodi as id 0, and Kodi deletes the real channels

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (fault injection); LOW; bug (silent wrong data); unit-testable
plus a glue check.** `ParseChannelJson()` and `ParseRecordingFields()` read `id` with `FieldOr(item, "id", 0)`, and the
list fetches push every item and report success. A string, missing, null or out-of-range id (a negative one wraps to
4294967295) makes every channel `iUniqueId` 0: the guide goes empty and Kodi deletes the real channels and their
per-channel settings (`PVRChannelGroupAllChannels.cpp`, `QueueDelete()`). Recordings all arrive as recording 0 and the
one-off timers vanish from Kodi while still on the server. Recurring rules already skip such an id. Reproduced with the
glue harness's `fault_probe` scenario: `FP_EXPECT_IDS=1 BIN=pvr_harness tests/glue/run.sh fault_probe 0 lists
"f_channels=strids"` (and `"f_recs=noids"`) fail today. Fix: skip an item whose id is not a positive in-range integer; a
non-empty answer that yields no usable item is a failed fetch, so the cached list stays. Add both runs to `ci.sh` with
the fix. Behaviour change.

#### Adding a timer waits the full request timeout on each of its optional lookups

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (fault injection); LOW; bug (a long block on Kodi's call);
glue.** The programme search behind an EPG timer, `ResolveSeriesRuleTvgId()`'s epgdata lookup and the series rule's
`evaluate/` call are all best effort (the timer is created whatever they answer), but none passes
`ShortRequestTimeoutMs()`, so each waits the configured timeout (30 s by default) against a server that accepts and
never answers. Kodi calls `AddTimer()` synchronously (`PVRTimers.cpp`), so an EPG timer can hold the caller 30 s and a
series rule up to 60 s. Reproduced: `TMO=30 FP_EXPECT_MAX_MS=9000 BIN=pvr_harness tests/glue/run.sh fault_probe 0 add
"f_search=hang"` (also `f_epgdata=hang`, `f_series_eval=hang`) took 30 s per call. Fix: the short bound (5 s) on those
three requests, as catch-up already has; add the run to `ci.sh`. Behaviour change.

#### A well-formed guide with no programmes replaces a populated one for the whole refresh interval

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (fault injection); LOW; robustness; glue.**
`EnsureEpgLoaded()` swaps in any successful parse, so a 200 with `<tv></tv>`, or channels with no `<programme>`,
replaces a full guide and is stamped fresh for `epg_refresh_hours`. Kodi keeps the tags it has, so the visible guide
does not blank, but nothing new arrives and the addon's own lookups (recording-to-programme links, catch-up checks) run
on nothing until the next refresh. Truncated XML, HTML and empty bodies are already refused. Whether 0.34.1 can emit
such a guide mid-refresh is not known. Reproduced: `FP_EXPECT_KEEP=1 BIN=pvr_harness tests/glue/run.sh fault_probe 0
lists "f_epg=emptytv"` fails. Fix: when the held guide has programmes and the new parse has none, keep the old one and
stamp a non-durable failure (the one-minute retry). Behaviour change.

#### A failed recordings or timer-rules fetch is sent again on every Kodi call, each waiting the full timeout

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (fault injection); LOW; robustness (request storm, blocked PVR
threads); glue.** Channels and guide have a one-minute failure gate (`kChannelEpgFailureRetryMinutes`);
`EnsureRecordingsLoaded()` and `EnsureTimerRulesLoaded()` record no failure time. Under a failing recordings list each
of `GetTimersAmount`, `GetTimers`, `GetRecordingsAmount` and `GetRecordings` sends its own request: 12 where a healthy
pass sends 3, and against a server that never answers one Kodi refresh pass can block for 4 x the timeout. The stale
lists are served correctly. Reproduced: `FP_EXPECT_MAX="GET /api/channels/recordings/=3" BIN=pvr_harness
tests/glue/run.sh fault_probe 0 lists "f_recs=s502html"` fails. Related to "A failed first fetch of the recurring rules
is answered to Kodi as no recurring rules". Fix: a short failure stamp (10-15 s) per cache, checked beside the TTL, with
explicit invalidation still bypassing it. Behaviour change.

#### An unlisted server time zone silently sets the recurring-timer zone to Manual on every start

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (setting text vs behaviour); LOW; bug (timers off by the UTC
offset); the decision is unit-testable.** `SyncTimezoneFromDispatcharr()` writes
`DesiredRecurringRuleTimezoneSetting()`'s answer on every start, and that is `manual` for any zone not among the 52
listed (all of Oceania and South America, most of Asia). A user who picked a listed zone with the same rules has it
overwritten, and with the manual offset left at 0 recurring timers run off by the whole UTC offset. The only trace is a
debug line. `RECURRING_RULES.md` records "Dispatcharr's real value wins"; the overwritten pick and the missing notice
are new. Fix: the help (strings.po #30061) says the setting follows the server on every start; a one-time notification when the
sync lands on Manual with offset 0 and the server zone is not UTC (a pure decision, tested); optionally leave a user's
listed pick alone when the server zone is unknown.

#### The host and username settings are used unvalidated

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (setting text vs behaviour); LOW; robustness; unit-testable.**
`FormatHostForUrl()` brackets anything containing `:` as IPv6, so a host entered as `http://name` or `name:9191` builds
`http://[http://name]:9191`, and a leading or trailing space also gives a malformed URL; the user sees only
"unreachable". A trailing `/` (`name/`) builds `http://name/:9191/api/...`, so the login POST, password included, goes
to port 80 (or 443) of that host. An empty username (the state after install) is sent as a real login. Checked with curl
against localhost for each shape. Fix: a pure `NormalizeHostSetting()` (trim, strip a scheme, strip a trailing `/` or
path, split a non-IPv6 `:port`), and a "not configured" state with one notification while the username is empty.
Behaviour change.

#### An empty guide after a successful fetch is never logged, and the shared-number refusal needs both debug switches

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (logs vs TROUBLESHOOTING); MEDIUM; diagnosability; log and
docs only.** "Guide empty, channels play" has four causes the log cannot tell apart once `/output/epg` answers 200: no
programmes sent, XMLTV channel ids not matching the channels' keys (the lookup misses silently), two channels sharing a
number (the addon then reports no guide for both, on purpose), or a stale guide kept. The guide load logs only failures,
and `GetEPGForChannel()`'s shared-number refusal is a DEBUG line behind `m_debugLogging`. TROUBLESHOOTING has no entry
for it. Fix: one line per guide load (programmes, channel ids, how many channels matched), one WARNING when
`FindAmbiguousChannelNumbers()` is non-empty and changed, and a TROUBLESHOOTING entry for shared numbers.

#### A timeshift buffer that fails for good writes nothing to Dispatcharr's log, and its ffmpeg.log is deleted with it

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (logs vs TROUBLESHOOTING); MEDIUM; diagnosability; plugin log
only.** When ffmpeg exits before its first segment (a provider limit, a 403, no connection), the `BufferFailedError`
branch of `timeshift_buffer`'s action handling tears the buffer down and returns the message, with no logger call; the
server log shows `started ffmpeg pid=...` and then nothing. The cause and the last ffmpeg lines go only into the answer,
which reaches `kodi.log`, and the teardown removes the channel folder with `ffmpeg.log`. The bug template asks for
Dispatcharr's logs for a plugin issue. An ordinary stop is also unlogged. On 0.34 Celery may log the raised error on the
action path (not confirmed); the file-server manifest route logs nothing. Fix: a WARNING with the channel and message in
the fatal branch and an INFO line on teardown. Moves the plugin's version.

#### Seven smaller logging fixes: levels, wording and missing lines

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (logs vs TROUBLESHOOTING); LOW; diagnosability; log text only,
grep the tests for matched substrings first.** (1) A successful `get_edl` logs nothing, and the plugin's reason for an
empty answer ("No EDL file for this recording...") is dropped: one DEBUG line with the count and the sanitized message.
(2) Every Server-side open failure ends with "confirm the timeshift_buffer Dispatcharr plugin is installed and enabled,
and that this addon's configured account is a Dispatcharr admin", even when the plugin itself answered (a provider 403,
the buffer limit): add the hint only for a `run/` 403 or 404. (3) No line names the addon's or Dispatcharr's version:
one INFO line at start with both, the timeshift mode and http/https plus port (no host). (4) The login backoff is never
logged, and during it every call replays the stored error as if the server had just answered: one WARNING when it is
armed (status, seconds until the next try) and a "not retried yet:" prefix; see also "A login 429 counts toward the
credential backoff". (5) Seven startup-sync failures (`could not read/check ...`: admin flag, DVR access, catch-up,
zone) and the realtime connect failure log only with both debug switches: ungate the seven, and log the first realtime
failure of a streak at WARNING. (6) An unreachable server writes about 120 default-level lines an hour, half of them the
"deferring the guide fetch" WARNING repeating the ERROR before it: ERROR on the first of a streak and when the text
changes, DEBUG for repeats, one INFO on recovery. (7) A deliberate series-rule refusal (the cases TROUBLESHOOTING calls
"not bugs") is logged as a WARNING and then an ERROR "failed to delete timer": return it without the generic ERROR.

### Architectural / concurrency

#### A destroy waits about half a second for its abort to reach a request in flight

**Opened 2026-11-29, from the review and live check of `Piers`'s settings re-delivery destroy fix (its `CLOSED_ITEMS.md`,
"A background thread can write `settings_redelivery` while the PVR instance is being destroyed"); LOW; shutdown latency, not
a hang; untested side.** `Shutdown()` calls `AbortInFlightRequests()` first, which only sets `m_abortRequests`. A
transfer sees it in `XferInfoCallback()`, which libcurl calls when data moves and, on an idle transfer, only every so
often (`TransferAbortResult()`'s comment says about once a second). So a request waiting on a server that has not
answered yet carries on until the next call. Measured: the glue scenario `redelivery_destroy` (one request held by the
fake) destroyed the instance in 480 to 501 ms on every run, with and without the fix, under ASan and TSan; live on Kodi 22
RC2 (Linux), the addon logged the aborted request 455 ms after Kodi's "Destroying PVR client", and Kodi's main thread
waits in that destroy on exit, on an addon disable or update, and on every client restart. The wait is per destroy, not
per request, since every transfer polls the same flag. Measured on `Piers` (Kodi 22); `Omega` aborts the same way (`XferInfoCallback()` on the same flag), and has no such glue scenario. Options, none tried: wake the
transfers at once (running requests on a libcurl multi handle, which has a wakeup call; a large change), or make the abort
close the transfers' sockets (`CURLOPT_OPENSOCKETFUNCTION` recording each socket, `shutdown()` on abort), which ends a
blocked wait at once but needs care against a socket libcurl has already closed and reused. Worth it only if destroy
latency is shown to matter, for example on a slow box where Kodi's exit is already long.

**From Kodi's source, 2026-12-18** (the 2026-12-18 review sweep). The constructor and destructor both run under
`IAddonInstanceHandler`'s static lock, so no other binary addon instance of any kind can be created or destroyed
meanwhile, and, on a restart, under the PVR clients lock, so the GUI stalls on any `GetClient()` for as long. Kodi's
main thread waits on the destroy itself only at exit (`CPVRManager::Deinit()`); a restart or disable runs it on a job
thread and an update in `OnPreInstall()`, where the main thread stalls only through the clients lock. The constructor's
own sequential requests (about ten in `Initialise()`) hold the same locks for as long; moving the padding, zone, admin
and catch-up syncs to the background thread would shorten that if it ever matters.

#### A PVR restart the addon did not ask for loses a parked padding push

**Opened 2026-12-18, from the 2026-12-18 review sweep (Kodi's PVR call contract); LOW; lifecycle; untested side.** Kodi
destroys and re-creates every PVR instance whenever any PVR addon is installed, updated, enabled, disabled or answers
NEED_RESTART (`CPVRClients::UpdateClients()`, both lines), and on this addon's own update
(`CPVRClient::OnPreInstall()`). The restart handshake (`m_restartPending`, the padding hand-off) assumes the addon
asked, so on such a re-create a padding push parked for `RetryDeferredServerSyncs()` is neither handed off nor sent, and
the next instance's sync writes the server's value back over the user's edit. Fix: hand a parked push off in
`Shutdown()` when no restart was requested (small behaviour change). The contract is now noted beside
`m_restartPending`.

#### A restart prompt raised from the addon's own thread can hang a destroy that joins it

**Opened 2026-12-18, from the 2026-12-18 review sweep (Kodi's PVR call contract); LOW; hang lead; untested side.** A
settings write that brings in a connection change makes Kodi show its "needs restart" dialog on the writing thread and
block it until the user presses OK (`CAddonDll` creating `CAddonStatusHandler` on the same thread, with a static lock
held across the dialog; both lines). The settings re-delivery write runs on a tracked thread, which `Shutdown()` joins.
If the instance is destroyed for another reason while that dialog is open (another PVR addon updating, a disable, a quit
not made through the GUI), the destroying thread joins it while holding Kodi's PVR clients lock, and a GUI thread that
then needs that lock can no longer dismiss the dialog. Needs a save during construction, an unattended prompt and an
unrelated destroy at once, so rare; from reading only. No cheap fix; recorded so it is recognised if seen.

#### Settings writes during a restart take the same locks in the same order that aborted Kodi 22

**Opened 2026-12-18, from the 2026-12-18 review sweep (Kodi's PVR call contract); LOW to MEDIUM; Kodi 21; untested
side.** `Piers` holds the addon's settings writes until Kodi has registered the instance (`f42ac30`), fixing Kodi 22's
abort on an in-session restart after a change of server address. It was not ported because Kodi 21.3 did not crash on
the same change live (2026-11-24). Kodi 21's source has all three ingredients, though: `StopClient()` holds
`CPVRClients::m_critSection` across `ReCreate()`, so the constructor runs under it; every setting write reaches
`IsWindowActive()` and the graphics lock (`AddonBase.cpp`, `GUIWindowManager.cpp`); and the GUI thread takes the clients
lock under the graphics lock whenever a visible item reads a recording's resume point
(`PVRRecording::GetResumePoint()`). So the live result was timing, not structure, and an address change still writes
`api_key_host` on the constructing thread here; a background write during the restart's join is a hang rather than an
abort. Options: port `m_settingsWritesHeld` and `SettingsWritesBlocked()` (timing only), or keep the decision with the
reason corrected (`BRANCHES.md` was corrected on 2026-12-18).

### Design decision needed

#### An in-progress recording never gets a resume point or a watched mark

**Opened 2026-12-18, from the 2026-12-18 review sweep (Kodi's PVR call contract); MEDIUM; behaviour; untested side.**
VideoPlayer fills the stop bookmark only when the stream's start time is 0 (`VideoPlayer.cpp`, both lines), and
`OnPlayerCloseFile` returns at once on an empty bookmark (`ApplicationPlayerCallback.cpp`). The addon reports an
in-progress recording's real start time (`GetRecordedStreamTimes()` on `Piers`, the recording branch of
`GetStreamTimes()` on `Omega`), so stopping one saves no resume point and playing it to the end sets no play count;
finished recordings are fine (Kodi uses the demuxer's times). The reason in `DispatcharrClient.h` for the non-zero start
applies to live channels only: `CPVRGUITimesInfo` resets unless a channel is playing. A non-zero start also makes
`GetContentRanges()` return no cut or chapter ranges. From Kodi's source, not seen live. Fix: report start time 0 for a
recorded stream, keeping the growing end; needs a live check that the seek bar still tracks, and a decision on the side
effect: a stop near the current end would then mark a still-growing recording watched.

#### Recordings carry no channel name, and Kodi keys their resume state on a path that changes

**Opened 2026-12-18, from the 2026-12-18 review sweep (Kodi's PVR call contract); LOW; display and data loss; untested
side.** The recordings loop never calls `SetChannelName()`, and Kodi does not derive a recording's channel from its
channel uid, so its channel label falls back to the provider name and JSON-RPC's `channel` is empty (`PVRGUIInfo.cpp`,
`PVRRecording.cpp`). Separately, with `SetSupportsRecordingPlayCount(false)` Kodi keeps a recording's resume point and
play count in its video database under a `pvr://` path built from the directory, title, season and episode, year,
episode name, channel name, start time and id (`PVRRecordingsPath.cpp`), read once when it first sees the recording. A
rename, Dispatcharr's later enrichment of the title or episode, or the placeholder title's replacement changes the path,
so the state is gone after Kodi restarts (`TROUBLESHOOTING.md` notes it since 2026-12-18). Setting the channel name
changes every path once, and again on a channel rename. The real fix for both is the play-count and last-position
capabilities backed by an addon-side store keyed by recording id; decide whether that is worth it before setting the
channel name.

#### A successful empty channel list wipes Kodi's channels

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (fault injection); LOW; design decision; glue.**
`EnsureChannelsLoaded()` commits any successful answer, so a 200 with `[]` where the addon held channels leaves 0
channels and 0 groups, drops the guide and triggers the resync; Kodi then deletes every channel of the client and its
per-channel settings. The same answer on groups removes every group, and on recordings empties the recordings and
one-off timers. A server that really has no channels gives the same answer. Options: treat populated-to-empty as suspect
once (keep the old list, refetch after the one-minute gate, accept the second empty answer), or record that an empty
answer is trusted. Reproduced: `FP_EXPECT_KEEP=1 BIN=pvr_harness tests/glue/run.sh fault_probe 0 lists
"f_channels=empty"`.

#### After a Dispatcharr restart, `timeshift_buffer` cleans nothing up until a client runs a plugin action

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (upgrades and saved state); LOW; orphaned files; plugin.** The
reaper and the file server start only inside `Plugin.run()` (`_ensure_reaper_running()`), and the orphan scrub runs only
in the reaper loop; nothing runs at import. Buffers alive at a restart (an image upgrade, or the restart the plugin
README asks for after an update) leave their folders under `storage_path`, about 9 GB each at the README's figures,
until a later action, a disable or delete, or the scrub button. A user who stopped using Server-side mode keeps them
indefinitely. Lead, not reproduced: ffmpeg runs with `start_new_session=True`, so where a restart does not kill the
whole process tree it could keep writing, and since 0.8.19 only the reaper deletes old segments. A version-0 manifest
has no load hook to attach a scrub to. Options: a scrub at import guarded so it runs once per process, or a README line
saying leftovers are cleared at the next Server-side playback or by the scrub button.

### Release, CI and manual testing

#### The glue harness's fake Dispatcharr is more lenient than 0.34.1 in three places

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; test fidelity; glue harness only.** No
live bug is hidden today, but each lets a regression stay green in `glue-harness`: (1) a recording Range at or past the
end gets 416 from the fake, where 0.34.1's recording view clamps only the end and answers 206 with a backwards
`Content-Range` (the addon reaches EOF before asking, in `ReadRecordingStream()`); (2) the fake answers
`/api/accounts/api-keys/` and the plugin `run/` paths without checking credentials, where 0.34.1 requires an
authenticated user (admin for `run/`), so a dropped Authorization header there would pass; (3) with `route_etag=1` the
fake puts an ETag on error answers, which the real plugin never does. From the sources on both sides, not a repro. Fix:
mirror the real shapes in `fake_dispatcharr.py` (206, a 401 without a credential, no ETag on errors), or note the
divergences in `tests/glue/README.md`.

**More found 2026-12-18** (the 2026-12-18 review sweep, against 0.34.1's `RecordingViewSet` and serializers). The fake's
`stop/` always answers 200, where 0.34.1 answers 409 for a recording already completed, interrupted or failed, and its
success body is `{"success": true, "status": "stopped"}`; its `extend/` neither moves `end_time` nor refuses a finished
recording or a non-positive `extra_minutes` (400); a recording PATCH skips the serializer's checks (an end in the past
refused, a past start moved to now, padding applied with a `program`); a recurring rule POST needs no `start_date`,
`end_date` or `days_of_week`; and the series bodies lack `"success": true`. No addon code depends on these today.

#### The plugin tests run on the CI runner's Python, not on the Python 3.13 Dispatcharr 0.34.1 runs plugins on

**Opened 2026-12-13, from a note of the 2026-12-12 bug, security and hardening sweep; LOW; testing gap.** Dispatcharr
0.34.1's image installs Python 3.13 (`docker/DispatcharrBase`) and runs both plugins on it, but `unit-tests-python` uses
whatever `python3` `ubuntu-latest` ships (3.12 today) and pins no version, and the local test runs are on 3.12 as well;
`ruff.toml` targets `py311`. Nothing different was found by reading the calls the plugins lean on (`rglob`, `rmtree`,
`realpath`, `http.server`), so no bug is known; the gap is that a 3.13 change in the standard library (`http.server`'s
request handling, `shutil`, `pathlib`) would not show in CI. Fix: run the plugin tests on 3.13 too, with
`actions/setup-python` pinned by SHA like the other actions (a matrix of the runner's Python and 3.13, or 3.13 only),
and move `ruff.toml`'s target if 3.13 becomes the floor.

#### The addon is built with no exploit-mitigation flags of its own

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening (defence in depth); live-only for the flags
(each platform's build and a load test), unit-testable for a gate check.** The addon's `CMakeLists.txt` sets no
hardening flag, so each shipped library gets its toolchain's defaults. On `Piers`'s published 0.14.7 zips (this branch's
`CMakeLists.txt` sets no flag either): CoreELEC aarch64 has no stack protector, no fortify and no `BIND_NOW` (confirmed
with `readelf`), Linux x86-64 from CI has the stack protector and fortify but no `BIND_NOW`, Android has the stack
protector and `BIND_NOW`, and the Windows DLL has ASLR and NX but not Control Flow Guard. Not a bug by itself: it is
what stands behind a memory-safety bug in the code that parses server data, on CoreELEC especially. Fix: set
`-fstack-protector-strong -D_FORTIFY_SOURCE=2 -D_GLIBCXX_ASSERTIONS` and `-Wl,-z,relro,-z,now` for GCC/Clang and
`/guard:cf` for MSVC in the addon's own `CMakeLists.txt`; optionally have the release gate fail an ELF library without
`BIND_NOW` or a stack-protector import.

#### The Windows release runner's guard against outside pull requests is in a file a pull request can change

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening, documentation.** The `build-windows` job's
`if:` skips a pull request from another repository, and the closed entry "A pull request could run its own build steps
on the Windows runner" reads as if that condition were the protection. A `pull_request` run uses the workflow file from
the pull request's own commit, so a hostile one can drop the `if:` or add a job with `runs-on: windows-latest`, and its
steps then run on the machine that builds the release DLL, which keeps state between runs; the Linux runner that builds
the Linux and plugin zips has no such guard at all. What actually protects both is on the forge: no outside accounts, or
approval required before an outside pull request's run, neither recorded in the repository (the forge's handling was not
checked; reasoning from the trigger's semantics). Fix: record the real control in `docs/BUILDING.md`'s CI section and
the closed entry (outside runs need approval; a pull request touching `.github/` is never approved to run before
review); optionally give the release runners a label only push and tag jobs use.

#### .gitignore does not cover what the documented build and release recipes create in the working tree

**Opened 2026-12-17, from a note of the 2026-12-17 security sweep; LOW; hardening (repository hygiene).** `.gitignore`
covers the build outputs (`build/`, `build-tests/`, `build-glue/`, `dist/`, the libraries) but not `kodi-source/` (the
glue harness's dev-kit checkout, as CI makes it), `site/` (the gh-pages clone in `docs/BUILDING.md`'s repository steps),
`install/` and `prebuilt-downloads/` (`docs/BUILDING.md`'s build steps), `tsan.out` (the `unit-tests-tsan` job's log),
release zips (`*.zip`) or the export and gate directories a release run unpacks (checked with `git check-ignore`). A
`git add -A` run in the wrong place would stage them; the maintainer's local hooks are the only backstop, and an outside
contributor has none. Fix: add those paths (anchored to the repository root) and `*.zip`.

#### The 2026-12-18 mutation pass left `UnicodeText` and parts of four time and text modules unmutated

**Opened 2026-12-18, from the 2026-12-18 review sweep (test effectiveness); LOW; test coverage record.** The pass over
the time, EPG, recording and timer modules was stopped after its harness ran the workspace out of memory (mutants that
allocate without bound, no per-run cap). About 1,900 mutants ran; not run were most of `UnicodeText.cpp`, about 300 of
`TimeUtil.h`'s candidates, the rest of `TimeZoneUtil`, `DateTimeFormat`, `ServerOffsetCrossCheck` and
`SeriesRuleTextMatch`, and the remaining guard and relational mutants on the priority files. Its gaps found so far are
closed in the same sweep's test branch. Next time: cap each test run (`prlimit --as=2G timeout 60`) and keep workers
times `-j` small.

#### No fuzz smoke test runs in CI

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (fuzz refresh); LOW; test infrastructure.** The sweep's own
seeded mutation fuzzers (no libFuzzer or AFL in the build container) ran 14.1 million inputs over 26 C++ parser targets
under ASan and UBSan with no finding, plus 810,000 plugin inputs and 350,000 file-server requests (its plugin findings
were fixed the same day). The drivers are kept by the maintainer outside the repo. A CI smoke run would catch a regression
in a parser that the example-based tests miss: the C++ driver at about 2,000 inputs per target with a fixed seed, the
WebSocket client against fuzzed handshakes, about 3,000 file-server requests, and the plugins' pure helpers. The
state-shape plugin targets belong in it only once their readers' widened exception handling has landed.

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
padding hand-off), once, after a restart for a change of the real-time updates setting, with the same three stacks.

**Root cause in Kodi's source, 2026-12-18** (the 2026-12-18 review sweep; read, not reproduced).
`CPVREpgContainer::UpdateEPG()` creates its `CPVRGUIProgressHandler` only while `m_bIsInitialising` (the first guide
update after a start) and `displayupdatepopup` is on, which is why it strikes right after "Started". The handler's
thread calls `GetWindow()`, which takes the graphics lock. The main thread, holding that lock while drawing, reaches
`CreateChannelEpg()` and waits in `WaitForUpdateFinish()` for `m_updateEvent`. `UpdateEPG()` ends with
`progressHandler.reset()`, whose `~CThread` joins the handler's thread, before it sets `m_updateEvent` (Kodi 22
`EpgContainer.cpp`, the `reset()` about 25 lines above the `Set()`; Kodi 21 the same order). An upstream fix is to set
the event before destroying the handler, or not to join under it. A possible user workaround, untested live:
`<epg><displayupdatepopup>false</displayupdatepopup> </epg>` in `advancedsettings.xml`, which keeps the handler from
being created.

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
**Not fixed in 0.35.0 (2026-12-21; read in its source, not measured):** `PluginRunAPIView._run_via_worker()` still calls
`apply_async()` from the gevent web worker (`gevent = 400` in `docker/uwsgi.ini`). 0.35.0's changelog fix for leaked
descriptors in gevent workers is a different leak: the epoll and eventfd handles of live-proxy threads in a uWSGI
process started without the monkey-patch options. Re-count the descriptors on 0.35 if a server gets upgraded anyway.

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

#### docs/BUILDING.md has no quick start, and most of its length is history and release process

**Opened 2026-12-18, from the 2026-12-18 human-facing documentation sweep (five read-only reviews by doc area); filed
rather than fixed, a restructure.** 82 KB, and a first-time Linux contributor can't find a short path to a build and a
test run: no prerequisites list (CI's are `build-essential cmake libcurl4-openssl-dev pkg-config`), no mention of
`ctest`, `pytest` or the glue harness, and step 1 clones the Kodi branch head although `KODI_COMMIT`'s comment in
`build.yml` says the head builds an addon Kodi 22.0 RC1 refuses (the pinned commit should be the default, the head the
exception). Windows step 2 holds a 38-line audit narrative and the long-paths note the repository-rename story; the
CoreELEC section is about 20 KB, mostly first-build history, with Omega's `DEVICE`/`ARCH` values primary on `Piers`; the
Android section is the same; three blocks aren't about building (Kodi's first-boot EPG sync on slow hardware, "What
Windows TLS this addon actually uses", the Linux 0.4.0 anecdote with the SSH/Wayland launch crash). Proposal: a Linux
quick start first (packages, the unit tests, Kodi at `KODI_COMMIT`, the harness `make`, where the zip lands, the
rebuild trap), then per-platform recipes with a Piers/Omega values table, history compressed to pointers at the
`CLOSED_ITEMS.md` entries that already hold it, and "Release assets" plus "Distribution: the Kodi repository" either
moved to a new release document under `docs/` or kept under a "Maintainer: releasing" divider. Estimated 82 KB to about 30 KB.
Constraints: keep the Windows archive rows (`tools/tests/test_dependency_pins.py`) and the `zip_plugins.py` line
(`tools/tests/test_plugin_zip_contents.py`) or retarget the tests; keep or update every heading other files cite ("Linux
/ macOS", "CoreELEC on an ODROID N2+" (`package.mk`), "Which CI jobs run", "Rebuilding after an update", "Release
assets" (CLAUDE.md, `build.yml`, README and others), "Distribution: the Kodi repository"); run
`tools/check_doc_refs.py`; Omega's copy is restructured by hand.

#### CHANGELOG.md is two to four times longer than its readers need

**Opened 2026-12-18, from the 2026-12-18 human-facing documentation sweep; filed rather than fixed, a restructure.**
113 KB, 311 bullets, median 43 words; recent entries explain the old bug's mechanism, repeat one change under several
pieces and list changes nobody can observe, and everything before `0.12.0` (29 KB) is the releases whose tags and
assets were cleared on 2026-10-06, with nearly all of the file's incident narrative. Proposal: (1) a house style for
new entries, written into CONTRIBUTING.md's versioning section with a pointer from CLAUDE.md: one sentence of what the
user now sees (about 30 words), a second only for something the user must do; no mechanism or internal names;
invisible changes folded into one closing "robustness and efficiency" bullet; doc-only corrections unlisted unless an
instruction changed; a change spanning addon and plugin described once, under the piece the user must update; only
Added / Changed / Fixed / Removed / Security; one bullet-lead style; within a release, addon then `timeshift_buffer`
then `recording_edl` then the repository addon. (2) Rewrite `0.14.1`-`0.14.7` once in that style (about 20 KB less).
(3) Move everything before `0.12.0` to `docs/RELEASE_HISTORY.md` (it is already that era's table), leaving about ten
lines a user may still need (the two addon-id renames, the `1.0.x` to `0.9.0` step-back, the sports padding setting
added and removed, pause/rewind Off by default, Android since `0.11.0`). (4) Collapse `timeshift_buffer`
`0.6.3`-`0.8.13` and `recording_edl` `0.2.1`-`0.2.3`, which first shipped together in `0.12.0`, into one entry of
user-visible outcomes (`0.8.14` stays separate). (5) Replace each release's four-line prose intro with a fixed two-line
header (Kodi line and counterpart version; plugin versions and what to do). Estimated 113 KB to 45-50 KB. Both
branches (Omega's file has the same entries under `0.13.x`); the published release notes are frozen snapshots, so
nothing already posted changes.

#### tests/glue/README.md mixes how to run the harness with per-scenario history

**Opened 2026-12-18, from the 2026-12-18 human-facing documentation sweep; filed rather than fixed, a restructure.**
32 KB of its 38 KB is per-scenario contracts and fix history (table cells of about 2 KB, 50 lines of run-on prose for
`pvr_harness` with before/after counts and sweep references), and it gives no short way to get Kodi's headers: CI uses a
sparse, blob-filtered fetch of `xbmc/addons/kodi-dev-kit/include` at `KODI_COMMIT` (a few MB), the README only points at
a full Kodi checkout; it also lists no prerequisites (g++ 13+, libcurl dev headers, python3, curl) and its command block
has no `tests/glue/ci.sh` line. Proposal: keep the build/run section and "Limits"; add the sparse fetch (outside the
checkout, or fix the `.gitignore` entry under Fix known with it), the prerequisites and `ci.sh`; make the scenario list
one table for both binaries (scenario and arguments, what it proves in one line, env needed, CI or by hand, rough
duration); move measured before/after numbers and incident references to the matching `docs/TEST_COVERAGE.md`
sections. Estimated about 20 KB less.

#### settings.xml ships about 110 lines of audit history to every device

**Opened 2026-12-18, from the 2026-12-18 human-facing documentation sweep; LOW; filed rather than fixed.** The comments
in `pvr.dispatcharr-unofficial/resources/settings.xml` (around the padding, time zone, realtime and hidden-setting
blocks) and the header of `addon.xml.in` carry numbered audit passes and dated corrections of earlier comments, about
6 KB of a 19 KB file installed with the addon. Not visible in Kodi. Proposal: keep a one- or two-line reason per
setting (for example why a setting is hidden with a `<visible>` child), move the rest to the matching `docs/` section.
Changes a shipped file, so the addon's version moves: batch it with another addon change.

#### docs/TROUBLESHOOTING.md has no entries for the first-run failures, and its order doesn't follow setup

**Opened 2026-12-18, from the 2026-12-18 human-facing documentation sweep; improvement, filed at the maintainer's
request.** The guide covers playback and Kodi quirks well, but a new user who installs the addon and sees no channels,
or no live TV, finds nothing, though the addon already raises a notification for most of these: (1) the account can't
read the channel list ("This Dispatcharr account has the Streamer role..." or "Dispatcharr refused this account access
to the channel list...", `ChannelAccess.cpp`); (2) "too many requests" after wrong credentials (README has it,
TROUBLESHOOTING doesn't); (3) Server-side mode with an account that "isn't an admin -- live channels will fail to play"
(`PVRDispatcharr.cpp`), plus the plugin README's log lines ("the stream was refused with HTTP 403", "the buffer could
not connect to ...") and the restart after a plugin update; (4) Local mode, or "Catch-up through
inputstream.ffmpegdirect (experimental)", without `inputstream.ffmpegdirect` installed (strings.po #30028, #30048: "must
be installed, or live playback fails"); (5) Kodi refusing the addon with "Unknown error" and `version 'CURL_OPENSSL_4'
not found` on LibreELEC and other non-Debian Linux until the next release, and glibc older than 2.38. Recording and
timer problems with a known cause or message but no entry: a repeating timer an hour off after a clock change (the
"Recurring timer: timezone" setting), "...doesn't support partial downloads" (a reverse proxy must pass `Range`),
"Catch-up is disabled for this Dispatcharr account or instance", "Two series rules share one timer in Kodi..." (belongs
in the Series timers section), recording padding greyed out (not an admin), commercials not skipped (the recording_edl
plugin and Dispatcharr's Comskip option). Also: the symptom table opens with playback rows and its order differs from
the sections'; regroup both by stage (installing and starting; channels and guide; live TV; recordings and timers;
Kodi's own quirks). Smaller: the buffer-ended-after-30-s bullet could name the plugin's **Idle timeout (seconds)**
setting; "Kodi's own player decides how long to wait" could give Kodi's 20 s default and point at `curllowspeedtime`;
the Stalls section lacks the You see / Why / What to do labels; "check that the installs are up to date" could name the
release that fixed it. Each entry 2-4 lines.

**Corrected 2026-12-19** (the 2026-12-19 eight-part sweep, logs vs TROUBLESHOOTING). Item (2)'s "too many requests" is
not text a user sees anywhere: 0.34.1 answers a throttled login with `{"detail": "Too many login attempts. Try again
later."}`, and the addon raises no notification or connection state for a login 429, so the only trace is `initial login
failed: Dispatcharr returned HTTP 429` in `kodi.log` (the README now says so). The entry should describe
that.

#### The bug report template doesn't ask for what a diagnosis needs

**Opened 2026-12-18, from the 2026-12-18 human-facing documentation sweep; improvement, filed at the maintainer's request.** `.github/ISSUE_TEMPLATE/bug_report.yml`'s logs field mentions only Kodi's debug logging, while
`docs/TROUBLESHOOTING.md` says most addon lines need the addon's own **Enable verbose debug logging** too (Advanced
category, shown only at the Advanced or Expert settings level); the form doesn't link TROUBLESHOOTING, so known
limitations and Kodi-core quirks arrive as bugs; and it doesn't ask for the **Live TV pause/rewind** mode (Off / Local
/ Server-side), which every live-TV entry branches on, or the Dispatcharr account type (admin or standard). Fix: a
TROUBLESHOOTING link in the intro, both logging switches in the logs field, and two optional fields (a mode dropdown
with "not a live-TV problem", an account-type input).

#### Smaller gaps in the README and the plugin READMEs

**Opened 2026-12-18, from the 2026-12-18 human-facing documentation sweep; improvement, filed at the maintainer's request.** README: (1) the `timeshift_buffer` and `recording_edl` bullets don't link the plugins' READMEs or say their zips
are on the same release page, and Local mode doesn't say to install **inputstream.ffmpegdirect** from Kodi's
repository first (`addon.xml.in` lists it as optional, so Kodi doesn't install it); the three timeshift modes would read
better as a three-row table than inside the `timeshift_buffer` bullet; (2) radio channels are supported
(`SetSupportsRadio(true)`, Dispatcharr 0.32.0 or later) but Features doesn't say so; (3) nothing says the Advanced
category (debug logging, API key) appears only at the Advanced or Expert settings level. Plugin READMEs: (4)
`timeshift_buffer`'s storage step never says the default `/data/timeshift` is on Dispatcharr's mapped `/data` volume,
and "persistent" is the wrong test (free space is: about 9 GB per channel watched at once at default settings); (5)
`recording_edl`'s action table lists ids where the admin sees labels; add a label column; (6) the admin requirement is
worded as `user_level >= 10`, where the reader's question is which account to enter in Kodi; (7) neither says which
Dispatcharr version it was checked with or points at the README's 0.34 plugin-stop note. Plugin code: (8) action and
error messages name setting ids ("the test_channel_uuid setting", "max_concurrent_buffers", "storage_path") where the
plugin page shows labels; grep `src/` and the tests for matched substrings first, and it moves the plugin's version.

#### Kodi shows no release notes or disclaimer for the addon, and CHANGELOG.md doesn't say which release line it covers

**Opened 2026-12-18, from the 2026-12-18 human-facing documentation sweep; improvement, filed at the maintainer's request.** `pvr.dispatcharr-unofficial/addon.xml.in` has no `<news>`, the only release text Kodi shows (in the addon's
information dialog), so a user updated through the Kodi repository never sees "what changed" or "redeploy the plugin";
and the "unofficial, not affiliated" statement is the tail of `<description>` rather than a `<disclaimer>`, which Kodi
shows as its own field. A `<news>` of a few lines per release, leading with any action needed, adds a release step
(and could get a consistency test that it names the current version). Separately, `CHANGELOG.md`'s preamble never says
it is one line's file (`Piers`: `0.14.x`, `Omega`: `0.13.x`, shared up to `0.13.0`) and doesn't link the other
branch's; README links it relatively, so a reader gets whichever branch they browse. Add a line on that and on the
heading scheme (bare `[x.y.z]` is the addon, a backticked name a plugin or the repository addon). Also, the next time
the repository addon's `addon.xml.in` changes for a real reason: its comment cites `docs/BUILDING.md`, "Kodi
repository", whose heading is "Distribution: the Kodi repository".

#### CONTRIBUTING.md misses rules a contributor will break, and SECURITY.md's scope misses a piece it supports

**Opened 2026-12-18, from the 2026-12-18 human-facing documentation sweep; improvement, filed at the maintainer's request.** (1) `.github/PULL_REQUEST_TEMPLATE.md` says CONTRIBUTING explains each point, but its "Docs updated where behaviour
changed (README for users, `docs/` for the why)" has no counterpart there (CLAUDE.md's "Docs split by audience"); (2)
CONTRIBUTING doesn't say a new pure-logic module gets `tests/test_<module>.cpp` and a line in `tests/CMakeLists.txt`,
or that a bug fix on the tested side gets a test that fails without it; (3) its pytest bullet lists plugins, `tools/`
and version files, but `tools/tests/` also reads `docs/` (OPEN_ITEMS counts, doc citations, BUILDING.md pins), so a
docs-only change can fail `unit-tests-python`; simplest is "run `pytest` before every push". (4) It would be more direct
led by a ten-line checklist (target branch first, then format, tests, docs, privacy, how you tested) and one four-row
table of the test layers, replacing the CI inventory it gives twice; its platform list omits Android (CLAUDE.md too).
(5) `SECURITY.md` lists the Kodi repository addon as supported but its Scope covers only the addon and the plugins; add
the repository addon and its index (anything that would let someone other than the maintainer change what Kodi
installs).

#### Kodi: an addon call can enter after the wait that is meant to precede a destroy

**Opened 2026-12-18, from the 2026-12-18 review sweep (Kodi's PVR call contract); LOW; Kodi limitation; not
reproduced.** `CPVRClient::DoAddonCall()` checks that calls are not blocked and then counts the call in, and `Destroy()`
sets the block and waits for the count to reach zero; neither step is atomic with the other, so a call that passed the
check can enter after the wait returned, and an exit interleaved with another entry can leave the event signalled for
that whole call (`PVRClient.cpp`, both lines). Instruction-sized windows; Kodi stops its own PVR, EPG and GUI-info
threads first. The addon's `Shutdown()` relies on Kodi's guarantee. Optional hardening: a shared lock at each entry
point and an exclusive one in `Shutdown()` after `AbortInFlightRequests()`; otherwise only worth a Kodi report.

#### Dispatcharr 0.35.0 changes how a live channel starts and where a new client joins

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (Dispatcharr look-ahead, `dev` 90 commits past v0.34.1);
MEDIUM; behaviour shift; re-time on the release candidate.** On `dev` (a3bd42c0, 8efad618, c63bcf38, edb06808):
`experimental_ingest_buffer` defaults to on, a cold channel is promoted after at least 2 s of stream time (up to 3 s of
waiting for 6 s) instead of after 4 chunks, low-bitrate channels publish on a 6 s cap, every new client's first bytes
are trimmed to a video keyframe with PAT/PMT and SPS/PPS prepended (`resolve_join_position`,
`prepare_first_join_chunk`), and `new_client_behind_seconds` goes from 5 to 6. Installs that saved their proxy settings
keep their stored values. The live proxy views, status codes, `Retry-After` and the `live:channel:*:metadata` fields are
unchanged, so nothing breaks; a provider with no opening burst should start a few seconds slower, radio faster, and the
mid-GOP join failures the plugin works around may go away server-side. When it ships: re-run the cold-start timings
(first play, twenty cold starts, `start_buffer` to first segment) with the setting on and off, and move
`timeshift_buffer`'s "5 by default" comment and `_DEFAULT_NEW_CLIENT_BEHIND_SECONDS` fallback to 6.
**Shipped in 0.35.0 (2026-12-21; checked against the `v0.35.0` tag's source, not yet live):** all four commits are in
it, the setting was renamed before release to `advanced_stream_analysis` ("Advanced stream analysis", Settings → Proxy;
`apps/proxy/config.py` defaults it to true), and `new_client_behind_seconds` defaults to 6 for fresh installs only.
The `live:channel:{uuid}:metadata` hash still carries `stream_id` and `stream_switch_time`, which the plugin's
stream-switch detection reads; 0.35.0 only adds keys. The re-timing is now due, and should note which value the lab
server's saved proxy settings hold.

#### Dispatcharr 0.35.0 drops the guide's `xmltv_ns` episode number for season 0 or episode 0

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (Dispatcharr look-ahead); LOW; behaviour shift; tests and
comments only.** On `dev` (5adb6f21) `generate_epg` writes `xmltv_ns` only when season and episode are both 0 or more,
so a special no longer arrives as `-1.N.`. With an `onscreen_episode` such as `S0E3` the result is the same (season 0,
episode 3); without one the export writes `E3` and the special's season becomes unknown, so `SetSeriesNumber(0)` is no
longer called. When it ships: a parser test for the onscreen-only shapes, and reword the `XmlTvParser.cpp` comment (and
its test) that says Dispatcharr's export writes -1 for season 0.
**Shipped in 0.35.0 (2026-12-21; read in the `v0.35.0` tag's `apps/output/epg.py`):** unchanged from `dev`. The
onscreen element is `onscreen_episode` when the stored guide data has one, else `E<episode>`, so a special keeps season
0 only when its guide source supplied an onscreen number, and an
episode 0 of a real season now loses that season too (it used to arrive as `<s>.-1.`). The addon cannot recover the
season from that export; the comments to reword are `src/PVRDispatcharr.cpp`'s at `SetSeriesNumber` and
`tests/test_xmltv_parser.cpp`'s specials test. Keep `ParseEpisodeNum()` accepting -1 for servers before 0.35.
Whether to raise the lost season with Dispatcharr is the maintainer's call.

#### Dispatcharr 0.35.0 reworks the catch-up proxy pool and applies per-user network limits to recordings

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (Dispatcharr look-ahead); LOW; behaviour shift; re-test when
it ships.** On `dev` (3242be2d, fd6127f3) a catch-up session holds one provider slot shared by its streams, and a seek
that displaces a running stream joins at once instead of waiting up to 2 s and failing over; the external statuses (503
"Stream slot busy", 416, 401) are unchanged. New: `catchup_proxy` answers 403 when the user's own
`allowed_networks.STREAMS` excludes the client, and the recording `file` and `hls` views get the same check (0034b622),
so an account with a personal network list that excludes the Kodi box can no longer play recordings or catch-up. When it
ships: re-run `CATCHUP.md`'s seek timing, and add a TROUBLESHOOTING line for the 403 if it turns up.
**Shipped in 0.35.0 (2026-12-21; checked against the `v0.35.0` tag's source, not yet live):** all three commits are in
it (changelog: #2080, and the two STREAMS network-restriction entries under Security). `apps/timeshift/views.py` drops
the busy-session preempt and wait for per-stream holds on one shared slot; `network_access_allowed(..., "STREAMS")`
guards catch-up and both recording views. Seek timing is now due.

#### Dispatcharr's plugin framework: a new 503 from `run/`, safe mode, and stricter manifest versions on a branch

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (Dispatcharr look-ahead); LOW; plugin API; comments and docs
only.** On `dev`: importing, enabling or deleting a plugin reloads only that plugin (89d1fc24); `run/` can answer 503
`{"success": false, "error": ...}` when the shared reload lock cannot be opened, handled as an ordinary failure but
missing from `PluginRunResult.h`'s list of non-2xx answers; and with `DISPATCHARR_SAFE_MODE=true` (e3c8bf81) no plugin
loads, so Server-side mode fails on every channel open and no EDL markers arrive. On the `feat/plugin-pages` branch
only: an invalid or unknown `manifest_version` is refused at enable (ours declare none, legacy version 0, which still
loads), and plugins can serve sandboxed pages, which could host a buffer status page. When the release lands: the 503 in
the comment, a safe-mode line in both plugin READMEs, and a note on any future move to manifest version 1 or 2.
**Shipped in 0.35.0 (2026-12-21; read in the `v0.35.0` tag's source):** the targeted reload, the 503 (raised as
`PluginRefreshError` from `discover_plugins()`, which `run/` calls first) and safe mode (`dispatcharr/safe_mode.py`)
are in it; the manifest-version check and plugin pages are not. Also new in 0.35.0 and harmless here: `run/`'s
"started" answer gains a `trigger` field, and the plugin list no longer returns settings to non-admins (neither the
addon nor the plugins read that list).

#### Dispatcharr 0.35.0 gives channel groups a saved order Kodi could use

**Opened 2026-12-19, from the 2026-12-19 eight-part sweep (Dispatcharr look-ahead); LOW; optional feature.** On `dev`
(migration `0042_channelgroup_sort_order`) `/api/channels/groups/` items gain `sort_order` (null when unset) and
`min_channel_number`; the list order itself is unchanged and the addon ignores unknown fields. If the admin's group
order should show in Kodi, `GetChannelGroups()` could sort by it once the release ships.
**Shipped in 0.35.0 (2026-12-21):** unchanged from `dev`, with `POST /api/channels/groups/reorder/` (admin only) to
save the order. In 0.35.0 the order already decides the category order its own Xtream Codes output sends
(`get_live_categories`), with unranked groups after the ranked ones by lowest channel number, so following the same rule
in Kodi would match what other clients show.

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

#### 32-bit CoreELEC on Kodi 21 can't install from the repository

**Opened 2026-11-30, from GitHub issue #3 (reported 2026-11-24); cause read from Kodi's and CoreELEC's source, not yet
seen live here; documented, fix deferred.** On CoreELEC 21's 32-bit `arm` images (Amlogic-ng), the repository shows
only itself: that Kodi build does not accept the CoreELEC entry's `linux-armv7`, and every tag it does accept (`all`,
`linux`) every other Linux Kodi 21 accepts too (`BUILDING.md`, "Distribution: the Kodi repository", the **Platform**
bullet). The reporter found `linux` but no `linux-armv7` in their `kodi.bin`, which agrees. README.md and
TROUBLESHOOTING.md send those users to Install from zip, so they get no automatic updates. The fix, if they ask for
updates: a second repository addon with its own id, version and Kodi 21 index, in which the CoreELEC entry is tagged
`linux`, installed only on those boxes. The cost is a fifth versioned piece through `tools/build_kodi_repo.py`, the
release gate and the Pages site, and the risk that a copy installed on a Linux PC offers it the ARM build. `Omega`
only: `Piers`'s CoreELEC build is `aarch64`. `tools/tests/test_build_kodi_repo.py` pins what that Kodi is offered.

### Tooling (tools/)

#### kodi_screenshot.py still takes the Kodi webserver password on the command line

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; hardening; unit-testable
(`tools/tests/`).** `kodi_smoke_test.py` refuses `--password` (a command line is visible to every user of the machine)
and reads `KODI_JSONRPC_PASSWORD` or prompts, but `tools/kodi_screenshot.py` imports the same `JsonRpcClient` and kept
`--password`, so the password lands in `ps` and shell history; it also has no `--https`, so the Basic credentials always
go in clear. Fix: reuse `_resolve_password("KODI_JSONRPC_PASSWORD", ...)`, refuse `--password` the same way, and pass
`https=`.

#### The release gate accepts zip entry names that Windows reads as another entry's file

**Opened 2026-12-13, from a note of the 2026-12-12 bug, security and hardening sweep; LOW; hardening; unit-testable
(`tools/tests/test_check_release_zip.py`).** `check_release_zip.py` refuses absolute, climbing, drive-letter and
backslash names and repeated or case-colliding ones, but a probe zip holding `a/addon.xml` beside `a/addon.xml::$DATA`,
`a/addon.xml.` or `a/addon.xml ` passes, as does a reserved device name such as `a/AUX`. On NTFS the first three are the
same file as `a/addon.xml` (a stream suffix, a trailing dot or space is dropped), the same class as the repeated-name
check. Needs a hostile zip, which only the release's own build produces; whether Kodi's Windows extraction honours those
names was not tested. Fix: refuse a `:` anywhere, a path component ending in `.` or a space, and the reserved device
names (`CON`, `PRN`, `AUX`, `NUL`, `COM1`-`COM9`, `LPT1`-`LPT9`, with or without an extension).

#### The release gate does not hold an addon zip's addon.xml to the tag beyond its id, version and library

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening; unit-testable
(`tools/tests/test_check_release_zip.py`).** `check_release_zip.py` compares `resources/` with the tag and the
`kodi.binary.*` imports across zips, but reads `addon.xml` only for the id, version, library attribute and those
imports, so a hand-built zip from a tree with an edited `addon.xml.in` passes with an extra required `<import>` (which
Kodi installs from the user's repositories) or a different `<source>`, and `build_kodi_repo.py` copies that `addon.xml`
into the index as it is. Reproduced on `Piers`'s eight real 0.14.7 zips (the gate is the same here but for six lines):
after both edits to the Windows zip the gate's output was byte-identical. The id, version and library are also read by
regular expression from the raw bytes, comments included, so a commented-out `<addon ...>` before the real one is what
the gate checks (hand-crafted only). Fix: parse `addon.xml` with an XML parser and compare it with the tree's
`addon.xml.in`, the build-substituted parts masked.

#### The release gate's plain-HTTP check on the repository addon matches one spelling only

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening; unit-testable.** `plain_http_urls()` is
case-sensitive, knows only `http://`, and recognises the repository extension only as `point="xbmc.addon.repository"` in
double quotes. Reproduced with a repository zip built by `build_kodi_repo.py`'s own helpers: lowercase `http://` fails
the gate, but `HTTP://`, `Http://`, `ftp://` and `http://` with a single-quoted `point=` all pass. `fill_template`
accepts lowercase `https://` only, so today only a URL written into the template itself or a hand-made repository zip
gets there; with hashes off, a man in the middle would then choose what Kodi installs. Fix: parse the `addon.xml` and
require every `info`, `checksum`, `datadir` and `artdir` value of a repository addon to start with lowercase `https://`
(an allow-list, not a deny pattern).

#### The plugin and repository zip tools pack whatever a symbolic link in the tree points at

**Opened 2026-12-17, from the 2026-12-17 security sweep; LOW; hardening; unit-testable.** `zip_plugins.py` and
`build_kodi_repo.py` walk the tree and read each name by path, so a tracked symbolic link (git mode 120000) is packed as
an ordinary member holding its target's contents; `check_release_zip.py` reads the tree the same way, so its comparison
agrees with the zip. Reproduced: a link to a file outside the tree was packed into a plugin zip and passed the gate, and
a link to `/proc/self/environ` packed the zipping process's environment. No symbolic link is tracked today. Needs a
merged pull request adding one that review missed. Fix: refuse anything that is not a regular file in `plugin_members()`
and `build_repository()`, and add a `tools/tests` check that no tracked path has mode 120000.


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

Proposals, not bugs, from the 2026-11-28 refactoring and optimization sweep: five more read-only reviews over the same
areas (CI left out, after the two CI speed sweeps), told not to repeat the 2026-11-22 sweep, each proposal checked
against the code before it was filed. None of its 14 entries is open: all were fixed between 2026-11-29 and 2026-12-01
(`CLOSED_ITEMS.md`). Its measurements were from out-of-tree builds and micro-benchmarks on one x86 Linux machine (g++
-O2, Python 3.12); nothing was measured on an ARM box.

Proposals, not bugs, from the 2026-12-17 performance sweep: five read-only reviews by area on `Piers`
(DispatcharrClient; PVRDispatcharr and WebSocketClient; the other `src/` modules and the Catch2 suite;
`timeshift_buffer`; `recording_edl`, `tools/`, the glue harness and the Python suite) against Dispatcharr 0.34.1's
source, told not to repeat the two earlier sweeps, each proposal checked against the code before it was filed, each also
checked against this branch's code. Fifteen entries, ranked by expected payoff; the first two need a decision before any
work. Measurements are from out-of-tree builds and benchmarks on one x86 Linux machine shared with the other reviewers
(g++ -O2, Python 3.12, ffmpeg 6.1); nothing was measured on ARM or against a real server. Looked at and not worth it
there: a key-filtered or SAX parse of the JSON lists (about 25% of a parse that runs hours apart), conditional GETs or
gzip (0.34.1 offers neither on these endpoints), the timeshift file server's per-request path (0.9 ms a manifest poll,
1.0 ms a 256 KiB segment read), the WebSocket idle wake-ups, `recording_edl`'s scrub walks and staging-folder lookups,
and storing an entry's categories as one string.

#### Server-side timeshift waits out ffmpeg's full default input probe before the first playlist on a cold start

**Opened 2026-12-17, from the 2026-12-17 performance sweep; HIGH payoff, MEDIUM-HIGH risk; design decision needed, then
a live check.** `_build_ffmpeg_command()` passes no input options before `-i`, so for MPEG-TS ffmpeg keeps probing for
its default 5 s of stream time even after every stream is found, and nothing is muxed until the probe ends. Measured
with the plugin's own argv on ffmpeg 6.1 against a paced 4.5 Mbit/s 720p source with a 2 s GOP, seconds from spawn to
`live.m3u8`: 5.2 with no initial burst, 3.2 with a 2 s burst, 1.2 with a 4 s burst; with `-analyzeduration 3M` 3.2, 1.2
and 0.06. The lab's 3.0-4.5 s from `start_buffer` to the first listed segment (`docs/TIMESHIFT.md`) fits the 2 s burst
row. The cost: the same option also shortens the wait for a stream still lacking parameters (7 s by default), so a
mid-GOP join whose next keyframe is further away than the new value exits 234 and restarts on the `hls` fallback (one
audio track, no subtitles); every 6 s GOP case measured at 2 s and two of three at 3 s did. Options: accept that for
GOPs over 3 s; retry once on the mapped argv with the default probe before the fallback and remember the channel; or a
setting that defaults to today. Live checks before choosing: Dispatcharr's own ffmpeg (8.1 on 0.33, 9.0 on 0.34) may
already end the probe early; the first manifest would list one segment, not two or three (a thinner tail cushion); DVB
subtitle and teletext streams must still be found; the start-timing constants tuned to today's probe. Tests: an argv
test for the flag, plus a decision test beside `_should_restart_without_audio_map()` if the retry is chosen; the
real-ffmpeg mid-GOP tests need re-timing. Plugin version bump.

#### The periodic whole-guide fetch runs even when no EPG source was refreshed on the server

**Opened 2026-12-17, from the 2026-12-17 performance sweep; potentially HIGH payoff, MEDIUM-HIGH risk; design decision
needed (changes what a setting means).** With realtime updates on, a finished EPG refresh already schedules a guide
fetch 330 s later, yet the `epg_refresh_hours` poll (gate: `ShouldAttemptGuideFetch`) still downloads and parses the
whole guide on top; with realtime off (the default) the poll is the only signal. `docs/EPG.md` records the guide export
taking 24 s against a real instance, and each client repeats it six times a day at defaults. Two variants, neither
tried: stretch the periodic staleness (to a day, say) while the realtime session is healthy, falling back to
`epg_refresh_hours` when it is not; or, with realtime off, read the EPG sources list first and skip the guide when no
source's `updated_at` moved since the last good load. Caveats: dummy-EPG channels are generated only 3 days ahead, so
some periodic fetch must stay; re-pointing a channel at other EPG data moves no source's `updated_at`; `updated_at` also
moves on a failed refresh (an extra fetch only); whether a non-admin account may read the sources list is unchecked.
Found by reading the code and 0.34.1's source, nothing measured. The staleness decision is pure (`Staleness.h`); the
sources check is live-only.

#### Every guide load makes Kodi re-import every channel's guide, changed or not

**Opened 2026-12-17, from the 2026-12-17 performance sweep; MEDIUM payoff, MEDIUM risk; pure compare unit-testable,
trigger loop live/glue.** After any successful `EnsureEpgLoaded()` the refresh thread calls `TriggerEpgUpdate()` for
every channel. Read in Kodi 22's source: each becomes a forced update, a full `GetEPGForChannel()` for that channel and
an `UpdateEntries()` pass that reads the channel's stored tags from SQLite and scans them once per new tag. This comes
on top of Kodi's own `epg.epgupdate` pass, so at defaults the whole lineup is re-imported up to 18 times a day instead
of 12, and far more with a short `epg_refresh_hours`; `docs/BUILDING.md` already records an old Android device still in
its first all-channels round after 28 minutes. Proposal: after the swap the old guide belongs to the worker, so compare
each channel's old and new entries (under `m_dataMutex` one channel at a time) and trigger only channels whose guide
changed, are new, or changed guide key or ambiguity, always on the first load, with a maximum-silence fallback like
`kChannelSyncMaxSilenceHours`. The compare must drop old entries that merely aged out (the server filters on end time
against now minus the past days, so every list's head moves on every fetch) and then require equality on every field
`GetEPGForChannel()` emits. Measured (x86): 12.8 ms for 200,000 entries, 53 ms for 800,000, off Kodi's threads. Tests:
Catch2 table for the compare (aged-out head, new tail entry, changed title, new past entries with catch-up on, empty to
non-empty), a glue scenario counting triggers over two identical loads and one with a single channel changed, and a live
check that an edited programme still shows promptly.

#### The guide parse keeps the whole XML tree alive while it builds the guide map

**Opened 2026-12-17, from the 2026-12-17 performance sweep; MEDIUM payoff, LOW risk; unit-testable (`XmlTvParser`).**
`XmlTvParser` builds the per-channel map beside a pugixml DOM that lives until the parse returns, and glibc then cannot
give the DOM's freed pages back because the map's allocations sit above them. Proposal: in the second `programme` loop
take the next sibling first and `remove_child()` each node once converted (the skip paths too); pugixml frees a page
once its nodes are gone, so the map reuses the DOM's memory. The count pass's keys point into the document buffer, not
the nodes, so they are unaffected. Measured with synthetic guides shaped like Dispatcharr's export, peak and retained
RSS on the largest, 64-bit: 795/614 MB today against 585/404 MB; 32-bit 563/382 against 383/202 MB; on the smallest,
64-bit, 111/86 against 82/57 MB. About 3% more parse time, on the background thread; output identical and the existing
parser tests pass unmodified against a prototype. The code already names this parse as where a large guide runs out of
memory on small boxes. Test: add a case with skipped programmes interleaved among good ones on several channels; record
the numbers in `docs/TEST_COVERAGE.md`'s XmlTvParser section. Android and Windows allocators not measured.

#### The bundled pugixml is built without its compact mode

**Opened 2026-12-17, from the 2026-12-17 performance sweep; MEDIUM on 64-bit, LOW on 32-bit payoff, MEDIUM risk; build
configuration; suite plus a live smoke per platform.** Every element costs a 64-byte node and every attribute 40 bytes
on 64-bit, which is why the largest synthetic guide's DOM is about 400 MB. Setting pugixml's `PUGIXML_COMPACT` option
before `FetchContent_MakeAvailable` in `CMakeLists.txt` and `tests/CMakeLists.txt` measured (that guide, 64-bit):
peak/retained 795/614 MB today, 470/289 MB compact alone (parse time unchanged), 401/212 MB with the entry above (11%
slower). On 32-bit it adds little to that entry (383 to 366 MB peak) for 24% more parse time. The parser tests pass with
it. The option changes pugixml's ABI, which is safe because every build, the CoreELEC package included, links the
addon's own static FetchContent copy; but nothing in `CMakeLists.txt` hides symbols, so whether another loaded addon's
non-compact pugixml could interpose on Linux needs checking first, and it needs a live smoke test on at least one device
per platform family.

#### The last viewer's Stop waits for the whole timeshift buffer directory to be deleted

**Opened 2026-12-17, from the 2026-12-17 performance sweep; MEDIUM payoff, LOW-MEDIUM risk; unit-testable teardown
order; the latency is live-only.** `_teardown_buffer()` stops ffmpeg, then `_remove_channel_files()` renames the
directory aside (`_move_aside_and_remove()`, 0.5 ms) and removes the tombstone inline (or in `_deferred_removals()`,
still inside the action) before `stop_buffer` answers, and the addon waits for that answer before Kodi opens the next
channel. Measured: about 0.25 ms per file, so 0.9 s after two hours at defaults and about 3.6 s at the segment cap,
against the addon's 5 s stop bound. Proposal: after the rename, hand the tombstone to one module-level daemon worker
with a queue; `stop_buffer` then answers once ffmpeg is stopped and the state deleted, which is all the next start
needs. A worker that dies mid-removal is already covered by `_scrub_tombstones()`; keep the in-place fallback (rename
failed) synchronous. A real gain on 0.34 (prefork worker, real threads); neither better nor worse on gevent (0.33 and
earlier). Tests: a slowed removal with teardown returning before it and the name free at once, a drain helper for the
tests that assert the directory is gone, and a queued tombstone left behind taken by `_scrub_tombstones()`. Plugin
version bump.

#### The release gate searches for blocklist terms one regular expression at a time

**Opened 2026-12-17, from the 2026-12-17 performance sweep; LOW-MEDIUM payoff, MEDIUM (privacy gate) risk; unit-testable
(`tools/tests/test_check_release_zip.py`).** `scan_member()` runs every term as its own case-insensitive search over
three or four views of each member (latin-1, UTF-16LE at both alignments, NFC UTF-8 with a non-ASCII term), and `main()`
checks the zips one after another. Measured on a real eight-zip release set with a synthetic 52-term list: 28 s with an
ASCII list, 46 s with one non-ASCII term, about 80% of it in those searches. Four independent steps: (a) one process per
zip, results in argument order (27 to 11 s, identical output; needs spawn-safe top-level functions for Windows and
macOS); (b) the byte view by lowering each member once and a plain substring test per byte form, running the regex only
on a hit for the report text (3.3 to 0.16 s on the largest member); (c) the wide views through a case-fold table derived
from `re` itself plus `str.translate`, again with the regex only on a hit, so the table can only rule a search out; (d)
skip a path pattern whose required literal is absent. (b)+(c)+(d) prototype: 26 to 6 s ASCII, 45 to 16 s non-ASCII,
identical output including 240 planted hits in mixed case and every encoding. A single combined alternation was tried:
no gain. Because a missed term is a leak, (b) and (c) need differential tests against the regex-only path over planted
encodings and cases, and a test that the fold table matches what `re.IGNORECASE` accepts over all code points; (a) needs
pooled equals serial, in order, with a failing zip in the middle.

#### A live cold start polls for the first segment every 500 ms

**Opened 2026-12-17, from the 2026-12-17 performance sweep; MEDIUM-LOW payoff, LOW-MEDIUM risk; pure delay helper
unit-testable, the gain live-only.** After `start_buffer`, `OpenLiveTimeshiftStream()` calls `RefreshLiveManifest()` up
to 30 or 60 times, sleeping `kColdStartSleepMs` (500 ms) between tries, so it notices the first segment 0-500 ms late,
about 250 ms on every channel switch that starts a new buffer (`docs/TIMESHIFT.md` records six "not ready" polls on a
live cold start). Proposal: when the plugin's file-server route answered "not ready" (0.8.19+), sleep 100 ms, optionally
keeping 500 ms for the first segment length; keep 500 ms when the try went to the `get_live_manifest` action (a Celery
task, and 0.34's per-action connection leak); make the give-up purely wall-clock (`ColdStartWallClockBudgetMs` exists).
About 15-20 small polls instead of six; a warm route poll measured 0.92 ms on loopback. The in-progress recording cold
start uses the same constant but its tries can run segment HEAD probes; leave it. Tests: a pure delay helper and the
time-based give-up in `RequestTimeout.h`, a glue scenario counting route polls.

#### _stop_ffmpeg() always sleeps 200 ms before its first useful check

**Opened 2026-12-17, from the 2026-12-17 performance sweep; LOW-MEDIUM payoff, LOW risk; unit-testable (the poll
schedule).** `_stop_ffmpeg()` checks right after SIGTERM, when ffmpeg is always still alive, then sleeps 0.2 s per loop.
Measured on ffmpeg 6.1 copying a paced stream: gone 48-55 ms after SIGTERM, `_stop_ffmpeg()` returned at 200-201 ms,
four runs of four. About 140 ms on every Stop, channel switch, reaper teardown and audio-map or stream-switch restart.
Proposal: poll every 10-20 ms for the first 200 ms, then 100-200 ms up to the unchanged 2 s deadline (each check is one
`/proc/<pid>/stat` read), with the schedule as a pure generator and a table test; the existing tests stub
`_is_process_alive()` and `time.sleep()`. ffmpeg 9 not measured. Plugin version bump.

#### Independent list requests run one after another

**Opened 2026-12-17, from the 2026-12-17 performance sweep; LOW-MEDIUM payoff, LOW-MEDIUM risk; glue or live for the
concurrency; a small pure helper for the renewal.** `EnsureChannelsLoaded()` waits for the channel list, then the group
list, both heavy for an admin account on 0.34.1 (channels with six joins and a streams prefetch, groups with every
provider group and a count over the whole streams table) and neither filterable; `EnsureTimerRulesLoaded()` fetches
series rules, then recurring rules, on every timers refresh; and `RenewRecurringRules()` fetches the recurring list,
then triggers the timer update that fetches it again moments later. Proposal: run the first two pairs concurrently and
commit as now (wall time becomes the slower of the two; two more transfers is within what the client already runs at
once, with the connection cache still unshared); have the renewal hand its list to the cache, or skip the refetch when
nothing was renewed (12 small GETs an hour at defaults). Not the rejected handle pool: that saved connection setup, this
removes waiting on the server. Server cost read from source, not timed.

#### The access token is treated as stale after 4 minutes against a 30-minute server lifetime

**Opened 2026-12-17, from the 2026-12-17 performance sweep; LOW payoff, LOW risk; unit-testable (a JWT lifetime
decoder).** `StoreTokens()` sets the freshness hint to 4 minutes (chosen when SimpleJWT's 5-minute default was assumed);
Dispatcharr 0.34.1 issues 30-minute tokens. The only periodic authenticated traffic on an idle Kodi is the 5-minute
recordings cycle, so the token is always stale when it runs and for the last minute of each cycle: about one user action
in five (Stop, channel switch, catch-up Play, the EDL fetch, timer edits) pays a refresh POST first, some on Kodi's main
thread, and an idle client sends 12 refreshes an hour instead of about 2. Proposal: derive the hint from the token's own
`exp` minus `iat` (both server-stamped, so the client clock does not matter), for example the smaller of the lifetime
less a minute and 80% of it, falling back to 4 minutes when it does not decode or is under 5 minutes. The reactive 401
path and the wake-time invalidation stay. Tests: Catch2 for the decoder (valid, missing claims, bad base64, huge or
negative lifetime, segment count) and a glue count of refresh hits over two cycles. `docs/TIMESHIFT.md` and
`docs/API_NOTES.md` cite the 4 minutes and need a note.

#### The recordings and series-rule caches are stamped with the fetch's start time

**Opened 2026-12-17, from the 2026-12-17 performance sweep; LOW payoff, LOW risk; glue-testable.**
`EnsureRecordingsLoaded()` and `EnsureTimerRulesLoaded()` set `m_recordingsCachedAt` and `m_seriesRulesCachedAt` to the
`now` taken on entry, against a 2 s TTL (`kRecordingsAndTimersCacheTtlSeconds`). Kodi runs `GetTimers()` (three GETs)
and then `GetRecordings()`, which reuses the list only if all of that fits inside 2 s of the first GET's start, so a
slow server, a WAN link or a very large recordings list fetches and parses the largest DVR response twice per cycle (the
2026-11-24 live count of four requests a cycle was on a LAN). Proposal: stamp with the commit time, as
`EnsureChannelsLoaded()` and `EnsureEpgLoaded()` do; the generation checks already guard an invalidation landing
mid-fetch. Found independently by two reviewers; code reading only. Test: the glue `refresh_fetches` scenario with a
per-request delay on the fake, asserting one recordings GET per cycle.

#### Genre and series detection lowercases and rescans every category of every guide entry

**Opened 2026-12-17, from the 2026-12-17 performance sweep; LOW payoff, LOW risk; unit-testable (`EpgTagUtil`).**
`MapCategoriesToGenreType()` lowercases each category and runs up to 33 keyword searches, each building a `std::string`
keyword, and `CategoriesIndicateSeries()` lowercases again, for every entry `GetEPGForChannel()` emits, under
`m_dataMutex`. Measured (x86): 175 ms per 200,000 entries, 772 ms per 800,000; with each distinct category classified
once per guide load (a few hundred values, kept as a genre mask and a says-series flag per entry or in a small map built
on the worker), 40 ms and 139 ms. Matters only on full-lineup passes on ARM, which the re-import entry above would make
rarer. Test: the existing cases plus one asserting the memoized result equals the direct one over the keyword table.

#### The audio-map probe tries first the spelling current Dispatcharr's ffmpeg rejects

**Opened 2026-12-17, from the 2026-12-17 performance sweep; LOW payoff, LOW risk; unit-testable.**
`_AUDIO_MAP_SPELLINGS` lists `0:a:u?` first, which ffmpeg 8.1 and later (Dispatcharr 0.33 and 0.34) refuse, as the
comment above it says, so every current install runs the probe twice: one extra ffmpeg run, about 40 ms measured on x86
and more on an ARM server, per worker process (Celery's autoscaled children come and go). Proposal: swap the order; on
ffmpeg 6.1 the new first spelling exits 0 but maps no audio, which `_audio_map_maps_audio()` already rejects, so 6.1
takes two runs instead of one. The tests that index the tuple by position need flipping. Plugin version bump.

#### The documented local C++ test command runs the suite serially

**Opened 2026-12-17, from the 2026-12-17 performance sweep; LOW payoff, LOW risk; docs only.** `CLAUDE.md` and
`CONTRIBUTING.md` give `ctest --test-dir build-tests --output-on-failure`, one process per case in turn: 26 s measured
on 8 cores, against 3.8 s for `tools/run_catch2_shards.py` with one shard per core and 5.4 s for `ctest -j`. CI and the
Stop hook already shard (2026-11-27). Proposal: document the sharded runner or `ctest -j` as the everyday command,
noting that the WebSocketClient cases assert wall-clock bounds and can flake under load.
