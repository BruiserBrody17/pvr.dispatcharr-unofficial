"""
Timeshift Buffer -- a Dispatcharr plugin.

Records a rolling, per-channel HLS-style buffer to disk so a client (this
plugin was designed alongside pvr.dispatcharr-unofficial, a Kodi PVR addon) can
pause/rewind live TV without needing a local, on-device buffer the way
inputstream.ffmpegdirect's own timeshift mode provides today.

Design notes (see docs/TIMESHIFT.md and docs/API_NOTES.md in
pvr.dispatcharr-unofficial for the full reasoning):

- Reads from Dispatcharr's own live proxy (/proxy/ts/stream/<uuid>) rather
  than re-fetching from the upstream provider directly. Confirmed via
  apps/proxy/live_proxy's source that multiple viewers of one channel
  already share a single upstream connection, so this plugin acting as
  "one more viewer" doesn't cost an extra connection against whatever
  concurrent-stream limit the upstream provider enforces, as long as
  someone (a real viewer, or this buffer itself) is already/also watching.
- Confirmed stream_ts (the view behind that URL) is @permission_classes
  ([AllowAny]), gated only by network_access_allowed(request, "STREAMS")
  -- unrestricted by default. A loopback request from inside this plugin's
  own process needs no API key/token. Which address the STREAMS check
  judges depends on the start (read in Dispatcharr's source, confirmed
  live 2026-11-01 on 0.33.0, see docs/CLOSED_ITEMS.md): a proxied channel's request
  carries X-Real-IP with the viewer's address (see
  _stream_attribution_headers()), which Dispatcharr trusts from 127.0.0.1
  (get_client_ip()), so it is judged against the Kodi device; a channel
  whose stream profile is Redirect (or whose profile lookup fails, see
  _ffmpeg_input_headers()) or a start with no client_ip sends no
  X-Real-IP and is judged against loopback. A narrowed STREAMS list
  therefore has to allow both. On a modular 0.34 install the request
  comes from the Celery container (_internal_base_url()), so that
  container's Docker network address takes loopback's place (checked
  live 2026-11-20 with a Redirect-profile channel). 0.34's
  get_client_ip() trusts X-Real-IP from any private peer unless
  DISPATCHARR_TRUSTED_PROXIES narrows that, in which case it has to
  include the Celery container (on one container, loopback) for the
  viewer's address to count (read in the source). The viewer's address is the one the addon
  saw on its own side of the connection (CURLINFO_LOCAL_IP), so behind NAT
  or a VPN it is not the address direct playback is judged by. A refused
  start's ffmpeg exits on a 403, which _buffer_failed_message() names.
- ffmpeg's segment muxer does most of the hard work: it cuts the stream
  into segment files and maintains a sliding-window HLS playlist natively
  (-segment_list_size). It deletes no old files, so the idle-timeout reaper
  (below), which also stops a buffer nobody watches, removes those that
  have left the playlist on each tick (_sweep_stray_segments()). 0.8.0 to
  0.8.18 used the hls muxer, which deleted them itself but cannot carry
  subtitles (see _build_ffmpeg_command()).
- Segment files must NOT live under Django's MEDIA_ROOT directly (that
  resolves to <app dir>/media, which -- confirmed against the project's
  own docker-compose.yml -- isn't under the one volume (./data:/data) the
  container actually bind-mounts, so it wouldn't survive a container
  recreate and wouldn't benefit from redirecting it to real storage the
  way this project's recordings path already can be). Files live under the
  configurable storage_path (default /data/timeshift) instead.
- Originally tried serving those files by symlinking MEDIA_ROOT/timeshift
  -> storage_path, relying on Django's existing static(MEDIA_URL, ...)
  route. Confirmed live against a real instance that this doesn't work:
  dispatcharr/urls.py's catch-all SPA route
  (path("<path:unused_path>", TemplateView...)) is concatenated BEFORE the
  appended static() patterns, and Django tries patterns in order, so the
  catch-all wins for every /media/... request and returns the React app
  shell instead of the file -- MEDIA_ROOT is effectively unreachable
  directly in this deployment mode, a routing quirk in Dispatcharr itself,
  not something this plugin can fix from the outside. Since plugins can't
  register their own URL routes either (confirmed via apps/plugins/loader.py
  -- no route-registration hook exists), this plugin instead runs its own
  minimal HTTP server (see _BufferHTTPServer below), bound to its own port
  (http_port setting) directly on files under storage_path. That port needs
  to be exposed through your container config, the same way 9191 already
  is -- this is the one real infrastructure requirement beyond installing
  the plugin. Every request needs a per-buffer access token (see
  _check_access_token), issued only via the authenticated start_buffer
  action -- reachability alone doesn't grant access, since this server has
  no other auth of its own (Dispatcharr's own session/API-key auth doesn't
  apply to it; nothing here proxies through Dispatcharr's normal web port).
- Idle-timeout liveness comes mostly from the HTTP server itself: every
  successful file fetch (playlist or segment, GET or HEAD) and every
  manifest route poll refreshes last_heartbeat, as do the heartbeat and
  get_live_manifest actions. A playing viewer reads segments all the time;
  the addon keeps a paused viewer, or one waiting at the live edge, alive
  with a HEAD of the playlist on this server (src/TimeshiftFileServerKeepAlive.h
  in the addon) and ends a buffer with stop_buffer when playback closes
  (it uses OpenLiveStream/CloseLiveStream). A fetch that also carries a
  viewer_id query param (since 0.8.17; the addon's segment reads send one
  from the release after 0.14.2 / 0.13.2) refreshes that viewer's own
  last-seen time as well. (The first design leaned on the request stream
  alone, because the ffmpegdirect STREAMURL route described below gave the
  addon no stop callback; that route is gone.)

Verified live end-to-end against a real Dispatcharr instance and a real
pvr.dispatcharr-unofficial build: buffer capture, this plugin's own HTTP serving,
and a real channel opening and playing cleanly are all confirmed working.

This plugin originally routed live playback through
`inputstream.ffmpegdirect` (a plain `STREAMURL`), with a `snapshot_buffer`
action (copy the buffer's currently-listed segments into a separate,
finite, `ENDLIST`-terminated playlist a client could seek within, since
Kodi gates `canseek` on a known duration a perpetually-growing live
playlist can never have) as a workaround for that route's own seeking,
which turned out to be broken outright, not just imprecise. That whole
approach is **superseded**: pvr.dispatcharr-unofficial now exposes the buffer via
Kodi's own `OpenLiveStream`/`ReadLiveStream`/`SeekLiveStream` API instead,
using Kodi's native internal demuxer directly -- real seeking within the
growing live buffer itself, no snapshot needed at all. That needed two
things from this plugin: Range support in the file server (`do_GET`, see
below -- individual segment files are Range-read directly, no HLS
playlist involved for this path), and the `get_live_manifest` action
(also below), which exposes the buffer's currently-known segments with a
stable, HLS-media-sequence-derived `sequence` number so a client can merge
repeated fetches into one consistent, growing byte-address space as the
rolling window advances. Confirmed live: real pause/rewind/fast-forward/
live-follow from plain Play, including a 95-second rewind spanning
several manifest refreshes. `snapshot_buffer` and the ffmpegdirect route
it existed for have both been removed entirely as a result -- see
pvr.dispatcharr-unofficial's own docs/TIMESHIFT.md for the full investigation this
summary compresses, including the exact `av_seek_frame` failure signature
that motivated moving off ffmpegdirect in the first place.
"""

import contextlib
import hashlib
import io
import ipaddress
import json
import logging
import mimetypes
import os
import re
import secrets
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
import uuid
from datetime import timedelta
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlparse

# ---------------------------------------------------------------------------
# Redis-backed state. A plain Python module-level dict would NOT be shared
# across Dispatcharr's worker processes (uWSGI workers up to 0.33, Celery
# prefork worker processes from 0.34, where every action is a task, confirmed
# live 2026-11-29 on 0.34.1) -- the
# worker that handles start_buffer may not be the one that later handles
# stop_buffer or heartbeat. Redis is the
# same shared-state mechanism apps/proxy/live_proxy itself uses for exactly
# this kind of cross-worker coordination (see RedisKeys/ChannelService in
# that app for the established pattern this mirrors).
# ---------------------------------------------------------------------------

_REDIS_PREFIX = "timeshift_buffer:"
_REDIS_LEADER_KEY = _REDIS_PREFIX + "reaper_leader"
_REDIS_LEADER_TTL = 30  # seconds; the reaper thread renews this while alive
# A fresh random token written by stop() on a disable or delete, which Dispatcharr delivers to the one worker
# that served that request only (apps/plugins/api_views.py, v0.33.0): from 0.34 a web worker, while actions, and so the
# reapers, file servers and ffmpegs, are in Celery's processes. Each worker adopts the current token whenever it
# runs an action (_adopt_stop_token()), which only an enabled plugin does, and its reaper stops that worker's file
# server and itself once the key holds a token the worker never adopted (_reaper_loop()). Either way a worker that finds
# a token new to it ends the buffers that stop() could not reach (_sweep_after_stop()). Never deleted: a marker that
# a re-enabled worker cleared was also cleared by the disabling worker's own actions while its teardown ran (the
# disable commits only after stop() returns), which undid the stop for every worker. The TTL only bounds how long a
# deleted plugin leaves the key behind: every live reaper reads it within a tick, and a key that expires stops nothing.
_REDIS_STOP_TOKEN_KEY = _REDIS_PREFIX + "stop_token"
# The storage paths of the buffers a stop() was about to end, a Redis set, for the workers that look for what it could
# not reach (_record_stopped_storage_paths()). Same TTL as the token.
_REDIS_STOPPED_PATHS_KEY = _REDIS_PREFIX + "stopped_storage_paths"
# The settings the latest action ran with, for the file server's manifest route (_route_settings()). A day's TTL,
# renewed by every action, so a removed plugin leaves nothing for long.
_REDIS_SETTINGS_KEY = _REDIS_PREFIX + "settings"
_REDIS_SETTINGS_TTL_SECONDS = 86400
_REDIS_STOP_TOKEN_TTL = 24 * 3600
_REDIS_START_BUFFER_LOCK_PREFIX = _REDIS_PREFIX + "start_lock:"
# Generous relative to how long _start_buffer()'s own locked section ever
# actually takes (a handful of Redis round-trips plus one ffmpeg spawn) --
# a safety net for a caller that dies while holding the lock (a worker
# process killed mid-request), not a normal-case wait, so erring long
# here costs nothing in practice but erring short would reopen the exact
# race this lock exists to close if a legitimately-slow _start_ffmpeg()
# call ever outlived a too-short TTL. A start parked past it anyway (a gevent
# worker busy elsewhere on 0.33 and earlier; on 0.34, whose Celery prefork
# processes are not gevent-patched, a stalled process) finds out at
# _renew_start_buffer_lock().
_START_BUFFER_LOCK_TTL = 30
# Reserved lock name (not a channel uuid) for the section of start_buffer that counts the running buffers and
# registers the new one, so max_concurrent_buffers holds across channels.
_START_SLOT_LOCK_ID = "__start_slot__"
# Generous headroom past any reasonable idle_timeout_seconds -- a self-healing
# backstop in case the reaper thread itself dies or Redis outlives a container
# restart while the ffmpeg processes it was tracking don't: worst case, a
# buffer state entry (and whatever it points at) disappears on its own
# instead of lingering forever pointing at a dead PID.
_BUFFER_STATE_TTL = 600

# Upper limits for the settings that had none (2026-10-18 audit): a mistyped extra digit or two is accepted as typed
# otherwise. A day of buffer is already tens of thousands of segment files and tens of GB per channel; 64 buffers is far
# past any provider's concurrent-stream limit; an idle timeout is capped at half the state TTL above, so that TTL stays
# the headroom past it that its comment describes.
_MAX_BUFFER_MINUTES = 24 * 60
_MAX_CONCURRENT_BUFFERS = 64
_MAX_IDLE_TIMEOUT_SECONDS = _BUFFER_STATE_TTL // 2
# Missed by that audit (2026-10-23 sweep): a mistyped 3600 meant no segment closed before the addon's cold start gave
# up on the playlist, and one .ts file grew until the buffer stopped. The playlist appears only once the first segment
# closes (at least this long, then the next keyframe), and the addon waits about 30 s for it while this plugin answers
# "not ready" (kColdStartExtendedAttempts in DispatcharrClient.cpp), so the cap leaves about 10 s for ffmpeg's start,
# the provider connection and the keyframe. Lower it if that budget shrinks. Never more than the shortest buffer.
_MAX_SEGMENT_SECONDS = 20
# The most segments the playlist lists (2026-10-23 sweep): every get_live_manifest call answers with all of them, and
# the addon asks up to twice a second per viewer, so the cost follows the segment count, not the minutes. A day of
# 2-second segments (43,200) took 3.2 s for a worker's first manifest on local disk (0.6 s with the files in the page
# cache) and was 6 MB of JSON per answer; 7200 is 4 hours at the default segment length (1 MB, 0.2 s with the files
# cached), and a day still fits with 12-second segments. On 0.33 and earlier, whose workers are gevent greenlets, a
# stat() does not yield, so a long sweep holds the whole worker whatever the locking. On 0.34 actions run in Celery
# prefork processes that are not gevent-patched (confirmed live 2026-11-29 on 0.34.1), so the file server's threads are
# real OS threads, and since 0.8.21 the sweep runs outside _manifest_cache_lock, so one channel's sweep no longer holds
# up another's manifest. The cap is what bounds the sweep on any version.
_MAX_VISIBLE_SEGMENTS = 7200

_HTTP_THREAD_NAME = "timeshift_buffer_http"
_REAPER_THREAD_NAME = "timeshift_buffer_reaper"

_reaper_thread = None
_reaper_stop_event = None
# Held across _ensure_reaper_running()'s check-then-start, see its comment.
_reaper_lock = threading.Lock()
# The stop token this worker last saw while running an action (see _REDIS_STOP_TOKEN_KEY); None when there was none.
_adopted_stop_token = None
# Updated on every run() call (see _ensure_reaper_running()'s own comment
# for the real bug this fixes). The fallback of _route_settings(), which
# the reaper reads on every tick, when Redis cannot say.
_latest_settings_dict = {}


def _redis():
    # core.utils.RedisClient, the same pattern core code uses inside
    # apps/timeshift/api_views.py (update_catchup_session_position ->
    # _trigger_timeshift_stats_update). Confirmed safe for plugin use by
    # extensive live use this session -- buffer state and reaper
    # leader-election both rely on it working correctly across worker
    # processes, and did throughout testing.
    from core.utils import RedisClient

    return RedisClient.get_client()


def _buffer_key(channel_uuid):
    return f"{_REDIS_PREFIX}buffer:{channel_uuid}"


class _BufferState(dict):
    """A buffer's state dict that remembers the exact JSON text it was read
    from (`raw`), so _cas_buffer_state() can compare against what Redis
    really holds byte for byte instead of against a re-serialization of the
    parsed copy."""

    raw = None


def _get_buffer_state(channel_uuid):
    raw = _redis().get(_buffer_key(channel_uuid))
    if not raw:
        return None
    state = _BufferState(json.loads(raw))
    state.raw = raw
    return state


def _set_buffer_state(channel_uuid, state):
    _redis().set(_buffer_key(channel_uuid), json.dumps(state), ex=_BUFFER_STATE_TTL)


def _expected_text(state) -> str:
    """The text a compare-and-set or compare-and-delete expects Redis to still hold for `state`: what it was read as
    (_BufferState.raw), else its serialisation, for a plain dict that was never read from Redis."""
    expected = getattr(state, "raw", None)
    return expected if expected is not None else json.dumps(state)


# Sets a key only if it still holds exactly the text the caller read -- the one
# atomic step an optimistic read-modify-write needs.
_CAS_SCRIPT = """
local current = redis.call('GET', KEYS[1])
if current == ARGV[1] then
  redis.call('SET', KEYS[1], ARGV[2], 'EX', tonumber(ARGV[3]))
  return 1
end
return 0
"""

#: How many times _update_buffer_state() re-reads and retries when another
#: writer got in between its read and its write.
_STATE_UPDATE_ATTEMPTS = 10

_cas_fallback_logged = False


def _cas_buffer_state(channel_uuid, expected, new_state) -> bool:
    """Writes `new_state` only if the stored state is still exactly `expected`
    (the JSON text it was read as). Returns whether it was written.

    Falls back to a plain, unguarded write when this Redis refuses scripts
    (a ResponseError) -- the behavior every writer had before this existed, so
    an unusual Redis setup loses the protection but not the plugin. Any other
    error (a dropped connection) propagates to the caller, as it always did."""
    global _cas_fallback_logged
    try:
        return bool(
            _redis().eval(_CAS_SCRIPT, 1, _buffer_key(channel_uuid), expected, json.dumps(new_state), _BUFFER_STATE_TTL)
        )
    except Exception as exc:
        if not _is_redis_response_error(exc):
            raise
        if not _cas_fallback_logged:
            _cas_fallback_logged = True
            logging.getLogger(__name__).warning(
                "timeshift_buffer: this Redis refused the compare-and-set script (%s) -- buffer state updates are "
                "unguarded read-modify-write again",
                exc,
            )
        _set_buffer_state(channel_uuid, new_state)
        return True


def _update_buffer_state(channel_uuid, mutate, initial=None):
    """Atomic read-modify-write of one buffer's state, for every writer that
    used to do a plain GET then SET.

    `mutate(state)` receives a freshly read copy, changes it in place and
    returns it -- or returns None to decline writing (and `state` is
    discarded). If another writer changes the stored state between the read
    and the write, the write is refused and the whole thing is retried against
    the new state, so `mutate` may run more than once and must be safe to
    (it should only touch the dict it is given).

    Returns (outcome, state): ("written", the state that was stored),
    ("absent", None) when there is no state for this channel -- never
    resurrected by a late write -- ("declined", None) when `mutate` returned
    None, or ("contended", None) after _STATE_UPDATE_ATTEMPTS lost races.

    Closes three consequences of the unguarded version (docs/OPEN_ITEMS.md): a
    heartbeat overwriting another request's viewer registration, a heartbeat
    overwriting the "stopping" marker so a start_buffer could reattach to a
    buffer mid-teardown, and a heartbeat read just before a teardown being
    written back afterwards, resurrecting a deleted state.

    `initial`: a state this request has just read (a _BufferState with its `raw`), tried first instead of reading it
    again: a file-server request reads the state for its token check a moment before its heartbeat write, and the
    second GET was one of the round trips per segment read and manifest poll (2026-11-22 refactoring sweep). Safe
    because the compare-and-set compares the raw text: if anything was written since, the attempt is refused and the
    loop re-reads as before. `mutate` gets a copy parsed from `raw`, so the caller's dict is never changed. Not used
    once this Redis has refused the script, since the unguarded fallback write would store a state built from the
    older read (the refusal that first reveals it writes from it once, as unguarded as any fallback write)."""
    for attempt in range(_STATE_UPDATE_ATTEMPTS):
        state = None
        if attempt == 0 and getattr(initial, "raw", None) is not None and not _cas_fallback_logged:
            state = _BufferState(json.loads(initial.raw))
            state.raw = initial.raw
        if state is None:
            state = _get_buffer_state(channel_uuid)
        if state is None:
            return "absent", None
        expected = _expected_text(state)
        updated = mutate(state)
        if updated is None:
            return "declined", None
        if _cas_buffer_state(channel_uuid, expected, updated):
            return "written", updated
    return "contended", None


def _delete_buffer_state(channel_uuid):
    _redis().delete(_buffer_key(channel_uuid))
    _forget_cached_manifest(channel_uuid)


def _forget_cached_manifest(channel_uuid):
    # Single choke point for every "this buffer is gone" path (stop_buffer,
    # stop_all, the reaper, dead-buffer cleanup in start_buffer) -- drops
    # this worker's own cached manifest state (see _get_live_manifest's
    # _manifest_cache) too, so it doesn't outlive the buffer it was for.
    # A future start_buffer for the same channel_uuid always begins with a
    # fresh ffmpeg process and a fresh live.m3u8, whose mtime/size will
    # essentially never coincidentally match a stale cache entry's, but
    # dropping it here is cheap and removes any doubt.
    with _manifest_cache_lock:
        _manifest_cache.pop(channel_uuid, None)


# Deletes a key only if it still holds exactly the text the caller read: _CAS_SCRIPT's counterpart for a delete.
_CAD_SCRIPT = """
local current = redis.call('GET', KEYS[1])
if current == ARGV[1] then
  redis.call('DEL', KEYS[1])
  return 1
end
return 0
"""

_cad_fallback_logged = False


def _compare_and_delete_buffer_state(channel_uuid, expected) -> bool:
    """Deletes the state only if it is still exactly `expected` (the JSON text it was read as); returns whether it was
    deleted. Falls back to a plain delete when this Redis refuses scripts, as _cas_buffer_state() does."""
    global _cad_fallback_logged
    try:
        deleted = bool(_redis().eval(_CAD_SCRIPT, 1, _buffer_key(channel_uuid), expected))
    except Exception as exc:
        if not _is_redis_response_error(exc):
            raise
        if not _cad_fallback_logged:
            _cad_fallback_logged = True
            logging.getLogger(__name__).warning(
                "timeshift_buffer: this Redis refused the compare-and-delete script (%s) -- a slow teardown can "
                "delete the state of a buffer started after it again",
                exc,
            )
        _delete_buffer_state(channel_uuid)
        return True
    if deleted:
        _forget_cached_manifest(channel_uuid)
    return deleted


def _delete_buffer_state_if_instance(channel_uuid, instance) -> str:
    """Deletes this channel's state only while it still describes `instance` (_same_buffer_instance()). Returns
    "deleted", "absent", "replaced" (another instance, or a state that cannot be read, is there now: left alone) or
    "contended" (it kept changing under _STATE_UPDATE_ATTEMPTS tries: left for its TTL).

    The end of a teardown (2026-10-18 audit): its unconditional delete ran after the segment removal, which on a large
    buffer can outlast _TEARDOWN_GRACE_SECONDS, after which a start_buffer may already have replaced the buffer -- and
    the old teardown then deleted the new state, leaving its viewer on 403s and its ffmpeg untracked."""
    for _ in range(_STATE_UPDATE_ATTEMPTS):
        try:
            current = _get_buffer_state(channel_uuid)
        except ValueError:
            return "replaced"
        if current is None:
            _forget_cached_manifest(channel_uuid)
            return "absent"
        if not _same_buffer_instance(current, instance):
            return "replaced"
        if _compare_and_delete_buffer_state(channel_uuid, _expected_text(current)):
            return "deleted"
    return "contended"


def _list_buffer_keys():
    # SCAN, not KEYS: KEYS walks the whole keyspace in one blocking command, on a Redis that also carries Dispatcharr's
    # proxy and Celery traffic, and this runs on every reaper tick (15 s) and under the start-slot lock of every start.
    keys = [k.decode() if isinstance(k, bytes) else k for k in _redis().scan_iter(match=_buffer_key("*"), count=500)]
    # SCAN promises every key that stays in the keyspace at least once, not exactly once (a keyspace resized between
    # calls repeats some, and this one is shared with Celery and the proxy): a repeat would be counted twice against
    # max_concurrent_buffers and listed twice.
    return list(dict.fromkeys(keys))


_unreadable_state_keys_logged = set()


def _log_unreadable_state_once(key):
    """One warning per key (the reaper ticks every 15 s and the value lives up to 10 minutes)."""
    if key in _unreadable_state_keys_logged or len(_unreadable_state_keys_logged) > 256:
        return
    _unreadable_state_keys_logged.add(key)
    logging.getLogger(__name__).warning("timeshift_buffer: ignoring the unreadable buffer state at %s", key)


def _iter_buffer_states():
    """Yields the parsed state dict for every currently-tracked buffer,
    skipping any key whose value is already gone by the time it's read
    (a real, if narrow, race between _list_buffer_keys() listing it and
    this read -- TTL expiry or a concurrent delete)."""
    client = _redis()
    for key in _list_buffer_keys():
        raw = client.get(key)
        if not raw:
            continue
        # One value that is not valid JSON, or has no channel, must not stop every reaper tick, the orphan scrub and
        # list/stop-all (callers index state["channel_uuid"]); it clears itself when its TTL expires.
        try:
            state = json.loads(raw)
        except (ValueError, RecursionError):
            # RecursionError: deeply nested brackets (found by the fuzz sweep, FUZ-5).
            state = None
        # A channel that is not a string (a list, a dict) is as unusable: the reaper keys its tracker and its log
        # throttles by it, and an unhashable one ended every tick (found by the reaper-guard branch's review).
        if not isinstance(state, dict) or not state.get("channel_uuid") or not isinstance(state["channel_uuid"], str):
            _log_unreadable_state_once(key)
            continue
        yield state


def _start_buffer_lock_key(channel_uuid: str) -> str:
    return _REDIS_START_BUFFER_LOCK_PREFIX + channel_uuid


def _acquire_start_buffer_lock(channel_uuid: str) -> str | None:
    """Per-channel lock around _start_buffer()'s own classify-then-spawn
    sequence (SET NX EX -- the same primitive _reaper_loop's own leader
    election below already uses, just per-channel and short-lived
    instead of singleton and continuously renewed). Fixes a real,
    live-confirmed race (see docs/OPEN_ITEMS.md's own entry, and
    _start_buffer()'s own comment on where this is actually used): two
    near-simultaneous start_buffer calls for the same channel could each
    read no existing buffer, each independently spawn their own ffmpeg
    process, and leave one of them permanently orphaned -- invisible to
    the reaper, stop_buffer, stop_all, AND the orphan-directory scrub
    (confirmed live: both processes write into the same channel-uuid-
    named directory, so it still reads as "tracked" once either one's
    own state write lands).

    Returns a unique token identifying this specific acquisition (pass
    it to _release_start_buffer_lock() -- never a bare "release", so a
    caller can't accidentally release a lock a slower caller of its own
    already lost to TTL expiry and a third caller has since acquired),
    or None when another caller already holds it. Callers should treat
    None the same way _classify_existing_buffer()'s own "stopping" case
    already is -- fail fast with a retryable error rather than block,
    since blocking here risks a request timing out instead of a quick,
    clean "try again shortly", and the lock's own TTL already guarantees
    the wait is always short-lived regardless of which caller loses."""
    token = f"{os.getpid()}:{threading.get_ident()}:{time.time()}"
    if _redis().set(_start_buffer_lock_key(channel_uuid), token, nx=True, ex=_START_BUFFER_LOCK_TTL):
        return token
    return None


def _is_redis_response_error(exc: BaseException) -> bool:
    """Whether `exc` is redis-py's ResponseError or a subclass of it. The reply a Redis with an ACL that
    withholds scripting gives is "NOPERM", which redis-py raises as NoPermissionError, a SUBCLASS of
    ResponseError: matching the class name exactly re-raised it instead of falling back to the unscripted
    path, so a release escaped the `finally` of _start_buffer and every heartbeat writer failed (found by
    the 2026-10-04 eighth hardening sweep; redis-py is not importable here, so it is matched by name)."""
    return any(cls.__name__ == "ResponseError" for cls in type(exc).__mro__)


_SCRIPT_REFUSED = object()


def _eval_unless_refused(client, script, *args):
    """`client.eval(script, *args)`, or _SCRIPT_REFUSED when the script cannot run here: a client without `eval`, or
    a Redis that refuses scripts (a ResponseError, _is_redis_response_error()). Any other error propagates. For the
    start lock's release and renewal, which then fall back to a plain read and compare. The state's compare-and-set
    and compare-and-delete do not use it: they call `eval` without that check, and each logs its own refusal once."""
    eval_fn = getattr(client, "eval", None)
    if eval_fn is None:
        return _SCRIPT_REFUSED
    try:
        return eval_fn(script, *args)
    except Exception as exc:
        if not _is_redis_response_error(exc):
            raise
        return _SCRIPT_REFUSED


# Deletes the lock only while it still holds the caller's own token.
_RELEASE_LOCK_SCRIPT = """
if redis.call('GET', KEYS[1]) == ARGV[1] then
  return redis.call('DEL', KEYS[1])
end
return 0
"""


@contextlib.contextmanager
def _start_lock(channel_uuid: str):
    """Holds the start lock of `channel_uuid` (or _START_SLOT_LOCK_ID) while the block runs and gives its token, or
    None when another holder has it, for the block to answer that. Released on the way out, whatever happens; nested
    inside _deferred_removals(), the release comes before the deferred removals. Written out as acquire, try and
    finally six times until 0.8.20 (docs/CLOSED_ITEMS.md, "Structural refactors in `timeshift_buffer`")."""
    token = _acquire_start_buffer_lock(channel_uuid)
    try:
        yield token
    finally:
        if token is not None:
            _release_start_buffer_lock(channel_uuid, token)


def _release_start_buffer_lock(channel_uuid: str, token: str) -> None:
    """Only deletes the lock if it still holds the exact token this
    caller was given by _acquire_start_buffer_lock() -- guards against
    releasing a lock a *different* caller has since legitimately
    acquired (this caller's own held it past its TTL, e.g. a slow
    ffmpeg spawn or a delayed request), which would let two callers'
    own locked sections overlap after all, defeating the point."""
    client = _redis()
    key = _start_buffer_lock_key(channel_uuid)
    # Atomic where this Redis allows scripts: the GET-then-DEL below left a window in which the lock
    # could expire and be taken by the next caller between the two, and the DEL then removed THEIR lock
    # (found by the 2026-10-04 seventh hardening sweep; it needs the hold to reach the full 30 s TTL).
    if _eval_unless_refused(client, _RELEASE_LOCK_SCRIPT, 1, key, token) is not _SCRIPT_REFUSED:
        return
    # This Redis refuses scripts: the plain compare-then-delete.
    if _decode_token(client.get(key)) == token:
        client.delete(key)


_RENEW_LOCK_SCRIPT = """
if redis.call('GET', KEYS[1]) == ARGV[1] then
  return redis.call('EXPIRE', KEYS[1], ARGV[2])
end
return 0
"""


def _renew_start_buffer_lock(channel_uuid: str, token: str) -> bool:
    """Whether this caller still holds the lock, and if so a fresh _START_BUFFER_LOCK_TTL on it. A start checks this
    before it spawns ffmpeg and before it writes its state: up to 0.33 Dispatcharr's workers are gevent greenlets, and
    another greenlet's blocking work on the same worker (a teardown's `rmtree` of a large buffer) can park this one at
    any Redis call past the TTL (from 0.34 an action runs in a Celery prefork process with no gevent patching,
    confirmed live 2026-11-29 on 0.34.1, which a stall can hold the same way). A start on another worker can then take
    the lock and start its own buffer, and the parked
    one resuming would stop that ffmpeg as untracked and write its state over the other's. Renewing, not only
    checking, gives the step that follows a full TTL of its own, so only a second park of that length inside it can
    still lose the lock; _start_ffmpeg() checks again after the one wait it can make. A lock that merely expired, with
    nobody holding it now, counts as lost: a whole start may have come and gone meanwhile."""
    client = _redis()
    key = _start_buffer_lock_key(channel_uuid)
    renewed = _eval_unless_refused(client, _RENEW_LOCK_SCRIPT, 1, key, token, _START_BUFFER_LOCK_TTL)
    if renewed is not _SCRIPT_REFUSED:
        return bool(renewed)
    # This Redis refuses scripts: the same two-step fallback as the release, with the same narrow window.
    if _decode_token(client.get(key)) != token:
        return False
    client.expire(key, _START_BUFFER_LOCK_TTL)
    return True


# ---------------------------------------------------------------------------
# Storage path
# ---------------------------------------------------------------------------


#: How long _shared_now() counts on from one reading of Redis TIME before it asks again.
_SHARED_CLOCK_RESYNC_SECONDS = 5.0

# The last reading of Redis TIME: (the client asked, its seconds, this process's monotonic clock then). Replaced
# whole, never changed in place, so a thread reading it sees one consistent reading.
_shared_clock_sync = None


def _shared_clock_reading(sync, client, monotonic_now: float, resync_seconds: float) -> float | None:
    """The shared time a reading of Redis TIME (_shared_clock_sync's shape) implies at `monotonic_now`: the reading plus
    the monotonic time since. None when Redis must be asked again: no reading yet, one from another client (Dispatcharr
    keeps one per process; a new one may reach another server), one `resync_seconds` old, or a monotonic clock that
    reads earlier than it did then."""
    if sync is None:
        return None
    synced_client, redis_seconds, synced_monotonic = sync
    if synced_client is not client:
        return None
    elapsed = monotonic_now - synced_monotonic
    if elapsed < 0 or elapsed >= resync_seconds:
        return None
    return redis_seconds + elapsed


def _shared_now() -> float:
    """Seconds since the epoch on the one clock every Dispatcharr worker shares: Redis's own TIME.

    The heartbeat stamps and the stopping marker are written by one worker and compared by another, possibly on
    another host, and their wall clocks differ by that host's skew; Redis answers for all of them (found by the
    2026-10-04 eighth hardening sweep). This does NOT protect against the host's own clock being stepped: Redis TIME is
    the Redis host's wall clock, and containers on one host share it (the usual deployment, and the all-in-one image
    runs Redis in the same container), so a manual change or a VM resume moves it as far as time.time(). The reaper's
    idle checks therefore do not subtract these stamps any more: they age a heartbeat on the reaper's own monotonic
    clock (`_IdleTracker`, 0.8.14). Falls back to this process's wall clock when Redis cannot say (not reachable, or a
    stand-in without TIME), which is what these timestamps always were.
    Timestamps that are only compared with this process's own filesystem (a directory's mtime, the owner file) stay on
    time.time().

    Redis is asked at most every _SHARED_CLOCK_RESYNC_SECONDS; in between the last answer is carried forward on this
    process's monotonic clock (_shared_clock_reading()). Every stamp was a TIME round trip of its own, one more for each
    retried compare-and-set (2026-11-22 refactoring sweep). The cost: a step of the Redis
    host's clock reaches this process up to that long later, against the 30 s and 120 s windows these stamps are
    compared with (_TEARDOWN_GRACE_SECONDS, _RESTART_MARKER_SECONDS, _STOPPED_VIEWER_TTL_SECONDS). A failed TIME is
    not remembered: the next call asks again, as before."""
    global _shared_clock_sync
    try:
        client = _redis()
        if client is not None:
            carried = _shared_clock_reading(_shared_clock_sync, client, time.monotonic(), _SHARED_CLOCK_RESYNC_SECONDS)
            if carried is not None:
                return carried
            before = time.monotonic()
            seconds, microseconds = client.time()
            now = float(seconds) + float(microseconds) / 1_000_000.0
            _shared_clock_sync = (client, now, (before + time.monotonic()) / 2.0)
            return now
    except Exception:
        pass
    return time.time()


def _channel_dir(storage_path: str, channel_uuid: str) -> Path:
    # Validated as a well-formed UUID before ever being used as a path
    # segment. channel_uuid can reach here from caller-supplied run/
    # action params (_resolve_channel_uuid() rejects a non-UUID value
    # before it gets this far, in the normal case) or from Redis-
    # persisted buffer state (which a pre-fix version of this plugin
    # could have written unvalidated) -- checking here too, at the one
    # place every caller actually builds a filesystem path, closes both.
    # A value like "../recordings" would otherwise let start_buffer's
    # mkdir and stop_buffer's/the reaper's later shutil.rmtree() (see
    # _remove_channel_files()) operate entirely outside storage_path --
    # the same class of traversal _BufferRequestHandler._resolve_path()
    # already guards against for the HTTP file server, just not
    # previously applied here.
    try:
        uuid.UUID(str(channel_uuid))
    except (ValueError, AttributeError, TypeError) as exc:
        raise ValueError(f"invalid channel_uuid: {channel_uuid!r}") from exc
    return Path(storage_path) / str(channel_uuid)


# ---------------------------------------------------------------------------
# Minimal HTTP server for serving buffer files.
#
# Plugins can't register routes on Dispatcharr's own Django app (confirmed
# via apps/plugins/loader.py), and MEDIA_ROOT turned out to be unreachable
# in practice (see the module docstring). So this plugin serves storage_path
# itself, on its own port. Deliberately stdlib-only (http.server) rather
# than pulling in a dependency, matching Plugins.md's "keep dependencies
# minimal" guidance -- this only ever needs to serve small text playlists
# and a handful-of-seconds .ts segments to a single kind of client, nothing
# that needs a real web framework.
# ---------------------------------------------------------------------------

_http_server = None
_http_server_thread = None
_http_server_storage_path = None
# Reentrant: _ensure_http_server_running() calls _stop_http_server() on a config
# change while holding it. See _ensure_http_server_running()'s comment.
_http_server_lock = threading.RLock()


def _parse_request_url(request_path: str):
    """(path, query) of a file-server request's raw path (a handler's own self.path): the path percent-decoded, the
    query as parse_qs() gives it. Raises ValueError where urlparse() does: an unbalanced bracket in what the target
    names as a host, which an absolute-form request line ("GET http://[x/... HTTP/1.0") delivers as written (a leading
    "//[" too, on a Python whose parse_request() lacks the open-redirect fix that collapses it to one "/"). The
    handler parses each request once (_BufferRequestHandler._request_url())."""
    parsed = urlparse(request_path)
    return unquote(parsed.path), parse_qs(parsed.query)


def _resolve_url_path(raw: str, storage_path: str):
    """Pure logic pulled out of _BufferRequestHandler._resolve_path
    specifically so it's unit-testable without a real HTTP request/server
    (see tests/test_timeshift_buffer.py) -- resolves a request's
    percent-decoded path (_parse_request_url()) against storage_path, returning
    (channel_uuid, resolved_filesystem_path), or (None, None) if the
    request doesn't map to a real location under storage_path.

    The literal ".." guard is not redundant with .resolve() below: the
    token is checked against the first path component, and
    `/<A>/../<B>/seg_1.ts` resolves inside storage_path (into B's
    directory), so the containment check passes it. Only this guard keeps
    one channel's token from reading another channel's files (2026-12-18
    test-effectiveness sweep)."""
    # A percent-encoded null byte (e.g. "%00") decodes to a literal "\x00"
    # here, which Path(...).resolve() below raises an uncaught ValueError
    # on -- found via a project-wide review, confirmed by reproduction
    # (added 2026-09-27, a 52nd-pass audit): this function's own caller
    # (_resolve_and_authorize(), called from do_GET()/do_HEAD() with no
    # exception handling around it, since this is meant to be a pure,
    # already-validated path resolver) has nothing to catch that, so any
    # client able to reach this server's own port -- bound to 0.0.0.0, by
    # design, since it must be reachable from outside the container --
    # could trigger a dropped connection and a traceback logged for every
    # such request, with no token needed. Checked here rather than left to
    # .resolve() to reject, like the traversal guard below.
    if "\x00" in raw:
        return None, None
    parts = raw.strip("/").split("/")
    if ".." in parts or len(parts) < 2:
        return None, None
    channel_uuid = parts[0]

    # A symlink loop under storage_path (left there by something else; the storage is often shared) makes resolve()
    # raise RuntimeError on Python 3.12 and earlier, and an OSError is possible for other unreadable links; either
    # used to reach handle_error() as a dropped connection and a traceback per request, before the token check
    # (2026-10-31 bug sweep). Such a path names no servable file, so it is a 404 like the cases above.
    try:
        storage_root = Path(storage_path).resolve()
        candidate = (storage_root / raw.lstrip("/")).resolve()
    except (OSError, RuntimeError):
        return None, None
    if storage_root not in candidate.parents and candidate != storage_root:
        return None, None
    return channel_uuid, candidate


# Distinct sentinel for _parse_range()'s "unsatisfiable" result, compared
# with `is` rather than `==` -- a plain (False, False) tuple used to be
# compared with `==`, and Python's `0 == False` meant a perfectly valid,
# satisfiable (0, 0) range (a client asking for just the first byte, e.g.
# via `bytes=0-0`) was indistinguishable from the unsatisfiable sentinel
# and got rejected with a spurious 416. A real bug, not hypothetical --
# found via a project-wide review, not reproduced live.
_RANGE_UNSATISFIABLE = object()

# Matches a token query param's value so it can be redacted out of this
# plugin's own HTTP access logging -- see _BufferRequestHandler.log_message's
# own comment for why. [^&\s]* stops at the next query param (&) or
# whitespace (the HTTP request line itself is space-separated, e.g.
# '"GET /uuid/seg.ts?token=xyz HTTP/1.1" 200 -'), so this only ever
# consumes the token value itself, never anything after it.
_TOKEN_QUERY_PARAM_RE = re.compile(r"token=[^&\s]*")


def _redact_token_query_param(text: str) -> str:
    """Replaces a token=... query param's value with REDACTED wherever it
    appears in `text`. Mirrors pvr.dispatcharr-unofficial's own identical
    redaction in ReadLiveTimeshiftStream()'s logging: this buffer's own
    access_token (see _check_access_token) grants unauthenticated read
    access to its segments for the buffer's whole lifetime, and this
    plugin's own logger may be configured to persist what it's given --
    a real gap found via a project-wide review, not itself independently
    reproduced."""
    return _TOKEN_QUERY_PARAM_RE.sub("token=REDACTED", text)


# Longer than any id a client of this plugin generates (the addon's are 16 hex digits); keeps a token holder from
# writing an arbitrarily long key into the buffer's state through a request path.
_MAX_REQUEST_VIEWER_ID_LENGTH = 128


def _viewer_id_from_query(query: dict):
    """The `viewer_id` query param of a file-server request (its query as _parse_request_url() gives it), or None when
    there is none or it is not usable (empty, longer than _MAX_REQUEST_VIEWER_ID_LENGTH). A read that carries one
    refreshes that viewer's own heartbeat (_touch_heartbeat()), so a viewer whose API heartbeats fail while its segment
    reads work stays listed, and stop_buffer from another viewer does not find an empty list and end the buffer under
    it (0.8.17)."""
    values = query.get("viewer_id")
    if not values:
        return None
    viewer_id = _resolve_viewer_id({"viewer_id": values[0]})
    if viewer_id is None or len(viewer_id) > _MAX_REQUEST_VIEWER_ID_LENGTH:
        return None
    return viewer_id


def _apply_read_heartbeat(state: dict, now: float, viewer_id, supplied_token):
    """The state write for one served file-server request (_touch_heartbeat()), or None to write nothing.

    None when the request's token names a buffer this state has replaced since _check_access_token() let the request
    through: the token is checked with one read and the write happens later (from that read, or a re-read when the
    compare-and-set refuses it), so another worker's teardown and start can land in between, and the read would
    otherwise register its viewer on the replacement (the same check the heartbeat
    and get_live_manifest actions make inside their atomic update). Otherwise _apply_heartbeat(), with the request's
    viewer_id only if the buffer knows it: listed, or registered by an action and pruned since (`known_viewers`).

    A read needs only the buffer's URL token, where every action needs a Dispatcharr login. Until 0.8.25 a read could
    add any id, so whoever held a leaked token could list a viewer of their own, and the last real viewer's stop then
    left the buffer, and its provider connection, running for as long as they kept asking. An unknown id now refreshes
    the buffer-wide stamp only, as a read that names nobody does."""
    if _is_stale_access_token(state, supplied_token):
        return None
    # A viewer that has just stopped is not known either, but goes through to _apply_heartbeat(), which ignores its
    # straggling read altogether.
    if (
        viewer_id
        and viewer_id not in state.get("viewers", [])
        and viewer_id not in state.get("known_viewers", [])
        and not _was_stopped_recently(state, viewer_id, now)
    ):
        viewer_id = None
    return _apply_heartbeat(state, now, viewer_id)


# Only the playlist and its segments are ever served. The channel directory also holds ffmpeg.log
# (unbounded), ffmpeg.owner.json and earlier.json, which no client has any use for -- a token holder could read
# the log, and ask for it concurrently, since the token is the only access control here.
_SERVABLE_NAME_RE = re.compile(r"(live\.m3u8|seg_[0-9]+\.ts)")

# The file server's one route that is not a file: GET /<channel_uuid>/manifest.json?token=...&viewer_id=... answers
# exactly what the get_live_manifest action does (Plugin._answer_live_manifest_poll()), as JSON. From Dispatcharr 0.34
# every plugin action is a Celery task, and each one leaks two Redis connections in the uwsgi worker that dispatches it,
# so a viewer at the live edge, which polls the manifest two to three times a second, ran the workers out of file
# descriptors in about a quarter of an hour and every plugin action failed after that (docs/OPEN_ITEMS.md,
# "Dispatcharr 0.34 leaks two Redis connections per plugin action"). The file server costs Dispatcharr nothing and
# answers outside its task queue. The token is the same access control the segments have; the action is still there,
# and the addon goes back to it for any answer the route does not give (an older plugin's 404, a 403 once the buffer
# is gone or replaced, a 503).
_MANIFEST_ROUTE_NAME = "manifest.json"


# The newest settings this process knows of: those of its own latest action, or those it last read from Redis,
# whichever came later. _route_settings()'s fallback when the key is missing (its day's TTL ran out with no action
# anywhere, or Redis was flushed) or unreadable: the process's own copy alone could be older than what every reaper and
# listener had already moved to, and since 0.8.20 they all follow _route_settings(), so a listener moved back to an old
# storage_path until the next action published again (found by the branch's review).
_last_known_settings = None


def _publish_settings(settings_dict) -> None:
    """Records the settings an action ran with where every process's manifest route can read them (_route_settings()).
    Best effort: the route then falls back to what this process last knew."""
    global _last_known_settings
    _last_known_settings = settings_dict
    with contextlib.suppress(Exception):
        _redis().set(_REDIS_SETTINGS_KEY, json.dumps(settings_dict, default=str), ex=_REDIS_SETTINGS_TTL_SECONDS)


def _route_settings() -> dict:
    """The settings a manifest-route poll runs with: the latest action's (_publish_settings()), whichever process ran
    it. Each process's own copy (_latest_settings_dict) changes only when an action runs there, and since the addon
    polls the route, actions are few (start, stop, a fallback while the route fails): a process could keep a setting
    changed since for the rest of a session, and a stream switch followed from it would see "storage path or port
    changed" and not follow it, or restart with the old segment length (found by the branch's review). When Redis
    cannot say, the newest settings this process knows of (_last_known_settings), then its own copy."""
    global _last_known_settings
    try:
        raw = _redis().get(_REDIS_SETTINGS_KEY)
        if raw:
            parsed = json.loads(raw)
            if isinstance(parsed, dict):
                _last_known_settings = parsed
                return parsed
    except Exception:
        pass
    return _last_known_settings if _last_known_settings is not None else _latest_settings_dict


def _read_once(read):
    """A zero-argument callable that calls `read` the first time and gives that answer every time after."""
    answers = []

    def once():
        if not answers:
            answers.append(read())
        return answers[0]

    return once


def _settings_of(settings) -> dict:
    """A manifest poll's settings as a dict. They come as one (the get_live_manifest action has them already) or as a
    callable that reads them (the file server's route, _read_once(_route_settings)), which is called only here, where a
    poll is about to use a setting: a steady poll never does, and the Redis read was one of its round trips."""
    return settings() if callable(settings) else settings


def _close_thread_db_connections():
    """Closes the Django database connections this thread opened, if any. A manifest poll reads Dispatcharr's config
    while a stream switch is pending (_switch_settle_seconds(), _why_not_follow_stream_switch()); in an action, Celery
    closes the task's connection afterwards, but a file-server request thread has nobody to do it, and Django keeps one
    connection per thread. Outside Dispatcharr (the tests) there is no Django, and nothing to close."""
    try:
        from django.db import connections

        connections.close_all()
    except Exception:
        pass


# Size of each piece of a response body written to the socket.
_SEND_CHUNK_BYTES = 256 * 1024

# What a viewer that disconnects or stops reading mid-response raises in a handler: logged as one line, not a traceback
# (_BufferHTTPServer.handle_error()). BrokenPipeError and ConnectionResetError are ConnectionErrors; TimeoutError is a
# socket deadline running out.
_CLIENT_GONE_ERRORS = (ConnectionError, TimeoutError)


def _is_servable_name(name: str) -> bool:
    return _SERVABLE_NAME_RE.fullmatch(name) is not None


def _client_key(address):
    """What the per-client connection cap counts a peer as: its IPv4 address (also when it arrives as an IPv4-mapped
    address on the dual-stack socket), or the /64 an IPv6 address belongs to. A host holding a /64 can use a different
    source address for every connection, so counting each address alone made the per-client cap meaningless for IPv6.
    The other side of that: every device of an IPv6 home LAN (one /64) shares one quota of max_connections_per_client,
    where IPv4 devices each have their own; with one request per connection and a handful of viewers it does not
    bind."""
    if not address:
        return None
    try:
        parsed = ipaddress.ip_address(address.split("%", 1)[0])
    except ValueError:
        return address
    if parsed.version == 6:
        if parsed.ipv4_mapped is not None:
            return str(parsed.ipv4_mapped)
        return str(ipaddress.IPv6Network((parsed, 64), strict=False))
    return str(parsed)


class _DeadlineSocketReader(io.RawIOBase):
    """Reads a socket the way StreamRequestHandler does, except that each recv waits at most
    until an absolute deadline (a time.monotonic() value from `deadline()`, or no deadline
    when that returns None) instead of a fresh full timeout every time. Raises socket.timeout
    (the same exception a plain timeout raises, which handle_one_request already treats as a
    request that timed out) once the deadline has passed."""

    def __init__(self, sock, deadline, default_timeout, byte_budget=None):
        self._sock = sock
        self._deadline = deadline
        self._default_timeout = default_timeout
        self._byte_budget = byte_budget
        self._request_bytes = 0

    def readable(self):
        return True

    def readinto(self, buffer):
        deadline = self._deadline()
        if deadline is None:
            self._sock.settimeout(self._default_timeout)
        else:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise socket.timeout("the request took too long to arrive")
            self._sock.settimeout(min(remaining, self._default_timeout))
        received = self._sock.recv_into(buffer)
        # Only while a request is being received (a deadline is set): the deadline bounds how long, this bounds how
        # much. http.server accepts a 64 KiB request line and 100 header lines of 64 KiB each, about 6.5 MB held in
        # memory per connection before the token is looked at; 64 connections of that size measured 418 MB resident.
        if deadline is not None and self._byte_budget is not None:
            self._request_bytes += received
            if self._request_bytes > self._byte_budget:
                raise socket.timeout("the request headers are larger than any real client sends")
        return received


class _BufferRequestHandler(BaseHTTPRequestHandler):
    """Serves GET /<channel_uuid>/<filename> straight from storage_path.

    Requires a valid ?token=... query param matching that buffer's own
    access_token (see _check_access_token) on every request -- this
    server has no other access control, and reachability alone (this port
    is meant to be exposed outside the container, same as Dispatcharr's
    own) previously meant readability. No directory listing, no write
    support. Does support Range requests
    (added for the growing-live-buffer byte-stream path -- see
    get_live_manifest below and pvr.dispatcharr-unofficial's DispatcharrClient,
    which mirrors its already-proven recording-playback Range-read pattern
    against individual segment files here instead of one Dispatcharr-served
    recording file)."""

    server_version = "TimeshiftBufferHTTP/0.1"

    # Fix for a real, confirmed resource-leak risk found via a
    # project-wide review (a 24th-pass audit), not itself independently
    # reproduced: BaseHTTPRequestHandler's own base class,
    # socketserver.StreamRequestHandler, defaults `timeout` to None (no
    # timeout at all), and this server is a ThreadingHTTPServer that
    # spawns one thread per connection with no limit on how many. Since
    # this port is meant to be reachable outside the container (see this
    # class's own docstring) and needs no token just to open a
    # connection (only to actually read a segment), anyone who can reach
    # it could open connections and never send a request line -- or a
    # viewer that vanishes mid-request/mid-response -- pinning a thread
    # and file descriptor here forever, in every SO_REUSEPORT worker
    # process. daemon_threads=True already means a hung thread can't
    # block _stop_http_server() itself, so this is a resource-leak
    # hardening fix, not a hang fix. 60s is generous enough for a slow
    # client still receiving one multi-MB segment body. (sendall()'s own
    # timeout, since Python 3.5, bounds the whole call; do_GET() sends a
    # body in chunks, under its own absolute deadline built on this.)
    timeout = 60

    # An ABSOLUTE budget for receiving the request line and headers. `timeout` above is a
    # socket timeout, which restarts with every recv, so a client sending one byte every few
    # seconds never finishes its request line (up to 64 KiB) or headers and holds a thread and
    # a descriptor here indefinitely, before any token check -- proven against the real
    # plugin 2026-10-04 (the 24th-pass fix above only closed the silent-connection case; a
    # silent connection was dropped at ~60 s, a dripping one was still open after 150 s).
    # Every real client (the Kodi addon, ffmpeg) sends its whole request at once.
    request_deadline_seconds = 10

    # The most a client may send before its request line and headers are complete: a real one (the Kodi addon, ffmpeg)
    # sends under 1 KiB, so 16 KiB is generous, and bounds what one connection can make the server hold in memory
    # (see _DeadlineSocketReader).
    request_header_budget_bytes = 16 * 1024

    # The slowest a client may drain a response body, for the body's own absolute deadline (see
    # do_GET()). A real viewer on even a poor link reads a segment far faster than this.
    body_min_rate_bytes_per_second = 32 * 1024

    def setup(self):
        super().setup()
        self._request_deadline = time.monotonic() + self.request_deadline_seconds
        self.rfile = io.BufferedReader(
            _DeadlineSocketReader(
                self.connection,
                lambda: self._request_deadline,
                self.timeout,
                self.request_header_budget_bytes,
            )
        )

    def parse_request(self):
        # The headers are in (parse_request reads them); whatever follows, a slow body or a slow
        # reader of a large response, is bounded by `timeout` per operation as before.
        try:
            return super().parse_request()
        finally:
            self._request_deadline = None
            # _DeadlineSocketReader shrank the socket's timeout to what was left of the request
            # deadline, and since Python 3.5 that timeout bounds a whole sendall(): without
            # restoring it a large segment sent to a slow reader was cut off after the seconds the
            # headers had left over (a 32 MiB body stopped after about 2.6 MiB, proven against 0.8.1).
            with contextlib.suppress(OSError):
                self.connection.settimeout(self.timeout)

    def log_message(self, fmt, *args):
        # Redacts a ?token=... query param's value before this ever
        # reaches the logger -- see _redact_token_query_param's own
        # comment. Formats eagerly here (rather than passing fmt/args
        # through for the logger's own lazy %-formatting) since the
        # request line this normally logs (self.requestline, via the
        # base class's own log_request()) is exactly where the token
        # lives, and there's no way to redact it after the fact once
        # %-substitution has already happened lazily inside the logger.
        logger = getattr(self.server, "plugin_logger", None)
        if logger:
            logger.debug("timeshift_buffer http: %s", _redact_token_query_param(fmt % args))

    # (self.path, _parse_request_url(self.path)) for the request being handled.
    _parsed_url = None

    def _request_url(self):
        """(path, query) of this request (_parse_request_url()), parsed once however many of the methods below read
        it. Keyed by self.path, which parse_request() sets anew for every request a connection carries. A path
        urlparse() rejects raises ValueError; do_GET() and do_HEAD() answer that with a 400 first
        (_rejected_unparseable_target()), so nothing after them meets it."""
        cached = self._parsed_url
        if cached is None or cached[0] != self.path:
            cached = self._parsed_url = (self.path, _parse_request_url(self.path))
        return cached[1]

    def _rejected_unparseable_target(self):
        """True, after answering 400, when urlparse() rejects this request's target. An absolute-form request line
        with an unbalanced bracket where the host would be ("GET http://[x/live.m3u8 HTTP/1.0") reaches the handler
        as written; unanswered, it ended in handle_error()'s traceback at error level with nothing sent, for anyone
        who could reach the port, with no token. Logged at debug, without the target, which may carry a token."""
        try:
            self._request_url()
        except ValueError:
            logger = getattr(self.server, "plugin_logger", None)
            if logger:
                logger.debug("timeshift_buffer http: answering 400 to a request target it cannot parse")
            self.send_error(400, "Bad request")
            return True
        return False

    def _request_token(self):
        """The request's `token` query param (the first one), or None."""
        return self._request_url()[1].get("token", [None])[0]

    def _request_viewer_id(self):
        """_viewer_id_from_query() of the request."""
        return _viewer_id_from_query(self._request_url()[1])

    def _resolve_path(self):
        """Returns (channel_uuid, filesystem_path), or (None, None) if the
        request doesn't map to a real file under storage_path."""
        return _resolve_url_path(self._request_url()[0], self.server.storage_path)

    def _touch_heartbeat(self, channel_uuid, state=None):
        # Every successful fetch (playlist or segment) counts as "someone's
        # still watching" -- this is what lets the idle reaper work without
        # the Kodi addon (or any other client) needing to separately call
        # the heartbeat action on some timer it doesn't naturally have.
        # inputstream.ffmpegdirect re-fetches a live .m3u8 on an interval for
        # as long as playback continues and simply stops once it doesn't, so
        # this request stream IS the liveness signal, not just a proxy for
        # one. Best-effort: a Redis hiccup here shouldn't fail the actual
        # file response.
        #
        # A fetch that names its viewer (this plugin since 0.8.17; the addon's segment reads in the release after
        # 0.14.2 / 0.13.2) refreshes that viewer's own stamp too, through the same _apply_heartbeat() the heartbeat
        # action uses: a stopped viewer's in-flight read does not add it back, and one the reaper pruned is re-added
        # (_apply_read_heartbeat()).
        #
        # `state` is what the token check read; the write tries it first instead of reading it again
        # (_update_buffer_state()'s `initial`).
        viewer_id = self._request_viewer_id()
        token = self._request_token()
        try:
            _update_buffer_state(
                channel_uuid,
                lambda current: _apply_read_heartbeat(current, _shared_now(), viewer_id, token),
                initial=state,
            )
        except Exception:
            logger = getattr(self.server, "plugin_logger", None)
            if logger:
                logger.exception("timeshift_buffer: heartbeat-on-fetch failed for %s", channel_uuid)

    @staticmethod
    def _parse_range(range_header, file_size):
        """Parses a single-range "bytes=X-Y" / "bytes=X-" header value.
        Returns (start, end) inclusive, or None if absent/unparseable (caller
        falls back to serving the whole file) or _RANGE_UNSATISFIABLE if the
        range is unsatisfiable (caller sends 416) -- a distinct sentinel
        object, not a (False, False) tuple, so a valid (0, 0) result (the
        first byte only) is never mistaken for it."""
        if not range_header or not range_header.startswith("bytes="):
            return None
        spec = range_header[len("bytes=") :].split(",")[0].strip()  # first range only; multi-range unsupported
        if "-" not in spec:
            return None
        start_str, _, end_str = spec.partition("-")
        try:
            if start_str == "":
                # "bytes=-N" -- last N bytes.
                suffix_len = int(end_str)
                if suffix_len <= 0:
                    return None
                start = max(0, file_size - suffix_len)
                end = file_size - 1
            else:
                start = int(start_str)
                end = int(end_str) if end_str != "" else file_size - 1
        except ValueError:
            return None
        if start < 0 or start >= file_size or end < start:
            return _RANGE_UNSATISFIABLE
        return start, min(end, file_size - 1)

    def _check_access_token(self, channel_uuid):
        """The buffer's state when the request carries its token, else None; the heartbeat write and the manifest poll
        go on from that read (_touch_heartbeat(), _serve_manifest())."""
        # Requires the caller to already know this specific buffer's own
        # token, issued only via the authenticated start_buffer/heartbeat
        # plugin actions (see _start_buffer's own comment) -- this file
        # server has no other access control of its own (see the module
        # docstring's "Idle-timeout liveness" bullet for why it's a plain
        # unauthenticated-by-Dispatcharr-standards HTTP server at all).
        # Without this, reaching this port at all (which the plugin's own
        # docs ask users to expose the same way as Dispatcharr's main
        # port -- often the whole LAN, sometimes further) was enough to
        # read any channel's currently-buffered live segments with zero
        # Dispatcharr credentials.
        state = _get_buffer_state(channel_uuid)
        expected = state.get("access_token") if state else None
        if not expected:
            return None
        provided = self._request_token()
        if provided is None:
            return None
        # secrets.compare_digest() only accepts bytes-like objects or
        # ASCII-only strings -- a percent-encoded non-ASCII query value
        # (e.g. "?token=%C3%A9") raised an uncaught TypeError here, which
        # propagates straight through do_GET()/do_HEAD() with no try/except
        # around this call: no response is ever sent (not even a clean
        # 403), just a logged traceback. Not an auth bypass -- comparing
        # as UTF-8 bytes instead sidesteps the ASCII-only restriction
        # entirely while keeping the same timing-safe comparison; the
        # try/except is defensive (str.encode("utf-8") can't actually fail
        # for a well-formed str, but a request path shouldn't be trusted
        # to always produce one).
        try:
            matches = secrets.compare_digest(provided.encode("utf-8"), expected.encode("utf-8"))
        except UnicodeEncodeError:
            return None
        return state if matches else None

    def _resolve_and_authorize(self):
        """Shared do_GET/do_HEAD preamble: resolves the request path,
        checks the access token, and confirms the target file exists --
        sending the appropriate error response itself on any failure.
        Returns (channel_uuid, target, the buffer's state as the token check
        read it) on success, (None, None, None) otherwise (caller should just
        return immediately in that case)."""
        channel_uuid, target = self._resolve_path()
        if channel_uuid is None:
            self.send_error(404, "Not found")
            return None, None, None
        state = self._authorize(channel_uuid)
        if state is None:
            return None, None, None
        try:
            servable = target is not None and _is_servable_name(target.name) and target.is_file()
        except OSError:
            # pathlib's is_file() swallows only ENOENT, ENOTDIR, EBADF and ELOOP: a component longer than the file
            # system allows (ENAMETOOLONG, and a long seg_ name still matches the pattern) raised out of the handler,
            # so an authenticated viewer got a dropped connection and the log a traceback (2026-11-28 bug sweep;
            # confirmed live on Dispatcharr 0.34.1's Python 3.13.18).
            servable = False
        if not servable:
            self.send_error(404, "Not found")
            return None, None, None
        return channel_uuid, target, state

    def _authorize(self, channel_uuid):
        """Checks the request's token for `channel_uuid`: the buffer's state when it matches (_check_access_token()),
        else None after sending the 403 or 503 itself."""
        try:
            state = self._check_access_token(channel_uuid)
        except Exception:
            # The token lives in Redis, and redis-py's ConnectionError/TimeoutError are not the built-in ones (a
            # corrupt state raises ValueError): uncaught, every playlist and segment request during an outage ended in
            # handle_error()'s traceback and a dropped connection instead of a status (2026-10-23 bug sweep). A 503
            # says "try again", which is what an outage is; the log is throttled the way the reaper's is.
            log, suppressed = _token_lookup_log_throttle.check()
            logger = getattr(self.server, "plugin_logger", None)
            if log and logger:
                logger.exception(
                    "timeshift_buffer http: couldn't read the buffer state to check a token, answering 503 "
                    "(%d similar failure(s) since the last report)",
                    suppressed,
                )
            self.send_error(503, "Service unavailable")
            return None
        if state is None:
            self.send_error(403, "Forbidden")
            return None
        return state

    def _manifest_route_channel(self):
        """The channel uuid when this request names a buffer's manifest route (_MANIFEST_ROUTE_NAME), else None. Only
        the canonical form of the uuid, the one the buffer's state and directory are keyed by."""
        parts = self._request_url()[0].strip("/").split("/")
        if len(parts) != 2 or parts[1] != _MANIFEST_ROUTE_NAME or not _is_canonical_uuid(parts[0]):
            return None
        return parts[0]

    def _serve_manifest(self, channel_uuid):
        state = self._authorize(channel_uuid)
        if state is None:
            return
        logger = getattr(self.server, "plugin_logger", None) or logging.getLogger(__name__)
        token = self._request_token()
        try:
            # The settings are read from Redis only if this poll decides a restart or a stream switch: a steady poll
            # never reads them (_settings_of()).
            answer = Plugin._answer_live_manifest_poll(
                channel_uuid,
                self._request_viewer_id(),
                token,
                _read_once(_route_settings),
                logger,
                from_file_server=True,
                state=state,
            )
            body, etag = _encode_manifest_answer(answer)
        except Exception:
            logger.exception("timeshift_buffer http: manifest route failed for %s, answering 503", channel_uuid)
            self.send_error(503, "Service unavailable")
            return
        finally:
            _close_thread_db_connections()
        # Decided after the poll, so a 304 has had every effect a 200 has (the viewer refresh, a stream-switch follow,
        # a restart or teardown): only the body is left out. An older addon sends no If-None-Match and gets the 200.
        if _if_none_match_matches(self.headers.get("If-None-Match"), etag):
            self.send_response(304)
            self.send_header("ETag", etag)
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        if etag:
            self.send_header("ETag", etag)
        self.end_headers()
        self.wfile.write(body)

    @staticmethod
    def _content_type_for(path) -> str:
        """Pure content-type selection for a served file -- pulled out of
        do_GET() specifically so it's unit-testable standalone; see
        tests/test_timeshift_buffer.py. mimetypes.guess_type() doesn't
        know either of these extensions on every platform/Python build, so
        both are pinned explicitly rather than left to guesswork; anything
        else falls back to a generic octet-stream."""
        content_type = mimetypes.guess_type(str(path))[0]
        if path.suffix == ".m3u8":
            content_type = "application/vnd.apple.mpegurl"
        elif path.suffix == ".ts":
            content_type = "video/mp2t"
        return content_type or "application/octet-stream"

    @staticmethod
    def _plan_range_response(range_result, file_size: int):
        """Turns _parse_range()'s result into the response shape do_GET()
        needs: (status, seek_start, read_length, content_range_header).
        Pure -- no file I/O. read_length is None for a plain 200
        (whole-file) response, matching do_GET()'s own unbounded f.read().
        Caller checks range_result is _RANGE_UNSATISFIABLE separately (a
        416 has no body to seek/read at all). Pulled out specifically so
        it's unit-testable standalone; see tests/test_timeshift_buffer.py."""
        if range_result is None:
            return 200, 0, None, None
        start, end = range_result
        return 206, start, end - start + 1, f"bytes {start}-{end}/{file_size}"

    def do_GET(self):
        if self._rejected_unparseable_target():
            return
        manifest_channel = self._manifest_route_channel()
        if manifest_channel is not None:
            self._serve_manifest(manifest_channel)
            return
        channel_uuid, target, state = self._resolve_and_authorize()
        if channel_uuid is None:
            return

        content_type = self._content_type_for(target)

        try:
            f = target.open("rb")
        except OSError:
            # Segment was deleted by the reaper's sweep of old segments between the
            # playlist listing it and this request reading it -- a real,
            # expected race for a live-recycling buffer, not a bug. Treat
            # it the same as "not there right now."
            self.send_error(404, "Not found")
            return

        with f:
            # The size comes from the open file, not from a stat of the path beforehand: the muxer
            # rewrites live.m3u8 by writing a temp file and renaming it over, so a stat and a later
            # open could describe two different files and the response carried one's Content-Length
            # with the other's (shorter) body -- a truncated playlist (found by the 2026-10-04 seventh
            # hardening sweep, proven by forcing the interleaving).
            try:
                file_size = os.fstat(f.fileno()).st_size
            except OSError:
                self.send_error(404, "Not found")
                return
            range_result = self._parse_range(self.headers.get("Range"), file_size)
            if range_result is _RANGE_UNSATISFIABLE:
                self.send_response(416)
                self.send_header("Content-Range", f"bytes */{file_size}")
                self.end_headers()
                return

            status, start, length, content_range = self._plan_range_response(range_result, file_size)
            self._touch_heartbeat(channel_uuid, state)

            f.seek(start)
            remaining = file_size - start if length is None else length
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Length", str(remaining))
            if content_range:
                self.send_header("Content-Range", content_range)
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            # In chunks, never the whole file at once: the body used to be read() into memory in one
            # piece, so a handful of concurrent requests for a large file allocated that much each
            # (found by the 2026-10-04 fourth hardening sweep). A file that shrinks mid-send ends the
            # body short, which the client sees as a truncated response.
            #
            # Each write is a sendall() bounded by the socket timeout, so chunking alone made the bound
            # per chunk: a client taking nearly `timeout` seconds to drain each 256 KiB held the
            # connection (and an open, possibly already-deleted, segment) for size/256 KiB times
            # `timeout` (proven by the fifth sweep). The body gets one absolute deadline instead -- the
            # per-operation timeout plus the time the whole body needs at a floor rate -- and each write's
            # timeout is what is left of it.
            deadline = time.monotonic() + self.timeout + remaining / self.body_min_rate_bytes_per_second
            while remaining > 0:
                left = deadline - time.monotonic()
                if left <= 0:
                    self.close_connection = True
                    break
                chunk = f.read(min(_SEND_CHUNK_BYTES, remaining))
                if not chunk:
                    break
                self.connection.settimeout(min(self.timeout, left))
                self.wfile.write(chunk)
                remaining -= len(chunk)

    def do_HEAD(self):
        if self._rejected_unparseable_target():
            return
        channel_uuid, target, state = self._resolve_and_authorize()
        if channel_uuid is None:
            return

        try:
            file_size = target.stat().st_size
        except OSError:
            # Same real, expected recycled-segment race do_GET's own
            # stat()/open() already guards against -- this one was
            # missing it, an asymmetry found via a project-wide review
            # (the addon itself never sends HEAD to this server, so low
            # impact in practice, but any other HEAD client would
            # otherwise get a dropped connection and a traceback in the
            # log instead of a clean 404).
            self.send_error(404, "Not found")
            return

        self._touch_heartbeat(channel_uuid, state)
        self.send_response(200)
        self.send_header("Content-Type", self._content_type_for(target))
        self.send_header("Content-Length", str(file_size))
        self.send_header("Accept-Ranges", "bytes")
        self.end_headers()


class _BufferHTTPServer(ThreadingHTTPServer):
    """ThreadingHTTPServer with SO_REUSEPORT set before bind.

    _http_server/_http_server_thread/_http_server_storage_path below are
    plain module-level globals -- fine for state genuinely local to one
    process, but Dispatcharr runs multiple WSGI worker processes (this is
    exactly why buffer state itself lives in Redis instead, see this
    file's own top-of-module comment), so each worker has its own
    separate copy of these globals. Without SO_REUSEPORT, only the first
    worker process ever asked to run a plugin action successfully binds
    this port; every other worker's own first attempt fails with "Address
    already in use" -- confirmed live, not theoretical: this is the exact
    error a real instance logged, repeatedly, during ordinary use. Worse
    than just log spam: if the one worker that *did* bind successfully
    later dies or gets recycled (routine for a WSGI server under normal
    operation), port 9192 goes completely unserved until some other
    worker happens to retry and win the now-open race -- and confirmed
    live that this window lines up with a real pvr.dispatcharr-unofficial
    live-timeshift stall (its HTTP reads against this server fail outright
    for as long as nothing is listening).

    SO_REUSEPORT lets every worker process bind its own socket on the same
    port at once, with the kernel load-balancing incoming connections
    across all of them -- safe specifically because every worker's
    listener serves identical content (the same shared storage_path files
    on disk), unlike the buffer state itself (needs one true, coordinated
    value -- Redis) or the reaper thread (must not run redundantly in
    every worker -- its own Redis leader election below). There's no
    "wrong" worker to answer a GET here, so there's nothing to coordinate:
    any worker's listener dying just means the others keep serving,
    without a gap, and a freshly-spawned replacement worker binds
    successfully on its own first attempt too."""

    # At most this many connections are handled at once per worker; one more is closed at once.
    # A thread and a descriptor per connection with no ceiling is what a flood of idle or
    # slow connections used to pin (see _BufferRequestHandler.request_deadline_seconds). Every
    # real use is a handful of short requests -- a Kodi viewer plus ffmpeg's playlist polls.
    max_connections = 256
    # ...and at most this many from one client address, so a single peer that needs no token to
    # open a connection cannot hold every slot against the real viewers (about 26 silent
    # connections a second keep 256 slots full for the 10 s request deadline). Generous against
    # real use -- a viewer plus ffmpeg's playlist polls is a handful -- because several viewers
    # behind one NAT share an address. Found by the 2026-10-04 third hardening sweep.
    max_connections_per_client = 64
    # A refusal is logged at most once per this many seconds, so a flood cannot also flood the log.
    refusal_log_interval_seconds = 30

    def __init__(self, *args, **kwargs):
        self._connection_slots = threading.BoundedSemaphore(self.max_connections)
        self._client_counts = {}
        self._client_counts_lock = threading.Lock()
        self._last_refusal_log = None
        self._refusals_since_log = 0
        super().__init__(*args, **kwargs)

    def _log_refusal(self, reason):
        now = time.monotonic()
        with self._client_counts_lock:
            self._refusals_since_log += 1
            if self._last_refusal_log is not None and now - self._last_refusal_log < self.refusal_log_interval_seconds:
                return
            count, self._refusals_since_log = self._refusals_since_log, 0
            self._last_refusal_log = now
        logger = getattr(self, "plugin_logger", None)
        if logger:
            logger.warning("timeshift_buffer http: refused %d connection(s) since the last report (%s)", count, reason)

    def _acquire_client_slot(self, client):
        with self._client_counts_lock:
            if self._client_counts.get(client, 0) >= self.max_connections_per_client:
                return False
            self._client_counts[client] = self._client_counts.get(client, 0) + 1
            return True

    def _release_client_slot(self, client):
        with self._client_counts_lock:
            remaining = self._client_counts.get(client, 0) - 1
            if remaining > 0:
                self._client_counts[client] = remaining
            else:
                self._client_counts.pop(client, None)

    def process_request(self, request, client_address):
        client = _client_key(client_address[0]) if client_address else None
        if not self._acquire_client_slot(client):
            self.shutdown_request(request)
            self._log_refusal("this client already has %d open" % self.max_connections_per_client)
            return
        if not self._connection_slots.acquire(blocking=False):
            self._release_client_slot(client)
            self.shutdown_request(request)
            self._log_refusal("%d already open" % self.max_connections)
            return
        try:
            super().process_request(request, client_address)
        except BaseException:
            self._connection_slots.release()
            self._release_client_slot(client)
            raise

    def handle_error(self, request, client_address):
        # socketserver's default prints a full traceback to stderr for every exception a handler raises, and a viewer
        # that stops mid-segment (a channel change, a seek) raises one into the body loop of do_GET().
        exc = sys.exc_info()[1]
        logger = getattr(self, "plugin_logger", None)
        if isinstance(exc, _CLIENT_GONE_ERRORS):
            if logger:
                logger.debug("timeshift_buffer http: client went away mid-response (%s)", type(exc).__name__)
            return
        if logger:
            logger.exception("timeshift_buffer http: error while serving a request")
            return
        super().handle_error(request, client_address)

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self._connection_slots.release()
            self._release_client_slot(_client_key(client_address[0]) if client_address else None)

    def server_bind(self):
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
        super().server_bind()


class _BufferHTTPServerV6(_BufferHTTPServer):
    """The same server on a dual-stack IPv6 socket (`::` with IPV6_V6ONLY
    off), which accepts IPv4 clients too (as IPv4-mapped addresses).

    Bound to `0.0.0.0` only, as it used to be, a client whose host resolves
    to an IPv6 address -- a non-Docker install configured with an IPv6-only
    or IPv6-preferred host, which this addon's own timeshift URLs already
    cater to (FormatHostForUrl()) -- could never reach this port."""

    address_family = socket.AF_INET6

    def server_bind(self):
        self.socket.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        super().server_bind()


def _create_http_server(port: int, logger):
    """Binds the file server, preferring a dual-stack IPv6 socket and
    falling back to IPv4 only where that isn't available (a container with
    IPv6 disabled has no `::` to bind -- most Docker setups). Returns
    (server, description of what it bound), or (None, None) if neither
    worked. A port that's simply taken fails both, and is reported once
    per `_bind_failure_log_throttle` interval: every run() retries the bind,
    so a port held for hours used to add an error line to every plugin call
    in every worker (2026-10-31 bug sweep)."""
    try:
        server = _BufferHTTPServerV6(("::", port), _BufferRequestHandler)
        _bind_failure_log_throttle.reset()
        return server, f"[::]:{port} (IPv4 and IPv6)"
    except OSError as exc_v6:
        v6_error = exc_v6
    try:
        server = _BufferHTTPServer(("0.0.0.0", port), _BufferRequestHandler)  # noqa: S104 -- must be reachable from outside the container by design
    except OSError as exc:
        log, suppressed = _bind_failure_log_throttle.check((port, exc.errno))
        if log:
            logger.error(
                "timeshift_buffer: couldn't bind http server on port %d: %s (%d similar failure(s) since the last "
                "report)",
                port,
                exc,
                suppressed,
            )
        else:
            logger.debug("timeshift_buffer: still couldn't bind http server on port %d: %s", port, exc)
        return None, None
    _bind_failure_log_throttle.reset()
    logger.info("timeshift_buffer: no dual-stack IPv6 socket available (%s) -- serving IPv4 only", v6_error)
    return server, f"0.0.0.0:{port} (IPv4 only)"


def _ensure_http_server_running(storage_path: str, port: int, logger):
    # Serialized: every run() calls this first, and several can land at once on
    # the first requests after a worker starts (0.33's gevent workers run each
    # request in its own greenlet; a 0.34 Celery prefork process, not
    # gevent-patched (confirmed live 2026-11-29 on 0.34.1), runs one action at a
    # time, where the lock costs nothing). Unlocked, two of them both pass the "not running yet"
    # check and both bind -- SO_REUSEPORT lets the second succeed -- and the
    # module keeps only the second server's handle, so the first listener can
    # never be shut down by stop() and answers requests for the life of the worker.
    with _http_server_lock:
        _ensure_http_server_running_locked(storage_path, port, logger)


def _ensure_http_server_running_locked(storage_path: str, port: int, logger):
    global _http_server, _http_server_thread, _http_server_storage_path

    if _http_server is not None:
        if _http_server_storage_path == storage_path and _http_server.server_port == port:
            return  # already running with the same config
        logger.info("timeshift_buffer: http server config changed, restarting")
        _stop_http_server_locked(logger)

    server, bound = _create_http_server(port, logger)
    if server is None:
        return

    server.storage_path = storage_path
    server.plugin_logger = logger
    server.daemon_threads = True

    thread = threading.Thread(target=server.serve_forever, name=_HTTP_THREAD_NAME, daemon=True)
    # So that a later import of this module -- which starts with none of this
    # module's globals -- can still find and stop this listener, see
    # _stop_orphaned_threads().
    thread.tsb_server = server
    thread.start()

    _http_server = server
    _http_server_thread = thread
    _http_server_storage_path = storage_path
    logger.info("timeshift_buffer: serving %s on %s", storage_path, bound)


def _refresh_http_server(storage_path: str, port: int, logger, stop_event: threading.Event):
    """The reaper's per-tick counterpart of _ensure_http_server_running(): restarts this worker's listener when the
    settings have moved on since it was started, but starts none. Only run() starts a listener here, so a stop() or a
    stop token that stopped one is never undone. Since 0.8.19 the addon polls the manifest route, so a worker can go a
    whole session without an action; its listener kept serving the old storage_path, and with SO_REUSEPORT sharing
    reads between listeners, that share of segment reads answered 404 ("segment gone" to the addon) after a change
    (2026-11-21 sweep).

    `stop_event` is checked before and after the restart: the reaper of an earlier import (_stop_orphaned_threads())
    still sees its module's _http_server, which the sweep shut down through the thread's handle without clearing, and
    a listener it bound after the sweep's enumerate() would be one nothing stops until Dispatcharr restarts (found by
    the branch's review). The sweep sets every reaper's event before it looks for listeners, so a listener bound
    before the event was set is found, and one bound after it is closed here."""
    with _http_server_lock:
        if _http_server is None or stop_event.is_set():
            return
        _ensure_http_server_running_locked(storage_path, port, logger)
        if stop_event.is_set():
            _stop_http_server_locked(logger)


def _stop_http_server(logger):
    with _http_server_lock:
        _stop_http_server_locked(logger)


def _stop_http_server_locked(logger):
    global _http_server, _http_server_thread, _http_server_storage_path
    if _http_server is None:
        return
    try:
        _http_server.shutdown()
        _http_server.server_close()
    except Exception:
        logger.exception("timeshift_buffer: error stopping http server")
    _http_server = None
    _http_server_thread = None
    _http_server_storage_path = None


# ---------------------------------------------------------------------------
# ffmpeg process management
# ---------------------------------------------------------------------------


def _proxy_url(channel_uuid: str, base_url: str) -> str:
    # base_url is _internal_base_url()'s: 127.0.0.1:9191 (nginx inside the all-in-one container) was confirmed live,
    # extensively, and http://web:9191 on a modular 0.34.1 install (2026-11-20).
    #
    # output_format=mpegts because the proxy answers this request (which carries the caller's JWT unless the channel
    # redirects, see _ffmpeg_input_headers()) in the format _resolve_output_format() (apps/proxy/live_proxy/views.py)
    # picks: the URL's output_format, then that user's Output Format Override, then the server's Default Output Format.
    # Since Dispatcharr 0.33.0 that can be HLS, a redirect to a playlist, and fMP4 before it. ffmpeg probes its input
    # and copes with either (measured live on 0.33.0), but each costs the server an HLS segmenter or an fMP4 conversion
    # per buffer that asking for MPEG-TS avoids.
    return f"{base_url.rstrip('/')}/proxy/ts/stream/{channel_uuid}?output_format=mpegts"


# How long the access token put on ffmpeg's command line stays valid -- see _stream_attribution_headers().
_STREAM_TOKEN_LIFETIME_SECONDS = 120


def _channel_redirects_to_provider(channel_uuid: str, logger) -> bool:
    """True when the proxy answers this channel with a 302 to the provider's own URL instead of streaming it.

    stream_ts() (apps/proxy/live_proxy/views.py, Dispatcharr 0.33.0) checks channel.get_stream_profile().is_redirect()
    before it looks at output_format or the caller and hands the request to _handle_redirect_stream(), and ffmpeg
    re-sends its custom -headers to the redirect target (checked live on 0.33.0's own ffmpeg): the account's bearer
    token and the viewer's LAN address went to a third party (docs/CLOSED_ITEMS.md). The same calls Dispatcharr makes,
    so a profile that comes from the channel's override or the server default counts too. A failed lookup answers
    True: losing the Stats attribution is harmless, leaking the token is not."""
    try:
        from apps.channels.models import Channel

        return bool(Channel.objects.get(uuid=channel_uuid).get_stream_profile().is_redirect())
    except Exception:
        logger.exception(
            "timeshift_buffer: couldn't look up the stream profile of channel %s -- starting its buffer without the "
            "account's token or the viewer's address, in case the proxy redirects it to the provider",
            channel_uuid,
        )
        return True


def _ffmpeg_input_headers(channel_uuid: str, params: dict, logger):
    """The -headers string for the buffer's ffmpeg, or None: none at all for a channel that redirects to its
    provider, where they would reach the provider and attribute nothing (the proxy releases its slot before the
    client follows)."""
    if _channel_redirects_to_provider(channel_uuid, logger):
        logger.info(
            "timeshift_buffer: channel %s streams through a redirect (or its profile is unknown) -- its buffer "
            "connects without the account's token or the viewer's address",
            channel_uuid,
        )
        return None
    return _stream_attribution_headers(params, logger)


def _str_param(params: dict, key: str) -> str:
    """params[key] stripped when it is a string, else "" (absent). The addon always sends strings, but another caller's
    number, list or object raised AttributeError on .strip() before the best-effort blocks below, failing start_buffer
    instead of streaming anonymously (found by the fuzz sweep, FUZ-3)."""
    value = params.get(key)
    return value.strip() if isinstance(value, str) else ""


def _stream_attribution_headers(params: dict, logger):
    """Returns an ffmpeg `-headers` string (each line `\\r\\n`-terminated)
    that makes the buffer's ffmpeg connection to /proxy/ts/stream/<uuid>
    attribute correctly in Dispatcharr's own Stats screen, or None if
    neither piece of info is available. Two independent problems, both
    confirmed by reading Dispatcharr's own source, not guessed:

    1. stream_ts() (apps/proxy/live_proxy/views.py) is decorated
       @api_view, so it's a DRF view -- request.user is only ever
       populated from DEFAULT_AUTHENTICATION_CLASSES (JWTAuthentication),
       never from a plain unauthenticated GET the way ffmpeg's own -i
       connection makes one. Without an Authorization header the
       connection registers with user=None, and StreamConnectionCard.jsx
       (frontend) shows any uid that's falsy or the string '0' as
       'Anonymous'. `params["username"]` is the Dispatcharr account
       pvr.dispatcharr-unofficial (or whichever client called start_buffer) is
       already configured with -- generating a token for it directly via
       rest_framework_simplejwt (this plugin runs in-process with Django)
       avoids a second login flow.
    2. Because this buffer's ffmpeg runs server-side inside Dispatcharr's
       own container rather than on the viewer's device, its connection's
       real REMOTE_ADDR is the container's own loopback address --
       confirmed live showing as 127.0.0.1 in Stats regardless of which
       device is actually watching. dispatcharr/utils.py's get_client_ip()
       honors X-Real-IP directly once REMOTE_ADDR itself is trusted (which
       127.0.0.1 is, by default). Deliberately X-Real-IP and not
       X-Forwarded-For: get_client_ip()'s XFF handling walks the chain and
       *skips* any hop that's itself in a trusted/private range -- correct
       for its usual reverse-proxy case, but wrong here, since a home-LAN
       viewing device's own IP (e.g. 10.x/192.168.x) is private too and got
       silently skipped as if it were just another internal proxy, leaving
       REMOTE_ADDR (127.0.0.1) as the answer either way -- confirmed live,
       this was exactly why XFF alone didn't work. X-Real-IP has no such
       filtering: it's trusted at face value once REMOTE_ADDR itself is."""
    lines = []

    username = _str_param(params, "username")
    if username:
        try:
            from django.contrib.auth import get_user_model
            from rest_framework_simplejwt.tokens import RefreshToken

            User = get_user_model()
            user = User.objects.get(username=username)
            access = RefreshToken.for_user(user).access_token
            # ffmpeg is handed this on its command line, which /proc/<pid>/cmdline shows to
            # every local user, and it only authenticates once, when it connects (no -reconnect
            # is set, see _build_ffmpeg_command()). So the token lives for a couple of minutes
            # instead of the account's default access lifetime -- found by the 2026-10-04
            # second hardening sweep.
            access.set_exp(lifetime=timedelta(seconds=_STREAM_TOKEN_LIFETIME_SECONDS))
            access_token = str(access)
            lines.append(f"Authorization: Bearer {access_token}\r\n")
        except Exception:
            # Best-effort: a buffer that streams anonymously is still a
            # working buffer. Don't let a bad username block start_buffer.
            logger.exception(
                "timeshift_buffer: couldn't mint a stream-owner token for user %r -- "
                "buffer will stream anonymously (check the caller's Dispatcharr "
                "account still exists)",
                username,
            )

    client_ip = _str_param(params, "client_ip")
    if client_ip:
        try:
            # ipaddress.ip_address() alone isn't enough: its own IPv6
            # zone/scope-id handling (the "%..." suffix, e.g.
            # "fe80::1%eth0") only rejects an empty scope id or one
            # containing another "%" -- anything else, including
            # embedded "\r\n", passes straight through as a "valid"
            # address. A real, confirmed bypass of this exact injection
            # guard, found via a project-wide review (2026-09-26):
            # "fe80::1%x\r\nX-Injected: evil" parses successfully,
            # reintroducing the same header-smuggling class this guard
            # was written to close in the first place (see this
            # function's own docstring/comment below). A zone/scope id
            # is never legitimate for this field anyway -- it only
            # disambiguates which LOCAL interface a link-local address
            # routes through, not something a REMOTE client's own
            # attribution address would ever carry -- so any "%" here is
            # rejected outright, closing the whole class rather than
            # just the one payload shape found. The explicit "\r"/"\n"
            # check is defense in depth on top of that, not reliant on
            # this being the only way ipaddress' own parsing could ever
            # let a control character through.
            if "%" in client_ip or "\r" in client_ip or "\n" in client_ip:
                raise ValueError("not a bare IP address")
            ipaddress.ip_address(client_ip)
        except ValueError:
            # A bare IP is all X-Real-IP is for -- anything else (in
            # particular embedded \r\n, which .strip() above only trims
            # from the ends, not the middle) doesn't belong in an HTTP
            # header value at all. Found via a full-codebase security
            # review (2026-09-10): unvalidated, this let a caller smuggle
            # a second, pipelined request onto ffmpeg's connection to
            # Dispatcharr's own loopback proxy. See docs/TIMESHIFT.md's
            # "client_ip header injection" section for the full writeup.
            logger.warning(
                "timeshift_buffer: rejecting non-IP client_ip value %r "
                "(stream will start without X-Real-IP attribution)",
                client_ip,
            )
        else:
            lines.append(f"X-Real-IP: {client_ip}\r\n")

    return "".join(lines) or None


def _int_setting(
    settings_dict: dict, key: str, default: int, minimum: int | None = None, maximum: int | None = None
) -> int:
    """Parses a numeric plugin setting, falling back to `default` for
    anything `int()` can't handle -- pulled out specifically so it's
    unit-testable standalone; see tests/test_timeshift_buffer.py.

    Fixed a real, confirmed bug found via a project-wide review, not
    itself independently reproduced: every one of this plugin's numeric
    settings (segment_seconds, buffer_minutes, http_port,
    idle_timeout_seconds, max_concurrent_buffers) was read with a bare
    `int(settings_dict.get(key, default))` -- Dispatcharr's own
    `_merge_settings_with_defaults()` (apps/plugins/loader.py) only fills
    in a *missing* key, not one present but empty, and its own frontend
    number field can save an emptied field as `""` -- so clearing any one
    of these in Dispatcharr's settings UI raised an uncaught
    `ValueError` at the very top of `run()`, breaking every action for
    that plugin instance, including `stop_buffer`/`stop_all` (exactly the
    actions someone would need to actually recover from a bad setting).

    `minimum` additionally floors an in-range-but-nonsensical value (a
    parsed 0 or negative number is not a parse failure `int()` would
    catch on its own) -- e.g. `segment_seconds=0` divides by zero in
    `_compute_segment_counts()`, and `idle_timeout_seconds=0` makes the
    reaper's own per-tick `_stale_viewers()` treat every viewer as
    stale immediately, tearing down every buffer on every reaper tick.

    `maximum` caps the same way, added 2026-09-26 (a 21st-pass audit,
    fixing a real, confirmed bug in the same class the `minimum` guard
    above already covers, found via a project-wide review, not itself
    independently reproduced): an in-range-looking `http_port` above
    65535 parses fine as a plain `int`, but `socket.bind()` then raises
    `OverflowError` (not `OSError`, the only exception
    `_ensure_http_server_running()` catches) -- and since that call runs
    unconditionally at the very top of `run()`, before action dispatch,
    it broke every action the exact same way an unparseable value did,
    including `stop_buffer`/`stop_all`.
    """
    try:
        value = int(settings_dict.get(key, default))
    except (TypeError, ValueError, OverflowError):  # OverflowError: int(float("inf")) from a JSON Infinity
        return default
    if minimum is not None and value < minimum:
        return minimum
    if maximum is not None and value > maximum:
        return maximum
    return value


def _str_setting(settings_dict: dict, key: str, default: str) -> str:
    """Parses a string plugin setting, falling back to `default` when the
    value is missing, not a string, or empty/whitespace-only after
    stripping -- the same class of bug `_int_setting()` above already
    fixes for numeric settings, added 2026-09-26 (a 23rd-pass audit,
    fixing a real, confirmed bug found via a project-wide review, not
    itself independently reproduced): Dispatcharr's own
    `_merge_settings_with_defaults()` (`apps/plugins/loader.py`) only
    fills in a *missing* key, not one present but emptied, and this
    plugin read `storage_path`/`internal_base_url` raw via a bare
    `settings_dict.get(key, default)` at every one of their own call
    sites.

    A cleared `storage_path` becomes `Path("")` -- the worker process's
    own current working directory -- so every buffer's files, the HTTP
    file server's own served root, and the reaper's orphan scan would
    all silently operate against the wrong directory instead of failing
    loudly. A cleared `internal_base_url` makes ffmpeg's own input URL a
    bare, unresolvable path, failing every single `start_buffer` with an
    unhelpful ffmpeg error instead of a clear "bad setting" one.

    Doesn't reject a relative path -- only an emptied/missing/non-string
    value falls back to `default`; a deliberately-relative
    `storage_path` (unusual, but not itself invalid) is left alone.

    Returned stripped (2026-10-24 sweep): Dispatcharr stores the value as
    typed, so a pasted " /data/timeshift" was a relative path (and ffmpeg,
    run from the channel directory, then never wrote its playlist, so
    every start failed with "live playlist not found"), and a trailing
    space on `internal_base_url` reached ffmpeg's input URL and failed
    every start with the provider-stream-limit message.
    """
    value = settings_dict.get(key, default)
    if not isinstance(value, str) or not value.strip():
        return default
    return value.strip()


_DEFAULT_INTERNAL_BASE_URL = "http://127.0.0.1:9191"

# Every setting this plugin reads with a default and, for a number, a range: (kind, default, minimum, maximum). The one
# copy of each, read by _setting() and by Plugin.fields (docs/CLOSED_ITEMS.md, "Structural refactors in
# `timeshift_buffer`"); a default or range used to be written out again at each of about twenty call sites.
_SETTING_SPECS = {
    "storage_path": ("str", "/data/timeshift", None, None),
    "buffer_minutes": ("int", 60, 1, _MAX_BUFFER_MINUTES),
    "segment_seconds": ("int", 2, 1, _MAX_SEGMENT_SECONDS),
    "idle_timeout_seconds": ("int", 30, 1, _MAX_IDLE_TIMEOUT_SECONDS),
    "max_concurrent_buffers": ("int", 4, 1, _MAX_CONCURRENT_BUFFERS),
    "internal_base_url": ("str", _DEFAULT_INTERNAL_BASE_URL, None, None),
    "http_port": ("int", 9192, 1, 65535),
}


def _setting(settings_dict: dict, key: str):
    """The value of setting `key` (one of _SETTING_SPECS) from `settings_dict`, defaulted and, for a number, clamped:
    _int_setting() or _str_setting() with the setting's own default and range. Pure, so it is unit-tested directly."""
    kind, default, minimum, maximum = _SETTING_SPECS[key]
    if kind == "int":
        return _int_setting(settings_dict, key, default, minimum=minimum, maximum=maximum)
    return _str_setting(settings_dict, key, default)


def _loopback_answers(port: int) -> bool:
    """Whether something accepts a TCP connection on 127.0.0.1:`port` in this container (_internal_base_url())."""
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=1):
            return True
    except OSError:
        return False


def _dispatcharr_port(environ) -> str:
    """`DISPATCHARR_PORT` as the port nginx listens on: Dispatcharr's docker/init/03-init-dispatcharr.sh substitutes it
    into the nginx config unless it is not a whole number, when nginx gets 9191 instead (the variable itself keeps the
    bad value, the entrypoint having exported it before that check). That check is on the raw value, so a stray space
    (" 8080") also leaves nginx on 9191. Unset or blank (a bare-metal install; the entrypoint turns empty into 9191) is
    9191 too, and so is a number no TCP port can be, where Dispatcharr's nginx would not start at all."""
    port = environ.get("DISPATCHARR_PORT") or ""
    if not (port.isascii() and port.isdigit()) or not 1 <= int(port) <= 65535:
        return "9191"
    return str(int(port))


def _internal_base_url(settings_dict: dict, environ, loopback_answers) -> str:
    """The base URL the buffer's ffmpeg reads Dispatcharr's live proxy from: the Internal base URL setting, unless it
    is left at its default, which then means Dispatcharr's own port on loopback or, on a modular install where that
    does not answer, Dispatcharr's web container.

    From Dispatcharr 0.34 plugin actions run in the Celery worker, and on a modular install (Dispatcharr's default
    docker/docker-compose.yml, `DISPATCHARR_ENV=modular`) that is its own container, where nothing listens on
    loopback: every start failed with ffmpeg's "Connection refused" (checked live on a 0.34.1 modular stack,
    docs/CLOSED_ITEMS.md). Dispatcharr's own recordings meet the same problem and pick their URL in
    apps/channels/tasks.py (the DVR stream base URL): an explicit `DISPATCHARR_INTERNAL_TS_BASE_URL`, else, on a
    modular install, `http://<DISPATCHARR_WEB_HOST or web>:<DISPATCHARR_PORT or 9191>`. The default follows those two
    only on a modular install where loopback does not answer: up to 0.33 actions ran in the web container, whose
    nginx does, and a buffer reading through loopback is judged by Network Access as loopback (or by the viewer's
    X-Real-IP, which 0.33 trusts from loopback), not as a container's address. Their all-in-one fallback (uwsgi on
    127.0.0.1:5656) is never taken. An unset or blank variable counts as absent, where Dispatcharr would use the
    blank.

    Everywhere else the default is loopback on `DISPATCHARR_PORT` (_dispatcharr_port()): on the all-in-one image nginx
    listens there, so a port moved from 9191 (docker-compose.aio.yml's own example is 8080) failed every start until
    the setting was changed by hand (docs/CLOSED_ITEMS.md). The loopback check never counts the plugin's own Buffer
    server port, already listening in this container by the time a buffer starts: with `DISPATCHARR_PORT` equal to
    it, the check would find the plugin itself and ffmpeg would ask it for Dispatcharr's stream."""
    configured = _setting(settings_dict, "internal_base_url")
    if configured.rstrip("/") != _DEFAULT_INTERNAL_BASE_URL:
        return configured
    port = _dispatcharr_port(environ)
    loopback = f"http://127.0.0.1:{port}"
    if (environ.get("DISPATCHARR_ENV") or "").strip().lower() != "modular":
        return loopback
    own_port = _setting(settings_dict, "http_port")
    if int(port) != own_port and loopback_answers(int(port)):
        return loopback
    explicit = (environ.get("DISPATCHARR_INTERNAL_TS_BASE_URL") or "").strip()
    if explicit:
        return explicit.rstrip("/")
    host = (environ.get("DISPATCHARR_WEB_HOST") or "").strip() or "web"
    return f"http://{host}:{port}"


def _compute_segment_counts(buffer_minutes: int, segment_seconds: int) -> tuple[int, int]:
    """Pure arithmetic core of _start_ffmpeg's segment-count sizing --
    pulled out specifically so it's unit-testable standalone; see
    tests/test_timeshift_buffer.py. Returns (visible_segments,
    wrap_segments).

    visible_segments floors at 1 (max(1, ...)) so a segment_seconds
    larger than the whole configured buffer window still produces a
    playable single-segment playlist rather than 0, and is capped at
    _MAX_VISIBLE_SEGMENTS, which shortens the window instead (see that
    constant). Note the invariant
    `visible_segments * segment_seconds == buffer_minutes * 60` for any
    input under that cap where segment_seconds evenly divides the window -- an actual
    real-world debugging aid: this exact formula was cited in
    docs/TIMESHIFT.md to rule out a suspected ~89s audio-sync-error
    correlation, by showing no realistic buffer_minutes/segment_seconds
    combination could produce that number.

    wrap_segments (how many segment files are kept on disk, listed or not) is deliberately a larger count
    than what the playlist advertises as visible, so a client that just
    requested an old segment has headroom before the reaper's sweep deletes it
    (the state's `segment_keep_extra`, wrap minus visible; the name is from 0.7.x,
    when ffmpeg wrapped and overwrote filenames in place, which nothing does now) -- the same
    class of "don't reveal/rely on something about to move under you" caution this project already
    applied to its own gradual-cap fix for in-progress-recording
    playback (see pvr.dispatcharr-unofficial's docs/RECORDINGS.md --
    that mechanism has since been replaced by a native-demuxer approach
    that doesn't need a cap at all, but the same underlying caution
    still applies here), just via a size margin here instead of a
    request-count hold.
    """
    visible_segments = min(max(1, (buffer_minutes * 60) // segment_seconds), _MAX_VISIBLE_SEGMENTS)
    wrap_segments = visible_segments * 2
    return visible_segments, wrap_segments


# Dispatcharr 0.35 puts the decoder's parameter sets in front of a new client's first video when that lacks them, in a
# packet of their own with no timestamp (build_parameter_set_packets(), "PES, no PTS"). The MPEG-TS muxer refuses a
# stream whose first packet has none ("first pts and dts value must be set") and ffmpeg exits with one packet of video
# written, so the channel ended as it started, about one start in five (docs/TIMESHIFT.md, "A first packet with no
# timestamp (0.8.24)"). This gives that one packet the decode time ffmpeg has estimated for it, about the start of the
# input. The first packet only: a later one without a timestamp is not refused, and a guess there could put frames out
# of order. A missing timestamp is INT64_MIN, compared by value because ffmpeg 4.4's setts has no NOPTS constant.
#
# -time_base: with any video bitstream filter, ffmpeg 6.1 rounds every video timestamp to the declared frame period
# unless told the time base (healthy streams 6 to 18 ms off their audio). 1:90000 is MPEG-TS's own.
_FIRST_VIDEO_TIMESTAMP_ARGS = [
    "-time_base:v",
    "1:90000",
    "-bsf:v",
    "setts=pts=if(eq(N\\,0)*lt(PTS\\,-9e18)\\,DTS\\,PTS)",
]


def _build_ffmpeg_command(
    input_url: str,
    attribution_headers: str | None,
    segment_seconds: int,
    playlist_path,
    visible_segments: int,
    segment_pattern: str,
    audio_map: str | None = None,
    start_number: int = 0,
) -> list[str]:
    """Pure argv-assembly core of _start_ffmpeg -- pulled out specifically
    so the exact flag order is unit-testable standalone without touching
    subprocess/the filesystem; see tests/test_timeshift_buffer.py.

    `audio_map` is the spelling _usable_audio_map() found this ffmpeg accepts. None is the fallback, 0.8.18's own
    fallback argv plus the first packet's timestamp: no -map (ffmpeg's default pick of one video and one audio stream),
    -sn and the `hls` muxer.

    `start_number` numbers the first segment, and so the playlist's #EXT-X-MEDIA-SEQUENCE: the restart after the channel
    switched upstream streams (_restart_after_stream_switch()) carries on from the killed ffmpeg's numbers, so a client
    keeps one sequence (_carry_playlist_over()).

    -headers must precede -i: ffmpeg applies -headers to the input that
    follows it, not globally -- confirmed by this file's own top-of-file
    design notes on attribution headers, so this exact ordering isn't
    incidental. Deliberately NOT -reset_timestamps 1: see _start_ffmpeg's
    own comment on this file for the seeking regression that flag caused.

    The `segment` muxer with -individual_header_trailer 0 (0.8.19, docs/TIMESHIFT.md "Subtitles and teletext in the
    buffer"): one MPEG-TS muxer across all the files, so the continuity counters run on across each splice the addon
    makes (0.8.0's "Packet corrupt" was the segment muxer's default, a fresh muxer and counters from 0 per file), and
    subtitle streams stay in the MPEG-TS beside the video. The `hls` muxer, used from 0.8.0 to 0.8.18, sends them to a
    WebVTT muxer, which refuses DVB subtitles and teletext and fails the start. What the hls muxer did besides is the
    plugin's now: the reaper deletes old segment files (_sweep_stray_segments()), and a restart's playlist join is
    _carry_playlist_over()'s. Each file still starts with the programme tables (the segment muxer sets the MPEG-TS
    muxer's resend_headers per file), and the playlist is written by a rename, as the hls muxer's was.

    The fallback keeps the hls muxer because the segment muxer refuses a video stream the probe found no picture size
    for ("dimensions not set", and ffmpeg exits), where the hls muxer copies it: a video stream that is declared and
    never sent, and a join between two keyframes further apart than the probe's 7 s. ffmpeg's own pick still takes the
    second, so on the segment muxer the fallback would fail too. A mapped start that exits that way is restarted on the
    fallback (_should_restart_without_audio_map()), which buffers such a channel as 0.8.18 did, with one audio track
    and no subtitles.
    """
    cmd = [
        "ffmpeg",
        "-nostdin",
        "-loglevel",
        "warning",
    ]
    if attribution_headers:
        cmd += ["-headers", attribution_headers]
    cmd += ["-i", input_url, *_FIRST_VIDEO_TIMESTAMP_ARGS]
    if audio_map:
        cmd += [
            # Every audio track, not ffmpeg's default pick of one, which left a channel's other audio languages
            # unselectable in Kodi; each choice below was measured against generated streams (docs/TIMESHIFT.md,
            # "Every audio track, not just the first"). Audio is mapped as usable only (see _usable_audio_map()): a
            # track declared but never sent has no sample rate and, mapped, fails the start ("sample rate not set").
            # Video is the first stream with no `:u`: a probe that began mid-GOP has no picture size yet and `:u`
            # would drop the video, and Kodi plays the first of several anyway. Not -map 0, which would also take data
            # streams. The `?`: no video (radio), no audio or no subtitle still starts.
            "-map",
            "0:v:0?",
            "-map",
            audio_map,
            # Every subtitle stream ffmpeg knows the codec of (DVB subtitles, teletext), in the same spelling as the
            # audio map's, which is the one this ffmpeg reads: Kodi lists the DVB ones as subtitles and shows the
            # teletext in its teletext viewer, as with Off mode (docs/TIMESHIFT.md, "Subtitles and teletext in the
            # buffer").
            "-map",
            _subtitle_map(audio_map),
        ]
    else:
        # ffmpeg's default pick takes a teletext stream for any output that carries subtitles, and the hls muxer then
        # fails the start on it: it sends subtitle streams to a WebVTT muxer, which refuses DVB subtitles and teletext.
        return cmd + [
            "-sn",
            "-c",
            "copy",
            "-f",
            "hls",
            "-hls_time",
            str(segment_seconds),
            "-hls_list_size",
            str(visible_segments),
            # Segment files kept on disk beyond the listed ones: as many as the listed ones, the margin the reaper's
            # sweep keeps for the segment muxer too (`segment_keep_extra`, from _compute_segment_counts()).
            "-hls_delete_threshold",
            str(max(1, visible_segments)),
            "-hls_flags",
            "delete_segments+omit_endlist",
            "-start_number",
            str(start_number),
            "-hls_segment_filename",
            segment_pattern,
            str(playlist_path),
        ]
    # With every audio track mapped, one that goes quiet can make the muxer hold the others back for up to its default
    # 10 s while it waits to interleave it; Dispatcharr's own FFmpeg profiles set the same 100K (0.1 s) for that reason
    # (docs/CLOSED_ITEMS.md, "Slow starts").
    cmd += ["-c", "copy", "-max_interleave_delta", "100K"]
    # The segment muxer renames the new playlist into place before it closes the segment it lists (segment_end() in
    # libavformat/segment.c, 6.1 and 8.0), so up to an I/O buffer of that segment could reach the disk after a poll had
    # stat()ed it short, and the addon keeps the first size it is told (found by the branch's review). flush_packets
    # reaches the MPEG-TS muxer inside it (segment.c copies the flags), whose flush at each segment's end then writes
    # every byte before the rename. The hls muxer closed each segment before listing it.
    cmd += ["-fflags", "+flush_packets"]
    cmd += [
        "-f",
        "segment",
        "-segment_format",
        "mpegts",
        "-segment_time",
        str(segment_seconds),
        "-individual_header_trailer",
        "0",
        "-segment_start_number",
        str(start_number),
        "-segment_list",
        str(playlist_path),
        "-segment_list_type",
        "m3u8",
        "-segment_list_size",
        str(visible_segments),
        "-segment_list_flags",
        "+live",
        segment_pattern,
    ]
    return cmd


def _subtitle_map(audio_map: str) -> str:
    """The -map for every subtitle stream with a known codec, spelt like `audio_map` (one of _AUDIO_MAP_SPELLINGS),
    whose stream type is the only part that differs: ffmpeg parses `s` and `a` the same way, so the spelling this
    ffmpeg was found to read for audio is the one it reads here."""
    return "0:s:" + audio_map[len("0:a:") :]


# "Every usable audio stream, none is fine" has no spelling every ffmpeg reads the same way (measured 2026-11-09):
# ffmpeg 6.1 takes `0:a:u?` and reads `0:a:u:?` as an invalid specifier, which it skips silently, mapping no audio
# with exit 0; ffmpeg 8.1 (Dispatcharr 0.33.0's) refuses `0:a:u?` ("Trailing garbage after stream specifier: u?"),
# failing every start, and takes `0:a:u:?`. Plain `0:a:u` parses on both but stops a channel with no audio.
_AUDIO_MAP_SPELLINGS = ("0:a:u?", "0:a:u:?")
_AUDIO_MAP_UNSET = object()
_usable_audio_map_cache = _AUDIO_MAP_UNSET


def _audio_map_maps_audio(ffmpeg_output: str) -> bool:
    """Whether an `ffmpeg -loglevel info` run over a two-audio-stream input mapped both: its "Stream mapping" section
    lists `Stream #0:0 -> #0:0` and `Stream #0:1 -> #0:1`. A positive check of both, because ffmpeg 6.1 skips a
    spelling it does not understand, exits 0, and with no other -map left falls back to its default pick of one."""
    _, _, mapping = ffmpeg_output.partition("Stream mapping:")
    return "Stream #0:0 -> #0:0" in mapping and "Stream #0:1 -> #0:1" in mapping


def _select_audio_map(maps_audio):
    """The first of _AUDIO_MAP_SPELLINGS for which `maps_audio(spelling)` is True; None when every one answered False;
    _AUDIO_MAP_UNSET when none worked and at least one could not be tried (`maps_audio` returned None)."""
    inconclusive = False
    for spelling in _AUDIO_MAP_SPELLINGS:
        result = maps_audio(spelling)
        if result:
            return spelling
        inconclusive = inconclusive or result is None
    return _AUDIO_MAP_UNSET if inconclusive else None


def _ffmpeg_maps_audio_with(spelling: str) -> bool | None:
    """True or False once ffmpeg has run to the end; None when it could not be run or timed out (a fork failure, or a
    worker busy long enough for the timeout to fire first under gevent), which says nothing about this ffmpeg."""
    try:
        run = subprocess.run(  # noqa: S603 -- fixed argv, no shell
            [
                "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "info",
                "-f", "lavfi", "-i", "anullsrc[out0];anullsrc[out1]",
                "-t", "0.1", "-map", spelling, "-c", "copy", "-f", "null", "-",
            ],
            capture_output=True,
            stdin=subprocess.DEVNULL,
            timeout=5,
        )  # fmt: skip
    except FileNotFoundError:
        return False  # no ffmpeg on PATH: no buffer can start anyway, so nothing to retry
    except (OSError, subprocess.SubprocessError):
        return None
    return run.returncode == 0 and _audio_map_maps_audio(run.stderr.decode(errors="replace"))


def _usable_audio_map(logger) -> str | None:
    """The -map spelling for every usable audio stream that this host's ffmpeg understands, found once per process by
    running it (see _AUDIO_MAP_SPELLINGS). None when neither works (no lavfi, an ffmpeg that reads both differently):
    the buffer then runs 0.8.17's argv (plus -sn) and keeps one audio track, rather than risk failing or silencing every
    start. A probe that could not run is not kept: that start gets the fallback and the next one probes again."""
    global _usable_audio_map_cache
    if _usable_audio_map_cache is _AUDIO_MAP_UNSET:
        result = _select_audio_map(_ffmpeg_maps_audio_with)
        if result is _AUDIO_MAP_UNSET:
            logger.warning(
                "timeshift_buffer: could not run ffmpeg to check its -map syntax; this start buffers only ffmpeg's "
                "default audio track, the next one checks again"
            )
            return None
        _usable_audio_map_cache = result
        if result is None:
            logger.warning(
                "timeshift_buffer: this ffmpeg accepts none of %s; buffering only ffmpeg's default audio track",
                ", ".join(_AUDIO_MAP_SPELLINGS),
            )
    return _usable_audio_map_cache


# Names the ffmpeg this plugin started for a channel, inside that channel's own directory, so an
# ffmpeg whose Redis state has been lost can still be found and stopped -- see
# _reap_untracked_ffmpeg(). Found by the 2026-10-04 third hardening sweep: a Redis restart or flush
# while Dispatcharr (and so its ffmpeg children) kept running removed every buffer's state, the
# reaper and the orphan scrub only ever look at Redis-tracked buffers or at directories idle for
# 300 s, and a running muxer rewrites its directory every few seconds, so the ffmpeg held its
# provider slot and proxy connection indefinitely -- and the next start_buffer for that channel
# cleared the directory and spawned a second ffmpeg writing into the same one.
_OWNER_FILE_NAME = "ffmpeg.owner.json"


def _write_owner_file(channel_dir: Path, pid, start_ticks, started_at: float, logger, replaces=None):
    try:
        tmp = channel_dir / (_OWNER_FILE_NAME + ".tmp")
        tmp.write_text(json.dumps({"pid": pid, "pid_start_ticks": start_ticks, "started_at": started_at}))
        # Never over another live ffmpeg's: under gevent Popen itself can park this greenlet between the spawn and
        # this write, long enough for a later start to clear the directory and spawn its own; that start's file is
        # what lets its ffmpeg be found should its state be lost, and this one stops its ffmpeg at the next lock check.
        # `replaces` is the (pid, start ticks) of the ffmpeg a restart after a stream switch is taking over from: it is
        # still alive, frozen, until the new one is up (_restart_ffmpeg_locked()).
        other = _live_owner(channel_dir)
        if other is not None and (other["pid"], other["pid_start_ticks"]) not in ((pid, start_ticks), replaces):
            tmp.unlink(missing_ok=True)
            logger.warning(
                "timeshift_buffer: %s already names another running ffmpeg (pid %s) -- not replacing it with pid %s",
                channel_dir / _OWNER_FILE_NAME,
                other["pid"],
                pid,
            )
            return
        os.replace(tmp, channel_dir / _OWNER_FILE_NAME)
    except OSError:
        # Best effort: without it this buffer is only as recoverable as before.
        logger.exception("timeshift_buffer: couldn't record the ffmpeg owner file in %s", channel_dir)


def _read_owner_file(channel_dir) -> dict | None:
    """The owner file's contents, or None when it is absent or unusable (never raises)."""
    try:
        data = json.loads((Path(channel_dir) / _OWNER_FILE_NAME).read_text())
    except (OSError, ValueError, RecursionError):
        return None
    if not isinstance(data, dict) or not isinstance(data.get("pid"), int) or isinstance(data.get("pid"), bool):
        return None
    if data["pid"] <= 1:
        return None
    ticks = data.get("pid_start_ticks")
    started_at = None
    if isinstance(data.get("started_at"), (int, float)):
        try:
            started_at = float(data["started_at"])
        except OverflowError:
            # An integer too large for a float (found by the fuzz sweep, FUZ-5): unknown, like any other bad value.
            started_at = None
    return {
        "pid": data["pid"],
        "pid_start_ticks": ticks if isinstance(ticks, int) and not isinstance(ticks, bool) else None,
        "started_at": started_at,
    }


def _live_owner(channel_dir) -> dict | None:
    """The owner file's contents when it names an ffmpeg that is still running."""
    owner = _read_owner_file(channel_dir)
    # Without a recorded start time (/proc was unreadable when it started) a recycled pid cannot be
    # told from the ffmpeg, so such a file is never acted on.
    if owner is None or owner["pid_start_ticks"] is None:
        return None
    if not _is_process_alive(owner["pid"], owner["pid_start_ticks"]):
        return None
    return owner


def _reap_untracked_ffmpeg(channel_dir: Path, logger) -> bool:
    """Stops the ffmpeg an owner file in `channel_dir` names, if it is still running. Only called
    where the caller has established no Redis-tracked buffer exists for this channel -- on a fresh
    start (holding the channel's start lock) and for a scrubbed orphan -- so a live ffmpeg named
    here is one nothing is tracking. _stop_ffmpeg() refuses a pid whose start time changed, so a
    recycled pid is never signalled."""
    owner = _live_owner(channel_dir)
    if owner is None:
        return False
    logger.warning(
        "timeshift_buffer: found an ffmpeg (pid %s) with no tracked buffer in %s -- stopping it",
        owner["pid"],
        channel_dir,
    )
    _stop_ffmpeg({"pid": owner["pid"], "pid_start_ticks": owner["pid_start_ticks"]}, logger)
    return True


def _clear_channel_dir(channel_dir: Path, logger):
    """Removes whatever a previous buffer instance left in this channel's
    directory before a fresh one starts writing into it.

    Only ever called on a fresh-start path, where the caller holds this
    channel's start lock and has already established there is no tracked
    buffer to reattach to -- so anything in here is a leftover, never a live
    buffer's files. It can exist with no Redis state behind it after a
    container restart (Redis doesn't persist across one, the storage volume
    does), after _BUFFER_STATE_TTL expired, or after a teardown's rmtree
    only half-finished before its state delete still ran.

    Left in place it did real damage (docs/OPEN_ITEMS.md): until the new
    ffmpeg closed its first segment and rewrote live.m3u8,
    _get_live_manifest() served the stale playlist, with sequence numbers far
    above the new instance's; the addon trimmed to its last few segments, and
    once the new playlist restarted at sequence 0 every entry of it was
    filtered out as "not new" -- a viewer stalled at the tail until the new
    numbers caught up with the old ones. It also kept an old directory mtime,
    so a reaper tick could rmtree it as a 300s-old orphan out from under a
    buffer that was just starting, and the missing cwd then surfaced from
    Popen as a misleading "ffmpeg not found". Recreating the directory gives
    it a fresh mtime too.

    Moved aside rather than removed in place, so the removal itself can wait
    until the start lock is released (_deferred_removals()). A failed removal
    is logged there and is best effort: ffmpeg still starts."""
    if _move_aside_and_remove(channel_dir, logger):
        logger.info("timeshift_buffer: cleared leftover files from %s before starting a new buffer", channel_dir)


class _StartLocksLost(Exception):
    """Raised by _start_ffmpeg() when its caller's `still_held` check says the start locks are gone."""


def _start_ffmpeg(
    channel_uuid: str,
    params: dict,
    settings_dict: dict,
    logger,
    still_held=None,
    use_audio_map: bool = True,
    continue_playlist: bool = False,
    replaces=None,
) -> dict:
    """Clears the channel's directory and spawns its ffmpeg; returns the new buffer's state. `use_audio_map=False` is
    the restart of a buffer stuck on a video stream that is declared and never sent (_restart_without_audio_map()).
    `continue_playlist=True` keeps the directory and carries its playlist on (_carry_playlist_over()): the restart after
    the channel switched upstream streams (_restart_after_stream_switch()), whose predecessor, `replaces` ((pid, start
    ticks)), is tracked and still alive, frozen, so it is neither reaped here nor kept from handing over the owner
    file."""
    storage_path = _setting(settings_dict, "storage_path")
    segment_seconds = _setting(settings_dict, "segment_seconds")
    buffer_minutes = _setting(settings_dict, "buffer_minutes")
    base_url = _internal_base_url(settings_dict, os.environ, _loopback_answers)
    if base_url.rstrip("/") != _setting(settings_dict, "internal_base_url").rstrip("/"):
        logger.info(
            "timeshift_buffer: Internal base URL is left at its default; reading the stream from %s, where "
            "Dispatcharr answers on this install",
            base_url,
        )
    http_port = _setting(settings_dict, "http_port")

    visible_segments, wrap_segments = _compute_segment_counts(buffer_minutes, segment_seconds)
    if visible_segments == _MAX_VISIBLE_SEGMENTS and visible_segments * segment_seconds < buffer_minutes * 60:
        logger.warning(
            "timeshift_buffer: a %d-minute buffer of %ds segments is more than %d segments; buffering %d minutes "
            "(a longer segment length allows more)",
            buffer_minutes,
            segment_seconds,
            _MAX_VISIBLE_SEGMENTS,
            visible_segments * segment_seconds // 60,
        )

    channel_dir = _channel_dir(storage_path, channel_uuid)
    # Once per process, before the clear for the reason below: it runs ffmpeg, a yield under gevent, for up to a few
    # seconds, so the locks are checked (and renewed) after a run as after a reap. Before the headers, whose token is
    # short-lived.
    first_audio_map_probe = use_audio_map and _usable_audio_map_cache is _AUDIO_MAP_UNSET
    audio_map = _usable_audio_map(logger) if use_audio_map else None
    if first_audio_map_probe and still_held is not None and not still_held():
        raise _StartLocksLost()
    # Before the reap and the clear: it can query Dispatcharr's database, which may yield to another greenlet, and
    # from the clear to the spawn nothing should (_renew_start_buffer_lock()).
    attribution_headers = _ffmpeg_input_headers(channel_uuid, params, logger)
    # Before the directory is cleared (which would remove the owner file): an ffmpeg a lost Redis
    # state left running here would otherwise keep writing beside the new one.
    # Stopping one waits on it (_stop_ffmpeg()'s sleep, a yield under gevent), so the locks are checked again after
    # that, before this directory -- by then possibly a later start's -- is cleared.
    if (
        not continue_playlist
        and _reap_untracked_ffmpeg(channel_dir, logger)
        and still_held is not None
        and not still_held()
    ):
        raise _StartLocksLost()
    if not continue_playlist:
        _clear_channel_dir(channel_dir, logger)
    channel_dir.mkdir(parents=True, exist_ok=True)
    playlist_path = channel_dir / "live.m3u8"
    # Deliberately a bare relative filename, not channel_dir / "...": ffmpeg
    # writes whatever this template evaluates to verbatim into the segment
    # list. An absolute path here would put absolute filesystem paths in
    # the .m3u8, which an HTTP client can't resolve as a URI against the
    # playlist's own URL. Run with cwd=channel_dir below so the actual
    # files still land in the right place on disk.
    segment_pattern = "seg_%05d.ts"
    start_number = _carry_playlist_over(channel_dir, visible_segments) if continue_playlist else 0

    # The actual argv assembly lives in _build_ffmpeg_command() above so
    # it's unit-testable standalone -- see that function's own docstring
    # for why -reset_timestamps 1 is deliberately not included.
    cmd = _build_ffmpeg_command(
        _proxy_url(channel_uuid, base_url),
        attribution_headers,
        segment_seconds,
        playlist_path,
        visible_segments,
        segment_pattern,
        audio_map,
        start_number,
    )

    log_path = channel_dir / "ffmpeg.log"
    log_file = open(log_path, "ab")  # noqa: SIM115 -- lifetime tied to the subprocess, closed on stop
    proc = subprocess.Popen(  # noqa: S603 -- fixed argv, no shell, no user-controlled binary
        cmd,
        cwd=str(channel_dir),
        stdout=log_file,
        stderr=subprocess.STDOUT,
        stdin=subprocess.DEVNULL,
        start_new_session=True,  # own process group, so SIGTERM below doesn't touch the plugin's own process
    )

    pid_start_ticks = _proc_start_ticks(proc.pid)
    # The local clock, not the shared one: the owner file's age is compared with time.time() by the orphan scrub
    # (_is_untracked_orphan()), and with Redis on another host the two clocks differ by that host's skew. Written
    # before the first Redis call after the spawn, which can park this greenlet (_renew_start_buffer_lock()): a later
    # start that clears this directory meanwhile then finds this ffmpeg named here. A park inside Popen itself comes
    # before this write; _write_owner_file() then leaves the later start's file alone.
    _write_owner_file(channel_dir, proc.pid, pid_start_ticks, time.time(), logger, replaces=replaces)
    started_at = _shared_now()

    logger.info(
        "timeshift_buffer: started ffmpeg pid=%s for channel %s (buffer=%dmin, segment=%ds, visible=%d, wrap=%d)",
        proc.pid,
        channel_uuid,
        min(buffer_minutes, visible_segments * segment_seconds // 60),
        segment_seconds,
        visible_segments,
        wrap_segments,
    )

    state = {
        "channel_uuid": str(channel_uuid),
        "pid": proc.pid,
        # The process's own start time (/proc/<pid>/stat field 22, in clock ticks since boot),
        # so a later signal or liveness check can tell this ffmpeg from an unrelated process
        # that has since been handed the same pid -- see _proc_start_ticks(). None when /proc
        # can't be read, in which case checks fall back to trusting the pid as before.
        "pid_start_ticks": pid_start_ticks,
        "started_at": started_at,
        "last_heartbeat": _shared_now(),
        "storage_path": storage_path,
        "playlist_path": str(playlist_path),  # on-disk path, for local debugging (ffmpeg.log lives next to it)
        "http_port": http_port,
        # Path component only -- the plugin can't know its own externally-
        # reachable hostname from inside the container. The caller builds
        # the full URL as http://<whatever host it already uses>:<http_port><playlist_route>.
        "playlist_route": f"/{channel_uuid}/live.m3u8",
        "log_path": str(log_path),
        "audio_map": audio_map,
        # Segment files kept past the listed ones, so a client still reading one that has just left the list has
        # headroom before it is deleted (the reaper's sweep, _stray_segment_names()): with the listed ones, the same 2x
        # window the old -segment_wrap and then -hls_delete_threshold gave.
        "segment_keep_extra": max(1, wrap_segments - visible_segments),
        # How many segments the playlist lists, the ones carried over from before a stream switch included
        # (_listed_segments()).
        "visible_segments": visible_segments,
    }
    # What a restart needs to connect the same way (_restart_ffmpeg_locked()): get_live_manifest, which triggers both
    # kinds, carries neither. Never the -headers string itself, which holds a bearer token.
    state["input_params"] = {key: params.get(key) for key in ("username", "client_ip") if params.get(key)}
    return state


# ffmpeg's warning for a stream it found no picture size for. A video stream the programme map declares and never sends
# (a radio service that lists a video PID, a dead first video PID) prints it, and so does a harmless start between two
# keyframes (docs/TIMESHIFT.md, "A video stream that is declared and never sent"), so it counts only together with a
# playlist that is overdue.
_UNSENT_VIDEO_WARNING = re.compile(r"Could not find codec parameters for stream \d+ \(Video:")
# What the segment muxer (0.8.19) says when it refuses such a stream, before ffmpeg exits: a mapped start no longer
# waits on the stream that sends nothing, it fails at once (_build_ffmpeg_command()).
_NO_PICTURE_SIZE_EXIT = re.compile(r"dimensions not set")
# When a start that has written no playlist is due for the restart. A healthy start writes its first playlist once
# its first segment closes: the proxy's connect time plus a segment length or so (measured within 9 s at the default
# 2 s segments), so at least _UNSENT_VIDEO_GRACE_SECONDS past one segment length. But the restarted ffmpeg must still
# write its own first playlist inside the addon's wait for one (kColdStartExtendedAttempts in DispatcharrClient.cpp,
# 30 s while the plugin answers "not ready"), which costs it the stop, a reconnect and a segment (7.5 s from restart to
# playlist at 2 s segments, measured): with longer segments the restart comes earlier rather than too late, down to
# the probe's own few seconds, by which the warning has been printed.
_UNSENT_VIDEO_GRACE_SECONDS = 10
_ADDON_FIRST_PLAYLIST_WAIT_SECONDS = 30
_RESTART_TO_PLAYLIST_OVERHEAD_SECONDS = 6
_UNSENT_VIDEO_EARLIEST_SECONDS = 6
# How long a restart's marker (`restarting_since`) holds off a teardown of the instance it is replacing: its old ffmpeg
# is dead on purpose until the new one is adopted, a few seconds later.
_RESTART_MARKER_SECONDS = 30
# get_live_manifest's "not ready" answer to the poll that restarted the buffer without the audio map.
_RESTARTED_WITHOUT_AUDIO_MAP_MESSAGE = (
    "restarted the buffer without the audio map (no picture size for its video stream) -- the playlist follows shortly"
)
# The warning is printed while ffmpeg probes its input, before anything else is logged.
_UNSENT_VIDEO_LOG_READ_BYTES = 65536


def _should_restart_without_audio_map(
    state: dict, now: float, segment_seconds: int, log_text: str, alive: bool = True
) -> bool:
    """Whether a buffer that has written no playlist yet is stuck on a video stream it found no picture size for:
    started with the audio map, not restarted for this already, and its ffmpeg.log carries the warning. With ffmpeg
    `alive` (the hls muxer of 0.8.18, which waited on such a stream) also overdue; with ffmpeg gone, its log ends with
    the segment muxer's refusal of that stream, which leaves nothing to wait for. The caller has already established
    that there is no live.m3u8, and reads the head of the log for a live ffmpeg, the tail for one that exited (the
    warning and the refusal come last, after a probe's worth of decoder errors)."""
    if not state.get("audio_map") or state.get("restarted_without_audio_map"):
        return False
    if not _UNSENT_VIDEO_WARNING.search(log_text):
        return False
    if not alive:
        return bool(_NO_PICTURE_SIZE_EXIT.search(log_text))
    started_at = state.get("started_at")
    if not isinstance(started_at, (int, float)) or isinstance(started_at, bool):
        return False
    return now - started_at >= _unsent_video_restart_due_seconds(segment_seconds)


def _unsent_video_restart_due_seconds(segment_seconds: int) -> int:
    """Seconds after its start at which a start with no playlist and the warning is restarted: 12 at the default 2 s
    segments, 16 at 6 s, 14 at 10 s, 6 from 18 s (see the constants above)."""
    overdue = segment_seconds + _UNSENT_VIDEO_GRACE_SECONDS
    latest_that_fits = _ADDON_FIRST_PLAYLIST_WAIT_SECONDS - _RESTART_TO_PLAYLIST_OVERHEAD_SECONDS - segment_seconds
    return max(_UNSENT_VIDEO_EARLIEST_SECONDS, min(overdue, latest_that_fits))


def _restart_in_progress(state: dict, now: float) -> bool:
    """Whether a restart (without the audio map, or after a stream switch) has stopped this instance's ffmpeg on purpose
    and not yet adopted the new one: a poll that finds that ffmpeg dead meanwhile must not tear the buffer down."""
    since = state.get("restarting_since")
    return (
        isinstance(since, (int, float)) and not isinstance(since, bool) and 0 <= now - since < _RESTART_MARKER_SECONDS
    )


def _dead_only_for_a_restart(state: dict, fresh: dict, now: float) -> bool:
    """Whether a buffer `state` whose ffmpeg was found dead is only between a restart's kill and its adoption, as
    `fresh` (re-read after) shows: still marked, or already adopted from that very instance. Its manifest is then not
    "ended": the restart after a stream switch keeps the playlist, and a client told "ended" stops waiting at the
    tail."""
    if _restart_in_progress(fresh, now) and _same_buffer_instance(fresh, state):
        return True
    return fresh.get("restarted_from") == {"pid": state.get("pid"), "started_at": state.get("started_at")}


def _read_log_head(channel_dir: Path) -> str:
    try:
        with open(channel_dir / "ffmpeg.log", "rb") as f:
            return f.read(_UNSENT_VIDEO_LOG_READ_BYTES).decode("utf-8", errors="replace")
    except OSError:
        return ""


def _read_log_tail(channel_dir: Path) -> str:
    try:
        with open(channel_dir / "ffmpeg.log", "rb") as f:
            f.seek(max(0, os.fstat(f.fileno()).st_size - _UNSENT_VIDEO_LOG_READ_BYTES))
            return f.read(_UNSENT_VIDEO_LOG_READ_BYTES).decode("utf-8", errors="replace")
    except OSError:
        return ""


def _restart_without_audio_map(
    channel_uuid: str, state: dict, settings_dict: dict, logger, continue_playlist: bool = False
) -> bool:
    """Restarts a buffer stuck on a video stream that is declared and never sent, once, on the command line without
    the audio map, keeping its viewers and access token so a client waiting for the first playlist simply gets one.
    With `-map 0:v:0?` ffmpeg waits on a stream that sends nothing, and the start writes no playlist while ffmpeg runs
    on; ffmpeg's own pick of streams leaves such a stream out
    (docs/TIMESHIFT.md, "A video stream that is declared and never sent"). The price is one audio track on that channel.

    `continue_playlist=True` is the same restart for a buffer that already has a playlist: a stream-switch restart's
    new ffmpeg that the segment muxer refused after its adoption (its probe outlasts the restart's overlap), which
    carries the playlist on as the switch's restart does (Plugin._restart_if_switch_was_refused()).

    Under the channel's start lock, so no start_buffer runs meanwhile, and only for the instance `state` describes.
    True when the restart happened."""
    with _deferred_removals(logger), _start_lock(channel_uuid) as lock_token:
        if lock_token is None:
            return False  # a start, or this same restart from another request, is under way
        return _restart_without_audio_map_locked(
            channel_uuid, lock_token, state, settings_dict, logger, continue_playlist
        )


def _restart_without_audio_map_locked(
    channel_uuid, lock_token, state, settings_dict, logger, continue_playlist=False
) -> bool:
    current = _get_buffer_state(channel_uuid)
    if not current or not _still_running_instance(current, state):
        return False
    if current.get("restarted_without_audio_map") or not current.get("audio_map"):
        return False
    # The settings the new ffmpeg would start with must be the ones this buffer runs on: a changed storage path would
    # put it in another directory, and a changed port is start_buffer's to handle (_classify_existing_buffer()).
    storage_path = _setting(settings_dict, "storage_path")
    http_port = _setting(settings_dict, "http_port")
    if current.get("storage_path") != storage_path or current.get("http_port") != http_port:
        return False
    channel_dir = _channel_dir(storage_path, channel_uuid)
    # Checked again under the lock: a slow start can still have written its playlist since the caller looked. A dead
    # ffmpeg qualifies (the segment muxer exits on such a stream); the caller checked its log for that. The restart of
    # a refused switch needs the playlist it carries on, and its ffmpeg dead.
    if continue_playlist:
        if not (channel_dir / "live.m3u8").exists() or _is_process_alive(
            current.get("pid"), current.get("pid_start_ticks")
        ):
            return False
    elif (channel_dir / "live.m3u8").exists():
        return False

    def announce():
        if continue_playlist:
            logger.warning(
                "timeshift_buffer: the ffmpeg that followed channel %s's stream switch found no picture size for the "
                "new stream's video and exited -- most likely a join between two keyframes further apart than ffmpeg's "
                "probe; restarting it once with ffmpeg's own choice of streams (one audio track, no subtitles)",
                channel_uuid,
            )
            return
        logger.warning(
            "timeshift_buffer: channel %s has written no playlist %ds after its start and its ffmpeg found no picture "
            "size for a video stream -- one the programme lists and never sends, or a join between two keyframes "
            "further apart than ffmpeg's probe; restarting it once with ffmpeg's own choice of streams (one audio "
            "track, no subtitles)",
            channel_uuid,
            int(_shared_now() - current["started_at"]),
        )

    def adopted(fresh):
        fresh["restarted_without_audio_map"] = True

    return _restart_ffmpeg_locked(
        channel_uuid,
        lock_token,
        current,
        settings_dict,
        logger,
        use_audio_map=False,
        continue_playlist=continue_playlist,
        on_adopt=adopted,
        what="without the audio map",
        announce=announce,
    )


# How long a restart after a stream switch runs its new ffmpeg beside the frozen old one before killing the old one: the
# new connection is in the proxy's client list well inside it (it is one local HTTP request), and a refused one (a
# stream limit counting the old connection) has exited by then.
_OVERLAP_SECONDS = 1.5


def _is_stopped(pid) -> bool:
    """Whether the process is stopped by a signal (state T in /proc/<pid>/stat); False when that cannot be read."""
    stat_text = _read_proc_pid_stat(pid)
    return stat_text is not None and _parse_proc_pid_stat(stat_text)[0] == "T"


def _signal_tracked_ffmpeg(state: dict, sig) -> bool:
    """Sends `sig` to the buffer's ffmpeg process group, unless its pid now belongs to another process (the start time
    changed, as _stop_ffmpeg() checks). True when it was sent."""
    pid = state.get("pid")
    if not pid:
        return False
    if _pid_taken_by_another_process(pid, state.get("pid_start_ticks")):
        return False
    try:
        os.killpg(pid, sig)
    except OSError:
        return False
    return True


def _restart_ffmpeg_locked(
    channel_uuid,
    lock_token,
    current,
    settings_dict,
    logger,
    *,
    use_audio_map,
    continue_playlist,
    on_adopt,
    what,
    announce,
    on_kept=None,
) -> bool:
    """The part both restarts share, under the channel's start lock and after each has checked its own conditions on
    `current`: mark the state, replace the instance's ffmpeg with a new one spawned with the stored connection params,
    and adopt it into the same state (viewers, heartbeats and access token kept). `announce()` logs what is about to
    happen once the mark is in; `on_adopt(fresh)` adds what the kind of restart records. True when the new ffmpeg was
    adopted; on a failure the marker is cleared and the old ffmpeg is either still running (resumed) or dead, and then
    the buffer fails as a dead one.

    Without the audio map (no playlist yet, `continue_playlist` False) the old ffmpeg is killed first. After a stream
    switch the new one starts while the old one is only frozen (SIGSTOP), and the old one is killed once the new one has
    run for _OVERLAP_SECONDS: the frozen one writes nothing more, but its connection keeps the proxy's channel from
    having no client, which with Dispatcharr's default channel shutdown delay of 0 stops the channel at once; a new
    connection then found it stopping, or started it again on its first stream (docs/TIMESHIFT.md, "A stream switch
    that changes the video format (0.8.18)"). A new ffmpeg that exits inside the overlap (a stream limit that still
    counts the old connection refuses it) is not tried again without the old one: killing the old one first empties
    the channel just the same, and checked live, the proxy then started it again on its first stream and the switch
    was lost. The old ffmpeg is resumed instead, `on_kept(fresh)` records what the caller needs to not try again, and
    the buffer goes on as before the switch."""

    # Marked first, atomically and only for this instance: from the kill below until the adoption, Redis names a dead
    # ffmpeg, and another viewer's poll in that window would otherwise tear the buffer down as failed
    # (_restart_in_progress()).
    def mark(fresh):
        if not _still_running_instance(fresh, current):
            return None
        fresh["restarting_since"] = _shared_now()
        return fresh

    outcome, marked = _update_buffer_state(channel_uuid, mark)
    if outcome != "written":
        return False
    current = marked
    announce()

    def clear_mark(fresh):
        if not _same_buffer_instance(fresh, current) or "restarting_since" not in fresh:
            return None
        fresh.pop("restarting_since")
        fresh.pop("switch_frozen", None)  # resumed (back_out()) or dead
        return fresh

    def give_up():
        # The old ffmpeg is gone and nothing replaced it: without the marker the next poll reports the buffer failed
        # at once, rather than "not ready" until the marker runs out.
        _update_buffer_state(channel_uuid, clear_mark)
        return False

    def still_held():
        return _renew_start_buffer_lock(channel_uuid, lock_token)

    def spawn(replaces=None):
        return _start_ffmpeg(
            channel_uuid,
            current.get("input_params") or {},
            settings_dict,
            logger,
            still_held,
            use_audio_map=use_audio_map,
            continue_playlist=continue_playlist,
            replaces=replaces,
        )

    def kill_old():
        # SIGKILL, not SIGTERM: on SIGTERM the muxer would flush what it holds into a segment and playlist of this
        # instance, which a poll could be served before the new ffmpeg's own replace them under the same access
        # token. The segment a SIGKILL cuts short was never listed, a continuing ffmpeg numbers past it
        # (_carry_playlist_over()) and the reaper's sweep removes it.
        _stop_ffmpeg(current, logger, first_signal=signal.SIGKILL)

    frozen = continue_playlist and _signal_tracked_ffmpeg(current, signal.SIGSTOP)
    if not frozen:
        kill_old()

    def back_out():
        # Nothing new runs: a frozen old ffmpeg is resumed and the buffer goes on as it was; a killed one leaves it
        # dead, to fail as such.
        if frozen:
            _signal_tracked_ffmpeg(current, signal.SIGCONT)
        return give_up()

    def keep_old():
        logger.warning(
            "timeshift_buffer: the new ffmpeg for %s exited within %.1fs of connecting beside the old one, most likely "
            "refused by the account's stream limit (Dispatcharr counts both connections unless its user limit setting "
            "ignores same-channel connections) -- keeping the old one; the buffer goes on in the stream's old format",
            channel_uuid,
            _OVERLAP_SECONDS,
        )
        _signal_tracked_ffmpeg(current, signal.SIGCONT)
        # The refused ffmpeg took the owner file over; it names the old one again (_reap_untracked_ffmpeg()).
        with contextlib.suppress(KeyError, ValueError):
            _write_owner_file(
                _channel_dir(current["storage_path"], channel_uuid),
                current.get("pid"),
                current.get("pid_start_ticks"),
                time.time(),
                logger,
            )

        def kept(fresh):
            if not _same_buffer_instance(fresh, current):
                return None
            fresh.pop("restarting_since", None)
            fresh.pop("switch_frozen", None)
            if on_kept is not None:
                on_kept(fresh)
            return fresh

        _update_buffer_state(channel_uuid, kept)
        return False

    try:
        if not still_held():
            # Another start may own the channel by now; it finds this instance as it is and acts on that.
            return back_out()
        new = spawn(replaces=(current.get("pid"), current.get("pid_start_ticks")) if frozen else None)
        if frozen:
            deadline = time.monotonic() + _OVERLAP_SECONDS
            while time.monotonic() < deadline and _is_process_alive(new["pid"], new["pid_start_ticks"]):
                time.sleep(0.1)
            if not _is_process_alive(new["pid"], new["pid_start_ticks"]):
                return keep_old()
            kill_old()
    except _StartLocksLost:
        return (
            back_out()
            if frozen and _is_process_alive(current.get("pid"), current.get("pid_start_ticks"))
            else give_up()
        )
    except Exception:
        logger.exception("timeshift_buffer: couldn't restart the buffer for %s %s", channel_uuid, what)
        return (
            back_out()
            if frozen and _is_process_alive(current.get("pid"), current.get("pid_start_ticks"))
            else give_up()
        )

    def adopt(fresh):
        if not _still_running_instance(fresh, current):
            return None
        # What a teardown decided on the old instance needs to follow it here (_teardown_following_a_restart()).
        fresh["restarted_from"] = {"pid": fresh.get("pid"), "started_at": fresh.get("started_at")}
        for key in (
            "pid",
            "pid_start_ticks",
            "started_at",
            "playlist_path",
            "log_path",
            "audio_map",
            "segment_keep_extra",
            "visible_segments",
        ):
            if key in new:
                fresh[key] = new[key]
        fresh.pop("restarting_since", None)
        fresh.pop("switch_frozen", None)
        on_adopt(fresh)
        return fresh

    def adoption_landed():
        # Redis can store the write and lose only its reply: the write then raises, or, sent again by the client, is
        # refused for no longer finding the state it expects. Either way the new ffmpeg is the buffer's, tracked and
        # serving its viewers, and must not be stopped. A read that fails too leaves it unknown, and an ffmpeg nothing
        # may be tracking is the worse of the two mistakes.
        try:
            fresh = _get_buffer_state(channel_uuid)
        except Exception:
            return False
        if not fresh or not _still_running_instance(fresh, new):
            return False
        logger.warning(
            "timeshift_buffer: the restarted buffer for %s was stored although Redis did not confirm it -- keeping it",
            channel_uuid,
        )
        _forget_cached_manifest(channel_uuid)
        return True

    try:
        outcome = _update_buffer_state(channel_uuid, adopt)[0] if still_held() else "lock lost"
    except Exception:
        if adoption_landed():
            return True
        _stop_ffmpeg(new, logger)
        if frozen:
            kill_old()
        give_up()
        raise
    if outcome != "written":
        if adoption_landed():
            return True
        # Stopped or replaced meanwhile: this ffmpeg belongs to nobody.
        logger.warning(
            "timeshift_buffer: the buffer for %s changed during its restart (%s) -- stopping the new ffmpeg",
            channel_uuid,
            outcome,
        )
        _stop_ffmpeg(new, logger)
        if frozen:
            kill_old()  # the instance it belonged to was stopped or replaced as well
        return give_up()
    _forget_cached_manifest(channel_uuid)
    return True


# The hash where Dispatcharr's live proxy keeps what a channel is playing; its `stream_id` and `stream_switch_time` are
# rewritten on every switch to another of the channel's streams, automatic (StreamManager._try_next_stream()) or
# manual (ChannelService.change_stream_url()), and not on a reconnect to the same stream. Read in apps/proxy/live_proxy
# at v0.30.0, v0.32.0 and v0.33.0 (redis_keys.py, constants.py).
_UPSTREAM_METADATA_KEY = "live:channel:{}:metadata"
# Dispatcharr starts a new client this far behind live (Stream Settings' new_client_behind_seconds: 6 by default from
# 0.35.0, 5 before; the value here stands in only when the setting can't be read), so a new ffmpeg reads the old
# stream's last seconds first, probes the old format again and is mislabelled as before, unless the switch is at least
# that old. The margin covers the new stream's connect and the proxy's own switch handling: a restart 1 to 2 s after a
# manual switch once raced it, and the channel stayed on its old stream.
_SWITCH_SETTLE_MARGIN_SECONDS = 3.0
_DEFAULT_NEW_CLIENT_BEHIND_SECONDS = 6.0
# The first Kodi whose player follows a change of video format in the programme map. Kodi 21's demuxer ignores one in
# every mode (checked live), so holding the picture for it gains nothing.
_FIRST_KODI_FOLLOWING_FORMAT_CHANGE = 22


def _resolve_kodi_version(params: dict):
    """start_buffer's `kodi_version` (the major version of the Kodi the addon runs in, sent since addon 0.14.4 and
    0.13.4) as an int, or None when it is missing or not a plausible one."""
    value = params.get("kodi_version")
    if isinstance(value, int) and not isinstance(value, bool) and 1 <= value <= 999:
        return value
    return None


def _record_viewer_kodi_version(state: dict, viewer_id, kodi_version) -> dict:
    """Records the Kodi version `viewer_id` started with (forgetting it when None). Returns `state`, mutated in place.

    Other viewers' entries are kept even when they are not listed: one the reaper pruned (its polls failed for longer
    than idle_timeout_seconds) is re-added by its next poll (_apply_heartbeat()), which carries no version, so dropping
    its entry here, as this did until 0.8.19, turned a Kodi 21 viewer into an unknown one and gave it the stream-switch
    hold (the 2026-11-14 sweep). An entry goes with its viewer's stop_buffer (_forget_viewer_kodi_version()) or with
    the buffer; what is left between is a viewer pruned that never came back."""
    versions = state.get("viewer_kodi_versions")
    kept = dict(versions) if isinstance(versions, dict) else {}
    viewers = state.get("viewers", [])
    if viewer_id:
        kept.pop(viewer_id, None)
        if kodi_version is not None and viewer_id in viewers:
            kept[viewer_id] = kodi_version
    if kept:
        state["viewer_kodi_versions"] = kept
    else:
        state.pop("viewer_kodi_versions", None)
    return state


def _forget_viewer_kodi_version(state: dict, viewer_id) -> dict:
    """Drops `viewer_id`'s entry from viewer_kodi_versions, for its stop_buffer. Returns `state`, mutated in place."""
    versions = state.get("viewer_kodi_versions")
    if isinstance(versions, dict):
        versions.pop(viewer_id, None)
        if not versions:
            state.pop("viewer_kodi_versions", None)
    return state


def _stream_switch_needs_hold(state: dict) -> bool:
    """Whether a switch on this buffer is worth holding its picture for (_freeze_for_stream_switch()): unless every
    viewer is known to be on a Kodi older than _FIRST_KODI_FOLLOWING_FORMAT_CHANGE. A viewer whose version is not
    known (an addon older than the one that sends it) counts as one that needs it, and so does a buffer with no listed
    viewers. A client reading without being listed (no viewer_id, or one the reaper pruned and its next poll has not
    re-added yet) is not seen at all: beside a listed Kodi 21 viewer, it goes without the hold."""
    viewers = state.get("viewers") or []
    versions = state.get("viewer_kodi_versions")
    if not viewers or not isinstance(versions, dict):
        return True
    return any(
        not isinstance(versions.get(v), int) or versions[v] >= _FIRST_KODI_FOLLOWING_FORMAT_CHANGE for v in viewers
    )


# What _upstream_stream() answers when Redis cannot say: unlike "no stream" (a proxy channel that went away), it must
# not resume a held buffer.
_UPSTREAM_UNKNOWN = object()


def _upstream_stream(channel_uuid: str):
    """(stream_id as a str, stream_switch_time as a float) of what Dispatcharr's proxy is playing for the channel;
    either is None when the proxy has none (no proxy channel, a channel that redirects to its provider, no switch
    yet). (_UPSTREAM_UNKNOWN, None) when Redis cannot say."""
    try:
        values = _redis().hmget(_UPSTREAM_METADATA_KEY.format(channel_uuid), "stream_id", "stream_switch_time")
    except Exception:
        return _UPSTREAM_UNKNOWN, None
    stream_id, switch_time = (v.decode("utf-8", errors="replace") if isinstance(v, bytes) else v for v in values)
    try:
        switch_time = float(switch_time) if switch_time else None
    except (TypeError, ValueError):
        switch_time = None
    return stream_id or None, switch_time


def _wall_clock() -> float:
    """This host's clock, the one Dispatcharr stamps `stream_switch_time` with (time.time() in the same container)."""
    return time.time()


def _switch_settle_seconds() -> float:
    """How old a switch must be before the buffer follows it: the proxy's new-client offset plus a margin."""
    try:
        from apps.proxy.live_proxy.config_helper import ConfigHelper

        behind = float(ConfigHelper.new_client_behind_seconds())
    except Exception:
        behind = _DEFAULT_NEW_CLIENT_BEHIND_SECONDS
    return max(0.0, behind) + _SWITCH_SETTLE_MARGIN_SECONDS


def _stream_switch_step(state: dict, upstream_stream_id, switch_time, now: float, settle: float) -> str | None:
    """What a poll that read the proxy's `upstream_stream_id` and `switch_time` should do about the buffer in `state`:
    "record" the stream the buffer is on, "restart" its ffmpeg because the channel switched streams since the buffer's
    ffmpeg started, "wait" for a switch to be `settle` seconds old first (its ffmpeg frozen meanwhile), "thaw" an ffmpeg
    frozen for a switch that went back before it settled, or nothing.

    The first sighting (the proxy writes the id once ffmpeg has connected, after start_buffer returned) is recorded,
    unless the proxy switched less than `settle` seconds before the buffer started, or after: ffmpeg, joining that far
    behind live, may then have probed the stream before the switch, and the switch is followed like a later one.
    `started_at` is Redis TIME and `switch_time` Dispatcharr's own clock: the same clock when Redis shares the host,
    the usual deployment; otherwise their skew moves that window by as much. A `restarting_since` mark counts only
    while it is fresh (_restart_in_progress()): one a failed restart left behind must not hold the buffer for good."""
    if state.get("stopping") or _restart_in_progress(state, now):
        return None
    recorded = state.get("upstream_stream_id")
    if not upstream_stream_id or recorded == upstream_stream_id:
        # frozen for a switch that went back (or a proxy channel that went away) before it settled
        return "thaw" if state.get("switch_frozen") else None
    if recorded is None:
        started_at = state.get("started_at")
        switched_since_start = (
            isinstance(switch_time, float)
            and isinstance(started_at, (int, float))
            and switch_time > started_at - settle
        )
        if not switched_since_start:
            return "record"
    if isinstance(switch_time, float) and now - switch_time < settle:
        return "wait"
    return "restart"


def _record_upstream_stream_id(channel_uuid: str, state: dict, upstream_stream_id: str) -> None:
    def record(fresh):
        if not _still_running_instance(fresh, state) or fresh.get("upstream_stream_id"):
            return None
        fresh["upstream_stream_id"] = upstream_stream_id
        return fresh

    _update_buffer_state(channel_uuid, record)


def _stream_limit_blocks_reconnect(stream_limit, limit_settings) -> bool:
    """Whether a second connection to the same channel by an account with `stream_limit` would end its first one. With
    a limit, Dispatcharr counts every connection unless its user limit settings ignore same-channel ones, and over the
    limit it ends the account's oldest connection by default (`terminate_on_limit_exceeded`, `terminate_oldest`; read in
    apps/proxy/utils.py at v0.33.0). Checked live with a limit of 1: the restart's new connection ended the old one,
    the channel was left with no client and stopped, and the buffer ended."""
    if not isinstance(stream_limit, int) or isinstance(stream_limit, bool) or stream_limit <= 0:
        return False
    settings = limit_settings if isinstance(limit_settings, dict) else {}
    return not settings.get("ignore_same_channel_connections", False)


def _account_stream_limit(username: str):
    """(stream_limit, user limit settings) for the Dispatcharr account the buffer connects as: (None, None) when the
    account cannot be read (outside Dispatcharr, an unknown account), the settings None when only they cannot."""
    try:
        from django.contrib.auth import get_user_model

        stream_limit = get_user_model().objects.filter(username=username).values_list("stream_limit", flat=True).first()
    except Exception:
        return None, None
    try:
        from core.models import CoreSettings

        limit_settings = CoreSettings.get_user_limits_settings()
    except Exception:
        # A limit with settings that cannot be read counts as one that ends the old connection (the safe side): the
        # buffer then goes on as before rather than possibly being ended.
        limit_settings = None
    return stream_limit, limit_settings


def _freeze_for_stream_switch(
    channel_uuid: str, state: dict, upstream_stream_id: str, settings_dict: dict, logger
) -> None:
    """Freezes (SIGSTOP) the buffer's ffmpeg while a switch settles, once. Left running, it went on writing the new
    stream's packets labelled as the old format for those seconds, and Kodi 22, fed them, showed a black picture after
    the restart's join even though it changed decoder (checked live on an abrupt failover). Frozen, it writes nothing:
    the client waits at the tail on the last good picture, as through the outage that caused the switch, and its
    connection keeps the proxy's channel from having no client. A buffer whose account's stream limit rules the restart
    out is not frozen: the switch is recorded as handled instead (_stream_limit_blocks_reconnect()). Nor is one whose
    viewers are all on Kodi 21, which cannot follow a format change anyway (_stream_switch_needs_hold()): it plays on
    until the restart."""
    if state.get("switch_frozen") == upstream_stream_id:
        return
    if not _stream_switch_needs_hold(state):
        # Every viewer is on Kodi 21: it plays on until the restart, which freezes the old ffmpeg itself and checks
        # _why_not_follow_stream_switch() under the lock (checked here, it would cost a database read on every poll).
        return
    why_not = _why_not_follow_stream_switch(state, settings_dict)
    if why_not:
        _record_stream_switch_handled(channel_uuid, state, upstream_stream_id, logger, why_not)
        return

    def freeze(fresh):
        if not _still_running_instance(fresh, state) or _restart_in_progress(fresh, _shared_now()):
            return None
        fresh["switch_frozen"] = upstream_stream_id
        return fresh

    if _update_buffer_state(channel_uuid, freeze)[0] == "written" and _signal_tracked_ffmpeg(state, signal.SIGSTOP):
        logger.info(
            "timeshift_buffer: channel %s switched to stream %s -- holding its buffer until the switch settles",
            channel_uuid,
            upstream_stream_id,
        )


def _thaw_after_stream_switch(channel_uuid: str, state: dict) -> None:
    """Resumes an ffmpeg frozen for a switch that will not be followed after all."""

    def thaw(fresh):
        # Not during a restart's overlap: the old ffmpeg resumed then would write into the playlist the new one writes.
        if (
            not _same_buffer_instance(fresh, state)
            or "switch_frozen" not in fresh
            or _restart_in_progress(fresh, _shared_now())
        ):
            return None
        fresh.pop("switch_frozen")
        return fresh

    if _update_buffer_state(channel_uuid, thaw)[0] == "written":
        _signal_tracked_ffmpeg(state, signal.SIGCONT)


_STREAM_LIMIT_REASON = (
    "its buffer's account has a stream limit and Dispatcharr counts a second connection to the same channel against "
    "it, which would end the buffer's own connection (Dispatcharr's user limit setting to ignore same-channel "
    "connections lets it follow the switch)"
)
_SETTINGS_CHANGED_REASON = "the plugin's storage path or port changed since the buffer started"


def _why_not_follow_stream_switch(state: dict, settings_dict: dict) -> str | None:
    """Why a switch on this buffer cannot be followed at all, or None. Checked before the hold, so a buffer that
    cannot be restarted is never frozen, and again under the lock."""
    storage_path = _setting(settings_dict, "storage_path")
    http_port = _setting(settings_dict, "http_port")
    if state.get("storage_path") != storage_path or state.get("http_port") != http_port:
        return _SETTINGS_CHANGED_REASON
    username = (state.get("input_params") or {}).get("username")
    if username and _stream_limit_blocks_reconnect(*_account_stream_limit(username)):
        return _STREAM_LIMIT_REASON
    return None


def _record_stream_switch_handled(channel_uuid: str, state: dict, upstream_stream_id: str, logger, why: str) -> None:
    """A switch that cannot be followed (`why`) is recorded as handled, so it is not tried again, and the buffer goes
    on as it was, resumed if it was held for the switch."""
    logger.info(
        "timeshift_buffer: channel %s switched streams, but %s -- not restarting; the buffer goes on in the stream's "
        "old format",
        channel_uuid,
        why,
    )

    def handled(fresh):
        if not _still_running_instance(fresh, state):
            return None
        fresh["upstream_stream_id"] = upstream_stream_id
        fresh.pop("switch_frozen", None)
        return fresh

    _update_buffer_state(channel_uuid, handled)
    # Resumed whether or not the write landed: nothing else would.
    if _is_stopped(state.get("pid")):
        _signal_tracked_ffmpeg(state, signal.SIGCONT)


# Channels with a restart thread running in this worker: a poll that lands while one runs does not start another.
_stream_switch_restarts = set()
_stream_switch_restarts_lock = threading.Lock()


def _start_stream_switch_restart(channel_uuid: str, state: dict, upstream_stream_id: str, settings_dict: dict, logger):
    """Runs _restart_after_stream_switch() beside the poll that found the switch settled, which answers at once. Run
    inside it, the restart (a lock, a database read and a token for the new connection, a first audio-map probe on a
    worker that has not run one, the 1.5 s overlap) could outlast the addon's 5 s limit on that poll, and a refresh
    the addon gives up on at the live tail ends playback (found by the branch's second review). The restart takes the
    channel's start lock and re-reads the state itself, so a thread in another worker is harmless."""
    with _stream_switch_restarts_lock:
        if channel_uuid in _stream_switch_restarts:
            return
        _stream_switch_restarts.add(channel_uuid)

    def run():
        try:
            _restart_after_stream_switch(channel_uuid, state, upstream_stream_id, settings_dict, logger)
        except Exception:
            logger.exception("timeshift_buffer: couldn't restart the buffer for %s after a stream switch", channel_uuid)
        finally:
            # The restart reads the database, and this thread is nobody's to clean up after: Celery closes only its
            # task's connection, and Django keeps one per thread.
            _close_thread_db_connections()
            with _stream_switch_restarts_lock:
                _stream_switch_restarts.discard(channel_uuid)

    try:
        threading.Thread(target=run, name="timeshift_buffer_switch_restart", daemon=True).start()
    except Exception:
        with _stream_switch_restarts_lock:
            _stream_switch_restarts.discard(channel_uuid)
        raise


def _restart_after_stream_switch(
    channel_uuid: str, state: dict, upstream_stream_id: str, settings_dict: dict, logger
) -> bool:
    """Restarts the buffer's ffmpeg after Dispatcharr switched the channel to another of its streams, carrying the
    playlist on (_carry_playlist_over()) under the same access token, so its client reads on across the join.

    `-c copy` keeps the codec ffmpeg probed at its start: its MPEG-TS demuxer sets a PID's stream type once, so a switch
    to a stream in another video format (H.264 to HEVC) on the same PID went on being written as the old one, and
    Kodi froze on the last good picture while the player time ran on and reset every few seconds (a switch onto other
    PIDs would leave the new video unmapped). A fresh ffmpeg probes the new stream. Every switch restarts, whether the
    format changed or not: the proxy's own codec fields are filled only for some stream profiles, and on a same-format
    switch the restart cost about 2 s of playback (docs/TIMESHIFT.md, "A stream switch that changes the video format
    (0.8.18)"). The caller waits until the switch has settled (_stream_switch_step()).

    Under the channel's start lock, only for the instance `state` describes and only while it is alive and has a
    playlist (a buffer still waiting for its first is left alone). True when the restart happened."""
    with _deferred_removals(logger), _start_lock(channel_uuid) as lock_token:
        if lock_token is None:
            return False  # a start, or this same restart from another viewer's poll, is under way
        return _restart_after_stream_switch_locked(
            channel_uuid, lock_token, state, upstream_stream_id, settings_dict, logger
        )


def _restart_after_stream_switch_locked(channel_uuid, lock_token, state, upstream_stream_id, settings_dict, logger):
    current = _get_buffer_state(channel_uuid)
    if not current or not _still_running_instance(current, state):
        return False
    previous = current.get("upstream_stream_id")
    if previous == upstream_stream_id:
        return False  # another poll's restart has already followed this switch
    why_not = _why_not_follow_stream_switch(current, settings_dict)
    if why_not:
        _record_stream_switch_handled(channel_uuid, current, upstream_stream_id, logger, why_not)
        return False
    channel_dir = _channel_dir(current["storage_path"], channel_uuid)
    if not (channel_dir / "live.m3u8").exists() or not _is_process_alive(
        current.get("pid"), current.get("pid_start_ticks")
    ):
        return False

    def announce():
        logger.info(
            "timeshift_buffer: channel %s switched from stream %s to %s -- restarting its ffmpeg so the buffer follows "
            "the new stream's format",
            channel_uuid,
            previous if previous is not None else "(the one it started on)",
            upstream_stream_id,
        )

    def adopted(fresh):
        fresh["upstream_stream_id"] = upstream_stream_id

    def kept(fresh):
        fresh["upstream_stream_id"] = upstream_stream_id  # handled, as far as it can be: not tried again

    return _restart_ffmpeg_locked(
        channel_uuid,
        lock_token,
        current,
        settings_dict,
        logger,
        # A buffer already restarted without the audio map keeps ffmpeg's own pick: its video stream is never sent.
        use_audio_map=bool(current.get("audio_map")) and not current.get("restarted_without_audio_map"),
        continue_playlist=True,
        on_adopt=adopted,
        what="after a stream switch",
        announce=announce,
        on_kept=kept,
    )


# ASCII digits, at most 18: int() of 4,300+ digits raises ValueError (Python's limit), and \d also matches non-ASCII
# digits; ffmpeg writes five (found by the fuzz sweep, FUZ-5). A longer name is not one of this plugin's.
_SEGMENT_NAME = re.compile(r"^seg_([0-9]{1,18})\.ts$")
# The part of a buffer's playlist from before its last stream-switch restart, which the new ffmpeg's live.m3u8 does not
# list (_carry_playlist_over()). JSON, not a playlist: its entries can skip a number, which one #EXT-X-MEDIA-SEQUENCE
# could not say.
_EARLIER_SEGMENTS_NAME = "earlier.json"


def _merge_listed_segments(earlier, live, limit):
    """The buffer's listed segments, (sequence, filename, duration_ms) in order: those carried over from before a stream
    switch that are older than live.m3u8's first, then live.m3u8's, the newest `limit` of them (None: all). Before the
    new ffmpeg has written its first playlist, live.m3u8 is still the old one's and `earlier` repeats it, which the
    sequence filter drops. Pure."""
    if live:
        earlier = [entry for entry in earlier if entry[0] < live[0][0]]
    merged = list(earlier) + list(live)
    if limit is not None and len(merged) > limit:
        merged = merged[-limit:]
    return merged


def _parse_earlier_segments(text: str) -> list:
    """earlier.json's entries as (sequence, filename, duration_ms), skipping anything malformed or out of order: the
    plugin writes the file itself, but a damaged one must cost only its own entries. Pure."""
    try:
        data = json.loads(text)
    except (ValueError, RecursionError):
        return []
    entries = []
    if not isinstance(data, list):
        return entries
    for item in data:
        if not (isinstance(item, list) and len(item) == 3):
            continue
        sequence, name, duration_ms = item
        if (
            _is_plain_int(sequence)
            and _is_plain_int(duration_ms)
            and isinstance(name, str)
            and _SEGMENT_NAME.match(name)
            and (not entries or sequence > entries[-1][0])
        ):
            entries.append((sequence, name, duration_ms))
    return entries


def _is_plain_int(value) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _listed_limit(state: dict):
    """How many segments the buffer lists (`visible_segments`); None for a state from before 0.8.19, whose playlist
    never had a carried-over part to trim."""
    value = state.get("visible_segments")
    return value if _is_plain_int(value) and value > 0 else None


def _numbered_by_filename(entries) -> list:
    """`entries` from _parse_live_playlist_lines() with each sequence taken from its file's number (seg_<n>.ts), which
    both muxers name by it. The segment muxer started at a -segment_start_number writes #EXT-X-MEDIA-SEQUENCE:0 until
    its first entry has left the list (measured with ffmpeg 6.1: seg_00003.ts listed under sequence 0), which after a
    stream-switch restart would number the new segments below the carried-over ones for a whole window. A list with
    any other name is left as listed (not one this plugin's ffmpeg wrote). Pure."""
    numbered = []
    for _sequence, name, duration_ms in entries:
        match = _SEGMENT_NAME.match(name)
        if not match:
            return entries
        numbered.append((int(match.group(1)), name, duration_ms))
    return numbered


def _listed_segments(channel_dir: Path, limit) -> tuple[int, list]:
    """The playlist's media sequence and its (sequence, filename, duration_ms) entries, carried-over ones first
    (_merge_listed_segments()), numbered by file name (_numbered_by_filename()). OSError when live.m3u8 cannot be
    read; a missing or unreadable earlier.json is none, and so is any with no `limit`."""
    lines = (channel_dir / "live.m3u8").read_text(encoding="utf-8", errors="replace").splitlines()
    media_sequence, live = _parse_live_playlist_lines(lines)
    live = _numbered_by_filename(live)
    # Only with a limit: a restart that writes earlier.json is adopted with `visible_segments`, and a state from before
    # 0.8.19 left with one (its restart refused, keep_old()) would otherwise list that snapshot for good, after its
    # hls muxer had deleted the files (found by the branch's review).
    earlier = []
    if limit is not None:
        try:
            earlier = _parse_earlier_segments((channel_dir / _EARLIER_SEGMENTS_NAME).read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError):
            earlier = []
    merged = _merge_listed_segments(earlier, live, limit)
    return (merged[0][0] if merged else media_sequence), merged


def _carry_playlist_over(channel_dir: Path, limit: int) -> int:
    """Before a stream-switch restart's new ffmpeg starts: writes what the playlist lists now to earlier.json, so a
    client keeps it, and returns the number the new ffmpeg's first segment takes. The segment muxer writes a playlist of
    its own segments only (it has no append_list, which the hls muxer used for this), so without the carry-over the
    playlist would start again at the switch and the addon would drop everything before it.

    The number is one past the highest on disk, not past the last listed: the old ffmpeg, frozen at this point
    (_restart_ffmpeg_locked()), holds its next segment open, and if the new one is refused and the old one resumed, a
    new ffmpeg that had reused that number would have truncated the file under it. The number skipped leaves a gap in
    the sequence, which the addon takes as it comes (it appends whatever is newer than what it has); earlier.json keeps
    each entry's own sequence for that reason. The skipped file is never listed and the reaper's sweep removes it.

    A live.m3u8 that cannot be read (the restart checked it exists) leaves earlier.json as it was rather than empty."""
    try:
        _, listed = _listed_segments(channel_dir, limit)
    except OSError:
        listed = None
    numbers = [int(m.group(1)) for m in map(_SEGMENT_NAME.match, os.listdir(channel_dir)) if m]
    next_number = max([*numbers, *(entry[0] for entry in (listed or [])[-1:]), -1]) + 1
    if listed is not None:
        temp = channel_dir / (_EARLIER_SEGMENTS_NAME + ".tmp")
        temp.write_text(json.dumps([list(entry) for entry in listed]), encoding="utf-8")
        os.replace(temp, channel_dir / _EARLIER_SEGMENTS_NAME)
    return next_number


def _stray_segment_names(names, media_sequence: int, keep_extra: int) -> list[str]:
    """The segment files among `names` numbered below the playlist's first listed segment by more than `keep_extra`
    (the state's `segment_keep_extra`), which a client reading behind the list has no more use for. The segment muxer
    deletes nothing itself; the hls muxer did, with -hls_delete_threshold, until 0.8.19. Since 0.8.18 this also caught
    what an append_list restart left behind (found by the stream-switch branch's review, reproduced with ffmpeg 6.1: a
    3-segment list with 3 kept past it left those 3 behind for good)."""
    stray = []
    for name in names:
        match = _SEGMENT_NAME.match(name)
        if match and int(match.group(1)) < media_sequence - keep_extra:
            stray.append(name)
    return stray


def _sweep_stray_segments(state: dict, logger) -> None:
    """Deletes the buffer's segment files that have left the playlist for good (_stray_segment_names()); a reaper tick's
    housekeeping, so a file goes up to one tick (15 s) after it is due. Every buffer since 0.8.19's segment muxer, which
    deletes none itself (_build_ffmpeg_command()); a buffer started by an older plugin's hls muxer is swept too, where
    it finds only what that muxer would delete anyway."""
    keep_extra = state.get("segment_keep_extra")
    if not _is_plain_int(keep_extra):
        return
    channel_dir = _channel_dir(state["storage_path"], state["channel_uuid"])
    try:
        first, listed = _listed_segments(channel_dir, _listed_limit(state))
        names = os.listdir(channel_dir)
    except OSError:
        return
    if not listed:
        return
    for name in _stray_segment_names(names, first, keep_extra):
        with contextlib.suppress(OSError):
            (channel_dir / name).unlink()


def _teardown_following_a_restart(state: dict, logger, abort_if=None) -> bool:
    """_teardown_buffer() for a stop that must end the channel's buffer whichever instance runs it (stop_all, a stop
    with no viewer_id, a last viewer's stop): one declined because a restart (without the audio map, or after a stream
    switch) adopted its new ffmpeg after `state` was read is repeated once on the instance that restart made, and only
    that one. `abort_if` is _teardown_buffer()'s, applied to both attempts."""
    if _teardown_buffer(state, logger, abort_if=abort_if) is not False:
        return True
    fresh = _get_buffer_state(state["channel_uuid"])
    if not fresh or fresh.get("restarted_from") != {"pid": state.get("pid"), "started_at": state.get("started_at")}:
        return False
    return _teardown_buffer(fresh, logger, abort_if=abort_if)


def _stop_ffmpeg(state: dict, logger, first_signal=signal.SIGTERM):
    pid = state.get("pid")
    if not pid:
        return
    start_ticks = state.get("pid_start_ticks")
    if _pid_taken_by_another_process(pid, start_ticks):
        # Ours is long gone (a restart reset the process table while Redis kept the state, or the pid wrapped).
        # Signalling it would SIGTERM, then SIGKILL, an unrelated process group.
        logger.warning(
            "timeshift_buffer: pid %s is no longer the ffmpeg this buffer started (its start time changed) "
            "-- not signalling it",
            pid,
        )
        return
    try:
        os.killpg(pid, first_signal)
        if first_signal != signal.SIGKILL and _is_stopped(pid):
            # One frozen for a stream switch (_freeze_for_stream_switch()) acts on SIGTERM only once resumed; this
            # would otherwise wait out its 2 s before the SIGKILL.
            os.killpg(pid, signal.SIGCONT)
    except ProcessLookupError:
        pass  # already gone
    except Exception:
        logger.exception("timeshift_buffer: failed to signal ffmpeg pid %s", pid)
        return

    # Give it a moment to exit cleanly (flush the segment list/moov, etc.)
    # before escalating -- mirrors this project's own Plugins.md-documented
    # stop() pattern (track a pid, SIGTERM it, log the outcome). 2s, not the
    # 5s this used to be: confirmed live (pvr.dispatcharr-unofficial's own
    # CloseLiveTimeshiftStream() now waits on this call synchronously, so
    # its own duration is directly what a user feels as "how long does
    # Stop take") that ffmpeg here can take close to the full deadline to
    # exit on SIGTERM alone -- no crash, no error, SIGKILL was never
    # needed, it just isn't prompt about it. Escalating to SIGKILL sooner
    # is safe for this specific pipeline regardless of why: a plain stream
    # copy (-c copy) writing segment files has nothing meaningful to lose
    # from an abrupt kill -- this plugin's own manifest only ever exposes
    # segments ffmpeg has already fully closed (see _get_live_manifest()),
    # so a segment truncated mid-write by SIGKILL was already invisible to
    # every client and gets cleaned up/overwritten normally either way.
    # monotonic, not time.time(): a wall-clock step backwards kept this poll (and the request thread
    # waiting on it) spinning until the clock caught up, and a step forwards SIGKILLed at once (found by
    # the 2026-10-04 eighth hardening sweep).
    start = time.monotonic()
    deadline = start + 2
    while time.monotonic() < deadline:
        # _is_process_alive(), not a bare os.killpg(pid, 0): a zombie
        # (already exited, not yet reaped -- this poll's own worker isn't
        # generally ffmpeg's real parent, see that function's own
        # docstring) still answers signal 0 successfully, so a plain
        # os.killpg() check here used to wait out the *entire* 2s
        # deadline and send a SIGKILL every single time regardless of how
        # quickly ffmpeg actually exited -- a real, confirmed-live-
        # symptom-matching bug (found via a project-wide review): this is
        # very likely the actual cause behind docs/TIMESHIFT.md's own "A
        # plain Stop took ~5s" investigation, which attributed the delay
        # to ffmpeg's own slow SIGTERM response rather than this poll's
        # inability to tell a zombie apart from a still-running process.
        if not _is_process_alive(pid, start_ticks):
            logger.debug(
                "timeshift_buffer: ffmpeg pid %s exited %.1fs after SIGTERM",
                pid,
                time.monotonic() - start,
            )
            return
        time.sleep(0.2)

    logger.warning("timeshift_buffer: ffmpeg pid %s didn't exit after SIGTERM, sending SIGKILL", pid)
    with contextlib.suppress(ProcessLookupError):
        os.killpg(pid, signal.SIGKILL)


def _parse_proc_pid_stat(stat_text: str):
    """(state, start ticks) from one /proc/<pid>/stat line ("pid (comm) state ppid ..."): the state field (3; "Z" a
    zombie, exited but not yet reaped by its real parent, "T" stopped by a signal) and the start time (22, clock ticks
    since boot), each None when it cannot be read. comm can itself contain spaces or parentheses, so the fields are
    counted from the LAST ')' rather than by splitting the whole line on whitespace: state is the first after it and
    starttime index 19."""
    close_paren = stat_text.rfind(")")
    if close_paren == -1:
        return None, None
    fields = stat_text[close_paren + 1 :].split()
    state = fields[0] if fields else None
    start_ticks = None
    if len(fields) > 19:
        with contextlib.suppress(ValueError):
            start_ticks = int(fields[19])
    return state, start_ticks


def _read_proc_pid_stat(pid) -> str | None:
    """Isolates the one filesystem read of /proc/<pid>/stat, so tests can monkeypatch this alone rather than needing
    a real /proc filesystem (this plugin always runs inside a real Linux container in production, but not necessarily
    under test)."""
    try:
        with open(f"/proc/{pid}/stat") as f:
            return f.read()
    except OSError:
        return None


def _proc_start_ticks(pid) -> int | None:
    """When this pid's process started, or None if it is gone or /proc is unreadable. A pid
    number can be handed to a different process once ours has exited (a restart resets the
    process table while Redis, in a multi-container deployment, keeps the buffer's state;
    plain pid wraparound under churn does it too -- docs/CLOSED_ITEMS.md, "timeshift_buffer
    trusts a Redis-stored pid"), but the pair (pid, start time) is never reused."""
    stat_text = _read_proc_pid_stat(pid)
    if stat_text is None:
        return None
    return _parse_proc_pid_stat(stat_text)[1]


def _start_ticks_differ(recorded, actual) -> bool:
    """Whether a pid's process is provably not the one started with `recorded` start ticks: both known, and
    different. Either one unknown (/proc unreadable now or when it started) counts as still ours: _is_process_alive()
    then errs towards "alive", and a signal goes out as it did before start times were recorded."""
    return recorded is not None and actual is not None and actual != recorded


def _pid_taken_by_another_process(pid, recorded_start_ticks) -> bool:
    """_start_ticks_differ() against what /proc says now, for a caller that has not read it yet; reads nothing when no
    start time was recorded."""
    if recorded_start_ticks is None:
        return False
    return _start_ticks_differ(recorded_start_ticks, _proc_start_ticks(pid))


def _is_process_alive(pid, start_ticks: int | None = None) -> bool:
    """Signal 0 checks a pid's existence without actually signaling it --
    works cross-worker-process (unlike Popen.poll()/os.waitpid(), which only
    work for the process's own parent), same reasoning as _stop_ffmpeg()'s
    own liveness poll above. Only tells you the process is gone, not its
    exit code -- getting that needs being the parent, which this plugin's
    Redis-tracked pid generally isn't (it's whichever WSGI worker process
    happened to handle the original start_buffer call, not necessarily this
    one).

    Signal 0 alone isn't enough, though: a zombie (already exited, but not
    yet reaped by its real parent) still answers signal 0 successfully --
    its process-table entry hasn't actually been freed yet -- so a plain
    kill(pid, 0) check reports it as "alive" indefinitely if nothing ever
    reaps it. That's a real risk here specifically because the Redis-
    tracked pid generally isn't this worker's own child (see above): if
    the worker that's the *actual* parent never calls wait()/waitpid() on
    it (its own Popen object went out of scope once _start_ffmpeg()
    returned, with nothing else ever calling .wait() on it), the zombie
    can persist until that worker process itself exits -- long enough to
    fool both start_buffer's dead-buffer cleanup and the idle-timeout
    reaper into treating an ffmpeg that already exited as still running.
    Reading /proc/<pid>/stat's own state field (rather than
    waitpid/Popen.poll()) works regardless of whether this call happens
    to be running in the real parent process, since any process in the
    same container can read it."""
    if not pid:
        return False
    try:
        os.killpg(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        # Some other user's process holds this pid, so it is not the ffmpeg this plugin started under its own user: the
        # start-time comparison below says so when one was recorded. This returned "alive" before reaching it, so a
        # buffer whose pid was recycled into another user's process was never seen to die (2026-10-18 audit).
        pass
    except Exception:
        # Anything else is unexplained -- assume alive rather than reap something still running.
        return True

    stat_text = _read_proc_pid_stat(pid)
    if stat_text is None:
        # Can't confirm zombie state either way (e.g. this isn't actually
        # Linux, or a permissions/timing gap) -- same conservative
        # "assume alive" default as the exception branch above.
        return True

    proc_state, actual_ticks = _parse_proc_pid_stat(stat_text)
    if _start_ticks_differ(start_ticks, actual_ticks):
        # The pid is alive, but it is somebody else's: the process this buffer started has
        # exited. Not a zombie check or a reap -- that process is not ours to touch.
        return False

    if proc_state == "Z":
        # Opportunistically reaps it if this call does happen to be
        # running in the real parent worker -- best-effort; a
        # ChildProcessError/OSError here just means it isn't (the common
        # case, see this function's own docstring above), not an error
        # worth surfacing.
        with contextlib.suppress(ChildProcessError, OSError):
            os.waitpid(pid, os.WNOHANG)
        return False

    return True


class BufferFailedError(RuntimeError):
    """Distinguishes "ffmpeg already exited, this buffer will never produce
    a segment" from a plain RuntimeError's "not ready yet, keep waiting" --
    see _get_live_manifest()'s own comment on why the distinction matters."""


# ffmpeg's HTTP input logs "HTTP error 403 Forbidden" and exits with "Server returned 403 Forbidden (access denied)".
_FFMPEG_HTTP_403_RE = re.compile(r"\b403 Forbidden\b")
# The same line for a 429 (seen on ffmpeg 6.1, whose exit line only says "Server returned 4XX Client Error").
_FFMPEG_HTTP_429_RE = re.compile(r"\b429 Too Many Requests\b")
# ffmpeg's TCP layer: "Connection to tcp://127.0.0.1:9191 failed: Connection refused" (seen live on a modular 0.34.1
# install, _internal_base_url()), and "Failed to resolve hostname web: ..." for a name that does not resolve.
_FFMPEG_CONNECT_FAILED_RE = re.compile(
    r"Connection to tcp://(?P<addr>\S+) failed: "
    r"(?:Connection refused|Connection timed out|Operation timed out|No route to host|Host is unreachable"
    r"|Network is unreachable)"
    r"|Failed to resolve hostname (?P<host>[^\s:]+)"
)


# A URL's scheme, its host as far as that is certain, and the rest of the line.
_URL_IN_LINE_RE = re.compile(r"(\b[a-z][a-z0-9+.-]*://)([^\s/?#@'\"]*)(.*)", re.IGNORECASE)


def _urls_cut_to_host(text: str) -> str:
    """`text` with every URL reduced to its scheme and host. For ffmpeg's lines (joined by " | ") on their way into
    Dispatcharr's log, which people paste into bug reports: on a Redirect-profile channel they can name the provider's
    own URL, account included. Accounts and passwords come unescaped in such URLs, so nothing is taken to end one but
    the end of its line, and what stands before the first '/' counts as the host only when no '@' follows."""

    def cut(match):
        scheme, host, rest = match.groups()
        if "@" in rest:
            return scheme + "..."
        if rest[:1] in ("/", "?", "#"):
            return f"{scheme}{host}/..."
        return scheme + host + _URL_IN_LINE_RE.sub(cut, rest)

    return " | ".join(_URL_IN_LINE_RE.sub(cut, line) for line in text.split(" | "))


def _buffer_failed_message(ffmpeg_log_lines) -> str:
    """The message for a buffer whose ffmpeg exited before its first segment, from the lines of its ffmpeg.log.

    A 403 is named apart from the usual provider-limit hint: a Kodi device (or loopback) outside a narrowed Streams
    network-access list looked like a provider-side stream limit (2026-10-24 bug sweep; the module docstring's
    STREAMS note says which address is judged when). On a Redirect-profile channel ffmpeg follows the proxy's 302, so
    the 403 can also be the provider's own, which the message has to leave open. So is a 429, which is how the live
    proxy refuses a Dispatcharr user already at its own stream limit (_stream_limit_response(),
    apps/proxy/live_proxy/views.py; read in 0.34.1 and 0.35.1), except on a Redirect channel: its buffer connects
    without the account's token (_ffmpeg_input_headers()), so there is no user to limit and the 429 is the provider's.
    A connection that failed outright is named too: on a modular 0.34 install with the Internal base URL pointing at
    loopback it read as the provider limit as well (_internal_base_url())."""
    connect_failed = next(
        (match for match in map(_FFMPEG_CONNECT_FAILED_RE.search, ffmpeg_log_lines) if match is not None), None
    )
    if any(_FFMPEG_HTTP_403_RE.search(line) for line in ffmpeg_log_lines):
        cause = (
            "the stream was refused with HTTP 403 -- if Settings -> Network Access -> Stream Endpoints is narrowed, it "
            "must allow this Kodi device's address and loopback (127.0.0.1, or on a modular install the Celery "
            "container's address); for a channel whose stream profile is Redirect, the provider itself may have "
            "refused it"
        )
    elif any(_FFMPEG_HTTP_429_RE.search(line) for line in ffmpeg_log_lines):
        cause = (
            "the stream was refused with HTTP 429 -- the Dispatcharr user this Kodi signs in with is most likely at "
            "its own stream limit, which is set on that user in Dispatcharr, not by the provider; for a channel whose "
            "stream profile is Redirect, it was the provider that refused it"
        )
    elif connect_failed is not None:
        target = connect_failed.group("addr") or connect_failed.group("host")
        cause = (
            f"the buffer could not connect to {target} -- if that is Dispatcharr, check the plugin's Internal base "
            "URL: from Dispatcharr 0.34 the plugin runs in the Celery worker, which on a modular install is its own "
            "container, where 127.0.0.1 is not Dispatcharr; for a channel whose stream profile is Redirect it may be "
            "the provider's address"
        )
    else:
        cause = "a provider-side concurrent-stream limit is the most common cause"
    message = f"ffmpeg exited before producing any segments -- it will not recover on its own ({cause})"
    log_tail = " | ".join(ffmpeg_log_lines[-5:])
    return message + (f"; last ffmpeg.log lines: {log_tail}" if log_tail else "")


def _remove_channel_files(state: dict, logger):
    # shutil.rmtree rather than a flat glob+unlink+rmdir: simpler, and
    # robust to whatever this directory happens to contain rather than
    # assuming a flat file list.
    try:
        channel_dir = _channel_dir(state["storage_path"], state["channel_uuid"])
    except ValueError:
        # A corrupted/pre-fix Redis entry, not a real channel -- nothing
        # safe to remove. Caller (_teardown_buffer) still proceeds to
        # delete the Redis state itself either way, so this doesn't get
        # stuck retrying the same bad entry forever.
        logger.error(
            "timeshift_buffer: refusing to remove files for invalid channel_uuid %r", state.get("channel_uuid")
        )
        return
    _move_aside_and_remove(channel_dir, logger)


def _move_aside_and_remove(directory: Path, logger) -> bool:
    """Renames a buffer directory to a tombstone and removes that -- at once, or under _deferred_removals() once the
    start lock is released. Returns whether the directory is gone from its own name: False when there was nothing
    there, or when it could neither be moved aside nor removed in place.

    Renamed out of the way first: the removal of a large buffer can outlast _TEARDOWN_GRACE_SECONDS, and a
    start_buffer after that recreates this directory for its new ffmpeg -- which the old rmtree's final rmdir used to
    remove as well (2026-10-18 audit). The rename is one step; whatever is left of an interrupted removal is found by
    name by the orphan scrub (_scrub_tombstones())."""
    target = directory.with_name(f"{_TOMBSTONE_PREFIX}{directory.name}.removing-{secrets.token_hex(4)}")
    try:
        os.rename(directory, target)
    except FileNotFoundError:
        return False
    except OSError:
        # Now, even under a start lock: deferred, it would remove whatever the next start put here.
        logger.exception(
            "timeshift_buffer: couldn't move %s aside before removing it -- removing it in place", directory
        )
        return _remove_tree(directory, logger)
    pending = getattr(_pending_removals, "paths", None)
    if pending is None:
        _remove_tree(target, logger)
    else:
        pending.append(target)
    return True


def _remove_tree(path: Path, logger) -> bool:
    try:
        shutil.rmtree(path)
    except FileNotFoundError:
        pass
    except OSError:
        logger.exception("timeshift_buffer: couldn't fully clean up %s", path)
        return False
    return True


_pending_removals = threading.local()


def _remove_trees(paths: list, logger) -> None:
    for path in paths:
        _remove_tree(path, logger)


def _remove_in_background(paths: list, logger) -> None:
    """_remove_trees() on a thread of its own, for an action somebody waits for. One that dies with its process (Celery
    can retire an idle worker) leaves a tombstone, which the orphan scrub takes once it has been idle for five minutes:
    in another worker whose reaper runs, or else after the next plugin action."""
    try:
        threading.Thread(
            target=_remove_trees, args=(paths, logger), name="timeshift_buffer_removal", daemon=True
        ).start()
    except RuntimeError:  # no thread to be had
        _remove_trees(paths, logger)


@contextlib.contextmanager
def _deferred_removals(logger, in_background=False):
    """While active on this thread, _move_aside_and_remove() only renames, and the tombstones are removed on exit.
    Entered outside the start lock (`with _deferred_removals(logger), _start_lock(...)`), so the removals run after the
    release: the lock's _START_BUFFER_LOCK_TTL is never renewed, and a removal under it (network storage, a buffer at
    _MAX_BUFFER_MINUTES) could outlast it, letting a second start_buffer for the channel take the lock and run beside
    the first -- two ffmpegs in one directory, or its state deleted by the first (2026-10-23 sweep). A nested use leaves
    the removals to the outermost, whose `in_background` decides whether the caller waits for them."""
    if getattr(_pending_removals, "paths", None) is not None:
        yield
        return
    paths = []
    _pending_removals.paths = paths
    try:
        yield
    finally:
        _pending_removals.paths = None
        if paths and in_background:
            _remove_in_background(paths, logger)
        else:
            _remove_trees(paths, logger)


#: A buffer directory moved aside for removal is named `.<channel uuid>.removing-<8 hex digits>`.
_TOMBSTONE_PREFIX = "."
_TOMBSTONE_RE = re.compile(r"\.([0-9a-f-]{36})\.removing-[0-9a-f]{8}")


def _is_tombstone_name(name: str) -> bool:
    match = _TOMBSTONE_RE.fullmatch(name)
    return match is not None and _is_canonical_uuid(match.group(1))


def _scrub_tombstones(storage_path: str, min_age_seconds: int, logger) -> list:
    """Removes buffer directories that _remove_channel_files() moved aside and never finished removing (the worker died
    mid-removal). A removal in progress keeps changing its directory's mtime, so only one idle for `min_age_seconds` is
    taken; tombstones are never reused, so no lock is needed."""
    root = Path(storage_path)
    if not root.is_dir():
        return []
    removed = []
    now = time.time()
    for entry in root.iterdir():
        if not _is_tombstone_name(entry.name) or not entry.is_dir():
            continue
        try:
            if now - entry.stat().st_mtime < min_age_seconds:
                continue
            shutil.rmtree(entry)
        except FileNotFoundError:
            continue
        except OSError:
            logger.exception("timeshift_buffer: couldn't remove the leftover %s", entry)
            continue
        removed.append(entry.name)
    if removed:
        logger.info("timeshift_buffer: removed %d interrupted buffer removal(s): %s", len(removed), ", ".join(removed))
    return removed


#: How long _classify_existing_buffer() trusts a "stopping" marker as a
#: still-legitimate, in-progress teardown before treating it as an
#: abandoned one instead -- see that function's own comment. Comfortably
#: covers _stop_ffmpeg()'s own ~2s SIGTERM/poll/SIGKILL deadline plus
#: _remove_channel_files()'s own directory removal (up to a few thousand
#: segment files at the largest configured buffer sizes) and the Redis
#: state delete that follow it.
_TEARDOWN_GRACE_SECONDS = 30


def _classify_existing_buffer(
    existing: dict | None,
    is_alive: bool,
    now: float | None = None,
    expected_http_port: int | None = None,
    expected_storage_path: str | None = None,
) -> str:
    """Classifies a Redis-tracked buffer state for start_buffer's own
    reattach decision -- the pure decision core of its "existing" branch.
    One of five outcomes:

    - "none": nothing tracked for this channel -- a genuinely fresh start.
    - "stopping": tracked, and _teardown_buffer() has marked it
      mid-teardown *within the last _TEARDOWN_GRACE_SECONDS*
      (`stopping_since`, added 2026-09-26 in a 27th-pass audit, fixing a
      real, confirmed race found via a project-wide review, not itself
      independently reproduced) -- checked regardless of `is_alive`, not
      only when it's still True: _stop_ffmpeg() can make the process
      stop testing alive well before _teardown_buffer() actually finishes
      removing its files and deleting its own Redis state (file removal
      for a large buffer can itself take real time, though a stop run as
      an action leaves it to the background since 0.8.23), and the old version
      of this function treated that entire remaining window as "dead"
      instead -- a concurrent start_buffer landing there ran its own
      full cleanup-and-restart, spawning a brand-new ffmpeg and writing
      brand-new state, which the *original*, still-in-flight teardown
      then finished by deleting -- an untracked ffmpeg left holding a
      provider stream slot until the container restarts, and a viewer
      handed a now-orphaned buffer. Reattaching to (or restarting
      alongside) a buffer that's committed to going away is unsafe
      either way; the caller is expected to retry shortly once teardown
      genuinely finishes.
    - "dead": tracked, but its ffmpeg process is gone, AND either it was
      never marked "stopping" at all, or its own "stopping" marker is
      older than the grace period above (or has no `stopping_since` at
      all -- a state written by an older version of this same plugin, or
      one this function otherwise can't time-bound) -- clean up and
      start fresh. This still self-heals a crash partway through
      _teardown_buffer() (after its own SIGTERM/SIGKILL sequence
      finished but before it got to remove files/delete state) the same
      way it always has, just correctly bounded by the grace period now
      instead of applying to the entire remaining teardown window
      unconditionally.
    - "stale_config": tracked and alive, but its own stored http_port/
      storage_path no longer matches the caller's current settings (added
      2026-09-26, a 33rd-pass audit, fixing a real, confirmed gap found
      via a project-wide review, not itself independently reproduced):
      _ensure_http_server_running() (called unconditionally at the top of
      every run(), on every worker) restarts that worker's own file
      server on a `storage_path`/`http_port` settings change, but this
      buffer's own already-running ffmpeg keeps writing segments under
      whatever `storage_path` it was actually launched with, and the
      caller who already has this buffer's old `http_port` has no way to
      learn the new one without a fresh start_buffer response telling it.
      Reattaching here would keep handing out the stale port/path pair
      indefinitely (nothing else ever refreshes it), leaving every
      current and future viewer of this channel unable to actually reach
      a single segment -- 404s against the new server root, or a
      connection refused once every worker has moved off the old port --
      while the old ffmpeg keeps holding a real provider stream slot and
      the idle reaper never reaps it, since heartbeats on this same
      "existing" branch keep refreshing `last_heartbeat` regardless.
      Treated by the caller like "dead" in spirit (clean up and start
      fresh with the current config), but needs an actual teardown
      first -- via _teardown_buffer(), not just the "dead" case's own
      state-only cleanup -- since the process is very much still alive.
      `expected_http_port`/`expected_storage_path` are `None` by default
      specifically so every existing caller that doesn't care to check
      config drift keeps working unchanged.
    - "reattach": tracked, alive, not (recently) stopping, and (when
      checked) its own stored config still matches -- the normal case.
    """
    if not existing:
        return "none"
    stopping_since = existing.get("stopping_since")
    if (
        existing.get("stopping")
        and isinstance(stopping_since, (int, float))
        and (now if now is not None else _shared_now()) - stopping_since < _TEARDOWN_GRACE_SECONDS
    ):
        return "stopping"
    if not is_alive:
        return "dead"
    if existing.get("stopping"):
        return "stopping"
    # "in existing", not just a truthy .get() -- an *absent* key (state
    # written by a plugin version old enough to predate recording this
    # field at all) means "unknown", not "confirmed different", the same
    # "don't assume" caution this codebase applies to every other
    # incomplete/legacy-state case. Only a key that's actually present
    # and disagrees counts as a real, confirmed mismatch.
    if expected_http_port is not None and "http_port" in existing and existing["http_port"] != expected_http_port:
        return "stale_config"
    if (
        expected_storage_path is not None
        and "storage_path" in existing
        and existing["storage_path"] != expected_storage_path
    ):
        return "stale_config"
    return "reattach"


def _same_buffer_instance(a: dict, b: dict) -> bool:
    """Whether two copies of a channel's buffer state describe the same
    running buffer. pid and started_at are set once, by _start_ffmpeg(), and
    never change for the life of one buffer instance (everything else --
    heartbeats, viewers, the stopping marker -- is rewritten all the time),
    so a restart is exactly what makes them differ."""
    return a.get("pid") == b.get("pid") and a.get("started_at") == b.get("started_at")


def _still_running_instance(fresh: dict, instance: dict) -> bool:
    """Whether `fresh`, a state just read, still describes `instance` and is not being torn down: what a restart and a
    stream switch check before acting on, or writing into, the buffer they read earlier, so that nothing lands on a
    buffer a stop has marked or on the one a later start put in its place. Each adds its own conditions after it."""
    return not fresh.get("stopping") and _same_buffer_instance(fresh, instance)


def _teardown_buffer(state: dict, logger, abort_if=None, holds_start_lock: bool = False) -> bool:
    """Stops ffmpeg, removes its segment files, and deletes the tracked
    state for a buffer -- the full "this buffer is done" sequence shared
    by the reaper, stop_buffer, a fatal get_live_manifest failure, and
    stop_all.

    Returns False, doing nothing, when the state Redis holds *now* says this
    teardown shouldn't happen:
      - it is a different instance of this channel's buffer than `state`.
        Callers read `state` earlier -- get_live_manifest before a manifest
        build that can take a few seconds, the reaper at the top of its tick
        -- and a concurrent start_buffer can classify that buffer "dead" and
        start a replacement in between. Tearing down from the stale copy then
        wrote the old state's stopping marker over the new one, rmtree'd the
        directory the new ffmpeg was writing into and deleted the new state
        (docs/OPEN_ITEMS.md);
      - `abort_if(current_state)` is true. stop_buffer and the reaper decide
        from a copy that says "nobody wants this buffer", and a start_buffer
        can reattach a viewer, or a heartbeat arrive, before the marker below
        lands -- the caller passes a predicate that re-checks against the
        freshest state, and it runs atomically with the marker write.
    A state that has disappeared altogether is neither: the old instance still
    has an ffmpeg to stop and files to remove -- but then nothing in Redis says
    who owns the directory any more, so the removal runs under the channel's
    start lock with a re-check (a start_buffer that finished after the read above
    must keep its new directory and state; found by the 2026-10-04 fifth hardening
    sweep, proven: both were gone afterwards). `holds_start_lock` is for the caller
    that is already inside the lock (_start_buffer_locked())."""
    why = {}

    def mark_stopping(current):
        if not _same_buffer_instance(current, state):
            why["replaced"] = current.get("pid")
            return None
        if abort_if is not None and abort_if(current):
            why["wanted"] = True
            return None
        current["stopping"] = True
        current["stopping_since"] = _shared_now()
        return current

    # Marked and persisted before anything else -- see
    # _classify_existing_buffer()'s own "stopping" case for the exact race
    # this closes: _stop_ffmpeg() below can take a couple of real seconds
    # (SIGTERM, poll, SIGKILL), long enough for a concurrent start_buffer
    # to land in between and reattach to a buffer that's about to have its
    # files removed and its state deleted out from under it. stopping_since
    # (added 2026-09-26, a 27th-pass audit) is what lets that same function
    # keep trusting this marker through the *rest* of this sequence too
    # (file removal, state delete), not just up until the process itself
    # stops testing alive -- see its own comment for the real bug this
    # closes. Written through _update_buffer_state() so a concurrent
    # heartbeat can no longer overwrite it with a copy that never had it.
    outcome, _marked = _update_buffer_state(state["channel_uuid"], mark_stopping)
    if outcome == "declined":
        if "replaced" in why:
            logger.warning(
                "timeshift_buffer: not tearing down channel %s -- its buffer was replaced since this teardown was "
                "decided (pid %s -> %s)",
                state["channel_uuid"],
                state.get("pid"),
                why["replaced"],
            )
        else:
            logger.info(
                "timeshift_buffer: not tearing down channel %s -- it is wanted again (a viewer or heartbeat arrived)",
                state["channel_uuid"],
            )
        return False
    state["stopping"] = True
    state["stopping_since"] = _shared_now()
    if outcome == "contended":
        # Heartbeats kept winning the race for ten attempts; the teardown
        # matters more than the tidiness of the write, so mark it the old way.
        logger.warning(
            "timeshift_buffer: couldn't mark %s stopping atomically -- writing the marker directly",
            state["channel_uuid"],
        )
        _set_buffer_state(state["channel_uuid"], state)
    if outcome == "absent" and not holds_start_lock:
        return _teardown_untracked_buffer(state, logger)
    _stop_ffmpeg(state, logger)
    _remove_channel_files(state, logger)
    if outcome == "absent":
        # Inside the start lock, so nothing can have been started meanwhile.
        _delete_buffer_state(state["channel_uuid"])
        _log_buffer_ended(state, logger)
        return True
    deleted = _delete_buffer_state_if_instance(state["channel_uuid"], state)
    if deleted == "replaced":
        logger.warning(
            "timeshift_buffer: channel %s was restarted while its old buffer was being removed -- leaving the new "
            "buffer's state alone",
            state["channel_uuid"],
        )
    elif deleted == "contended":
        logger.warning(
            "timeshift_buffer: couldn't delete the state of channel %s atomically -- it expires on its own",
            state["channel_uuid"],
        )
    _log_buffer_ended(state, logger)
    return True


def _log_buffer_ended(state: dict, logger):
    """The counterpart of "started ffmpeg pid=...", so the log shows when a buffer's provider stream was let go."""
    logger.info(
        "timeshift_buffer: ended the buffer for channel %s (ffmpeg pid %s)", state["channel_uuid"], state.get("pid")
    )


def _teardown_untracked_buffer(state: dict, logger) -> bool:
    """_teardown_buffer()'s tail for a buffer whose Redis state is already gone: stop the recorded
    ffmpeg, then remove its files and state only if nothing has been started for the channel since.
    Under the channel's start lock (skipped, as "a start is in progress", when held), with the state
    re-read: a different instance now tracked means a start_buffer finished meanwhile and owns the
    directory. The files are only moved aside under the lock (_deferred_removals())."""
    channel_uuid = state["channel_uuid"]
    with _deferred_removals(logger), _start_lock(channel_uuid) as token:
        if token is None:
            logger.info(
                "timeshift_buffer: not removing the files of channel %s -- a start_buffer is in progress",
                channel_uuid,
            )
            return False
        current = _get_buffer_state(channel_uuid)
        if current is not None and not _same_buffer_instance(current, state):
            logger.warning(
                "timeshift_buffer: not tearing down channel %s -- a new buffer was started since (pid %s -> %s)",
                channel_uuid,
                state.get("pid"),
                current.get("pid"),
            )
            return False
        _stop_ffmpeg(state, logger)
        _remove_channel_files(state, logger)
        _delete_buffer_state(channel_uuid)
        _log_buffer_ended(state, logger)
        return True


def _is_canonical_uuid(name: str) -> bool:
    """True only for the exact canonical, lowercase, hyphenated 36-
    character form (str(uuid.uuid4()) style) -- what every real
    Dispatcharr channel uuid, and everything this plugin itself ever
    writes via _channel_dir(), actually looks like.

    uuid.UUID() alone is deliberately lenient (accepts 32-hex-no-hyphens,
    mixed case, {braced}, urn:uuid: prefixed, ...), which is more
    permissive than _find_orphaned_channel_dirs() below actually needs:
    that scan is deciding whether a directory belongs to *this plugin*,
    not merely whether its name happens to be UUID-shaped in some form.
    A user's own directory in shared storage that happens to satisfy
    uuid.UUID()'s loose parsing (e.g. some other tool's 32-hex identifier
    scheme) has no legitimate reason to be mistaken for one of this
    plugin's own buffer directories -- requiring the round-trip to match
    exactly closes that gap without changing behavior for any directory
    this plugin has ever actually created.
    """
    try:
        return str(uuid.UUID(name)) == name
    except (ValueError, AttributeError, TypeError):
        return False


def _find_orphaned_channel_dirs(storage_path: str, min_age_seconds: int) -> list:
    """Directories directly under storage_path with no matching
    Redis-tracked buffer state, old enough to rule out a buffer that's
    still mid-start.

    Exists because the normal cleanup paths (the reaper's idle-heartbeat
    check, stop_buffer, stop_all) all work by iterating *currently
    Redis-tracked* buffers -- confirmed live that this leaves a real gap:
    a channel directory whose Redis state key is simply gone (expired
    past _BUFFER_STATE_TTL with nothing left to refresh it -- e.g. a
    client killed hard enough that it never sent stop_buffer, and no
    heartbeat arrived again before the TTL ran out -- or a state write
    that never happened at all, e.g. a crash between _start_ffmpeg()
    creating the directory and _set_buffer_state() persisting it) is
    invisible to every one of those, since none of them ever look at
    what's actually sitting in storage_path independent of what Redis
    currently says. This closes that gap by reconciling the filesystem
    against Redis directly, the one place these leaks are actually
    visible from.

    A directory's own mtime changes whenever ffmpeg writes a new segment
    file into it (a new directory entry), so "how long since this
    directory's mtime" is a real idle-since signal for an actively
    written buffer, not just a creation timestamp -- and for a
    freshly-mkdir'd but not-yet-written one, mtime is the creation time
    itself, so min_age_seconds also covers _start_ffmpeg's own narrow
    directory-created-before-state-persisted window.
    """
    root = Path(storage_path)
    if not root.is_dir():
        return []
    now = time.time()
    return [entry for entry in root.iterdir() if _is_untracked_orphan(entry, min_age_seconds, now)]


def _is_untracked_orphan(entry: Path, min_age_seconds: int, now: float) -> bool:
    """Whether `entry` is an orphaned buffer directory right now: a canonical-UUID-named directory with
    no Redis state, idle (or, with a live owner process, started) at least `min_age_seconds` ago.
    Re-evaluated by _scrub_orphaned_dirs() per entry under the channel's start lock, because the list
    built by _find_orphaned_channel_dirs() can be seconds old by the time the scrub reaches an entry."""
    if not entry.is_dir():
        return False
    # Fix for a real, confirmed, high-severity bug: this scan never
    # checked that a directory's own name is actually one of the
    # UUID-named channel directories this plugin creates (the same
    # check _channel_dir() already applies before ever building a
    # path) -- so *any* directory directly under storage_path (e.g.
    # a user pointing storage_path at real, persistent storage they
    # also use for something else, as this project's own README
    # explicitly encourages) that happened to be old enough and
    # untracked in Redis got treated as an orphan and recursively
    # deleted below via shutil.rmtree(), unattended, every ~15s via
    # the reaper. The same class of incident as recording_edl's own
    # 2026-09-05 one, but reachable with no explicit user action at
    # all and via a full recursive delete rather than an
    # empty-directory-only sweep. Reproduced: a temp root containing
    # "recordings/", "db/", and one real UUID-named buffer directory,
    # all backdated past min_age_seconds, had all three removed
    # before this check existed.
    if not _is_canonical_uuid(entry.name):
        return False
    try:
        if _get_buffer_state(entry.name) is not None:
            return False  # tracked -- not an orphan
    except ValueError:
        # A state that is not valid JSON raised out of here and ended the whole scrub pass, every tick, until its
        # TTL ran out (2026-10-18 audit). Skipped as if tracked: what it described is unknown, and the key expires.
        _log_unreadable_state_once(_buffer_key(entry.name))
        return False
    try:
        age = now - entry.stat().st_mtime
    except OSError:
        return False
    # A running ffmpeg rewrites its directory every few seconds, so the directory's own mtime
    # never looks idle for one whose Redis state was lost; how long the process has been
    # running is the age that matters then (see _reap_untracked_ffmpeg()).
    owner = _live_owner(entry)
    if owner is not None and owner["started_at"] is not None:
        age = now - owner["started_at"]
    return age >= min_age_seconds  # younger: too recent to be sure it isn't just starting up


def _scrub_orphaned_dirs(storage_path: str, min_age_seconds: int, logger) -> list:
    removed = []
    # Exited before _scrub_tombstones() below, which would otherwise find these (an orphan is old by definition).
    with _deferred_removals(logger):
        for entry in _find_orphaned_channel_dirs(storage_path, min_age_seconds):
            # Per entry, under the channel's start lock, with everything re-checked: stopping an
            # untracked ffmpeg takes up to two seconds, so by the time the scrub reached a later entry a
            # start_buffer for it could have finished -- new ffmpeg, new owner file, new Redis state --
            # and the stale list would have stopped that new ffmpeg and deleted its directory (found by
            # the 2026-10-04 fourth hardening sweep; the rmtree half is older, the stop made the window
            # seconds wide). A start in progress holds the lock, and the scrub skips that channel.
            with _start_lock(entry.name) as token:
                if token is None:
                    continue
                if not _is_untracked_orphan(entry, min_age_seconds, time.time()):
                    continue
                # An orphan with a live ffmpeg is the lost-Redis-state case: stop the process
                # first, or it recreates the files as fast as they are removed and keeps its
                # provider slot.
                try:
                    _reap_untracked_ffmpeg(entry, logger)
                except OSError:
                    # One entry, not the whole pass (the tombstone scrub below included).
                    logger.exception("timeshift_buffer: couldn't scrub orphaned directory %s", entry)
                    continue
                if _move_aside_and_remove(entry, logger):
                    removed.append(entry.name)
    if removed:
        logger.info(
            "timeshift_buffer: scrubbed %d orphaned buffer director%s: %s",
            len(removed),
            "y" if len(removed) == 1 else "ies",
            ", ".join(removed),
        )
    return removed + _scrub_tombstones(storage_path, min_age_seconds, logger)


_manifest_cache = {}
_manifest_cache_lock = threading.Lock()
# The most channels one worker keeps a cached manifest for. An entry holds the segment list a manifest answers with,
# and once the file server has answered with it, its JSON (0.8.20, _SegmentList): about 0.7 MB at the defaults (1,800
# segments) and 2.6 MB at _MAX_VISIBLE_SEGMENTS since 0.8.21 dropped two fields per segment and keeps the JSON compact
# and encoded (1.2 and 4.6 MB before; measured with tracemalloc, CPython 3.12, 2026-11-30). It is only removed in the
# worker that tears the buffer down (_delete_buffer_state()), so in every other worker an entry for a channel nobody
# watches any more stayed for the life of the process: 100 channels surfed was about 40 MB per worker (found by the
# twelfth hardening sweep). This bound keeps it at about 11 MB at the defaults and 42 MB if every entry is at
# _MAX_VISIBLE_SEGMENTS; one entry per watched buffer is the usual case. A dropped entry only means a cold rebuild on
# that channel's next call, which is what a worker that never served it does anyway. Well above max_concurrent_buffers
# (default 4), so a busy server never evicts a buffer that is in use.
_MANIFEST_CACHE_MAX_ENTRIES = 16
# One lock per channel, held across a manifest's playlist read and stat()s (0.8.21), which happen outside
# _manifest_cache_lock: two polls of one channel then still read once, the second answering from what the first
# stored, as they did when the one lock covered both, while another channel never waits on it. Added for the 3 s route
# timeout (kManifestRouteTimeout in the addon): a cold sweep that outlasts it makes the addon poll again, which without
# this started a second full sweep beside the first (found by the 0.8.21 branch's review). One small lock per channel
# the worker ever served, never removed; the server's channel count bounds it.
_manifest_build_locks = {}


def _manifest_build_lock(channel_uuid):
    """The channel's lock in _manifest_build_locks, made on first use. Taken before _manifest_cache_lock, never while
    holding it."""
    with _manifest_cache_lock:
        lock = _manifest_build_locks.get(channel_uuid)
        if lock is None:
            lock = _manifest_build_locks[channel_uuid] = threading.Lock()
        return lock


def _remember_manifest(channel_uuid, entry):
    """Stores a channel's cached manifest as the most recently used one and drops the least recently used
    entries beyond _MANIFEST_CACHE_MAX_ENTRIES. The caller holds _manifest_cache_lock."""
    _manifest_cache.pop(channel_uuid, None)
    _manifest_cache[channel_uuid] = entry
    while len(_manifest_cache) > _MANIFEST_CACHE_MAX_ENTRIES:
        _manifest_cache.pop(next(iter(_manifest_cache)))


class _SegmentList(list):
    """A manifest's segment list as _get_live_manifest() returns it, built once per change of the buffer and reused
    unchanged on every poll after (0.8.20; docs/CLOSED_ITEMS.md, "`timeshift_buffer`: an unchanged manifest is rebuilt
    and re-serialized on every poll"). Never mutated once built: a change builds a new one. `encoded` is its JSON as
    UTF-8 bytes, filled in by the first file-server answer that needs it (_encode_manifest_answer()) and kept with the
    list, so an unchanged manifest is neither serialized nor encoded again. `digest` is a hash of `encoded`, filled in
    with it by the same function, which builds the answer's ETag from it without hashing the list's JSON on every
    poll."""

    def __init__(self, *args):
        super().__init__(*args)
        self.encoded = None
        self.digest = None


def _manifest_segments(ordered):
    """The segment list a manifest answers with, from (sequence, filename, byte_size, duration_ms) tuples in playlist
    order, plus the byte and duration totals. Pure, so it is unit-tested directly.

    Each entry carries only what the addon reads (LiveManifestParser.cpp, on both branches and in every release): until
    0.8.21 each also carried its cumulative byte and time offsets, which no client ever read and which were about 40%
    of the body (docs/CLOSED_ITEMS.md, "The live manifest carries two per-segment fields no client reads"). The addon
    keys its own table on `sequence` and adds the sizes up itself."""
    segments = _SegmentList()
    total_bytes = 0
    total_ms = 0
    for sequence, seg_name, size, duration_ms in ordered:
        segments.append({"filename": seg_name, "sequence": sequence, "byte_size": size, "duration_ms": duration_ms})
        total_bytes += size
        total_ms += duration_ms
    return segments, total_bytes, total_ms


def _without_newest_segment(segments, total_bytes, total_ms):
    """`segments` (a manifest's _SegmentList) without its last entry, and the two totals to match. Pure, so it is
    unit-tested directly."""
    if not segments:
        return segments, total_bytes, total_ms
    newest = segments[-1]
    return _SegmentList(segments[:-1]), total_bytes - newest["byte_size"], total_ms - newest["duration_ms"]


def _with_newest_segment_resized(segments, total_bytes, new_size):
    """`segments` (a manifest's _SegmentList) with its last entry's byte size replaced, and the byte total to match. A
    new list: the old one may be in another request's hands. Pure, so it is unit-tested directly."""
    newest = segments[-1]
    resized = _SegmentList(segments[:-1])
    resized.append({**newest, "byte_size": new_size})
    return resized, total_bytes - newest["byte_size"] + new_size


# No spaces after the separators: 8% of a manifest body with the default ones.
_COMPACT_JSON = (",", ":")


def _encode_manifest_answer(answer):
    """A manifest poll's answer as the file server's JSON body, compact, and the body's ETag: (body, etag).

    The segment list, nearly all of it, is serialized and encoded once per _SegmentList and spliced in as bytes after
    the rest of the answer, which is the part that differs between polls: building the body as text and encoding all
    of it on every poll was most of a warm poll's time once the list was cached (27 us at 1,800 segments and 863 us at
    7,200, against 13 and 42 us joined as bytes with the smaller 0.8.21 entries; CPython 3.12, one x86 machine,
    2026-11-30).

    The ETag (0.8.21) lets the addon ask with If-None-Match and get a 304 with no body while the answer has not changed,
    which with 2 s segments is about five polls in six at the live edge (docs/CLOSED_ITEMS.md, "An unchanged live
    manifest is still sent in full"). The body is the rest of the answer followed by the list's JSON and nothing else,
    so a hash of the first with the list's kept digest identifies every byte of it: the message, `ended`, the totals and
    the stream fields included, not only the newest sequence. Hashing the whole body instead took 211 us per poll for a
    full default buffer's 153 KB, against a warm poll of 18 to 23 us with or without the tag (1,800 segments; CPython
    3.12, one x86 machine, 2026-12-01). Only an answer carrying a _SegmentList (a manifest, never an error or "not
    ready") gets one, None otherwise. Pure but for filling in the list's `encoded` and `digest`, so it is unit-tested
    directly."""
    segments = answer.get("segments")
    if not isinstance(segments, _SegmentList):
        return json.dumps(answer, separators=_COMPACT_JSON).encode("utf-8"), None
    encoded, digest = segments.encoded, segments.digest
    if encoded is None or digest is None:
        # Two requests may both get here for the same list; they compute the same bytes.
        encoded = json.dumps(segments, separators=_COMPACT_JSON).encode("utf-8")
        digest = hashlib.blake2b(encoded, digest_size=16).digest()
        segments.encoded = encoded
        segments.digest = digest
    rest = {key: value for key, value in answer.items() if key != "segments"}
    head = json.dumps(rest, separators=_COMPACT_JSON).encode("utf-8")
    body = head[:-1] + (b"," if rest else b"") + b'"segments":' + encoded + b"}"
    etag = '"' + hashlib.blake2b(head + digest, digest_size=16).hexdigest() + '"'
    return body, etag


def _if_none_match_matches(header, etag) -> bool:
    """Whether a request's If-None-Match header names `etag`: RFC 9110's weak comparison (a W/ prefix on either side is
    ignored), a comma-separated list, or "*". False for no header or no ETag. Pure, so it is unit-tested directly."""
    if not header or not etag:
        return False
    if header.strip() == "*":
        return True
    wanted = etag[2:] if etag.startswith("W/") else etag
    for candidate in header.split(","):
        candidate = candidate.strip()
        if candidate.startswith("W/"):
            candidate = candidate[2:]
        if candidate == wanted:
            return True
    return False


def _parse_live_playlist_lines(lines):
    """The text half of _get_live_manifest(): the playlist's #EXT-X-MEDIA-SEQUENCE
    (0 when absent or unreadable) and, in list order, one (sequence, filename,
    duration_ms) triple per #EXTINF: line that is followed by a URI line. No
    filesystem access, so it is unit-tested directly.

    The sequence is the media sequence plus the entry's position in the list,
    assigned here before any entry is dropped later for a missing file, so a
    surviving entry's sequence never shifts. A malformed duration ("inf", text)
    becomes 0 rather than failing the whole manifest -- ffmpeg is the only
    realistic writer and never emits one, but a parser reading generated content
    shouldn't assume that; OverflowError is caught beside ValueError because
    float("inf") parses fine and only round() rejects it (the same gap
    recording_edl's _parse_edl had). The duration is read up to the first comma:
    #EXTINF:<duration>,<title> is valid HLS even though ffmpeg writes no title.
    An #EXTINF: followed by a blank line is skipped as a whole: an empty filename
    would otherwise be stat()ed as the channel directory itself and reported as a
    segment of that directory's size."""
    media_sequence = 0
    for line in lines:
        if line.startswith("#EXT-X-MEDIA-SEQUENCE:"):
            with contextlib.suppress(ValueError):
                media_sequence = int(line[len("#EXT-X-MEDIA-SEQUENCE:") :].strip())
            break

    parsed = []
    list_index = 0  # position within the m3u8's own segment list, before any drops
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith("#EXTINF:") and i + 1 < len(lines) and not lines[i + 1].startswith("#"):
            seg_name = lines[i + 1].strip()
            i += 2
            if not seg_name:
                continue
            sequence = media_sequence + list_index
            list_index += 1
            try:
                duration_ms = int(round(float(line[len("#EXTINF:") :].split(",", 1)[0]) * 1000))
            except (ValueError, OverflowError):
                duration_ms = 0
            parsed.append((sequence, seg_name, duration_ms))
        else:
            i += 1
    return media_sequence, parsed


def _get_live_manifest(state: dict, logger) -> dict:
    """Builds a byte-addressable manifest of the buffer's currently-listed
    (live.m3u8) segments -- filename, sequence, byte size and duration, plus
    the byte and duration totals -- so a client can treat the rolling live buffer as
    one growing, seekable byte stream (Range-reading individual segment
    files directly, see _BufferRequestHandler's Range support) instead of
    going through inputstream.ffmpegdirect's HLS-seek machinery, which
    pvr.dispatcharr-unofficial's docs/TIMESHIFT.md documents as confirmed broken for
    this kind of buffer.

    Always reflects the current state of live.m3u8 -- never stale -- but
    doesn't necessarily redo the work of getting there: `_manifest_cache`
    (module-global, per-worker-process, keyed by channel_uuid) skips
    re-parsing the playlist and re-stat()-ing every visible segment when
    nothing has actually changed on disk since this same process last read
    it (checked via the playlist file's own mtime/size -- confirmed cheap
    and sufficient, no need for content hashing), and even when it has
    changed, only stat()s segments genuinely new since last time -- a
    sequence number is never reused for the life of *one buffer instance*
    (HLS media sequence is monotonic, and with the 0.7.x -segment_wrap
    muxer filenames were recycled too), so a cache hit by sequence is guaranteed to be the
    exact same bytes, the same invariant pvr.dispatcharr-unofficial's own
    RefreshLiveManifest() already relies on client-side -- with two
    deliberate exceptions, both confirmed live to matter, not just
    theoretical:

    - The newest (last-listed) segment on any given call is always
      re-stat()'d even if it matches a cached entry, since a size sampled
      the very first moment a segment becomes visible could race a
      not-yet-fully-flushed write, and unlike every other cached entry,
      that risk can't yet have been disproven by a later segment having
      since appeared after it (see the inline comment where this is
      checked).
    - The *whole cache entry* for a channel_uuid is discarded outright,
      not partially trusted, if `state["access_token"]` (a fresh random
      value per genuine new buffer instance, see _start_buffer's own
      comment) doesn't match what the cache was built from -- "a sequence
      number is never reused" is only true *within* one continuously-
      running buffer instance; a channel stopped and later restarted
      (e.g. a channel switch away and back) gets a brand-new ffmpeg
      process whose live.m3u8 restarts numbering from scratch, reusing
      the exact same (sequence, filename) pairs for completely different,
      unrelated file content. An earlier version of this same check
      compared the buffer's pid instead -- confirmed live that isn't
      good enough: pids get recycled by the OS, and under heavy
      start_buffer/stop_buffer churn (many hours of repeated test
      cycles), a stale cache entry tagged with a pid the OS has since
      reassigned to a genuinely new instance passed the check it should
      have failed. See the inline comment where `buffer_token` is read
      for the live incidents (a channel switched away from and back,
      then a cold open with heavy same-day buffer churn, both "Packet
      corrupt" within seconds) that found and then fully closed this.

    Matters because
    this is called far more often than the buffer could possibly have
    grown -- the addon's own catch-up-to-tail loop and throttled length
    checks call this repeatedly while waiting, not just once per new
    segment -- and at this plugin's default settings (buffer_minutes=60,
    segment_seconds=2) the visible window is 1800 segments, meaning a
    naive rebuild-from-scratch call was up to 1800 stat() syscalls just to
    answer "did anything change". Per-worker rather than Redis-backed:
    avoids adding a second, differently-shaped piece of Redis-persisted
    state alongside the buffer's own lifecycle state, and a cold worker
    (one that's never seen this channel_uuid, or a round-robin request
    landing on a different worker than last time) just falls back to a
    full stat() sweep once, exactly like this function always did before
    -- never worse than the old behavior, only better when it helps.

    The list is a rolling window: its first entry is whatever is currently
    oldest, and a later call's first entry will be different content once
    the window has advanced. A client that wants a stable address space
    across repeated calls (pvr.dispatcharr-unofficial does, to avoid its own
    position bookkeeping going stale mid-playback) keys its own cumulative
    table on each segment's absolute `sequence` (HLS's own
    #EXT-X-MEDIA-SEQUENCE plus its position in the list), which is stable for
    the life of the buffer however the window slides, and adds the sizes up
    itself; window-relative offsets were sent until 0.8.21 and never read.
    The list is built when the playlist changes; while it has not, the list
    built then is returned as is, along with its JSON once a file-server
    answer has encoded it (0.8.20, _SegmentList)."""
    channel_uuid = state["channel_uuid"]
    try:
        channel_dir = _channel_dir(state["storage_path"], channel_uuid)
    except ValueError as exc:
        # Matches this function's own established contract (raise
        # RuntimeError for "can't produce a manifest" conditions, already
        # handled by _get_live_manifest_action()'s caller) rather than
        # letting a corrupted/pre-fix Redis entry's ValueError propagate
        # as an unrelated exception type.
        raise RuntimeError(f"invalid channel_uuid in buffer state: {channel_uuid!r}") from exc
    live_playlist_path = channel_dir / "live.m3u8"
    if not live_playlist_path.is_file():
        # Two very different situations produce the identical symptom here
        # -- no playlist yet -- and a caller retrying blindly on either one
        # can't tell them apart: a buffer that's still cold-starting (ffmpeg
        # running, just hasn't finished its first segment
        # yet) versus one that will *never* produce a playlist because
        # ffmpeg already exited (confirmed live: an upstream provider's own
        # concurrent-stream limit, already fully used by other channels,
        # makes Dispatcharr's live proxy refuse the connection ffmpeg is
        # reading from -- ffmpeg has no -reconnect flag set here, so it
        # just exits rather than retrying forever). Checking whether the
        # tracked pid is still alive distinguishes them cheaply, so a
        # caller (pvr.dispatcharr-unofficial's own OpenLiveTimeshiftStream() cold
        # -start retry loop) can fail fast on the second case instead of
        # retrying for its full ~15s budget against something that will
        # never succeed.
        if not _is_process_alive(state.get("pid"), state.get("pid_start_ticks")):
            lines = []
            try:
                log_path = channel_dir / "ffmpeg.log"
                lines = log_path.read_text(encoding="utf-8", errors="replace").splitlines()
            except OSError:
                pass
            raise BufferFailedError(_buffer_failed_message(lines))
        raise RuntimeError("live playlist not found -- the buffer may not have produced any segments yet")

    try:
        playlist_stat = live_playlist_path.stat()
    except OSError:
        # Translates a low-level race (playlist vanished between the
        # existence check above and this stat()) into the same
        # caller-facing message as that check -- the original OSError
        # adds nothing a caller needs, so deliberately not chained.
        raise RuntimeError("live playlist not found -- the buffer may not have produced any segments yet") from None

    # A playlist already existing doesn't mean the process producing it
    # still is -- ffmpeg can die well after writing its first segment (an
    # upstream drop, a provider-side concurrent-stream limit kicking in
    # mid-stream, no -reconnect flag set here -- the same root causes the
    # "no playlist yet" branch above already handles for a buffer that
    # dies before ever producing one). Nothing else rewrites live.m3u8 or
    # its segments once ffmpeg has exited, so every future call here would
    # otherwise keep succeeding with the exact same frozen manifest
    # forever -- indistinguishable, from a caller's perspective, from a
    # genuinely live buffer that's just momentarily quiet. A real,
    # confirmed-live-symptom-matching gap (found via a project-wide
    # review, not itself independently reproduced): this is the missing
    # half of the addon's own LiveTimeshiftStreamState::fatal short-
    # circuit, which only ever got tripped by the never-started case
    # above, never by a buffer that dies mid-playback -- so the addon's
    # catch-up-to-tail loop burned its full retry budget on every single
    # read, forever, instead of failing fast. A missing/falsy pid (older
    # plugin-version state, or a caller that never recorded one) is left
    # alone here rather than treated as dead -- same conservative
    # "can't confirm either way" bias _is_process_alive() itself already
    # applies to its own inconclusive cases.
    #
    # UPDATE (2026-10-02, 0.7.0, docs/OPEN_ITEMS.md "Dead-buffer detection destroys a paused/
    # rewound viewer's rewind window"): this used to raise BufferFailedError, whose handler
    # tears the whole buffer down on the spot -- so the first poll after ffmpeg died wiped the
    # segments a viewer paused or rewound well behind live was still entitled to play (a
    # paused client keeps polling this action). Dead is not the same as exhausted: the
    # playlist and every listed segment are still on disk and still valid, only growth has
    # stopped. So the frozen manifest is returned, flagged `ended`, and the caller stops
    # waiting at the tail instead of reading on forever; teardown is left to stop_buffer and
    # the idle reaper, which fire as soon as nobody is polling any more.
    ended = bool(state.get("pid")) and not _is_process_alive(state["pid"], state.get("pid_start_ticks"))

    # Ties every cache entry to the specific ffmpeg process (buffer
    # *instance*) it was built from -- confirmed live this matters, not
    # just theoretical: a channel stopped and later restarted (e.g. a
    # channel switch away and back) gets a brand-new ffmpeg process whose
    # live.m3u8 restarts numbering from scratch, so its early segments
    # have the exact same (sequence, filename) pairs as the *previous*
    # buffer instance's -- despite being completely different files with
    # different real content. _delete_buffer_state() clears this same
    # worker process's own cache on a clean stop, but that alone isn't a
    # sufficient guarantee across a multi-worker deployment: the stop_buffer
    # call that tears down the old instance can land on a *different*
    # worker than the one that cached get_live_manifest data for it, in
    # which case that worker's own stale cache never gets cleared at all,
    # and would otherwise be trusted again the moment it next handles a
    # request for the *new* instance of the same channel_uuid -- reusing a
    # completely wrong size for a same-named, same-sequenced, but
    # genuinely different segment (confirmed live: a channel switched away
    # from and back produced exactly this, "Packet corrupt" within
    # seconds of the fresh buffer starting, caught by pvr.dispatcharr-unofficial's
    # own Content-Range cross-check -- see docs/TIMESHIFT.md's "1.0.7
    # follow-up #2").
    #
    # Identified by `access_token`, NOT `pid` -- confirmed live this
    # distinction matters: an earlier version of this fix compared pid,
    # which reproducibly still failed under heavy start_buffer/stop_buffer
    # churn (many hours of repeated test cycles against one channel),
    # because OS pids get recycled -- a stale cache entry tagged with a
    # pid the OS has since reassigned to a genuinely new ffmpeg process
    # passes an equality check it has no business passing. `access_token`
    # (see _start_buffer's own comment -- secrets.token_urlsafe(24),
    # freshly generated for every genuine new buffer instance, never
    # reused for a *different* instance no matter how much churn happens)
    # has none of that risk. A mismatch here is treated exactly like a
    # cold cache, full stop, no partial trust of anything in it.
    buffer_token = state.get("access_token")
    # Part of what the cache is built from since 0.8.19 (_listed_segments()); it changes only at a stream-switch
    # restart.
    try:
        earlier_stat = (channel_dir / _EARLIER_SEGMENTS_NAME).stat()
        earlier_key = (earlier_stat.st_mtime_ns, earlier_stat.st_size)
    except OSError:
        earlier_key = None

    # The cache is looked at and stored under _manifest_cache_lock, but the playlist read and every stat() happen
    # outside it (0.8.21): the lock is one per process, shared by every channel, and on Dispatcharr 0.34 the file
    # server's threads are real OS threads, so a cold rebuild for one channel on slow storage held up every other
    # channel's manifest in that process (docs/CLOSED_ITEMS.md, "`timeshift_buffer` reads the playlist and stats
    # segments while holding the one manifest lock"). The channel's own lock (_manifest_build_lock()) keeps two polls of
    # one channel from reading at once. What was read is stored only if the channel's entry is still the one the read
    # started from: a stop may have dropped it meanwhile. (A stop during a read that started with no entry is not seen,
    # as before 0.8.21: the entry stored then is the stopped instance's, which the access-token check never trusts for
    # a new one, and the size bound drops it.)
    with _manifest_build_lock(channel_uuid):
        with _manifest_cache_lock:
            started_from = _manifest_cache.get(channel_uuid)
            started_segments = started_from["segments"] if started_from is not None else None
            cached = started_from
            # A missing/empty buffer_token (state predates the access_token
            # feature, or something else went wrong establishing identity)
            # can't be trusted to match anything, itself included -- fails
            # closed to a full cold rebuild rather than risk two different
            # "unknown" instances comparing equal.
            if cached is not None and (not buffer_token or cached.get("instance_token") != buffer_token):
                cached = None
            unchanged = (
                cached is not None
                and cached["playlist_mtime_ns"] == playlist_stat.st_mtime_ns
                and cached["playlist_size"] == playlist_stat.st_size
                and cached.get("earlier_key") == earlier_key
            )
            # The entry's list is never mutated, only replaced (under this lock), so the one read here stays valid.
            cached_segments = started_segments if cached is not None else None
            if unchanged:
                media_sequence = cached["media_sequence"]
                total_bytes = cached["total_bytes"]
                total_ms = cached["total_duration_ms"]

        def still_started_from():
            """Under _manifest_cache_lock: the channel's entry is the one this call read (an old instance's included,
            which a rebuild then replaces), still holding the list it held then."""
            current = _manifest_cache.get(channel_uuid)
            return current is started_from and (current is None or current["segments"] is started_segments)

        if unchanged:
            # Nothing on disk has changed since our own last read of this
            # exact playlist file -- reuse it outright, no re-parse, not
            # even a re-read of the (small but non-zero) text file.
            # The segment list built when the playlist last changed is returned as it is while the newest entry's
            # size below holds (0.8.20): nothing else in it can change while the playlist has not.
            segments = cached_segments

            # Still re-stat()s the newest (last-listed) entry even on this
            # fast, nothing-changed path -- a real gap found via a
            # project-wide review: this function's own docstring/comment
            # below claims the newest segment is "always" re-verified even
            # on a cache match, but that re-stat previously lived only in
            # the "something changed" branch below, which never runs while
            # the playlist itself is unchanged. Under ffmpeg's own normal
            # one-segment-at-a-time behavior, a given segment is "newest"
            # for exactly the one call where it first appears (handled by
            # that branch), then immediately demoted on every call after
            # that -- meaning it would otherwise only ever get the single
            # earliest, highest-risk sample this whole mechanism exists to
            # double-check, with no actual second look ever happening.
            # Only matters if the underlying cross-process stat()
            # visibility lag this guards against is real (e.g. some
            # network filesystems); costs one extra stat() per call, same
            # as the other branch already accepts. A corrected size is
            # stored in the cached entry too, so it is what the *next*
            # fast-path hit reuses.
            if segments:
                newest = segments[-1]
                try:
                    newest_size = (channel_dir / newest["filename"]).stat().st_size
                except OSError:
                    # Recycled between being listed and this re-stat --
                    # drop it rather than report a segment that may no
                    # longer exist (same handling the other branch already
                    # gives its own newest-segment stat failure). Not
                    # stored: the next call re-stats it again, as before.
                    segments, total_bytes, total_ms = _without_newest_segment(segments, total_bytes, total_ms)
                else:
                    if newest_size != newest["byte_size"]:
                        segments, total_bytes = _with_newest_segment_resized(segments, total_bytes, newest_size)
                        with _manifest_cache_lock:
                            if still_started_from():
                                started_from["segments"] = segments
                                started_from["total_bytes"] = total_bytes
        else:
            # First pass: the (sequence, filename, duration_ms) triples in
            # playlist order, with no segment stat()ed yet -- any carried
            # over from before a stream switch first. Kept separate from
            # size resolution below so that step can tell which entry is
            # the newest one.
            try:
                media_sequence, parsed = _listed_segments(channel_dir, _listed_limit(state))
            except FileNotFoundError:
                # The stat() race above, a moment later: a teardown moved the directory aside in between. Only a file
                # that is gone: one that is there and cannot be read is a storage fault, which has to reach the log.
                raise RuntimeError(
                    "live playlist not found -- the buffer may not have produced any segments yet"
                ) from None

            # What the last build found, by sequence: (filename, byte_size).
            old_by_sequence = (
                {seg["sequence"]: (seg["filename"], seg["byte_size"]) for seg in cached_segments}
                if cached_segments is not None
                else {}
            )
            ordered = []
            newest_index = len(parsed) - 1
            for idx, (sequence, seg_name, duration_ms) in enumerate(parsed):
                # A sequence number is never reused for the life of a
                # buffer, so a hit here (same sequence, same filename) is
                # guaranteed to be the exact same bytes -- see this
                # function's own docstring -- with one deliberate
                # exception: the newest (last-listed) segment is never
                # trusted from cache, even on a match. ffmpeg only adds a
                # segment to the playlist once it's done writing it, but
                # confirming that "done" is visible to a stat() from a
                # separate process, on every filesystem, the *instant* the
                # entry first appears, isn't something this function
                # should assume -- a size sampled on that very first call
                # could plausibly race a not-yet-fully-flushed write.
                # Before this cache existed, that risk was harmless: the
                # *next* manifest call (of which pvr.dispatcharr-unofficial's own
                # cold-start retry loop issues several before ever reading
                # a byte) would simply re-stat and self-correct. Caching
                # turned a harmless, self-healing transient into a size
                # that, once wrong, stayed wrong for the rest of that
                # segment's time in the window -- exactly the shape of a
                # real, reproducible corrupt-playback report on a freshly
                # opened live-timeshift stream, which starts right at the
                # live edge (see pvr.dispatcharr-unofficial's own
                # kLiveEdgeMarginSegments) where the newest segment is
                # most likely to still be this fresh. Re-verifying just
                # the one newest entry costs at most one extra stat() per
                # call with something new -- in the common case (exactly
                # one new segment since last call) it costs nothing extra
                # at all, since that segment wasn't cached yet anyway.
                reusable = None if idx == newest_index else old_by_sequence.get(sequence)
                if reusable is not None and reusable[0] == seg_name:
                    size = reusable[1]
                else:
                    try:
                        size = (channel_dir / seg_name).stat().st_size
                    except (OSError, ValueError):
                        # Deleted (by the reaper's sweep of old
                        # segments) between the playlist listing it
                        # and this stat -- drop it rather than fail the
                        # whole manifest over one segment (sequence
                        # numbers for surviving entries are unaffected,
                        # since they were assigned from list position
                        # above, not from what survives here). ValueError: a
                        # name with a NUL in a damaged playlist (found by the
                        # fuzz sweep, FUZ-5).
                        continue

                ordered.append((sequence, seg_name, size, duration_ms))

            # The list is built for the playlist as it stands now; an unchanged playlist then reuses it as is (0.8.20).
            segments, total_bytes, total_ms = _manifest_segments(ordered)
            with _manifest_cache_lock:
                if still_started_from():
                    _remember_manifest(
                        channel_uuid,
                        {
                            "instance_token": buffer_token,
                            "playlist_mtime_ns": playlist_stat.st_mtime_ns,
                            "playlist_size": playlist_stat.st_size,
                            "earlier_key": earlier_key,
                            "media_sequence": media_sequence,
                            "segments": segments,
                            "total_bytes": total_bytes,
                            "total_duration_ms": total_ms,
                        },
                    )

    if not segments:
        raise RuntimeError("no segments currently available -- the buffer may be too new")

    return {
        "media_sequence": media_sequence,
        "segments": segments,
        "total_bytes": total_bytes,
        "total_duration_ms": total_ms,
        # True once ffmpeg has exited: the manifest is frozen, nothing more will ever be
        # appended. A reader behind the tail can carry on; one at the tail should end.
        "ended": ended,
    }


def _buffers_summary(buffers: list) -> str:
    """The list_buffers action's "message": the part of its result
    Dispatcharr's plugin page shows in its notification (0.34's task history,
    which can download the whole result, records only async actions, which
    this is not). Each buffer by the first eight characters of its channel
    uuid, with its viewer count and age. Pure, so it is unit-tested directly."""
    if not buffers:
        return "No active buffers"
    parts = [f"{b['channel_uuid'][:8]} ({b['viewers']} viewer(s), {b['age_seconds']}s old)" for b in buffers]
    return f"{len(buffers)} active buffer(s): " + ", ".join(parts)


class _IdleTracker:
    """Ages heartbeats on this process's monotonic clock instead of subtracting two wall-clock stamps (0.8.14).

    The reaper used to decide "idle" as `shared_now - last_heartbeat`. Both numbers come from the host's wall clock
    (Redis TIME is that clock when Redis shares the host, the usual deployment), so a step of more than
    `idle_timeout_seconds` between a heartbeat and the next tick (a manual change, a VM resume, a clock correction)
    made every watched buffer look idle at once: the viewers were pruned, the buffers stopped and the addon reported
    them gone; a step backwards made a really idle buffer look young until the clock caught up. Here the reaper
    remembers, per key, the heartbeat VALUE it last saw and when (monotonic) that value last changed; the age is the
    time since the change. A value that changes at all counts as a heartbeat, in either direction, so the stamp's
    meaning no longer matters, only that it moved. The first sighting of a key is age 0, so a reaper that has just
    started (or just won the election) gives every buffer one full `idle_timeout_seconds` to prove it is alive before
    reaping it; the cost is that a buffer abandoned while no reaper was watching lives that much longer. The clock
    is injectable for the tests."""

    def __init__(self, clock=time.monotonic):
        self._clock = clock
        self._seen = {}  # key -> (last value seen, monotonic time that value was first seen)

    def age(self, key, value) -> float:
        """Seconds since `value` was first seen for `key` (0.0 for a new key or a changed value)."""
        now = self._clock()
        previous = self._seen.get(key)
        if previous is None or previous[0] != value:
            self._seen[key] = (value, now)
            return 0.0
        return now - previous[1]

    def retain(self, keys) -> None:
        """Forgets every key not in `keys` (a buffer or viewer that is gone must not be remembered)."""
        keep = set(keys)
        for key in [k for k in self._seen if k not in keep]:
            del self._seen[key]

    def clear(self) -> None:
        self._seen.clear()


def _drop_stale_viewers(state, stale):
    """Removes from `state` (in place) each viewer in `stale` ({viewer_id: heartbeat value the reaper saw}) whose
    heartbeat in `state` is STILL that value, and returns True when it removed any. Run against a copy re-read just
    before writing back: a viewer that heartbeated since the reaper looked has a different value and is kept, and one
    that registered in the gap is not in `stale` at all."""
    heartbeats = state.get("viewer_heartbeats", {})
    gone = [v for v, seen in stale.items() if v in state.get("viewers", []) and heartbeats.get(v) == seen]
    if not gone:
        return False
    state["viewers"] = [v for v in state["viewers"] if v not in gone]
    state["viewer_heartbeats"] = {v: hb for v, hb in heartbeats.items() if v not in gone}
    return True


def _stale_viewers(state, uuid, idle_timeout, tracker):
    """{viewer_id: last heartbeat value} for each viewer of `state` whose own heartbeat has not changed for longer
    than `idle_timeout` seconds on the tracker's clock. A viewer's own stamp moves on its heartbeat action and on each
    file fetch that names it (_touch_heartbeat); a fetch that names no viewer refreshes only last_heartbeat, which is
    buffer-wide, not per-viewer. Needed because of that: a viewer that crashes hard enough never to call
    stop_buffer would otherwise stay in state["viewers"] forever, kept "alive" by other viewers' fetches, and block
    stop_buffer's reference count from reaching zero once the real viewers stop. A viewer with no recorded heartbeat
    (state from before the field existed, or a start_buffer that raced this instant) is treated as fresh and is not
    tracked, so an upgrade does not mass-prune viewers that have not reported in yet. Records every viewer it looked
    at in `tracker` and returns them with the stale ones."""
    stale = {}
    heartbeats = state.get("viewer_heartbeats", {})
    for viewer in state.get("viewers", []):
        value = heartbeats.get(viewer)
        if value is None:
            continue
        if tracker.age(("viewer", uuid, viewer), value) > idle_timeout:
            stale[viewer] = value
    return stale


def _resolve_viewer_id(params: dict):
    """The caller-supplied viewer_id as a non-empty str, or None when it's
    absent or unusable -- every action reads it through here rather than a
    bare params.get("viewer_id"). Pulled out specifically so it's
    unit-testable standalone; see tests/test_timeshift_buffer.py.

    Fix for a real, confirmed gap (added 2026-09-27, a 68th-pass audit,
    found via a project-wide review, confirmed by direct reproduction
    against this module, not reproduced live): viewer_id is caller-
    supplied JSON (Dispatcharr's own PluginRunAPIView passes `params`
    through untouched), and was used unchecked as a dict key and list
    element. Two real consequences, neither reachable from this plugin's
    own addon (which always sends a string) but both from any other
    client of this action:

    - A JSON array/object viewer_id raised TypeError ("unhashable type")
      at start_buffer's own `viewer_heartbeats` write -- on a fresh start,
      *after* _start_ffmpeg() had already spawned ffmpeg but before its
      state was ever saved, leaving an ffmpeg process nothing tracks
      (not stop_buffer, stop_all, nor the reaper), holding a real
      provider stream slot until the container restarts.
    - An integer viewer_id went into `viewers` as an int but came back
      out of Redis as a *string* key in `viewer_heartbeats` (JSON object
      keys are always strings), so the old _prune_stale_viewers()'s
      `heartbeats.get(v, now)` never found it and treated that viewer as
      permanently fresh -- a crashed client's phantom viewer_id could then
      keep its buffer alive forever, the exact leak that function exists
      to prevent.

    An int (not a bool) is normalized to its str form rather than
    rejected, so a client that consistently sends an integer id keeps
    working as a reference-counted viewer -- rejecting it would instead
    make its stop_buffer fall through to an unconditional teardown,
    killing every other viewer's buffer. Anything else counts as no
    viewer_id at all, the same degraded-but-safe path an older addon
    version that never sends one already takes."""
    viewer_id = params.get("viewer_id")
    if isinstance(viewer_id, bool):
        return None
    if isinstance(viewer_id, int):
        return str(viewer_id)
    if isinstance(viewer_id, str) and viewer_id:
        return viewer_id
    return None


def _is_stale_access_token(state: dict, supplied) -> bool:
    """Whether a caller-supplied access_token identifies a *different*
    buffer instance than the one currently tracked for this channel --
    i.e. the caller's own buffer died and someone else's start_buffer
    replaced it with a fresh one (new random token, see _start_buffer).
    False when nothing was supplied (an older addon that never sends one)
    or when the tracked state predates access_tokens entirely: only a
    positively-confirmed mismatch counts. Flagged from an 11th-pass audit
    (docs/OPEN_ITEMS.md): get_live_manifest's merge-by-sequence-number
    logic on the addon side otherwise can't tell a replaced buffer apart
    from a merely-quiet one."""
    if not isinstance(supplied, str) or not supplied:
        return False
    expected = state.get("access_token")
    if not isinstance(expected, str) or not expected:
        return False
    try:
        supplied_bytes = supplied.encode()
    except UnicodeEncodeError:
        # A lone surrogate ("\ud800" in the JSON body) cannot be ours: a mismatch, not a traceback out of the
        # action (found by the fuzz sweep, FUZ-1). The HTTP path's _check_access_token() already refuses it.
        return True
    return not secrets.compare_digest(supplied_bytes, expected.encode())


_REPLACED_BUFFER_MESSAGE = (
    "this caller's buffer was replaced by a newer one for the same channel -- call start_buffer again"
)


# How long a viewer's own stop_buffer keeps that viewer's late heartbeats from re-adding it (_apply_heartbeat()). A
# heartbeat already in flight when Kodi stops the channel lands within a second or two; the rest is margin for retries.
# A viewer that comes back calls start_buffer, which clears the mark at once.
_STOPPED_VIEWER_TTL_SECONDS = 120


def _was_stopped_recently(state: dict, viewer_id, now: float) -> bool:
    """Whether stop_buffer recorded `viewer_id` as stopped less than _STOPPED_VIEWER_TTL_SECONDS ago. A stamp in the
    future (the shared clock stepped back) counts as recent: refusing a re-add for longer only matters to a viewer
    that both stopped and kept heartbeating without a new start_buffer, which the addon never does."""
    stopped = state.get("stopped_viewers")
    stamp = stopped.get(viewer_id) if isinstance(stopped, dict) else None
    return isinstance(stamp, (int, float)) and now - stamp < _STOPPED_VIEWER_TTL_SECONDS


def _record_stopped_viewer(state: dict, viewer_id, now: float) -> dict:
    """Marks `viewer_id` as stopped at `now` (see _apply_heartbeat()), dropping marks that have run out so the map
    stays as small as the set of viewers that stopped in the last two minutes. Returns `state`, mutated in place."""
    stopped = state.get("stopped_viewers")
    kept = {}
    if isinstance(stopped, dict):
        kept = {
            v: t for v, t in stopped.items() if isinstance(t, (int, float)) and now - t < _STOPPED_VIEWER_TTL_SECONDS
        }
    kept[viewer_id] = now
    state["stopped_viewers"] = kept
    return state


def _clear_stopped_viewer(state: dict, viewer_id) -> dict:
    """Forgets a stop mark when `viewer_id` starts watching this buffer again. Returns `state`, mutated in place."""
    stopped = state.get("stopped_viewers")
    if isinstance(stopped, dict) and viewer_id in stopped:
        del stopped[viewer_id]
        if not stopped:
            del state["stopped_viewers"]
    return state


def _attach_viewer(state: dict, now: float, viewer_id, kodi_version) -> dict:
    """start_buffer's reattach to a running buffer: stamps the buffer, adds `viewer_id` (if given) with its own stamp
    and Kodi version, and gives the state an access token if it has none. The caller refuses a state marked stopping
    first, against the freshest state and atomically with the write: a teardown that marked the buffer stopping after
    start_buffer's classification must not gain a viewer (the marker used to be overwritable by a concurrent write,
    reopening exactly the race it closed). Returns `state`, mutated in place.

    The stop mark is cleared before _apply_heartbeat(), which would otherwise ignore a viewer that stopped in the last
    two minutes: an explicit start is that viewer coming back, not a straggling heartbeat.

    The token retrofit makes state left by a plugin older than the access-token requirement (_check_access_token())
    self-healing across an upgrade, instead of a buffer nobody could ever produce a token for ("none stored")."""
    if viewer_id:
        _clear_stopped_viewer(state, viewer_id)
    _apply_heartbeat(state, now, viewer_id)
    if viewer_id:
        _record_viewer_kodi_version(state, viewer_id, kodi_version)
    if "access_token" not in state:
        state["access_token"] = secrets.token_urlsafe(24)
    return state


def _detach_viewer(state: dict, viewer_id, now: float) -> dict:
    """stop_buffer's removal of one viewer: drops it from `viewers`, its stamp and its Kodi version, and marks it
    stopped at `now`. The mark is recorded even when the viewer was not listed (its start_buffer may have been the one
    refused while another start held the lock): either way a heartbeat it still has in flight must not add it back
    (_apply_heartbeat()). Returns `state`, mutated in place."""
    viewers = state.get("viewers", [])
    if viewer_id in viewers:
        viewers.remove(viewer_id)
        state.get("viewer_heartbeats", {}).pop(viewer_id, None)
    if viewer_id in state.get("known_viewers", []):
        # Or a read naming it could list it again once its stop mark has run out (_apply_read_heartbeat()).
        state["known_viewers"].remove(viewer_id)
    _forget_viewer_kodi_version(state, viewer_id)
    _record_stopped_viewer(state, viewer_id, now)
    return state


def _apply_heartbeat(state: dict, now: float, viewer_id=None) -> dict:
    """Pure state-mutation core of every heartbeat-only write-back path
    (_touch_heartbeat/_heartbeat/_get_live_manifest_action's own
    liveness touch) -- mutates only last_heartbeat, plus, if viewer_id is
    given, that viewer's own membership in `viewers` and `known_viewers`
    (which a prune leaves alone, _apply_read_heartbeat()) and its
    viewer_heartbeats entry, rather than touching anything else on
    `state`. Returns `state` (mutated in place) for convenient chaining.

    A viewer_id not currently in `viewers` is re-added, not ignored
    (changed 2026-09-29, `timeshift_buffer` 0.6.5, fixing a real gap
    flagged from a 10th-pass audit, docs/OPEN_ITEMS.md): once
    the viewer prune dropped a still-watching viewer (e.g. a >30s
    network stall), its later heartbeat/get_live_manifest calls used to be
    ignored forever, so it stayed uncounted -- and the buffer got torn
    down under it as soon as every other viewer stopped. Cost of the
    fix, until 0.8.16: a straggler heartbeat arriving after that viewer's
    own stop_buffer resurrected it, so the stop was not the last one and the
    buffer, with its provider connection, lived until the idle reaper ended it
    (the plugin integration run's `race` scenario failed about one run in
    four on it). stop_buffer now records the viewer as stopped
    (_record_stopped_viewer()), and a heartbeat for a viewer stopped less
    than _STOPPED_VIEWER_TTL_SECONDS ago is ignored, buffer-wide
    last_heartbeat included; a later start_buffer for that viewer clears it.
    A viewer the reaper pruned was never stopped, so it is still re-added.
    Pulled out specifically so it's unit-testable standalone; see
    tests/test_timeshift_buffer.py.

    Callers matter as much as this function: every write goes through
    _update_buffer_state(), whose compare-and-set refuses a state that
    changed since it was read, so a copy read earlier and held across
    real work in between (_get_live_manifest() can mean up to ~1,800
    stat() calls) is never written over a newer one; since 0.8.20 such a
    copy may be tried first (`initial`) and is re-read when refused.
    Real, confirmed race this closes: a
    concurrent start_buffer registering a new viewer in that gap had
    its registration silently overwritten once the expensive work
    finished and the stale, viewer-less copy got written back -- the
    "Concurrent viewers" bug (docs/TIMESHIFT.md) coming back through a
    race between two ordinary requests, not the already-fixed
    stop/reopen case that doc's own section covers."""
    if viewer_id and viewer_id not in state.get("viewers", []) and _was_stopped_recently(state, viewer_id, now):
        return state
    state["last_heartbeat"] = now
    if viewer_id:
        viewers = state.setdefault("viewers", [])
        if viewer_id not in viewers:
            viewers.append(viewer_id)
        known = state.setdefault("known_viewers", [])
        if viewer_id not in known:
            known.append(viewer_id)
        state.setdefault("viewer_heartbeats", {})[viewer_id] = now
    return state


# ---------------------------------------------------------------------------
# Idle reaper -- the one thing that actually needs a background loop, since
# nothing else ever stops a buffer once started. Leader-elected via Redis
# (SET NX with a TTL, renewed while alive) so only one worker process's
# thread is actually reaping at a time even though every worker loads this
# plugin module independently.
# ---------------------------------------------------------------------------


# How often a repeating reaper-tick failure is logged with its full traceback; the ticks in between
# are only counted. A Redis outage used to log a traceback every 15 s per worker, for as long as it
# lasted (found by the 2026-10-04 fifth hardening sweep).
_REAPER_ERROR_LOG_INTERVAL_SECONDS = 300


def _should_log_reaper_error(last_logged_at, now: float, interval: float = _REAPER_ERROR_LOG_INTERVAL_SECONDS) -> bool:
    """Whether a failed reaper tick at monotonic time `now` gets its full log entry: the first one, and
    then at most one per `interval`."""
    return last_logged_at is None or now - last_logged_at >= interval


class _LogThrottle:
    """The reaper's once-per-interval rule for a failure that repeats: for its failed ticks, one per channel whose share
    of a tick fails, and outside the reaper loop (the file server's handler threads share one, and every run() can hit
    the other). A failure with a different `key` (a new port or errno) is logged at once."""

    def __init__(self, interval: float = _REAPER_ERROR_LOG_INTERVAL_SECONDS, clock=time.monotonic):
        self._interval = interval
        self._clock = clock
        self._lock = threading.Lock()
        self._key = None
        self._logged_at = None
        self._suppressed = 0

    def check(self, key=None):
        """Returns (log, suppressed): whether this failure gets its full entry, and how many went unlogged before it."""
        with self._lock:
            now = self._clock()
            if key != self._key or _should_log_reaper_error(self._logged_at, now, self._interval):
                suppressed = self._suppressed
                self._key, self._logged_at, self._suppressed = key, now, 0
                return True, suppressed
            self._suppressed += 1
            return False, 0

    def reset(self) -> int:
        """After a success, so the next failure is logged at once. Returns how many failures went unlogged since the
        last report, for a caller that reports the recovery (the reaper's tick)."""
        with self._lock:
            suppressed = self._suppressed
            self._key, self._logged_at, self._suppressed = None, None, 0
            return suppressed


# Defined here, beside the interval they share, and looked up at call time by _resolve_and_authorize() and
# _create_http_server().
_token_lookup_log_throttle = _LogThrottle()
_bind_failure_log_throttle = _LogThrottle()

# A manifest that cannot be built, by channel (_answer_live_manifest_poll()). One per channel, as the reaper's are: with
# a shared one, only the first of several failing channels would ever be named.
_manifest_failure_log_throttles = {}


def _log_manifest_failure(channel_uuid, exc, logger) -> None:
    """Logs a failed manifest build with its traceback, once per interval while the same failure repeats. The addon
    takes the answer as "not ready" and asks again, ten times a second in a cold start's first seconds. Called while
    `exc` is being handled."""
    throttle = _manifest_failure_log_throttles.setdefault(channel_uuid, _LogThrottle())
    log, suppressed = throttle.check((type(exc), getattr(exc, "errno", None)))
    if log:
        logger.exception(
            "timeshift_buffer: manifest build failed for %s (%d similar failure(s) since the last report)",
            channel_uuid,
            suppressed,
        )


# ffmpeg's stdout and stderr go to <channel dir>/ffmpeg.log, opened in append mode and emptied only by a fresh
# start. At -loglevel warning a source that warns for every packet could add hundreds of megabytes a day to the
# Dispatcharr data volume (a suspicion of the 2026-10-04 third hardening sweep), so the reaper trims it.
_FFMPEG_LOG_MAX_BYTES = 16 * 1024 * 1024
_FFMPEG_LOG_KEEP_BYTES = 256 * 1024


def _cap_ffmpeg_log(channel_dir, max_bytes: int = _FFMPEG_LOG_MAX_BYTES, keep_bytes: int = _FFMPEG_LOG_KEEP_BYTES):
    """Trim ffmpeg.log in `channel_dir` to its last `keep_bytes` once it exceeds `max_bytes`. ffmpeg holds the file
    open with O_APPEND, so truncating in place is safe: its next write lands at the new end. A line or two written
    between the read and the truncate is lost, which is why this keeps the tail rather than starting empty (the
    last lines are what a "ffmpeg exited" error quotes). Returns True when it trimmed; never raises."""
    path = Path(channel_dir) / "ffmpeg.log"
    try:
        size = path.stat().st_size
        if size <= max_bytes:
            return False
        with open(path, "rb") as f:
            f.seek(max(0, size - keep_bytes))
            tail = f.read()
        nl = tail.find(b"\n")
        if 0 <= nl < len(tail) - 1:
            tail = tail[nl + 1 :]  # start on a whole line
        os.truncate(path, 0)
        with open(path, "ab") as f:
            f.write(b"[timeshift_buffer: ffmpeg.log exceeded %d bytes and was trimmed to its last lines]\n" % max_bytes)
            f.write(tail)
        return True
    except OSError:
        return False


def _reaper_tick_buffer(state: dict, uuid: str, idle_timeout: int, tracker, reaper_storage_path: str, logger) -> None:
    """One reaper tick's work on one buffer: trim its ffmpeg.log, delete its old segments, prune its stale viewers and
    tear it down once idle. The caller guards each call, so one buffer's failure does not stop the others."""
    # a state whose uuid is not usable as a path is the scrub's business, not this trim's. The buffer's
    # own storage path, not the current setting: after a change of the setting a running buffer's log
    # stays where it was started (the state keeps it for exactly that reason, see
    # _remove_channel_files()).
    with contextlib.suppress(ValueError, KeyError):
        _cap_ffmpeg_log(_channel_dir(state.get("storage_path") or reaper_storage_path, uuid))
    with contextlib.suppress(ValueError, KeyError):
        _sweep_stray_segments(state, logger)
    stale = _stale_viewers(state, uuid, idle_timeout, tracker)
    if stale:
        logger.info(
            "timeshift_buffer: pruned stale viewer(s) for channel %s (no heartbeat for %ds)",
            uuid,
            idle_timeout,
        )
        # Re-run the prune against a copy re-read right
        # before writing back, rather than the copy
        # _iter_buffer_states() read moments earlier --
        # narrows the same race _apply_heartbeat()'s own
        # comment describes: a concurrent start_buffer
        # registering a new viewer in this gap would
        # otherwise have its registration silently
        # overwritten by this stale write-back. A viewer
        # whose heartbeat moved since is kept.
        #
        # Dropping the last viewer does not end the buffer by itself: the buffer-wide check below does,
        # once segment reads stop too. A viewer whose API heartbeats fail (a 429, the addon skipping
        # one on an expired token) while its segment reads keep working is still watching, and the
        # addon relies on those reads alone to keep the buffer alive (DispatcharrClient.h,
        # SendTimeshiftHeartbeat()). Ending it here stopped such a buffer mid-playback (0.8.15).
        # Since 0.8.17 reads that name their viewer keep its own stamp fresh, so such a viewer is not
        # pruned while it reads; this still covers one that is paused (it fetches nothing) and a client
        # whose reads name nobody.
        _update_buffer_state(uuid, lambda fresh, gone=stale: fresh if _drop_stale_viewers(fresh, gone) else None)
    last_heartbeat = state.get("last_heartbeat", 0)
    buffer_age = tracker.age(("buffer", uuid), last_heartbeat)
    if buffer_age > idle_timeout:
        logger.info(
            "timeshift_buffer: reaping idle buffer for channel %s (no heartbeat for %ds)",
            uuid,
            int(buffer_age),
        )
        # Re-checked against the freshest state, atomically with the
        # stopping marker: a heartbeat that landed since this tick read
        # `state` (its value moved) means someone is watching after all.
        _teardown_buffer(
            state,
            logger,
            abort_if=lambda fresh, seen=last_heartbeat: fresh.get("last_heartbeat", 0) != seen,
        )


def _claim_reaper_leadership(client, my_token: str) -> bool:
    """Whether this reaper leads for the next _REDIS_LEADER_TTL, so that one worker's reaper does the shared work: it
    takes the lease when it is free and renews it when it already holds it (the lease names `my_token`)."""
    if client.set(_REDIS_LEADER_KEY, my_token, nx=True, ex=_REDIS_LEADER_TTL):
        return True
    if _decode_token(client.get(_REDIS_LEADER_KEY)) != my_token:
        return False
    client.expire(_REDIS_LEADER_KEY, _REDIS_LEADER_TTL)
    return True


def _reaper_loop(settings_getter, logger, stop_event: threading.Event, idle_tracker=None):
    my_token = f"{os.getpid()}:{time.time()}"
    tick_errors = _LogThrottle()
    # Idle ages are measured here, on this process's monotonic clock, from when each heartbeat value last CHANGED (see
    # _IdleTracker); the stamps are never subtracted from a wall clock. Only the elected reaper keeps it up to date.
    tracker = idle_tracker if idle_tracker is not None else _IdleTracker()
    # A buffer's failure within a tick, logged at most once per interval per channel while it repeats
    # (_reaper_tick_buffer()): one throttle shared by every channel named only the first failing one for as long as it
    # failed (found by the branch's review). A channel's throttle is dropped after a tick it gets through.
    buffer_errors = {}

    while not stop_event.is_set():
        try:
            # Fetched every tick, inside the try: a client taken once at thread start (and None, or a
            # connection that later died, for the rest of the worker's life) kept every later tick
            # failing, and since the thread stayed alive nothing ever restarted it -- no reaping or
            # scrubbing from that worker until Dispatcharr restarted.
            client = _redis()
            if client is None:
                raise RuntimeError("no Redis client available")
            stop_token = client.get(_REDIS_STOP_TOKEN_KEY)
            # Checked before leadership, so a worker that is not the leader stops too: its listener holds the
            # segment port either way. The http server and the adopted token are this module's own, so a reaper
            # left by an earlier import stops that import's listener, not the current one's.
            if _is_new_stop_token(stop_token, _adopted_stop_token) and _stop_for_stop_token(stop_token, logger):
                stop_event.set()
                _start_stop_sweep(settings_getter, logger)
                break
            settings_dict = settings_getter()
            # Every worker, leader or not: each has its own listener.
            _refresh_http_server(
                _setting(settings_dict, "storage_path"),
                _setting(settings_dict, "http_port"),
                logger,
                stop_event,
            )
            got_leadership = _claim_reaper_leadership(client, my_token)
            if not got_leadership:
                # A reaper that regains leadership later starts from a clean slate rather than from what it saw in an
                # earlier term (a buffer would otherwise be judged by a value remembered long ago).
                tracker.clear()
            if got_leadership:
                idle_timeout = _setting(settings_dict, "idle_timeout_seconds")
                reaper_storage_path = _setting(settings_dict, "storage_path")
                seen_keys = set()
                failed_now = set()
                for state in _iter_buffer_states():
                    uuid = state.get("channel_uuid")
                    if not uuid:
                        continue  # nothing to track or reap by; the scrub deals with such a leftover
                    seen_keys.add(("buffer", uuid))
                    # Each buffer on its own: a failure on one (a value of an odd type in its state, a Redis write that
                    # fails) used to end the whole tick there, so the buffers after it went without their idle check,
                    # their segment sweep and the orphan scrub below until a tick got through, and for good when the
                    # failure repeated. Since 0.8.19 the sweep is the only thing that deletes old segments (the
                    # segment muxer deletes none), so a buffer stuck that way would fill the disk (found by the
                    # segment-muxer branch's review).
                    try:
                        seen_keys.update(
                            ("viewer", uuid, v)
                            for v in state.get("viewers", [])
                            if v in state.get("viewer_heartbeats", {})
                        )
                        _reaper_tick_buffer(state, uuid, idle_timeout, tracker, reaper_storage_path, logger)
                    except Exception:
                        failed_now.add(uuid)
                        log, suppressed = buffer_errors.setdefault(uuid, _LogThrottle()).check()
                        if log:
                            logger.exception(
                                "timeshift_buffer: the reaper's work on channel %s failed; it goes on with the other "
                                "buffers (%d similar failure(s) since the last report)",
                                uuid,
                                suppressed,
                            )
                for recovered in set(buffer_errors) - failed_now:
                    del buffer_errors[recovered]
                tracker.retain(seen_keys)

                # Reconciles storage_path against Redis directly, catching
                # the class of leak the loop above structurally can't (see
                # _find_orphaned_channel_dirs' own comment) -- makes
                # scrub_orphaned_buffers a manual-cleanup convenience
                # rather than the only way this ever gets fixed. Same
                # min-age floor reasoning as that action's own default:
                # at least 5 minutes regardless of a shorter
                # idle_timeout_seconds, since there's no tracked state
                # here to double-check against before deleting.
                _scrub_orphaned_dirs(reaper_storage_path, max(idle_timeout, 300), logger)
            suppressed = tick_errors.reset()
            if suppressed:
                logger.info(
                    "timeshift_buffer: the reaper recovered after %d failed tick(s) whose errors were not logged",
                    suppressed,
                )
        except Exception:
            log, suppressed = tick_errors.check()
            if log:
                logger.exception(
                    "timeshift_buffer: reaper tick failed (%d similar failure(s) since the last report)",
                    suppressed,
                )

        stop_event.wait(15)


def _decode_token(value):
    return value.decode() if isinstance(value, bytes) else value


def _is_new_stop_token(current, adopted) -> bool:
    """Whether the stop token in Redis is one this worker has not adopted, i.e. a stop() since its last action. No
    token (never stopped, expired, or Redis flushed) stops nothing."""
    current = _decode_token(current)
    return current is not None and current != adopted


def _stop_for_stop_token(stop_token, logger) -> bool:
    """Stops this module's file server unless the worker adopted `stop_token` since the reaper read it. Re-checked
    under the server lock, which run()'s _ensure_http_server_running() takes after adopting: an action that adopted
    first keeps its listener, and one that adopts while this holds the lock finds the listener gone and starts it
    again, instead of relying on a listener this then stops."""
    with _http_server_lock:
        if not _is_new_stop_token(stop_token, _adopted_stop_token):
            return False
        logger.info(
            "timeshift_buffer: the plugin was disabled or deleted in another worker; stopping this worker's file "
            "server and reaper"
        )
        _stop_http_server_locked(logger)
        return True


# How long, and how often, a worker looks for buffers a disable or delete left running (_sweep_after_stop()). It can
# start before stop() has deleted any state, and stop() takes its time with several large buffers, so one look is not
# enough; nothing depends on the exact figures.
_STOP_SWEEP_SECONDS = 60
_STOP_SWEEP_INTERVAL_SECONDS = 5


def _start_stop_sweep(settings_getter, logger, first_look_after=0) -> None:
    """Runs _sweep_after_stop() on a thread of its own. Not on the reaper's, which must be gone by the time an action of
    a re-enabled plugin looks for it: _ensure_reaper_running() starts none while the old one is alive."""
    threading.Thread(
        target=_sweep_after_stop,
        args=(settings_getter, logger, first_look_after),
        name="timeshift_buffer_stop_sweep",
        daemon=True,
    ).start()


def _record_stopped_storage_paths(logger) -> None:
    """stop()'s note of where its buffers write, before it deletes the states, the only other place that says so: a
    buffer started before the Storage path setting was changed keeps its old path, and _sweep_after_stop() looked only
    under the current one. Paths are added, not replaced: an earlier stop's sweep may still need its own."""
    try:
        paths = {state.get("storage_path") for state in _iter_buffer_states()}
        paths = sorted(path for path in paths if isinstance(path, str) and path)
        if paths:
            client = _redis()
            client.sadd(_REDIS_STOPPED_PATHS_KEY, *paths)
            client.expire(_REDIS_STOPPED_PATHS_KEY, _REDIS_STOP_TOKEN_TTL)
    except Exception:
        logger.exception(
            "timeshift_buffer: couldn't record the storage paths of the buffers being stopped; on a modular install "
            "one started before Storage path was changed may keep running"
        )


def _stopped_storage_paths(settings_getter) -> list:
    """Where _sweep_after_stop() looks: the current Storage path, then any other a stop recorded."""
    current = _setting(settings_getter(), "storage_path")
    recorded = {_decode_token(path) for path in _redis().smembers(_REDIS_STOPPED_PATHS_KEY)}
    return [current, *sorted(recorded - {current})]


def _sweep_after_stop(settings_getter, logger, first_look_after=0) -> None:
    """Ends the buffers a disable or delete could not. Dispatcharr calls stop() in the web process, and on a modular
    install (web and Celery in containers of their own) the ffmpegs run where actions do, in the Celery container:
    stop() deletes the state, but finds no such pid, and may not remove the files either (Dispatcharr 0.35 runs Celery
    as root and the web workers as an unprivileged user). ffmpeg then kept the provider connection and wrote segments
    nothing trims, for as long as the plugin stayed disabled (confirmed live, docs/TIMESHIFT.md, "A disable on a modular
    install (0.8.23)"). Every worker does this, since each only sees that the plugin was stopped, not where. On a
    single container stop() has done it all and the first look finds nothing."""
    time.sleep(first_look_after)
    deadline = time.monotonic() + _STOP_SWEEP_SECONDS
    given_up = set()
    errors = _LogThrottle()
    path_errors = {}  # one each: a shared throttle takes two failing paths in turn for a new failure every time
    while True:
        left = False
        try:
            storage_paths = _stopped_storage_paths(settings_getter)
        except Exception:
            left, storage_paths = True, []
            if errors.check()[0]:
                logger.exception("timeshift_buffer: couldn't tell where to look for buffers the plugin's stop left")
        for storage_path in storage_paths:
            # Each on its own: an old path that cannot be listed any more must not hide the others.
            try:
                left = _end_untracked_buffers(storage_path, given_up, logger) or left
            except Exception:
                left = True
                if path_errors.setdefault(storage_path, _LogThrottle()).check()[0]:
                    logger.exception("timeshift_buffer: couldn't look for buffers left running by the plugin's stop")
        if not left or time.monotonic() >= deadline:
            return
        time.sleep(_STOP_SWEEP_INTERVAL_SECONDS)


def _state_is_of_another_directory(state: dict, entry: Path) -> bool:
    """Whether a channel's state belongs to a buffer other than the one in `entry`: the channel was started again in a
    new storage path after a stop left `entry`'s ffmpeg running in an old one. Compared as directories, not as text, and
    by the ffmpeg too, since a wrong yes ends the buffer someone is watching: anything unclear is a no."""
    owner = _read_owner_file(entry)
    if owner is None or not state.get("pid") or owner["pid"] == state["pid"]:
        return False
    try:
        return not os.path.samefile(_channel_dir(state["storage_path"], entry.name), entry)
    except (KeyError, TypeError, ValueError, OSError):
        return False


def _end_untracked_buffers(storage_path: str, given_up: set, logger) -> bool:
    """Stops every ffmpeg that runs here for a buffer without Redis state, and removes its files. Returns whether
    another look is worth it: such a buffer still has state (stop() has not got to it, or it was started since by a
    re-enabled plugin, which this must not touch), its start lock is taken, or a removal may still be in progress.

    Only where the ffmpeg its owner file names is alive in this container. No state here proves nothing about a
    directory whose ffmpeg is not: another Dispatcharr in a container of its own may share the storage path and be
    playing from it (found by the branch's review). Such a directory is the orphan scrub's, which goes by how long it
    has been idle.

    State counts only for the directory it is about (_state_is_of_another_directory()): the channel someone watched is
    the first to be opened again after a quick disable and re-enable, and that new buffer's state hid the old one.

    No minimum age, unlike that scrub: a start and a restart hold the channel's lock from before they create or take
    over the directory until its state is written, so under the lock no state means nobody's."""
    root = Path(storage_path)
    if not root.is_dir():
        return False

    def tracked(entry):
        try:
            state = _get_buffer_state(entry.name)
        except ValueError:
            return True  # unreadable, so unknown: left to its TTL, as the orphan scrub does
        return state is not None and not _state_is_of_another_directory(state, entry)

    left = False
    with _deferred_removals(logger):
        for entry in list(root.iterdir()):
            if _is_tombstone_name(entry.name):
                if entry.name not in given_up:
                    left = _end_tombstone(entry, given_up, logger) or left
                continue
            if not _is_canonical_uuid(entry.name) or _read_owner_file(entry) is None:
                continue
            # Before the ffmpeg is looked for: a poll may be replacing one that exited, and stop() then deletes the
            # state under the new one.
            if tracked(entry):
                left = True
                continue
            if _live_owner(entry) is None:
                continue
            with _start_lock(entry.name) as token:
                if token is None or tracked(entry):
                    left = True
                    continue
                if _reap_untracked_ffmpeg(entry, logger) and _move_aside_and_remove(entry, logger):
                    logger.info(
                        "timeshift_buffer: removed the buffer of channel %s, left behind when the plugin was disabled "
                        "or deleted",
                        entry.name,
                    )
    return left


# A removal in progress keeps changing its directory (_scrub_tombstones()), so one untouched this long is most likely
# not in progress. If it is (a rename leaves the directory's own mtime alone), two removals of one tombstone do no harm.
_TOMBSTONE_IDLE_SECONDS = 10


def _end_tombstone(entry: Path, given_up: set, logger) -> bool:
    """A buffer directory stop() renamed but could not empty: it may write to the storage folder (created by the web
    workers before Dispatcharr 0.34, say) and not to the channel's, which is root's. The segment muxer exits by itself
    then, the hls fallback does not (ffmpeg 6.1.1). Never a wanted buffer, so no lock. Returns whether to look again."""
    if _read_owner_file(entry) is None:
        return False  # being removed, or not left by a buffer: the orphan scrub's
    if not _reap_untracked_ffmpeg(entry, logger):
        try:
            if time.time() - entry.stat().st_mtime < _TOMBSTONE_IDLE_SECONDS:
                return True
        except OSError:
            return False
    given_up.add(entry.name)  # once: a removal that fails here fails again
    if _remove_tree(entry, logger):
        logger.info("timeshift_buffer: removed %s, which the plugin's stop could not empty", entry)
    return False


def _mark_plugin_stopped(reason, logger) -> None:
    """Tells the other workers' reapers that the plugin was disabled or deleted (see _REDIS_STOP_TOKEN_KEY). Best
    effort: with Redis unreachable they keep running until Dispatcharr restarts, as before 0.8.19."""
    try:
        _redis().set(_REDIS_STOP_TOKEN_KEY, f"{reason}:{uuid.uuid4().hex}", ex=_REDIS_STOP_TOKEN_TTL)
    except Exception:
        logger.exception(
            "timeshift_buffer: couldn't tell the other workers the plugin stopped; their file servers and reapers "
            "keep running until Dispatcharr restarts"
        )


_adopt_failures = _LogThrottle()


def _adopt_stop_token(logger) -> None:
    """Every run() (one GET), so that a worker whose reaper was still alive across a quick disable and re-enable takes
    the new token on its first action and its reaper does not then stop the listener that action relied on. Adopting
    only in this worker is the point: an action that raced a disable keeps at most its own worker running. On a
    failure the previous token is kept, so the reaper may stop this worker's threads and the next run() restarts
    them.

    A token new to this worker is also a stop whose leftovers its reaper will now never sweep for
    (_sweep_after_stop()), so that starts here. A quick disable and re-enable always comes this way in the worker of the
    first action after it: Dispatcharr has re-imported the plugin, and _stop_orphaned_threads() ended the reaper that
    would have seen the token (seen live). A little later, not to take a channel's start lock from the very action that
    is starting it, which stops that channel's leftover itself where both are in the same storage path."""
    global _adopted_stop_token
    try:
        token = _decode_token(_redis().get(_REDIS_STOP_TOKEN_KEY))
        if _is_new_stop_token(token, _adopted_stop_token):
            _start_stop_sweep(_route_settings, logger, _STOP_SWEEP_INTERVAL_SECONDS)
        _adopted_stop_token = token
        _adopt_failures.reset()
    except Exception:
        log, suppressed = _adopt_failures.check()
        if log:
            logger.exception(
                "timeshift_buffer: couldn't read the plugin's stop token (%d similar failure(s) since the last report)",
                suppressed,
            )


def _stopped_since_adopted() -> bool:
    """Whether the plugin was disabled or deleted since this worker last adopted the stop token, so that its reaper
    stops (or has stopped) at its next tick. Asked twice: a read that fails once, right after the state write
    succeeded, is most likely a blip, and the reaper reads the token again at its next tick, so a start that kept its
    buffer on one failed read could still lose its reaper (found by the branch's review). False when neither read
    works, which leaves that case open only while Redis stays unreadable, when the reaper cannot stop either."""
    for _attempt in range(2):
        try:
            return _is_new_stop_token(_redis().get(_REDIS_STOP_TOKEN_KEY), _adopted_stop_token)
        except Exception:
            continue
    return False


_orphans_swept = False


def _stop_orphaned_threads(logger):
    """Stops the file-server and reaper threads an EARLIER import of this
    module left running in this process, once per import.

    Dispatcharr reloads plugins by dropping a plugin's modules from
    sys.modules and importing them afresh -- on any plugin install, enable,
    disable or delete, for every enabled plugin -- and does not call the old
    module's stop() first, except in the one worker that handled that request.
    _http_server/_reaper_thread/_latest_settings_dict are plain module globals,
    so the fresh import starts with None/{} and no reference to what the old
    copy started; _ensure_http_server_running()/_ensure_reaper_running() then
    start a second listener (which SO_REUSEPORT lets bind beside the first) and
    a second reaper. The old listener kept answering segment requests from its
    own stale storage_path, split from the new one by the kernel; the old
    reaper kept reading its own frozen settings and, whenever it held Redis
    leadership, reaping and scrubbing by them (docs/OPEN_ITEMS.md).

    The threads themselves survive the reload, so they are found by name in
    threading.enumerate() and stopped through handles attached to them at
    creation (`tsb_server`, `tsb_stop_event`). Threads started by a version of
    this plugin that predates those handles can't be stopped this way -- only a
    Dispatcharr restart clears them -- and are reported once instead.

    Run once per import of this module (every worker imports it separately):
    nothing new can be orphaned afterwards except by another reload, which
    produces a new import of its own."""
    global _orphans_swept
    if _orphans_swept:
        return
    _orphans_swept = True
    unstoppable = 0
    # The reapers first, then the listeners from a fresh enumerate(): an earlier import's reaper can restart its
    # listener (_refresh_http_server()), and one it bound before its event was set must be in the list below.
    for thread in threading.enumerate():
        if thread.name == _REAPER_THREAD_NAME and thread is not _reaper_thread:
            stop_event = getattr(thread, "tsb_stop_event", None)
            if stop_event is None:
                unstoppable += 1
                continue
            stop_event.set()
            logger.info("timeshift_buffer: stopped a reaper left running by an earlier load of this plugin")
    for thread in threading.enumerate():
        if thread.name == _HTTP_THREAD_NAME and thread is not _http_server_thread:
            server = getattr(thread, "tsb_server", None)
            if server is None:
                unstoppable += 1
                continue
            try:
                server.shutdown()
                server.server_close()
                logger.info("timeshift_buffer: stopped a file server left running by an earlier load of this plugin")
            except Exception:
                logger.exception("timeshift_buffer: couldn't stop an orphaned file server")
    if unstoppable:
        logger.warning(
            "timeshift_buffer: %d file server/reaper thread(s) from an older version of this plugin are still "
            "running in this worker and can't be stopped from here -- they go away on the next Dispatcharr restart",
            unstoppable,
        )


def _ensure_reaper_running(settings_dict, logger):
    global _reaper_thread, _reaper_stop_event, _latest_settings_dict
    # Real, confirmed bug this fixes (found via a project-wide review):
    # this function only actually starts the thread on the very first
    # call -- every run() after that still built a fresh
    # `lambda: settings_dict` closure over *that* call's own dict, but it
    # was simply discarded by the early-return below, so the reaper kept
    # reading whichever settings_dict object happened to exist at the
    # moment it first started, forever. A later change to
    # idle_timeout_seconds/storage_path in Dispatcharr's own Plugin
    # Settings UI never reached the reaper thread until the worker
    # process itself restarted. Updating this module-level global on
    # every call, unconditionally (not just the first), and having the
    # reaper's getter read it (now as _route_settings()'s fallback)
    # rather than close over a specific call's dict, is what lets a later
    # run() call's settings reach it.
    _latest_settings_dict = settings_dict
    # Check-then-start under a lock: two run() calls landing together on a fresh
    # worker would both pass the check, and the second overwrote
    # _reaper_stop_event, leaving the first thread with no way to be stopped.
    with _reaper_lock:
        if _reaper_thread is not None and _reaper_thread.is_alive():
            return
        _reaper_stop_event = threading.Event()
        _reaper_thread = threading.Thread(
            target=_reaper_loop,
            # The latest action's settings in any process, not this one's: leadership is sticky and actions are rare
            # since the addon polls the manifest route, so the elected reaper kept an old idle_timeout_seconds and
            # scrubbed the old storage_path until its own process ran an action (2026-11-21 sweep).
            args=(_route_settings, logger, _reaper_stop_event),
            name=_REAPER_THREAD_NAME,
            daemon=True,
        )
        _reaper_thread.tsb_stop_event = _reaper_stop_event  # see _stop_orphaned_threads()
        _reaper_thread.start()


# ---------------------------------------------------------------------------
# Plugin class
# ---------------------------------------------------------------------------


def _manifest_route_fields(channel_uuid: str) -> dict:
    """Where a client polls the manifest outside Dispatcharr's task queue (_MANIFEST_ROUTE_NAME's comment), in the
    manifest answer and in start_buffer's. start_buffer carries them so the cold start's polls ("not ready" until the
    first segment closes) can go to the route too: they were the last per-start `run/` calls left besides the start and
    the stop, each one feeding Dispatcharr 0.34's per-action connection leak."""
    return {"segment_route_prefix": f"/{channel_uuid}/", "manifest_route_name": _MANIFEST_ROUTE_NAME}


class Plugin:
    name = "Timeshift Buffer"
    version = "0.8.25"
    description = (
        "Server-side rolling live-TV buffer per channel, so clients can "
        "pause/rewind live playback without a local on-device buffer."
    )
    author = "BruiserBrody17"
    help_url = (
        "https://github.com/BruiserBrody17/pvr.dispatcharr-unofficial/tree/Omega/dispatcharr-plugin/timeshift_buffer"
    )

    # The single source of truth for fields/actions: this plugin's plugin.json
    # carries none (Plugins.md's Quick Start example duplicates them there) and
    # declares no manifest_version, so it is a version-0 manifest and a loaded
    # plugin shows what this class declares. Tested directly on a pre-0.34
    # server: stripping fields/actions out of plugin.json left an identical
    # listing. Dispatcharr 0.34's loader (apps/plugins/loader.py) does read
    # plugin.json's copies: for a disabled or unloadable plugin's placeholder,
    # as a fallback when the class has none, and, for a manifest_version 2
    # plugin, as the authority for actions over the class's. Moving to
    # manifest_version 2 means declaring every action in plugin.json.
    fields = [
        {
            "id": "about",
            "label": "About",
            "type": "info",
            "description": (
                "Buffers are started and stopped by a client such as the pvr.dispatcharr-unofficial Kodi addon. "
                "The actions are for testing and cleanup."
            ),
        },
        {
            "id": "storage_path",
            "label": "Buffer storage path",
            "type": "string",
            "default": _SETTING_SPECS["storage_path"][1],
            "help_text": (
                "Folder inside the container where buffers are written. Needs free space for every buffered "
                "channel: about 9 GB each at 10 Mbit/s with the default 60 minutes."
            ),
        },
        {
            "id": "buffer_minutes",
            "label": "Buffer length (minutes)",
            "type": "number",
            "default": _SETTING_SPECS["buffer_minutes"][1],
            "help_text": (
                "How far back a viewer can rewind. At most 1440. A buffer holds at most 7200 segments, so above "
                "240 minutes raise Segment length too (a day needs 12-second segments)."
            ),
        },
        {
            "id": "segment_seconds",
            "label": "Segment length (seconds)",
            "type": "number",
            "default": _SETTING_SPECS["segment_seconds"][1],
            "help_text": (
                "Length of each buffer file. Shorter starts a channel faster and closer to live; longer allows a "
                "longer buffer. At most 20."
            ),
        },
        {
            "id": "idle_timeout_seconds",
            "label": "Idle timeout (seconds)",
            "type": "number",
            "default": _SETTING_SPECS["idle_timeout_seconds"][1],
            "help_text": (
                "Stops a buffer when its client vanishes without stopping it (a crash, a network drop); a normal "
                "stop ends it at once. Short values free a provider stream slot sooner. At most 300."
            ),
        },
        {
            "id": "max_concurrent_buffers",
            "label": "Max concurrent channel buffers",
            "type": "number",
            "default": _SETTING_SPECS["max_concurrent_buffers"][1],
            "help_text": (
                "Safety cap -- each active buffer is a real ffmpeg process plus continuous disk writes. At most 64."
            ),
        },
        {
            "id": "internal_base_url",
            "label": "Internal base URL",
            "type": "string",
            "default": _SETTING_SPECS["internal_base_url"][1],
            "help_text": (
                "How the plugin reaches Dispatcharr from inside its container. Left at this default, the port "
                "follows DISPATCHARR_PORT and a modular install uses the web container (usually http://web:9191); "
                "anything else entered here is used as it is. Don't put a username or password in it."
            ),
        },
        {
            "id": "http_port",
            "label": "Buffer server port",
            "type": "number",
            "default": _SETTING_SPECS["http_port"][1],
            "help_text": (
                "Port of the plugin's own file server, which clients read the buffer from; every request needs "
                "that buffer's access token. Publish the same port in your container config, as 9191 is (on a "
                "modular install, on the Celery container)."
            ),
        },
        {
            "id": "test_channel_uuid",
            "label": "Test channel UUID",
            "type": "string",
            "default": "",
            "help_text": "Channel the test actions use. Clients pass their own channel and ignore this.",
        },
    ]

    # What a client passes (the descriptions below are for the admin page, so they leave it out):
    # - start_buffer, stop_buffer, heartbeat, get_live_manifest: channel_uuid (required; run from the page, the Test
    #   channel UUID setting stands in) and an optional viewer_id; get_live_manifest also takes the access_token
    #   start_buffer returned.
    # - heartbeat: any file fetch refreshes the buffer-wide idle timeout; viewer_id (here, or as a query parameter on
    #   a file fetch) also refreshes that viewer's own last-seen time, which lets stop_buffer tell a viewer still
    #   watching from one that crashed (_stale_viewers). A client using viewer_id should send it well inside
    #   idle_timeout_seconds, including while paused, when it fetches nothing.
    # - get_live_manifest: the buffer's listed segments (file names, sequence numbers, byte sizes, durations), which
    #   the addon reads as one seekable byte stream with Range reads instead of ffmpegdirect's HLS seeking
    #   (docs/TIMESHIFT.md). The buffer must already be running.
    actions = [
        {
            "id": "start_buffer",
            "label": "Start Buffer (manual test)",
            "description": "Starts a buffer for the test channel and shows a playlist URL to try.",
            "button_label": "Start Test Buffer",
        },
        {
            "id": "stop_buffer",
            "label": "Stop Buffer",
            "description": "Stops the test channel's buffer and deletes its files.",
            "button_label": "Stop Test Buffer",
            "confirm": {
                "required": True,
                "title": "Stop buffer?",
                "message": "This ends the rolling buffer for the given channel and deletes its segment files.",
            },
        },
        {
            "id": "heartbeat",
            "label": "Heartbeat",
            "description": "Refreshes the test channel's idle timeout. Clients send it themselves.",
        },
        {
            "id": "get_live_manifest",
            "label": "Get Live Manifest (manual test)",
            "description": "Shows how many segments and seconds the test channel's buffer holds.",
            "button_label": "Get Test Manifest",
        },
        {
            "id": "list_buffers",
            "label": "List Active Buffers",
            "description": "Lists every running buffer with its viewer count and age.",
            "button_label": "Refresh List",
        },
        {
            "id": "stop_all",
            "label": "Stop All Buffers",
            "description": "Emergency cleanup: stops every active buffer and removes all segment files.",
            "button_label": "Stop Everything",
            "button_variant": "filled",
            "button_color": "red",
            "confirm": {
                "required": True,
                "title": "Stop all buffers?",
                "message": "This ends every active rolling buffer right now, for every channel and "
                "every viewer currently using one.",
            },
        },
        {
            "id": "scrub_orphaned_buffers",
            "label": "Scrub Orphaned Buffer Directories",
            "description": (
                "Deletes leftover buffer folders that no running buffer owns and that have been idle for at least "
                "five minutes. The plugin also does this by itself."
            ),
            "button_label": "Scrub Now",
            "confirm": {
                "required": True,
                "title": "Scrub orphaned directories?",
                "message": "Permanently deletes any buffer folder under the Buffer storage path with no "
                "matching tracked state and no recent activity. Does not touch anything currently "
                "active.",
            },
        },
    ]

    def run(self, action: str, params: dict, context: dict):
        settings_dict = context.get("settings", {})
        logger = context.get("logger")
        # Dispatcharr passes any truthy params through unchanged (`params or {}`), so a list, string or number reached
        # every params.get() below as an AttributeError traceback (found by the fuzz sweep, FUZ-2).
        if not isinstance(params, dict):
            params = {}

        storage_path = _setting(settings_dict, "storage_path")
        # Best-effort only -- a storage_path that can't be created (permission
        # denied, a read-only mount, or a path whose leaf already exists as a
        # plain file, which raises FileExistsError even with exist_ok=True)
        # used to raise here unguarded, before action dispatch and before
        # _ensure_reaper_running() ever got a chance to start a fresh worker's
        # reaper -- failing every action, including stop_all/stop_buffer/
        # list_buffers, none of which actually need storage_path to exist.
        # Same bug class as the earlier _int_setting()/_str_setting() fixes:
        # a bad setting disabling exactly the actions needed to recover. The
        # HTTP server binding itself doesn't need this directory either (it
        # resolves a path under storage_path per request, not at bind time),
        # and _start_ffmpeg() already creates the full channel-directory tree
        # (parents=True) when a buffer actually starts, so this was always
        # redundant for the one path that genuinely needs it.
        try:
            Path(storage_path).mkdir(parents=True, exist_ok=True)
        except OSError as exc:
            if logger:
                logger.warning("timeshift_buffer: couldn't create storage_path %s: %s", storage_path, exc)
        _stop_orphaned_threads(logger)
        # Before either thread is ensured: a reaper this starts must not find a token its worker has not adopted.
        _adopt_stop_token(logger)
        _publish_settings(settings_dict)
        _ensure_http_server_running(storage_path, _setting(settings_dict, "http_port"), logger)
        _ensure_reaper_running(settings_dict, logger)

        # Kodi waits for a stop before it opens the next channel, and for a start, and a large buffer takes seconds to
        # delete (0.25 ms a file). With the directory renamed, the state gone and ffmpeg stopped, nothing depends on it.
        # Not the scrub: it reports what it removed, and would find its own renamed directories as leftovers.
        if action != "scrub_orphaned_buffers":
            with _deferred_removals(logger, in_background=True):
                return self._run_action(action, params, settings_dict, logger)
        return self._run_action(action, params, settings_dict, logger)

    def _run_action(self, action, params, settings_dict, logger):
        if action == "start_buffer":
            return self._start_buffer(params, settings_dict, logger)
        if action == "stop_buffer":
            return self._stop_buffer(params, settings_dict, logger)
        if action == "heartbeat":
            return self._heartbeat(params, settings_dict, logger)
        if action == "get_live_manifest":
            return self._get_live_manifest_action(params, settings_dict, logger)
        if action == "list_buffers":
            return self._list_buffers()
        if action == "stop_all":
            return self._stop_all(logger)
        if action == "scrub_orphaned_buffers":
            return self._scrub_orphaned_buffers(settings_dict, logger)

        return {"status": "error", "message": f"Unknown action: {action}"}

    def stop(self, context: dict):
        """Called when the plugin is disabled, deleted, or reloaded."""
        logger = context.get("logger")
        if _reaper_stop_event is not None:
            _reaper_stop_event.set()
        # Real, confirmed bug found via a project-wide review (a 41st-pass
        # audit, 2026-09-27), fixed here, not reproduced live: Dispatcharr's
        # own PluginReloadAPIView (apps/plugins/api_views.py) calls
        # stop_all_plugins(reason="reload") -- fired by the Plugins page's
        # own "Reload" button AND its "refresh all repos" button, neither
        # of which implies any intent to touch this plugin's own buffers --
        # before disable() sets reason="disable" and delete() sets
        # reason="delete" (PluginManager.stop_plugin(),
        # apps/plugins/loader.py). Tearing down every live buffer on a
        # plain reload (this addon's own get_live_manifest then reports
        # fatal: true, ending playback server-wide for every viewer with
        # server-side timeshift active) was never actually intended by
        # this stop() -- only disabling or deleting the plugin should ever
        # destroy real, running buffers and their Redis state.
        #
        # Checks for "reload" specifically rather than gating on
        # "disable"/"delete" the other way around: every real production
        # call site always passes an explicit reason (confirmed against
        # Dispatcharr's own real current upstream source: "disable",
        # "delete", "reload" and, in 0.34.1, "capability_update_denied",
        # which disables the plugin and so gets the full teardown here;
        # only its own unit tests pass others, e.g. "shutdown"), but stop() may
        # still be invoked with no reason at all by something this plugin
        # doesn't control -- defaulting an unrecognized/missing reason to
        # the full, safe teardown (this function's own prior behavior)
        # rather than silently skipping it is the conservative choice.
        reason = context.get("reason")
        tearing_down = reason != "reload"
        try:
            if tearing_down:
                # Before the token, which is what sends the other workers looking there.
                _record_stopped_storage_paths(logger)
                # First, so the other workers' reapers stop reaping and scrubbing while this one tears down.
                _mark_plugin_stopped(reason, logger)
                self._stop_all(logger)
                # Also scrub anything already-orphaned at the moment of
                # teardown -- _stop_all() above only touches what's still
                # Redis-tracked, so without this a disable/delete would leave
                # existing orphans behind rather than actually cleaning
                # storage_path out.
                self._scrub_orphaned_buffers(context.get("settings", {}), logger)
        finally:
            # Always, also when Redis is unreachable and the teardown above raised: the listener of a plugin that was
            # just disabled or deleted must not stay bound in this worker until Dispatcharr restarts.
            _stop_http_server(logger)
            if tearing_down:
                # Again, last: Dispatcharr commits the disable only after stop() returns, so an action in any worker
                # (this one included, whose reaper stop() ended) can run during the teardown above and adopt the first
                # token. This one stops those workers too; what is left is the gap to Dispatcharr's commit.
                _mark_plugin_stopped(reason, logger)
        if tearing_down:
            # And the buffers once more, after that token: a start_buffer that adopted the first token and registered
            # its buffer after the scan above loses its worker's reaper to the second token, and since 0.8.19 nothing
            # else deletes its old segments, so it filled the disk until Dispatcharr restarted (2026-11-21 sweep). A
            # start that registers after this scan either adopted the second token, so its reaper lives, or finds the
            # token changed and stops its own buffer (_stopped_since_adopted() in _start_buffer_locked()). No second
            # scrub: it removes nothing younger than five minutes.
            self._stop_all(logger)

    # -- action implementations --------------------------------------------
    #
    # Dispatcharr's plugin action buttons (per Plugins.md) don't support
    # entering a parameter at click-time -- clicking one just calls
    # run(action, {}, context) with params empty. That's fine for the real
    # integration (a REST caller supplies params directly), but it means a
    # human manually testing via the Plugins page has no way to type in a
    # channel_uuid before pressing "Start Test Buffer". _resolve_channel_uuid
    # falls back to the test_channel_uuid setting field for that case, so
    # manual testing is: paste a UUID into that field, save settings, then
    # use the buttons (which will act on whatever's currently saved there).

    @staticmethod
    def _resolve_channel_uuid(params, settings_dict):
        raw = params.get("channel_uuid") or settings_dict.get("test_channel_uuid")
        if not raw:
            return None
        # Rejects anything that isn't a real UUID before it ever reaches
        # _channel_dir() -- every action below treats a None return here
        # identically to a missing channel_uuid (their existing "channel_uuid
        # is required" check), so a caller-supplied value like
        # "../recordings" is refused with the same ordinary error response
        # rather than being used to build a filesystem path. Dispatcharr's
        # own channel uuid field is a real UUID, so a non-UUID-shaped value
        # has no legitimate reason to reach here at all.
        try:
            # str(uuid.UUID(...)), not the caller-supplied `raw` itself:
            # uuid.UUID() is deliberately lenient (accepts uppercase,
            # {braced}, urn:uuid:-prefixed, and hyphen-less forms, same
            # looseness _is_canonical_uuid() -- plugin.py's own reaper
            # check -- was tightened against). Returning `raw` verbatim
            # meant the same real channel could resolve to a different
            # _channel_dir() path / Redis key depending on which
            # equivalent-but-differently-formatted UUID string happened
            # to be supplied, fragmenting one channel's buffer state
            # across multiple, independently max_concurrent_buffers-
            # counted "channels". The real addon always sends canonical
            # lowercase, so this is hardening (a manual test via the
            # test_channel_uuid setting field is the only realistic way
            # to supply a non-canonical form) rather than a live-
            # triggered bug -- found via a project-wide review.
            #
            # .strip() first: a value pasted into the test_channel_uuid
            # setting field routinely carries a trailing newline or space,
            # which uuid.UUID() rejects, and the caller then reported it as
            # "channel_uuid is required" -- a message that points away from
            # the real problem. A whitespace-only value strips to empty and
            # is refused the same way.
            return str(uuid.UUID(str(raw).strip()))
        except (ValueError, AttributeError, TypeError):
            return None

    @staticmethod
    def _manual_test_hint(params, http_port, playlist_route, access_token):
        """Where to fetch the playlist for the Plugins page's "Start Test Buffer" button, which is
        the only caller with empty params (it falls back to test_channel_uuid): the file server
        answers 403 to any request without the buffer's own token, and the page only shows the
        message, so without this a person following the README's manual check always got a 403 and
        concluded the plugin was broken. An API caller (the addon) supplies channel_uuid itself, gets
        the token as a field already, and its message is logged, so it never carries the token."""
        if params.get("channel_uuid") or not access_token:
            return ""
        return f" -- test with http://<dispatcharr-host>:{http_port}{playlist_route}?token={access_token}"

    def _start_buffer(self, params, settings_dict, logger):
        channel_uuid = self._resolve_channel_uuid(params, settings_dict)
        if not channel_uuid:
            return {
                "status": "error",
                "message": "channel_uuid is required (pass it as a param, or paste one into "
                "the test_channel_uuid setting for manual testing)",
            }

        # Per-channel lock around the whole classify-then-spawn sequence
        # in _start_buffer_locked() below -- see
        # _acquire_start_buffer_lock()'s own comment for the
        # real, live-confirmed race this closes (two near-simultaneous
        # callers each spawning their own ffmpeg process, one left
        # permanently orphaned). Fails fast with the same `retryable`
        # convention the "stopping" case below already uses, rather than
        # blocking -- the lock's own short TTL already guarantees
        # whichever caller loses only waits briefly either way, and a
        # blocking wait here would risk this request itself timing out
        # instead of a quick, clean "try again shortly". The directories a
        # dead, stale-config or leftover buffer leaves are only moved aside
        # under it, and removed after the release (_deferred_removals()).
        with _deferred_removals(logger), _start_lock(channel_uuid) as lock_token:
            if lock_token is None:
                return {
                    "status": "error",
                    "retryable": True,
                    "message": "Another start_buffer call for this channel is already in progress -- retry in a moment",
                }
            return self._start_buffer_locked(channel_uuid, lock_token, params, settings_dict, logger)

    def _start_buffer_locked(self, channel_uuid, lock_token, params, settings_dict, logger):
        """The actual classify-then-spawn logic, unchanged from before
        the locking fix above -- split out specifically so it stays
        directly unit-testable (existing tests call it via
        Plugin.run()'s own start_buffer dispatch, same as before; the
        lock itself is exercised by its own dedicated tests instead of
        needing every one of these to also mock Redis lock acquisition).
        Only ever called while _start_buffer() above already holds this
        channel's own lock -- never call this directly outside that."""
        # Registers this caller as one of the buffer's viewers (a plain
        # list, not a set -- state is round-tripped through Redis as JSON,
        # which has no native set type). Optional and best-effort: a caller
        # that doesn't pass one (an older addon version, or a manual click
        # of this plugin's own "Start Test Buffer" button, which calls
        # run() with empty params) just doesn't participate in reference
        # counting -- see _stop_buffer()'s own comment for exactly what
        # that degrades to.
        viewer_id = _resolve_viewer_id(params)
        kodi_version = _resolve_kodi_version(params)

        existing = _get_buffer_state(channel_uuid)
        is_alive = _is_process_alive(existing.get("pid"), existing.get("pid_start_ticks")) if existing else False
        # Read here (not just inside _start_ffmpeg(), which only runs on a
        # genuinely fresh start) so a config-mismatch reattach can be
        # detected before deciding whether to reuse this buffer at all --
        # see _classify_existing_buffer()'s own "stale_config" comment.
        current_http_port = _setting(settings_dict, "http_port")
        current_storage_path = _setting(settings_dict, "storage_path")
        classification = _classify_existing_buffer(
            existing,
            is_alive,
            expected_http_port=current_http_port,
            expected_storage_path=current_storage_path,
        )

        # A teardown is already in flight for this channel (see
        # _classify_existing_buffer()'s own "stopping" case) -- neither
        # reattaching to it nor starting a fresh duplicate is safe while
        # that's happening. Ask the caller to retry shortly instead.
        # `retryable: True` (same structured-signal convention as
        # get_live_manifest's own `fatal`, rather than the addon having to
        # pattern-match this message's own text) is what lets the addon's
        # own OpenLiveTimeshiftStream() retry briefly instead of failing
        # outright -- a real gap found via a project-wide review: this
        # window is normally brief (bounded by _stop_ffmpeg's own ~2s
        # SIGTERM deadline, plus file removal when the reaper does it), but a caller opening the
        # same channel inside it used to get a hard, non-retried failure.
        if classification == "stopping":
            return {
                "status": "error",
                "retryable": True,
                "message": "A buffer for this channel is currently stopping -- retry in a moment",
            }

        # Confirmed live this check matters, not just theoretical: a
        # buffer whose ffmpeg already died (see _get_live_manifest()'s
        # own comment -- e.g. a provider-side concurrent-stream limit
        # refusing the connection) otherwise stayed "existing" forever.
        # Every future start_buffer for the same channel would keep
        # reattaching to it (refreshing last_heartbeat below), which
        # both kept reporting false success to callers and kept the
        # idle-timeout reaper from ever reaping a buffer that will
        # never produce anything -- a permanently zombied channel until
        # someone noticed and called stop_buffer by hand. Treat a dead
        # process exactly like "no buffer exists" instead: clean up its
        # stale state and fall through to a genuinely fresh start.
        if classification == "dead":
            logger.warning(
                "timeshift_buffer: start_buffer found a dead buffer for %s (pid %s no longer running) -- "
                "cleaning up and starting fresh instead of reattaching",
                channel_uuid,
                existing.get("pid"),
            )
            # The state first, and only while it is still this dead instance: should this call have outlived its
            # lock, a start that took the lock since owns the state and the directory, and both stay its own.
            if _delete_buffer_state_if_instance(channel_uuid, existing) in ("replaced", "contended"):
                return {
                    "status": "error",
                    "retryable": True,
                    "message": "The buffer for this channel changed while restarting -- retry in a moment",
                }
            _remove_channel_files(existing, logger)
            existing = None

        # This buffer's own http_port/storage_path no longer match current
        # settings (see _classify_existing_buffer()'s own "stale_config"
        # comment) -- unlike "dead" above, the process is still alive and
        # holding a real provider stream slot, so this needs an actual
        # teardown (stop ffmpeg, remove its old files, delete its state),
        # not just a state cleanup, before falling through to a fresh
        # start with the current config.
        if classification == "stale_config":
            logger.warning(
                "timeshift_buffer: start_buffer found a buffer for %s with stale config "
                "(port %s->%s, storage_path %s->%s) -- tearing down and restarting",
                channel_uuid,
                existing.get("http_port"),
                current_http_port,
                existing.get("storage_path"),
                current_storage_path,
            )
            _teardown_buffer(existing, logger, holds_start_lock=True)
            existing = None

        if existing:

            def attach(current):
                # Checked against the freshest state, atomically with the
                # write (_attach_viewer()).
                if current.get("stopping"):
                    return None
                return _attach_viewer(current, _shared_now(), viewer_id, kodi_version)

            outcome, existing = _update_buffer_state(channel_uuid, attach)
            if outcome != "written":
                # Gone, stopping, or too contended to attach to since the
                # classification above -- neither reattaching nor starting a
                # duplicate is safe, so ask the caller to try again.
                return {
                    "status": "error",
                    "retryable": True,
                    "message": "The buffer for this channel changed while attaching -- retry in a moment",
                }
            return {
                "status": "ok",
                "message": f"Reattached to already-running buffer ({len(existing.get('viewers', []))} viewer(s))"
                + self._manual_test_hint(
                    params, existing["http_port"], existing["playlist_route"], existing.get("access_token")
                ),
                "http_port": existing["http_port"],
                "playlist_route": existing["playlist_route"],
                "already_running": True,
                "access_token": existing["access_token"],
                **_manifest_route_fields(channel_uuid),
            }

        # max_concurrent_buffers is a count over ALL channels, but the lock this call holds is per channel:
        # two starts for different channels each counted the same buffers, each saw room, and both spawned
        # (found by the 2026-10-04 sweep). One short global lock from the count to the state write makes the
        # count and the registration one step; the loser answers retryable like every other start-lock miss.
        with _start_lock(_START_SLOT_LOCK_ID) as slot_token:
            if slot_token is None:
                return {
                    "status": "error",
                    "retryable": True,
                    "message": "Another buffer is being started right now -- retry in a moment",
                }
            max_concurrent = _setting(settings_dict, "max_concurrent_buffers")
            if len(_list_buffer_keys()) >= max_concurrent:
                return {
                    "status": "error",
                    "message": f"Already at max_concurrent_buffers ({max_concurrent})",
                }

            # Both locks again before anything is stopped, cleared or spawned (_renew_start_buffer_lock()): a start
            # parked past its locks must not stop the ffmpeg a later start has meanwhile spawned here.
            if not self._still_holds_start_locks(channel_uuid, lock_token, slot_token):
                return self._start_locks_lost(channel_uuid, logger)

            try:
                state = _start_ffmpeg(
                    channel_uuid,
                    params,
                    settings_dict,
                    logger,
                    still_held=lambda: self._still_holds_start_locks(channel_uuid, lock_token, slot_token),
                )
            except _StartLocksLost:
                return self._start_locks_lost(channel_uuid, logger)
            except FileNotFoundError:
                return {"status": "error", "message": "ffmpeg not found in this container"}
            except Exception as exc:
                logger.exception("timeshift_buffer: failed to start buffer for %s", channel_uuid)
                return {"status": "error", "message": str(exc)}

            state["viewers"] = [viewer_id] if viewer_id else []
            state["known_viewers"] = list(state["viewers"])
            state["viewer_heartbeats"] = {viewer_id: _shared_now()} if viewer_id else {}
            _record_viewer_kodi_version(state, viewer_id, kodi_version)
            # Required by every request this buffer's own file server serves
            # from here on -- see _check_access_token's own comment for why.
            # token_urlsafe() output is already safe to place directly in a
            # URL query string (no escaping needed).
            state["access_token"] = secrets.token_urlsafe(24)
            # And again before the state write, which would otherwise replace a later start's state; losing them here
            # stops this call's own ffmpeg and leaves the directory, which may be the later start's by now. An error
            # asking is treated the same way, as the state write would most likely have failed too.
            try:
                held = self._still_holds_start_locks(channel_uuid, lock_token, slot_token)
            except Exception:
                _stop_ffmpeg(state, logger)
                raise
            if not held:
                _stop_ffmpeg(state, logger)
                return self._start_locks_lost(channel_uuid, logger)
            try:
                _set_buffer_state(channel_uuid, state)
            except Exception:
                # Without its state nothing finds this ffmpeg until the next start reaps it by its owner file or the
                # orphan scrub does after 300 s, and it holds its upstream connection meanwhile.
                _stop_ffmpeg(state, logger)
                raise
            # After the state write, so that stop()'s scans and this check between them cover every start: one that
            # registered before stop()'s last token is in its second scan, and one this finds stopped since its
            # worker adopted would run on with no reaper, and so with nothing deleting its old segments.
            if _stopped_since_adopted():
                logger.warning(
                    "timeshift_buffer: the plugin was disabled while the buffer for %s was starting -- stopping it",
                    channel_uuid,
                )
                _teardown_buffer(state, logger, holds_start_lock=True)
                return {"status": "error", "message": "The plugin was disabled while this buffer was starting"}
            return {
                "status": "ok",
                "message": f"Started a new buffer for channel {channel_uuid}"
                + self._manual_test_hint(params, state["http_port"], state["playlist_route"], state["access_token"]),
                "http_port": state["http_port"],
                "playlist_route": state["playlist_route"],
                "already_running": False,
                "access_token": state["access_token"],
                **_manifest_route_fields(channel_uuid),
            }

    @staticmethod
    def _still_holds_start_locks(channel_uuid, lock_token, slot_token) -> bool:
        # Both renewed, not short-circuited: the slot lock lost alone still lets another channel's start count past it.
        channel_held = _renew_start_buffer_lock(channel_uuid, lock_token)
        slot_held = _renew_start_buffer_lock(_START_SLOT_LOCK_ID, slot_token)
        return channel_held and slot_held

    @staticmethod
    def _start_locks_lost(channel_uuid, logger):
        logger.warning(
            "timeshift_buffer: start_buffer for %s held its start lock past %ds (this worker was busy elsewhere) "
            "-- not starting, another start may have taken over",
            channel_uuid,
            _START_BUFFER_LOCK_TTL,
        )
        return {
            "status": "error",
            "retryable": True,
            "message": "This start took too long and lost its lock to another -- retry in a moment",
        }

    def _stop_buffer(self, params, settings_dict, logger):
        channel_uuid = self._resolve_channel_uuid(params, settings_dict)
        if not channel_uuid:
            return {
                "status": "error",
                "message": "channel_uuid is required (see test_channel_uuid setting for manual testing)",
            }

        state = _get_buffer_state(channel_uuid)
        if not state:
            return {"status": "ok", "message": "no buffer was running"}

        # The caller's buffer token, when it sends one (the addon since 0.14.x): a stop that arrives after its buffer
        # was replaced (it died and another start_buffer started a new one) must not stop the replacement
        # (2026-10-18 audit). Checked again inside the atomic update below; past that, _teardown_buffer() refuses a
        # different instance than the one read here.
        supplied_token = params.get("access_token")
        replaced = {"status": "ok", "message": "this caller's buffer was already replaced; nothing stopped"}
        if _is_stale_access_token(state, supplied_token):
            return replaced

        # Reference-counted stop, not unconditional -- confirmed live this
        # matters: an earlier version of this addon called stop_buffer
        # unconditionally on every Close(), which killed a second viewer's
        # buffer the moment a first viewer also stopped watching (see
        # docs/TIMESHIFT.md's "Concurrent viewers" section in the addon
        # repo). A caller identifies itself via viewer_id (registered by
        # start_buffer above); this only removes *that* viewer from the
        # buffer's own tracked list; the underlying ffmpeg process is only
        # actually stopped once the list is empty. A caller with no
        # viewer_id (an older addon version, or this plugin's own manual
        # "Stop Test Buffer" button) can't be tracked at all, so it always
        # falls through to the unconditional stop below -- the same
        # behavior this action has always had for such callers, not a
        # regression, since there was never a way to reference-count them.
        viewer_id = _resolve_viewer_id(params)
        if viewer_id:
            # Only THIS viewer is removed here. A phantom viewer (crashed without ever calling stop_buffer, kept
            # "alive" in the buffer-wide heartbeat by the others' fetches) is not pruned in this request: a worker has
            # no memory between calls, so the only test it has is "now minus a stamp", which a host clock step
            # misjudges for every viewer at once (0.8.14, docs/CLOSED_ITEMS.md). The reaper, which can age the
            # stamps on a monotonic clock, drops the phantom, and its buffer-wide idle check ends the buffer once
            # nobody fetches segments any more (_reaper_loop).
            def drop_viewer(current):
                if _is_stale_access_token(current, supplied_token):
                    return None
                return _detach_viewer(current, viewer_id, _shared_now())

            outcome, state = _update_buffer_state(channel_uuid, drop_viewer)
            if outcome == "absent":
                return {"status": "ok", "message": "no buffer was running"}
            if outcome == "declined":
                return replaced
            if outcome != "written":
                return {
                    "status": "error",
                    "retryable": True,
                    "message": "The buffer for this channel is busy -- retry in a moment",
                }
            viewers = state.get("viewers", [])
            if viewers:
                return {
                    "status": "ok",
                    "message": "viewer removed; buffer still active for other viewers",
                    "remaining_viewers": len(viewers),
                }
            # Last viewer gone -- but a start_buffer can attach a new one before
            # the stopping marker lands, so the teardown re-checks atomically.
            # "Gone" is only as good as the list: a viewer whose API heartbeats
            # failed for longer than the idle timeout was pruned by the reaper
            # even though it still read segments, and this ended the buffer
            # under it (2026-10-23 bug sweep). Its reads now refresh its own
            # stamp when they carry its viewer_id (_touch_heartbeat(), 0.8.17),
            # so it stays listed; a client whose reads do not is still exposed.
            # A stream-switch restart in another worker can adopt its new ffmpeg between the write above and this
            # teardown; declined as "replaced", the new ffmpeg then kept its proxy connection with no viewers until
            # the reaper's idle check (the 2026-11-14 sweep), so the teardown follows the restart.
            if _teardown_following_a_restart(state, logger, abort_if=lambda fresh: bool(fresh.get("viewers"))) is False:
                return {
                    "status": "ok",
                    "message": "viewer removed; buffer still active for other viewers",
                }
            return {"status": "ok", "message": "Buffer stopped"}

        _teardown_following_a_restart(state, logger)
        return {"status": "ok", "message": "Buffer stopped"}

    def _heartbeat(self, params, settings_dict, logger):
        channel_uuid = self._resolve_channel_uuid(params, settings_dict)
        if not channel_uuid:
            return {
                "status": "error",
                "message": "channel_uuid is required (see test_channel_uuid setting for manual testing)",
            }

        # An explicit per-viewer heartbeat (viewer_id passed alongside
        # channel_uuid) is what lets _stale_viewers tell a genuinely
        # still-watching viewer apart from a crashed one -- see that
        # function's own comment. Only recorded for a viewer_id this
        # buffer (re-adding one the reaper dropped) --
        # see _apply_heartbeat()'s own comment for why this write-back
        # only ever touches the heartbeat/viewer fields, never the rest of
        # state (a pruned-but-still-watching viewer is re-added there).
        viewer_id = _resolve_viewer_id(params)
        # A viewer whose buffer was reaped and replaced by another viewer's start must not join the replacement: its
        # stop is then declined as stale, so the replacement and its provider slot outlived its own last viewer until
        # the reaper pruned the stray entry (confirmed live, docs/CLOSED_ITEMS.md, "The live heartbeat carries no
        # access token"). Checked inside the atomic update so a replacement landing mid-request is caught too.
        supplied_token = params.get("access_token")
        outcome, _state = _update_buffer_state(
            channel_uuid,
            lambda current: (
                None
                if _is_stale_access_token(current, supplied_token)
                else _apply_heartbeat(current, _shared_now(), viewer_id)
            ),
        )
        if outcome == "absent":
            return {"status": "error", "message": "no buffer running for this channel"}
        if outcome == "declined":
            return {"status": "error", "fatal": True, "message": _REPLACED_BUFFER_MESSAGE}
        if outcome != "written":
            return {"status": "error", "message": "could not record the heartbeat (buffer state busy) -- retry"}
        return {"status": "ok", "message": f"Heartbeat refreshed for channel {channel_uuid}"}

    def _get_live_manifest_action(self, params, settings_dict, logger):
        channel_uuid = self._resolve_channel_uuid(params, settings_dict)
        if not channel_uuid:
            return {
                "status": "error",
                "message": "channel_uuid is required (see test_channel_uuid setting for manual testing)",
            }
        return self._answer_live_manifest_poll(
            channel_uuid, _resolve_viewer_id(params), params.get("access_token"), settings_dict, logger
        )

    @classmethod
    def _answer_live_manifest_poll(
        cls, channel_uuid, viewer_id, supplied_token, settings_dict, logger, from_file_server=False, state=None
    ):
        """One manifest poll, the same answer whether it came as the get_live_manifest action or as a GET of the file
        server's manifest route (_BufferRequestHandler._serve_manifest(), _MANIFEST_ROUTE_NAME). `from_file_server`:
        the route needs only the buffer's token, not a Dispatcharr login, so its poll refreshes a viewer as a segment
        read does and registers no new one (_apply_read_heartbeat()). `settings_dict`: a dict, or a callable read only
        when a setting is used (_settings_of()). `state`: the buffer's state as the route's token check just read it,
        used instead of reading it again."""
        # Real, confirmed bug this fixes (found live 2026-09-28, see
        # docs/OPEN_ITEMS.md): this call site used to only refresh the
        # buffer-wide last_heartbeat, never this specific viewer's own
        # viewer_heartbeats entry, even though get_live_manifest is the
        # *only* thing a client still calls while paused (via the
        # addon's own GetStreamTimes() polling -- ReadLiveTimeshiftStream(),
        # the only call site that sends an explicit heartbeat action, is
        # what a pause actually stops). A paused viewer's own per-viewer
        # heartbeat went stale after idle_timeout_seconds regardless, got
        # pruned by the reaper, and if every other viewer then stopped,
        # the buffer was torn down out from under the still-paused
        # viewer -- confirmed live end-to-end against a real Kodi client.
        # (That is why the caller passes `viewer_id`.)

        if state is None:
            state = _get_buffer_state(channel_uuid)
        if not state:
            # By the time a caller is polling get_live_manifest at all, it
            # already went through a successful start_buffer, which writes
            # this same state synchronously before returning -- so its
            # absence here means the buffer was deliberately torn down
            # since (stop_buffer, the idle reaper, or this same function's
            # own fatal-error branch below on an earlier call), not a
            # startup race. Nothing will resurrect it on its own, so this
            # gets the same fatal: true treatment as a confirmed-dead
            # buffer below, rather than leaving a caller's retry loop to
            # burn its full budget against a buffer that no longer exists
            # at all.
            return {
                "status": "error",
                "fatal": True,
                "message": "no buffer running for this channel -- call start_buffer first",
            }

        # Deliberately no teardown here, unlike the dead-buffer branch
        # below: the buffer now tracked for this channel is a healthy one
        # belonging to a different viewer, not this caller's.
        if _is_stale_access_token(state, supplied_token):
            return {"status": "error", "fatal": True, "message": _REPLACED_BUFFER_MESSAGE}

        try:
            manifest = _get_live_manifest(state, logger)
        except BufferFailedError as exc:
            # Caught ahead of the plain RuntimeError branch below (it's a
            # subclass) -- `fatal: true` is what lets a caller (this
            # addon's own OpenLiveTimeshiftStream() cold-start retry loop)
            # stop retrying immediately instead of waiting out its full
            # budget against a buffer that will never produce a segment.
            # Also self-heals here rather than waiting for the next
            # start_buffer call to notice (see that method's own comment):
            # nothing else will proactively clean this up otherwise, since
            # a dead buffer with no further fetches never goes idle either.
            # Not while a restart (_restart_ffmpeg_locked()) has stopped this ffmpeg on purpose, and not when the
            # instance has been replaced since `state` was read (that restart's new ffmpeg, or another start's): the
            # buffer this caller polls is not the failed one, so it hears "not ready" and asks again (a replacement
            # with another token answers its next poll as replaced).
            #
            # First, a start the segment muxer refused for a video stream with no picture size (0.8.19) is restarted on
            # the fallback instead, as a live one stuck on that stream is below.
            if cls._restart_if_stuck_on_unsent_video(channel_uuid, state, settings_dict, logger):
                cls._touch_after_manifest_poll(channel_uuid, supplied_token, viewer_id, from_file_server)
                return {"status": "error", "message": _RESTARTED_WITHOUT_AUDIO_MAP_MESSAGE}
            if (
                _teardown_buffer(state, logger, abort_if=lambda fresh: _restart_in_progress(fresh, _shared_now()))
                is False
            ):
                return {"status": "error", "message": "the buffer is being restarted -- retry in a moment"}
            # The teardown has just removed ffmpeg.log, and the answer reaches only the Kodi that asked. Once per
            # failure: the state is gone, so the next poll is answered above.
            logger.warning(
                "timeshift_buffer: the buffer for channel %s failed: %s", channel_uuid, _urls_cut_to_host(str(exc))
            )
            return {"status": "error", "fatal": True, "message": str(exc)}
        except RuntimeError as exc:
            # Not ready yet. The addon keeps asking while it waits for the first playlist, so this is where a start
            # stuck on a video stream that is never sent is noticed (_restart_without_audio_map()).
            restarted = cls._restart_if_stuck_on_unsent_video(channel_uuid, state, settings_dict, logger)
            # A caller still waiting for the first playlist is watching: without this, a buffer whose upstream is
            # slow to answer looked idle from its start and the reaper ended it idle_timeout_seconds in, while the
            # addon was still polling (docs/CLOSED_ITEMS.md, "`timeshift_buffer` reaps a buffer that has not written
            # its first playlist yet as idle").
            cls._touch_after_manifest_poll(
                channel_uuid, supplied_token, viewer_id, from_file_server, initial=None if restarted else state
            )
            if restarted:
                return {"status": "error", "message": _RESTARTED_WITHOUT_AUDIO_MAP_MESSAGE}
            return {"status": "error", "message": str(exc)}
        except Exception as exc:
            _log_manifest_failure(channel_uuid, exc, logger)
            return {"status": "error", "message": str(exc)}
        _manifest_failure_log_throttles.pop(channel_uuid, None)  # it works again: the next failure is logged at once

        # Asking for the manifest is itself a sign this buffer is actively
        # being watched. The write-back must never store the copy read at
        # the top of this call over a newer state: _get_live_manifest()
        # above can mean up to ~1,800 stat() calls, long enough for a
        # concurrent start_buffer to register a new viewer in the meantime
        # -- writing back the stale, viewer-less copy would silently
        # overwrite that registration (a real, confirmed race; see
        # _apply_heartbeat()'s own comment). The compare-and-set in
        # _update_buffer_state() is what prevents it (below). state itself (http_port
        # etc., used in the response below) is stable, set-once metadata
        # unaffected by this, so the original read is still fine to
        # answer the caller from.
        #
        # No `or state` fallback here on purpose -- a real, confirmed
        # gap: this buffer can just as easily have been legitimately torn
        # down (stop_buffer, the idle reaper, or this same function's own
        # fatal-error branch above) in that same window, in which case
        # _get_buffer_state() correctly returns None. Falling back to the
        # stale top-of-function `state` would resurrect that already-
        # deleted buffer's state in Redis with a freshly refreshed
        # heartbeat, undoing the teardown. The manifest itself was
        # already built successfully and is still returned to the caller
        # either way; only the write-back is skipped.
        #
        # Since 0.8.20 the write tries the copy read at the top first (`initial`), and the compare-and-set refuses it if
        # anything was written since (a registration, a teardown), then re-reads (_update_buffer_state()). The
        # manifest build is cached (_manifest_cache), so that copy is usually still current, and its second GET was
        # one of the poll's round trips.
        cls._touch_after_manifest_poll(channel_uuid, supplied_token, viewer_id, from_file_server, initial=state)
        if manifest.get("ended"):
            fresh = _get_buffer_state(channel_uuid)
            if (fresh and _dead_only_for_a_restart(state, fresh, _shared_now())) or cls._restart_if_switch_was_refused(
                channel_uuid, state, settings_dict, logger
            ):
                manifest = {**manifest, "ended": False}
        else:
            cls._follow_stream_switch(channel_uuid, state, settings_dict, logger)

        return {
            "status": "ok",
            "message": (
                f"{len(manifest['segments'])} segment(s), {manifest['total_bytes']} bytes, "
                f"{manifest['total_duration_ms'] / 1000:.1f}s buffered"
                + (" (ffmpeg has exited -- no further segments will arrive)" if manifest.get("ended") else "")
            ),
            "http_port": state["http_port"],
            "channel_uuid": channel_uuid,
            **_manifest_route_fields(channel_uuid),
            **manifest,
        }

    @staticmethod
    def _follow_stream_switch(channel_uuid, state, settings_dict, logger) -> None:
        """Records the upstream stream a playing buffer is on, or restarts its ffmpeg once the channel has switched to
        another and the switch has settled (_stream_switch_step(), _restart_after_stream_switch()). A poll is where:
        the addon polls a playing buffer every few seconds, and a paused one too. Never fails the poll it rides on."""
        upstream_stream_id, switch_time = _upstream_stream(channel_uuid)
        if upstream_stream_id is _UPSTREAM_UNKNOWN:
            return  # Redis could not say: a held buffer stays held, nothing else changes
        try:
            # Read from Dispatcharr's config only when a switch is pending, not on every poll.
            pending = bool(upstream_stream_id) and upstream_stream_id != state.get("upstream_stream_id")
            settle = _switch_settle_seconds() if pending else 0.0
            step = _stream_switch_step(state, upstream_stream_id, switch_time, _wall_clock(), settle)
            if step == "record":
                _record_upstream_stream_id(channel_uuid, state, upstream_stream_id)
            elif step == "wait":
                _freeze_for_stream_switch(channel_uuid, state, upstream_stream_id, _settings_of(settings_dict), logger)
            elif step == "thaw":
                _thaw_after_stream_switch(channel_uuid, state)
            elif step == "restart":
                _start_stream_switch_restart(
                    channel_uuid, state, upstream_stream_id, _settings_of(settings_dict), logger
                )
        except Exception:
            logger.exception("timeshift_buffer: couldn't follow a stream switch on %s", channel_uuid)

    @staticmethod
    def _touch_after_manifest_poll(
        channel_uuid, supplied_token, viewer_id, from_file_server=False, initial=None
    ) -> None:
        """A get_live_manifest poll, answered or "not ready", counts as activity for the buffer and its caller.
        Applied to the stored state, never written over it from the copy read before the manifest was built: a
        concurrent start_buffer may have registered a viewer meanwhile (_apply_heartbeat()), and a buffer torn down
        meanwhile stays gone. That copy (`initial`) is tried first and refused by the compare-and-set if either
        happened (_update_buffer_state()). The token is checked again, as in _heartbeat(): a replacement started in
        the meantime must not get this caller registered on it."""
        if from_file_server:
            _update_buffer_state(
                channel_uuid,
                lambda fresh_state: _apply_read_heartbeat(fresh_state, _shared_now(), viewer_id, supplied_token),
                initial=initial,
            )
            return
        _update_buffer_state(
            channel_uuid,
            lambda fresh_state: (
                None
                if _is_stale_access_token(fresh_state, supplied_token)
                else _apply_heartbeat(fresh_state, _shared_now(), viewer_id)
            ),
            initial=initial,
        )

    @staticmethod
    def _restart_if_switch_was_refused(channel_uuid, state, settings_dict, logger) -> bool:
        """A buffer with a playlist whose ffmpeg exited on the segment muxer's refusal of a video stream with no picture
        size: only a stream-switch restart's ffmpeg gets there (a first start is refused before it writes any segment),
        adopted before its probe ended, onto a stream whose keyframes are further apart than the probe (found by the
        branch's review). 0.8.18's hls muxer copied that stream; the buffer is restarted once on the fallback, which
        does too, carrying the playlist on, rather than ended."""
        if not state.get("audio_map") or state.get("restarted_without_audio_map"):
            return False
        try:
            channel_dir = _channel_dir(state["storage_path"], channel_uuid)
        except (KeyError, ValueError):
            return False
        if not _should_restart_without_audio_map(state, _shared_now(), 0, _read_log_tail(channel_dir), alive=False):
            return False
        try:
            return _restart_without_audio_map(
                channel_uuid, state, _settings_of(settings_dict), logger, continue_playlist=True
            )
        except Exception:
            logger.exception(
                "timeshift_buffer: restarting the buffer for %s without the audio map after its stream switch failed",
                channel_uuid,
            )
            return False

    @staticmethod
    def _restart_if_stuck_on_unsent_video(channel_uuid, state, settings_dict, logger) -> bool:
        if not state.get("audio_map") or state.get("restarted_without_audio_map"):
            return False  # the common case, answered before any file is read
        try:
            channel_dir = _channel_dir(state["storage_path"], channel_uuid)
        except (KeyError, ValueError):
            return False
        if (channel_dir / "live.m3u8").exists():
            return False
        alive = _is_process_alive(state.get("pid"), state.get("pid_start_ticks"))
        log_text = _read_log_head(channel_dir) if alive else _read_log_tail(channel_dir)
        settings_dict = _settings_of(settings_dict)
        segment_seconds = _setting(settings_dict, "segment_seconds")
        if not _should_restart_without_audio_map(state, _shared_now(), segment_seconds, log_text, alive):
            return False
        try:
            return _restart_without_audio_map(channel_uuid, state, settings_dict, logger)
        except Exception:
            logger.exception(
                "timeshift_buffer: restarting the buffer for %s without the audio map failed", channel_uuid
            )
            return False

    def _list_buffers(self):
        buffers = []
        now = _shared_now()
        for state in _iter_buffer_states():
            buffers.append(
                {
                    "channel_uuid": state["channel_uuid"],
                    "age_seconds": int(now - state.get("started_at", now)),
                    "idle_seconds": int(now - state.get("last_heartbeat", now)),
                    "http_port": state.get("http_port"),
                    "playlist_route": state.get("playlist_route"),
                    # Reference-counted viewers (see _start_buffer()/_stop_buffer()'s
                    # own comments) -- diagnostic only, not itself load-bearing for
                    # cleanup: a caller with no viewer_id is simply never counted
                    # here even while it's genuinely watching.
                    "viewers": len(state.get("viewers", [])),
                }
            )

        # A human-readable summary as well as the raw list: Dispatcharr's
        # plugin page shows an action's "message" in its result notification
        # (nothing else of the result is visible there: 0.34's task history
        # records only async actions, and this one is not).
        return {"status": "ok", "message": _buffers_summary(buffers), "buffers": buffers}

    def _stop_all(self, logger):
        stopped = []
        for state in _iter_buffer_states():
            _teardown_following_a_restart(state, logger)
            stopped.append(state["channel_uuid"])
        message = "No buffers were running" if not stopped else f"Stopped {len(stopped)} buffer(s)"
        return {"status": "ok", "message": message, "stopped": stopped}

    def _scrub_orphaned_buffers(self, settings_dict, logger):
        storage_path = _setting(settings_dict, "storage_path")
        idle_timeout = _setting(settings_dict, "idle_timeout_seconds")
        # Same floor as the reaper's own automatic pass -- see
        # _find_orphaned_channel_dirs' comment on why an orphan (no
        # tracked state to double-check against) gets more margin than
        # ordinary heartbeat-based reaping.
        removed = _scrub_orphaned_dirs(storage_path, max(idle_timeout, 300), logger)
        message = (
            "No orphaned directories found"
            if not removed
            else f"Removed {len(removed)} orphaned director{'y' if len(removed) == 1 else 'ies'}"
        )
        return {"status": "ok", "message": message, "removed": removed}
