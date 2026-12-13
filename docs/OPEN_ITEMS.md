*(The project's running punch-list -- not part of the "confirmed live" API_NOTES.md family of docs. New items go under **Open**, in whichever category fits; when one is resolved, move it to [CLOSED_ITEMS.md](CLOSED_ITEMS.md) with a short note of how it was confirmed, rather than deleting it -- the closed entries are the record of what was tried and why. This file holds only what is still open, so it stays readable in one sitting; the history is there. A citation of this file for an item that is resolved (`docs/OPEN_ITEMS.md` in a code comment or an older doc) means that item's entry in `CLOSED_ITEMS.md`. The 1.0-era release-checklist history this file used to keep was removed once `1.0` stopped being a near-term target (see `CLAUDE.md`'s versioning note); it's preserved in git history.)*

# Open items

## Status at a glance

**29 open, 528 closed.** The closed entries are in [CLOSED_ITEMS.md](CLOSED_ITEMS.md), each with when and how it was
confirmed. The open ones came from:

- Two from the 2026-10-10 Tvheadend addon comparison ([PVR_HTS_COMPARISON.md](PVR_HTS_COMPARISON.md)); nothing is left
  from the same day's review of Dispatcharr and its plugin catalogue ([DISPATCHARR_SOURCE_REVIEW.md](DISPATCHARR_SOURCE_REVIEW.md)).
- One from the Kodi 22 work on `Piers`: what remains of Kodi 22 support.
- One upstream note from the 2026-10-25 review of Dispatcharr 0.33.0, and one from the 2026-11-01 live check of a
  recurring rule on a spring-forward day.
- One upstream note on Kodi from the 2026-11-16 live check of the settings re-delivery: a GUI deadlock after a PVR
  client restart.
- One user report from 2026-11-14: Off-mode live TV ending by itself on an Android tablet.
- One user report from 2026-11-24 (GitHub issue #3): the repository offering nothing to 32-bit CoreELEC on Kodi 21.
- Two from the 2026-11-18 live checks: Dispatcharr 0.34 leaking each plugin action's Redis connections, and Dispatcharr
  giving two overlapping recordings of one programme the same file.
- One from the 2026-11-29 review and live check of the settings re-delivery's destroy fix: the half second a destroy
  waits before its abort reaches a request in flight.
- Eighteen from the 2026-12-12 bug, security and hardening sweep (six read-only reviews by area against Dispatcharr
  0.34.1's source, each finding checked against the code): fourteen with a known fix, two in `tools/` and two on testing
  (the glue harness's fidelity, the plugins' Python version).

Every sweep, audit and live check not named above has nothing left open; what each one found and how it was resolved is
in [CLOSED_ITEMS.md](CLOSED_ITEMS.md).

| Section | Entries |
|---|---|
| Open: Needs a live check | 1 |
| Open: Fix known, not yet done | 14 |
| Open: Architectural / concurrency | 1 |
| Open: Design decision needed | 0 |
| Open: Release, CI and manual testing | 3 |
| Open: Upstream (Dispatcharr) or documentation accuracy | 5 |
| Open: Known gaps, deliberately deferred | 3 |
| Open: Tooling (tools/) | 2 |
| Open: Refactoring and optimization | 0 |
| Closed (in CLOSED_ITEMS.md): Fixed | 469 |
| Closed (in CLOSED_ITEMS.md): Closed without a change (refuted, explained or harmless) | 49 |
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

### Architectural / concurrency

#### A destroy waits about half a second for its abort to reach a request in flight

**Opened 2026-11-29, from the review and live check of the settings re-delivery's destroy fix (`CLOSED_ITEMS.md`, "A
background thread can write `settings_redelivery` while the PVR instance is being destroyed"); LOW; shutdown latency, not
a hang; untested side.** `Shutdown()` calls `AbortInFlightRequests()` first, which only sets `m_abortRequests`. A
transfer sees it in `XferInfoCallback()`, which libcurl calls when data moves and, on an idle transfer, only every so
often (`TransferAbortResult()`'s comment says about once a second). So a request waiting on a server that has not
answered yet carries on until the next call. Measured: the glue scenario `redelivery_destroy` (one request held by the
fake) destroyed the instance in 480 to 501 ms on every run, with and without the fix, under ASan and TSan; live on Kodi 22
RC2 (Linux), the addon logged the aborted request 455 ms after Kodi's "Destroying PVR client", and Kodi's main thread
waits in that destroy on exit, on an addon disable or update, and on every client restart. The wait is per destroy, not
per request, since every transfer polls the same flag. The same branch on `Omega`. Options, none tried: wake the
transfers at once (running requests on a libcurl multi handle, which has a wakeup call; a large change), or make the abort
close the transfers' sockets (`CURLOPT_OPENSOCKETFUNCTION` recording each socket, `shutdown()` on abort), which ends a
blocked wait at once but needs care against a socket libcurl has already closed and reused. Worth it only if destroy
latency is shown to matter, for example on a slow box where Kodi's exit is already long.

### Design decision needed

None open.

### Release, CI and manual testing

#### The glue harness's fake Dispatcharr is more lenient than 0.34.1 in three places

**Opened 2026-12-12, from the 2026-12-12 bug, security and hardening sweep; LOW; test fidelity; glue harness only.** No
live bug is hidden today, but each lets a regression stay green in `glue-harness`: (1) a recording Range at or past the
end gets 416 from the fake, where 0.34.1's recording view clamps only the end and answers 206 with a backwards
`Content-Range` (the addon reaches EOF before asking, in `ReadRecordingStreamImpl()`); (2) the fake answers
`/api/accounts/api-keys/` and the plugin `run/` paths without checking credentials, where 0.34.1 requires an
authenticated user (admin for `run/`), so a dropped Authorization header there would pass; (3) with `route_etag=1` the
fake puts an ETag on error answers, which the real plugin never does. From the sources on both sides, not a repro. Fix:
mirror the real shapes in `fake_dispatcharr.py` (206, a 401 without a credential, no ETag on errors), or note the
divergences in `tests/glue/README.md`.

#### Kodi 22 (`Piers`): the pinned Kodi commit, checks still missing, and the pre-release mark

**Opened 2026-10-15, what is left of the Kodi 22 port once the addon was confirmed on Kodi 22.0-RC1** (the closed entry "Kodi 22 (Piers) refused the addon" in `CLOSED_ITEMS.md` has what was done and how it was checked, including the other platforms' builds, their device runs and the first release). (1) Raise the pinned Kodi commit (`KODI_COMMIT`) from the `22.0rc1-Piers` tag to 22.0 final when it ships, and repeat the smoke run. (2) Not checked on Kodi 22: audio passthrough, a long soak and HEVC. (3) When Kodi 22.0 final ships and (1) is done: cut the next `Piers` release from the final without the pre-release mark (`0.14.0-Piers` to `0.14.7-Piers` were cut from RC1 and all carry it) so the newest-release badge can follow Kodi 22, and decide whether the repository's default branch should move from `Omega` to `Piers` (it stays on `Omega` while most users are on Kodi 21: the badge and the front-page README should send a Kodi 21 user to a build that works). (4) With 22.0 final: decide whether to keep the Off and Local mode warm-up (`StreamWarmUp.h`). Since 2026-12-01 it is known to matter only for Kodi 22.0-RC1 against Dispatcharr 0.33 or older (`CLOSED_ITEMS.md`, "Kodi 22's first-play probe is gone on Dispatcharr 0.34 and on Kodi 22.0-RC2"); elsewhere it costs one extra client on a cold channel for up to 15 s. Dropping it is a behaviour change on the untested side (the thread, the glue `warm_up` scenario and `tests/test_stream_warm_up.cpp` go with it).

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

#### The plugin tests run on the CI runner's Python, not on the Python 3.13 Dispatcharr 0.34.1 runs plugins on

**Opened 2026-12-13, from a note of the 2026-12-12 bug, security and hardening sweep; LOW; testing gap.** Dispatcharr
0.34.1's image installs Python 3.13 (`docker/DispatcharrBase`) and runs both plugins on it, but `unit-tests-python` uses
whatever `python3` `ubuntu-latest` ships (3.12 today) and pins no version, and the local test runs are on 3.12 as well;
`ruff.toml` targets `py311`. Nothing different was found by reading the calls the plugins lean on (`rglob`, `rmtree`,
`realpath`, `http.server`), so no bug is known; the gap is that a 3.13 change in the standard library (`http.server`'s
request handling, `shutil`, `pathlib`) would not show in CI. Fix: run the plugin tests on 3.13 too, with
`actions/setup-python` pinned by SHA like the other actions (a matrix of the runner's Python and 3.13, or 3.13 only),
and move `ruff.toml`'s target if 3.13 becomes the floor.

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
