"""Unit tests for dispatcharr-plugin/timeshift_buffer/plugin.py.

Loaded by explicit file path with a unique synthetic module name (not a
bare `import plugin`) since recording_edl's own plugin.py shares the same
filename -- importing both by name in one pytest session would otherwise
collide via sys.modules.

Covers only logic with no Redis/Django/real-HTTP-socket dependency --
the real Redis client (_redis()), the actual HTTP server, and real
ffmpeg subprocess management stay untested here, same boundary this
project draws elsewhere (see recording_edl's own tests and
docs/CLOSED_ITEMS.md's "No automated test suite exists" entry). Functions
that only had a Redis/Django dependency in *part* of their logic
(_find_orphaned_channel_dirs/_scrub_orphaned_dirs, _stream_attribution_headers)
are still tested by monkeypatching just that one call, or by only
exercising the code path that never touches it.

Plugin.run()'s own dispatch and every action handler's message
formatting *is* covered too, the same way as recording_edl's own
Plugin.run() tests: by monkeypatching the module-level Redis-touching
functions (_get_buffer_state/_set_buffer_state/_delete_buffer_state/
_list_buffer_keys/_iter_buffer_states) and process-management functions
(_start_ffmpeg/_remove_channel_files/_teardown_buffer/_is_process_alive)
each handler calls, plus the two lifecycle calls run() itself makes
unconditionally before ever dispatching (_ensure_http_server_running/
_ensure_reaper_running, stubbed to no-ops via the _run() helper below --
a real HTTP server/reaper thread has no place in a unit test).
"""

import importlib.util
import contextlib
import copy
import errno
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
import types
from pathlib import Path

import pytest

_PLUGIN_PATH = Path(__file__).parent.parent / "plugin.py"
_spec = importlib.util.spec_from_file_location("timeshift_buffer_plugin", _PLUGIN_PATH)
timeshift_buffer_plugin = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(timeshift_buffer_plugin)
# The real compare-and-set, kept before the autouse fixture below swaps in a
# stand-in for every other test.
_REAL_CAS = timeshift_buffer_plugin._cas_buffer_state
_REAL_CAD = timeshift_buffer_plugin._compare_and_delete_buffer_state
_REAL_START_STOP_SWEEP = timeshift_buffer_plugin._start_stop_sweep
_REAL_REMOVE_IN_BACKGROUND = timeshift_buffer_plugin._remove_in_background


class _FakeLogger:
    """Minimal stand-in for the plugin `context["logger"]` -- records
    calls rather than actually logging anything."""

    def __init__(self):
        self.calls = []

    def _record(self, level, fmt, args):
        self.calls.append((level, fmt % args if args else fmt))

    def debug(self, fmt, *args):
        self._record("debug", fmt, args)

    def info(self, fmt, *args):
        self._record("info", fmt, args)

    def warning(self, fmt, *args):
        self._record("warning", fmt, args)

    def error(self, fmt, *args):
        self._record("error", fmt, args)

    def exception(self, fmt, *args):
        self._record("exception", fmt, args)


@pytest.fixture(autouse=True)
def _cas_over_patched_state_functions(monkeypatch):
    """Most tests replace _get_buffer_state/_set_buffer_state with in-memory
    stand-ins. _update_buffer_state() (every state writer now goes through it)
    ends in _cas_buffer_state(), which talks to Redis directly; this default
    reimplements it over whatever those two currently are, so those tests
    keep exercising the same logic. The tests of the compare-and-set itself
    install their own fake Redis client instead (see _FakeStateRedis)."""

    def cas(channel_uuid, expected, new_state):
        current = timeshift_buffer_plugin._get_buffer_state(channel_uuid)
        if current is None:
            return False
        text = expected.decode() if isinstance(expected, bytes) else expected
        if json.dumps(current) != text:
            return False
        timeshift_buffer_plugin._set_buffer_state(channel_uuid, new_state)
        return True

    def cad(channel_uuid, expected):
        current = timeshift_buffer_plugin._get_buffer_state(channel_uuid)
        if current is None:
            return False
        text = expected.decode() if isinstance(expected, bytes) else expected
        if json.dumps(current) != text:
            return False
        timeshift_buffer_plugin._delete_buffer_state(channel_uuid)
        return True

    monkeypatch.setattr(timeshift_buffer_plugin, "_cas_buffer_state", cas)
    monkeypatch.setattr(timeshift_buffer_plugin, "_compare_and_delete_buffer_state", cad)


@pytest.fixture(autouse=True)
def stop_sweeps(monkeypatch):
    """The sweeps started after a stop token, as (settings_getter, logger, first_look_after): never as real threads,
    which would outlive their test and read the next one's fakes."""
    started = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_stop_sweep", lambda *a: started.append(a))
    return started


@pytest.fixture(autouse=True)
def background_removals(monkeypatch):
    """The removals an action left to a background thread, by path; done at once, so a test can look at the result."""
    handed_over = []

    def remove(paths, logger):
        handed_over.extend(paths)
        timeshift_buffer_plugin._remove_trees(paths, logger)

    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_in_background", remove)
    return handed_over


@pytest.fixture(autouse=True)
def _no_shared_clock_reading(monkeypatch):
    """_shared_clock_sync is module-global: without a reset, a test reusing one fake client within 5 s of another's
    reading would get the carried-forward time instead of its fake's TIME."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_clock_sync", None)


@pytest.fixture(autouse=True)
def _no_last_known_settings(monkeypatch):
    """_last_known_settings is module-global and every Plugin.run() sets it (_publish_settings()); without a reset one
    test's settings would answer another's _route_settings()."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_last_known_settings", None)


@pytest.fixture(autouse=True)
def _clear_manifest_cache():
    """_manifest_cache is real module-global mutable state -- clear it
    around every test so one test's cache entries can't leak into
    another's."""
    timeshift_buffer_plugin._manifest_cache.clear()
    yield
    timeshift_buffer_plugin._manifest_cache.clear()


_real_read_proc_pid_stat = timeshift_buffer_plugin._read_proc_pid_stat


@pytest.fixture(autouse=True)
def _only_our_own_processes_in_proc(monkeypatch):
    """Many tests use literal pids (1111, 1234, 4242) and stub os.killpg but not the /proc read, so they looked at
    whatever real process held that pid: a stopped one (state T) made _stop_ffmpeg() send an extra SIGCONT and the
    exact signal lists fail (2026-12-19 test-robustness sweep, ROB-4). The real read is kept for this process and its
    own children (the real-ffmpeg tests, test_is_stopped_reads_a_real_process_state); any other pid reads as no such
    process. A test that replaces _read_proc_pid_stat itself still wins."""

    def read(pid):
        text = _real_read_proc_pid_stat(pid)
        if text is None or pid == os.getpid():
            return text
        fields = text.rpartition(")")[2].split()
        if len(fields) > 1 and fields[1] == str(os.getpid()):
            return text
        return None

    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", read)


@pytest.fixture(autouse=True)
def _fixed_audio_map(monkeypatch):
    """_usable_audio_map() runs ffmpeg once per process; tests of _start_ffmpeg() get a fixed spelling instead, and
    the real-ffmpeg tests reset it to probe the ffmpeg they run."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_usable_audio_map_cache", "0:a:u?")


_UUID = "11111111-1111-1111-1111-111111111111"


# ---------------------------------------------------------------------
# _channel_dir
# ---------------------------------------------------------------------


def test_channel_dir_valid_uuid():
    d = timeshift_buffer_plugin._channel_dir("/data/timeshift", _UUID)
    assert d == Path("/data/timeshift") / _UUID


def test_channel_dir_rejects_traversal_attempt():
    """The exact security-relevant case this validation exists for: a
    non-UUID channel_uuid (e.g. path traversal) must be rejected before
    it's ever used to build a filesystem path a later mkdir/rmtree would
    act on."""
    with pytest.raises(ValueError):
        timeshift_buffer_plugin._channel_dir("/data/timeshift", "../../etc")


def test_channel_dir_rejects_non_uuid_string():
    with pytest.raises(ValueError):
        timeshift_buffer_plugin._channel_dir("/data/timeshift", "not-a-uuid")


# ---------------------------------------------------------------------
# _remove_channel_files
# ---------------------------------------------------------------------


def test_remove_channel_files_removes_an_existing_directory(tmp_path):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "seg_00000.ts").write_bytes(b"data")
    logger = _FakeLogger()

    timeshift_buffer_plugin._remove_channel_files({"storage_path": str(tmp_path), "channel_uuid": _UUID}, logger)

    assert not channel_dir.exists()


def test_remove_channel_files_is_a_noop_when_the_directory_is_already_gone(tmp_path):
    """_teardown_buffer calls this unconditionally -- a buffer that was
    never started, or whose files were already cleaned up, must not raise."""
    logger = _FakeLogger()

    timeshift_buffer_plugin._remove_channel_files({"storage_path": str(tmp_path), "channel_uuid": _UUID}, logger)

    assert not any(level == "exception" for level, _msg in logger.calls)


def test_remove_channel_files_refuses_an_invalid_channel_uuid_without_touching_disk(tmp_path):
    """A corrupted/pre-fix Redis entry: nothing safe to remove, so this
    must log and return rather than ever calling shutil.rmtree with a
    path built from the bad value."""
    logger = _FakeLogger()

    timeshift_buffer_plugin._remove_channel_files({"storage_path": str(tmp_path), "channel_uuid": "../../etc"}, logger)

    assert any(level == "error" for level, _msg in logger.calls)
    assert list(tmp_path.iterdir()) == []


def test_remove_channel_files_logs_but_does_not_raise_on_other_os_errors(tmp_path, monkeypatch):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    logger = _FakeLogger()

    def _raise(_path):
        raise PermissionError("denied")

    monkeypatch.setattr(timeshift_buffer_plugin.shutil, "rmtree", _raise)

    timeshift_buffer_plugin._remove_channel_files({"storage_path": str(tmp_path), "channel_uuid": _UUID}, logger)

    assert any(level == "exception" for level, _msg in logger.calls)


# ---------------------------------------------------------------------
# _resolve_url_path (through _parse_request_url, as the handler calls it)
# ---------------------------------------------------------------------


def _resolve_request(request_path, storage_path):
    return timeshift_buffer_plugin._resolve_url_path(
        timeshift_buffer_plugin._parse_request_url(request_path)[0], storage_path
    )


def test_resolve_url_path_valid():
    channel_uuid, path = _resolve_request(f"/{_UUID}/live.m3u8?token=abc", "/data/timeshift")
    assert channel_uuid == _UUID
    assert path == Path("/data/timeshift") / _UUID / "live.m3u8"


def test_resolve_url_path_rejects_dotdot_component():
    channel_uuid, path = _resolve_request(f"/{_UUID}/../../etc/passwd", "/data/timeshift")
    assert (channel_uuid, path) == (None, None)


def test_resolve_url_path_rejects_a_dotdot_into_another_channel(tmp_path):
    """The token is checked against the first path component, so `/<A>/../<B>/seg.ts` would be authorised with A's
    token and served from B's directory: both resolve under storage_path, so the later containment check passes it.
    The literal ".." guard is the only thing refusing it (2026-12-18 test-effectiveness sweep)."""
    other = "99999999-8888-7777-6666-555555555555"
    for channel in (_UUID, other):
        (tmp_path / channel).mkdir()
        (tmp_path / channel / "seg_00001.ts").write_bytes(b"x")

    channel_uuid, path = _resolve_request(f"/{_UUID}/../{other}/seg_00001.ts", str(tmp_path))
    assert (channel_uuid, path) == (None, None)


def test_resolve_url_path_rejects_missing_filename():
    channel_uuid, path = _resolve_request(f"/{_UUID}", "/data/timeshift")
    assert (channel_uuid, path) == (None, None)


def test_resolve_url_path_rejects_embedded_null_byte():
    """A 52nd-pass audit regression case: a percent-encoded null byte
    (%00) decodes to a literal "\\x00", which Path.resolve() raises an
    uncaught ValueError on if not caught here first -- this function's
    own caller has nothing to catch that."""
    channel_uuid, path = _resolve_request(f"/{_UUID}/%00evil.ts", "/data/timeshift")
    assert (channel_uuid, path) == (None, None)


def test_resolve_url_path_rejects_symlink_escape(tmp_path):
    """A symlink inside storage_path that resolves outside it must still
    be rejected even though the raw request string has no literal ".."
    component -- this is exactly why the function re-checks via
    Path.resolve() rather than trusting the string-level ".." guard
    alone."""
    storage = tmp_path / "storage"
    storage.mkdir()
    outside = tmp_path / "outside"
    outside.mkdir()
    (outside / "secret.txt").write_text("secret")
    (storage / "escape").symlink_to(outside)

    channel_uuid, path = _resolve_request("/escape/secret.txt", str(storage))
    assert (channel_uuid, path) == (None, None)


# ---------------------------------------------------------------------
# _redact_token_query_param -- used by _BufferRequestHandler.log_message
# to keep the buffer's own access_token out of whatever this plugin's
# logger is configured to persist.
# ---------------------------------------------------------------------


def test_redact_token_query_param_redacts_a_bare_token():
    text = '"GET /uuid/seg0.ts?token=abc123 HTTP/1.1" 200 -'
    redacted = timeshift_buffer_plugin._redact_token_query_param(text)
    assert "abc123" not in redacted
    assert "token=REDACTED" in redacted


def test_redact_token_query_param_stops_at_the_next_query_param():
    text = "GET /uuid/seg0.ts?viewer_id=v1&token=abc123&other=1 HTTP/1.1"
    redacted = timeshift_buffer_plugin._redact_token_query_param(text)
    assert redacted == "GET /uuid/seg0.ts?viewer_id=v1&token=REDACTED&other=1 HTTP/1.1"


def test_redact_token_query_param_redacts_a_real_tokens_dashes_and_underscores():
    """A real token is secrets.token_urlsafe(24): 32 characters from [A-Za-z0-9_-]. Nothing of it may survive."""
    token = "Ab-_9xYz_Q-1234567890abcdefGHIJ_"
    text = f'"GET /uuid/seg0.ts?token={token}&viewer_id=v1 HTTP/1.1" 200 -'
    assert (
        timeshift_buffer_plugin._redact_token_query_param(text)
        == '"GET /uuid/seg0.ts?token=REDACTED&viewer_id=v1 HTTP/1.1" 200 -'
    )


def test_redact_token_query_param_leaves_text_with_no_token_unchanged():
    text = '"GET /uuid/live.m3u8 HTTP/1.1" 200 -'
    assert timeshift_buffer_plugin._redact_token_query_param(text) == text


# ---------------------------------------------------------------------
# _BufferRequestHandler._parse_range (static method, no instance needed)
# ---------------------------------------------------------------------

_parse_range = timeshift_buffer_plugin._BufferRequestHandler._parse_range


def test_parse_range_absent_header():
    assert _parse_range(None, 1000) is None
    assert _parse_range("", 1000) is None


def test_parse_range_not_bytes_unit():
    assert _parse_range("items=0-10", 1000) is None


def test_parse_range_explicit_start_end():
    assert _parse_range("bytes=10-20", 1000) == (10, 20)


def test_parse_range_open_ended():
    assert _parse_range("bytes=990-", 1000) == (990, 999)


def test_parse_range_suffix_range():
    # "last 100 bytes" of a 1000-byte file.
    assert _parse_range("bytes=-100", 1000) == (900, 999)


def test_parse_range_suffix_range_larger_than_file():
    assert _parse_range("bytes=-5000", 1000) == (0, 999)


def test_parse_range_end_clamped_to_file_size():
    assert _parse_range("bytes=0-99999", 1000) == (0, 999)


def test_parse_range_first_byte_only_is_satisfiable_not_the_sentinel():
    """Regression test for a real bug: (0, 0) is a perfectly valid,
    satisfiable range (just the first byte), but comparing the old
    (False, False) sentinel with `==` treated it as unsatisfiable, since
    Python's `0 == False`. Must be a genuine (0, 0) tuple, not the
    sentinel object, and specifically not `is` the sentinel."""
    result = _parse_range("bytes=0-0", 1000)
    assert result == (0, 0)
    assert result is not timeshift_buffer_plugin._RANGE_UNSATISFIABLE


def test_parse_range_unsatisfiable_start_past_eof():
    assert _parse_range("bytes=1000-2000", 1000) is timeshift_buffer_plugin._RANGE_UNSATISFIABLE


def test_parse_range_unsatisfiable_end_before_start():
    assert _parse_range("bytes=50-10", 1000) is timeshift_buffer_plugin._RANGE_UNSATISFIABLE


def test_parse_range_unsatisfiable_zero_suffix():
    assert _parse_range("bytes=-0", 1000) is None


def test_parse_range_garbage_values():
    assert _parse_range("bytes=abc-def", 1000) is None


def test_parse_range_only_first_of_multirange():
    # Multi-range unsupported by design -- only the first range is honored.
    assert _parse_range("bytes=10-20,30-40", 1000) == (10, 20)


# ---------------------------------------------------------------------
# _BufferRequestHandler._content_type_for
# ---------------------------------------------------------------------

_content_type_for = timeshift_buffer_plugin._BufferRequestHandler._content_type_for


def test_content_type_for_m3u8():
    assert _content_type_for(Path("/data/live.m3u8")) == "application/vnd.apple.mpegurl"


def test_content_type_for_ts():
    assert _content_type_for(Path("/data/seg_00001.ts")) == "video/mp2t"


def test_content_type_for_unknown_extension_falls_back_to_octet_stream():
    assert _content_type_for(Path("/data/ffmpeg.log")) == "application/octet-stream"


# ---------------------------------------------------------------------
# _BufferRequestHandler._plan_range_response
# ---------------------------------------------------------------------

_plan_range_response = timeshift_buffer_plugin._BufferRequestHandler._plan_range_response


def test_plan_range_response_whole_file_when_no_range():
    status, start, length, content_range = _plan_range_response(None, 1000)
    assert status == 200
    assert start == 0
    assert length is None  # do_GET() reads to EOF unbounded, not a fixed length
    assert content_range is None


def test_plan_range_response_partial_content_for_a_real_range():
    status, start, length, content_range = _plan_range_response((10, 20), 1000)
    assert status == 206
    assert start == 10
    assert length == 11  # inclusive 10-20
    assert content_range == "bytes 10-20/1000"


def test_plan_range_response_first_byte_only():
    # The exact regression this pairs with: (0, 0) is satisfiable, not
    # the sentinel -- see test_parse_range_first_byte_only_is_satisfiable_not_the_sentinel.
    status, start, length, content_range = _plan_range_response((0, 0), 1000)
    assert status == 206
    assert start == 0
    assert length == 1
    assert content_range == "bytes 0-0/1000"


# ---------------------------------------------------------------------
# _BufferRequestHandler._check_access_token -- the only access control on
# this file server (see its own comment). Not a static method (needs
# self.path), and BaseHTTPRequestHandler.__init__ does real socket I/O, so
# an instance made without __init__ (_fake_handler()) stands in for self
# here, with only .path set -- the method reads that attribute through the
# handler's own _request_token(), plus the module-level _get_buffer_state
# call, which is monkeypatched the same way elsewhere in this file.
# ---------------------------------------------------------------------

_check_access_token = timeshift_buffer_plugin._BufferRequestHandler._check_access_token


def _fake_handler(path, **attrs):
    """A real handler instance without the socket I/O of its __init__: only what the method under test reads is set."""
    handler = timeshift_buffer_plugin._BufferRequestHandler.__new__(timeshift_buffer_plugin._BufferRequestHandler)
    handler.path = path
    for name, value in attrs.items():
        setattr(handler, name, value)
    return handler


def test_check_access_token_accepts_matching_token(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: {"access_token": "secret123"})

    handler = _fake_handler("/segment0.ts?token=secret123")

    assert _check_access_token(handler, "chan-uuid") == {"access_token": "secret123"}  # the state, for the write


def test_check_access_token_rejects_wrong_token(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: {"access_token": "secret123"})

    handler = _fake_handler("/segment0.ts?token=wrong")

    assert _check_access_token(handler, "chan-uuid") is None


def test_check_access_token_rejects_missing_token_query_param(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: {"access_token": "secret123"})

    handler = _fake_handler("/segment0.ts")  # no ?token= at all

    assert _check_access_token(handler, "chan-uuid") is None


def test_check_access_token_rejects_when_no_buffer_state_exists(monkeypatch):
    """No buffer for this channel at all (e.g. never started, or already
    torn down) -- must deny, not raise, and never treat a missing expected
    token as satisfied by a missing/empty provided one."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)

    handler = _fake_handler("/segment0.ts?token=anything")

    assert _check_access_token(handler, "chan-uuid") is None


def test_check_access_token_rejects_when_expected_token_is_empty_string(monkeypatch):
    """A falsy expected token (empty string, not just missing) must still
    deny -- an empty provided token must never accidentally satisfy it."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: {"access_token": ""})

    handler = _fake_handler("/segment0.ts?token=")

    assert _check_access_token(handler, "chan-uuid") is None


def test_check_access_token_rejects_a_non_ascii_token_instead_of_raising(monkeypatch):
    """Regression test for a real bug: secrets.compare_digest() only
    accepts bytes-like objects or ASCII-only strings -- a percent-encoded
    non-ASCII query value used to raise an uncaught TypeError here rather
    than a clean refusal, propagating straight through do_GET()/do_HEAD()
    with no response ever sent."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: {"access_token": "secret123"})

    handler = _fake_handler("/segment0.ts?token=%C3%A9")  # decodes to "é"

    assert _check_access_token(handler, "chan-uuid") is None


def test_parse_request_url_decodes_the_path_and_splits_the_query():
    parse = timeshift_buffer_plugin._parse_request_url
    assert parse(f"/{_UUID}/seg%5F1.ts?token=a%20b&viewer_id=v&token=c") == (
        f"/{_UUID}/seg_1.ts",
        {"token": ["a b", "c"], "viewer_id": ["v"]},
    )
    assert parse("/x/%2e%2e/y") == ("/x/../y", {})
    assert parse("/x/a.ts?token=") == ("/x/a.ts", {})  # parse_qs drops a blank value
    with pytest.raises(ValueError):
        parse("//[bad/live.m3u8?token=a")


def test_the_handler_parses_a_request_once_and_again_for_the_next_request(monkeypatch):
    calls = []
    real = timeshift_buffer_plugin._parse_request_url
    monkeypatch.setattr(timeshift_buffer_plugin, "_parse_request_url", lambda path: calls.append(path) or real(path))
    handler = _fake_handler(f"/{_UUID}/live.m3u8?token=t&viewer_id=v")

    assert handler._request_token() == "t"
    assert handler._request_viewer_id() == "v"
    assert handler._request_url()[0] == f"/{_UUID}/live.m3u8"
    assert len(calls) == 1

    handler.path = f"/{_UUID}/seg_00001.ts?token=u"  # the next request on the same connection
    assert handler._request_token() == "u"
    assert handler._request_viewer_id() is None
    assert len(calls) == 2


def test_every_reader_of_a_path_urlparse_rejects_raises_and_the_entry_points_answer_400_first():
    """The manifest route and the viewer id used to take the ValueError for "none" while the path resolution and the
    token read let it propagate to handle_error()'s traceback. do_GET() and do_HEAD() now answer such a target with a
    400 before any of them runs (test_http_handler.py sends the request lines), so each simply raises."""
    handler = _fake_handler("//[bad/live.m3u8?token=t&viewer_id=v", server=types.SimpleNamespace(storage_path="/x"))

    for reader in (
        handler._manifest_route_channel,
        handler._request_viewer_id,
        handler._resolve_path,
        handler._request_token,
    ):
        with pytest.raises(ValueError):
            reader()


# ---------------------------------------------------------------------
# _proxy_url
# ---------------------------------------------------------------------


def test_proxy_url_strips_trailing_slash():
    assert (
        timeshift_buffer_plugin._proxy_url(_UUID, "http://127.0.0.1:9191/")
        == f"http://127.0.0.1:9191/proxy/ts/stream/{_UUID}?output_format=mpegts"
    )


def test_proxy_url_no_trailing_slash():
    assert (
        timeshift_buffer_plugin._proxy_url(_UUID, "http://127.0.0.1:9191")
        == f"http://127.0.0.1:9191/proxy/ts/stream/{_UUID}?output_format=mpegts"
    )


# ---------------------------------------------------------------------
# _int_setting
# ---------------------------------------------------------------------


def test_int_setting_parses_a_valid_value():
    assert timeshift_buffer_plugin._int_setting({"segment_seconds": "5"}, "segment_seconds", 2) == 5


def test_int_setting_falls_back_to_default_when_the_key_is_missing():
    assert timeshift_buffer_plugin._int_setting({}, "segment_seconds", 2) == 2


def test_int_setting_falls_back_to_default_for_an_empty_string_the_real_bug_this_fixes():
    """A cleared number field in Dispatcharr's own settings UI can save
    as "" -- a bare int("") raised an uncaught ValueError at the very
    top of run(), breaking every action for that plugin instance."""
    assert timeshift_buffer_plugin._int_setting({"http_port": ""}, "http_port", 9192) == 9192


def test_int_setting_falls_back_to_default_for_a_non_numeric_string():
    assert timeshift_buffer_plugin._int_setting({"http_port": "not-a-number"}, "http_port", 9192) == 9192


def test_int_setting_floors_a_zero_value_at_the_given_minimum_the_real_bug_this_fixes():
    """segment_seconds=0 would otherwise divide by zero in
    _compute_segment_counts(); idle_timeout_seconds=0 would make the
    reaper treat every viewer as stale on every tick."""
    assert timeshift_buffer_plugin._int_setting({"segment_seconds": "0"}, "segment_seconds", 2, minimum=1) == 1


def test_int_setting_floors_a_negative_value_at_the_given_minimum():
    assert timeshift_buffer_plugin._int_setting({"buffer_minutes": "-5"}, "buffer_minutes", 60, minimum=1) == 1


def test_int_setting_with_no_minimum_allows_zero_and_negative_values():
    assert timeshift_buffer_plugin._int_setting({"x": "0"}, "x", 1) == 0
    assert timeshift_buffer_plugin._int_setting({"x": "-5"}, "x", 1) == -5


def test_int_setting_passes_through_a_valid_value_already_above_the_minimum():
    assert timeshift_buffer_plugin._int_setting({"segment_seconds": "5"}, "segment_seconds", 2, minimum=1) == 5


def test_int_setting_caps_a_value_above_the_given_maximum_the_real_bug_this_fixes():
    """http_port=70000 parses fine as a plain int, but socket.bind()
    then raises OverflowError -- not the OSError _ensure_http_server_
    running() actually catches -- breaking every action the same way an
    unparseable value did, since this runs before action dispatch."""
    assert (
        timeshift_buffer_plugin._int_setting({"http_port": "70000"}, "http_port", 9192, minimum=1, maximum=65535)
        == 65535
    )


def test_int_setting_passes_through_a_valid_value_already_below_the_maximum():
    assert (
        timeshift_buffer_plugin._int_setting({"http_port": "9192"}, "http_port", 9192, minimum=1, maximum=65535) == 9192
    )


def test_int_setting_with_no_maximum_allows_an_arbitrarily_large_value():
    assert timeshift_buffer_plugin._int_setting({"x": "999999"}, "x", 1) == 999999


# ---------------------------------------------------------------------
# _str_setting
# ---------------------------------------------------------------------


def test_str_setting_passes_through_a_valid_value():
    assert (
        timeshift_buffer_plugin._str_setting({"storage_path": "/mnt/data"}, "storage_path", "/data/timeshift")
        == "/mnt/data"
    )


def test_str_setting_falls_back_to_default_when_the_key_is_missing():
    assert timeshift_buffer_plugin._str_setting({}, "storage_path", "/data/timeshift") == "/data/timeshift"


def test_str_setting_falls_back_to_default_for_an_empty_string_the_real_bug_this_fixes():
    """A cleared text field in Dispatcharr's own settings UI can save as
    "" -- Path("") is the worker process's own current working
    directory, so this would otherwise silently redirect every buffer's
    files (and the HTTP server's own served root) there instead of
    failing loudly."""
    assert (
        timeshift_buffer_plugin._str_setting({"storage_path": ""}, "storage_path", "/data/timeshift")
        == "/data/timeshift"
    )


def test_str_setting_falls_back_to_default_for_a_whitespace_only_string():
    assert (
        timeshift_buffer_plugin._str_setting({"storage_path": "   "}, "storage_path", "/data/timeshift")
        == "/data/timeshift"
    )


def test_str_setting_falls_back_to_default_for_a_non_string_value():
    assert (
        timeshift_buffer_plugin._str_setting({"storage_path": 123}, "storage_path", "/data/timeshift")
        == "/data/timeshift"
    )


def test_str_setting_does_not_reject_a_relative_path():
    # Unusual, but not itself invalid -- only an emptied/missing/non-string
    # value falls back to the default.
    assert (
        timeshift_buffer_plugin._str_setting({"storage_path": "relative/dir"}, "storage_path", "/data/timeshift")
        == "relative/dir"
    )


def test_str_setting_strips_a_pasted_space_from_storage_path():
    # " /data/timeshift" as typed is a relative path under the worker's working directory.
    assert (
        timeshift_buffer_plugin._str_setting({"storage_path": " /data/timeshift"}, "storage_path", "/x")
        == "/data/timeshift"
    )


def test_start_ffmpeg_strips_a_trailing_space_from_internal_base_url(tmp_path, monkeypatch):
    commands = []
    monkeypatch.setattr(
        timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: commands.append(cmd) or _FakeProc()
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)

    timeshift_buffer_plugin._start_ffmpeg(
        _UUID, {}, {"storage_path": str(tmp_path), "internal_base_url": "http://127.0.0.1:9191 \t"}, _FakeLogger()
    )

    cmd = commands[0]
    assert cmd[cmd.index("-i") + 1].startswith("http://127.0.0.1:9191/proxy/")


# _internal_base_url: a modular 0.34 install runs the plugin in the Celery container, where 127.0.0.1:9191 is not
# Dispatcharr (checked live 2026-11-19 and 2026-11-20); the default then follows Dispatcharr's own DVR stream base URL.
# Everywhere else it is loopback on DISPATCHARR_PORT, where the all-in-one image's nginx listens.

_MODULAR = {"DISPATCHARR_ENV": "modular", "DISPATCHARR_PORT": "9191"}
_DISPATCHARR_ENV_VARS = (
    "DISPATCHARR_ENV",
    "DISPATCHARR_INTERNAL_TS_BASE_URL",
    "DISPATCHARR_WEB_HOST",
    "DISPATCHARR_PORT",
)


@pytest.fixture(autouse=True)
def _no_dispatcharr_environment(monkeypatch):
    """Inside a Dispatcharr container these are set, and _start_ffmpeg() reads them."""
    for name in _DISPATCHARR_ENV_VARS:
        monkeypatch.delenv(name, raising=False)


def _closed(port):
    return False


def _resolve(settings, environ, loopback=_closed):
    return timeshift_buffer_plugin._internal_base_url(settings, environ, loopback)


@pytest.mark.parametrize("settings", [{}, {"internal_base_url": "http://127.0.0.1:9191"}, {"internal_base_url": " "}])
def test_internal_base_url_default_on_a_modular_install_is_the_web_container(settings):
    assert _resolve(settings, _MODULAR) == "http://web:9191"
    assert _resolve(settings, {"DISPATCHARR_ENV": " Modular "}) == "http://web:9191"
    environ = dict(_MODULAR, DISPATCHARR_WEB_HOST="dispatcharr-web", DISPATCHARR_PORT="8080")
    assert _resolve(settings, environ) == "http://dispatcharr-web:8080"
    # Blank variables count as absent.
    assert _resolve(settings, dict(_MODULAR, DISPATCHARR_WEB_HOST="", DISPATCHARR_PORT=" ")) == "http://web:9191"


def test_internal_base_url_keeps_loopback_where_it_answers():
    """Dispatcharr 0.33 runs plugin actions in the web container even on a modular install: loopback stays."""
    asked = []

    def answers(port):
        asked.append(port)
        return True

    environ = dict(_MODULAR, DISPATCHARR_INTERNAL_TS_BASE_URL="http://proxyhost:5656")
    assert _resolve({}, environ, answers) == "http://127.0.0.1:9191"
    assert _resolve({}, dict(environ, DISPATCHARR_PORT="8080"), answers) == "http://127.0.0.1:8080"
    assert asked == [9191, 8080]


def test_internal_base_url_on_a_modular_install_with_a_port_nginx_would_not_take():
    asked = []

    def closed(port):
        asked.append(port)
        return False

    assert _resolve({}, dict(_MODULAR, DISPATCHARR_PORT="80a"), closed) == "http://web:9191"
    assert asked == [9191]


def test_internal_base_url_does_not_take_the_plugins_own_port_for_dispatcharr():
    """The Buffer server already listens in the Celery container, so loopback on its port is the plugin itself."""

    def never_asked(port):
        raise AssertionError("the plugin's own port is not checked")

    environ = dict(_MODULAR, DISPATCHARR_PORT="9192")
    assert _resolve({}, environ, never_asked) == "http://web:9192"
    assert _resolve({"http_port": "9300"}, dict(_MODULAR, DISPATCHARR_PORT="9300"), never_asked) == "http://web:9300"
    assert _resolve({"http_port": "9300"}, environ, lambda port: True) == "http://127.0.0.1:9192"


def test_internal_base_url_default_follows_dispatcharrs_explicit_override_on_a_modular_install():
    environ = dict(_MODULAR, DISPATCHARR_INTERNAL_TS_BASE_URL="http://proxyhost:5656/ ")
    assert _resolve({}, environ) == "http://proxyhost:5656"
    assert _resolve({}, dict(_MODULAR, DISPATCHARR_INTERNAL_TS_BASE_URL="  ")) == "http://web:9191"


@pytest.mark.parametrize(
    "environ", [{}, {"DISPATCHARR_ENV": "aio"}, {"DISPATCHARR_ENV": "dev"}, {"DISPATCHARR_ENV": ""}]
)
def test_internal_base_url_keeps_loopback_on_one_container(environ):
    def never_asked(port):
        raise AssertionError("loopback is only checked on a modular install")

    assert _resolve({}, environ, never_asked) == "http://127.0.0.1:9191"
    assert _resolve({"internal_base_url": "http://127.0.0.1:9191/"}, environ, never_asked) == "http://127.0.0.1:9191"
    # Dispatcharr's own override is for its recordings; one container keeps loopback.
    environ = dict(environ, DISPATCHARR_INTERNAL_TS_BASE_URL="http://127.0.0.1:5656")
    assert _resolve({}, environ, never_asked) == "http://127.0.0.1:9191"
    # The all-in-one image's nginx listens on DISPATCHARR_PORT (docker/init/03-init-dispatcharr.sh).
    environ = dict(environ, DISPATCHARR_PORT="8080")
    assert _resolve({}, environ, never_asked) == "http://127.0.0.1:8080"
    assert _resolve({"internal_base_url": "http://127.0.0.1:9191/"}, environ, never_asked) == "http://127.0.0.1:8080"
    assert _resolve({"internal_base_url": "http://127.0.0.1:9292"}, environ, never_asked) == "http://127.0.0.1:9292"


@pytest.mark.parametrize(
    ("value", "port"),
    [
        (None, "9191"),
        ("", "9191"),
        ("  ", "9191"),
        ("8080", "8080"),
        # nginx's check is on the raw value, so a stray space leaves it on 9191.
        (" 8080", "9191"),
        ("8080 ", "9191"),
        ("08080", "8080"),
        ("65535", "65535"),
        ("1", "1"),
        # Not a whole number: Dispatcharr's nginx falls back to 9191.
        ("80a", "9191"),
        ("-1", "9191"),
        ("8080.0", "9191"),
        ("\u0668\u0660\u0668\u0660", "9191"),
        # No TCP port: socket.create_connection() would raise OverflowError, not OSError.
        ("0", "9191"),
        ("65536", "9191"),
        ("99999999999999999999", "9191"),
    ],
)
def test_dispatcharr_port(value, port):
    environ = {} if value is None else {"DISPATCHARR_PORT": value}
    assert timeshift_buffer_plugin._dispatcharr_port(environ) == port


def test_internal_base_url_keeps_a_value_the_user_changed():
    environ = dict(_MODULAR, DISPATCHARR_INTERNAL_TS_BASE_URL="http://proxyhost:5656")
    for value in ("http://127.0.0.1:9292", "http://web:9191", "http://localhost:9191"):
        assert _resolve({"internal_base_url": f" {value} "}, environ) == value


def test_loopback_answers_tells_a_listening_port_from_a_closed_one():
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        port = listener.getsockname()[1]
        assert timeshift_buffer_plugin._loopback_answers(port)
    assert not timeshift_buffer_plugin._loopback_answers(port)


def test_start_ffmpeg_reads_from_the_web_container_on_a_modular_install(tmp_path, monkeypatch):
    commands = []
    monkeypatch.setattr(
        timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: commands.append(cmd) or _FakeProc()
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_loopback_answers", _closed)
    monkeypatch.setenv("DISPATCHARR_ENV", "modular")
    monkeypatch.setenv("DISPATCHARR_PORT", "9191")
    logger = _FakeLogger()

    timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, logger)

    cmd = commands[0]
    assert cmd[cmd.index("-i") + 1].startswith(f"http://web:9191/proxy/ts/stream/{_UUID}?")


def test_start_ffmpeg_reads_from_dispatcharr_port_on_one_container(tmp_path, monkeypatch):
    commands = []
    monkeypatch.setattr(
        timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: commands.append(cmd) or _FakeProc()
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)
    monkeypatch.setenv("DISPATCHARR_ENV", "aio")
    monkeypatch.setenv("DISPATCHARR_PORT", "8080")

    timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    cmd = commands[0]
    assert cmd[cmd.index("-i") + 1].startswith(f"http://127.0.0.1:8080/proxy/ts/stream/{_UUID}?")


@pytest.mark.parametrize(
    ("environ", "logged"), [({}, False), ({"DISPATCHARR_ENV": "aio", "DISPATCHARR_PORT": "8080"}, True)]
)
def test_start_ffmpeg_logs_only_an_address_other_than_the_setting(tmp_path, monkeypatch, environ, logged):
    """A default typed with a trailing slash resolves to the same address without it: nothing to report."""
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)
    for name, value in environ.items():
        monkeypatch.setenv(name, value)
    logger = _FakeLogger()

    settings = {"storage_path": str(tmp_path), "internal_base_url": "http://127.0.0.1:9191/"}
    timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, settings, logger)

    assert any("left at its default" in message for _, message in logger.calls) is logged


# ---------------------------------------------------------------------
# _compute_segment_counts
# ---------------------------------------------------------------------


def test_compute_segment_counts_typical_values():
    visible, wrap = timeshift_buffer_plugin._compute_segment_counts(buffer_minutes=60, segment_seconds=2)

    assert visible == 1800
    assert wrap == 3600


def test_compute_segment_counts_invariant_matches_buffer_window():
    """The exact invariant docs/TIMESHIFT.md cites to rule out a
    suspected ~89s audio-sync-error correlation: visible_segments *
    segment_seconds always reduces to the full buffer window in
    seconds, for any segment_seconds that evenly divides it."""
    for buffer_minutes, segment_seconds in [(60, 2), (5, 1), (300, 6), (1, 1)]:
        visible, _ = timeshift_buffer_plugin._compute_segment_counts(buffer_minutes, segment_seconds)
        assert visible * segment_seconds == buffer_minutes * 60


def test_compute_segment_counts_wrap_is_double_visible():
    visible, wrap = timeshift_buffer_plugin._compute_segment_counts(buffer_minutes=10, segment_seconds=5)

    assert wrap == visible * 2


def test_compute_segment_counts_floors_at_one_when_segment_longer_than_buffer():
    """A segment_seconds larger than the whole configured buffer window
    must still produce a playable single-segment playlist, not 0."""
    visible, wrap = timeshift_buffer_plugin._compute_segment_counts(buffer_minutes=1, segment_seconds=120)

    assert visible == 1
    assert wrap == 2


def test_compute_segment_counts_caps_the_listed_segments():
    """The 2026-10-23 sweep: a day of 2-second segments listed 43,200, every one in each manifest answer. The cap
    shortens the window rather than the segments; a day still fits once the segments are long enough."""
    cap = timeshift_buffer_plugin._MAX_VISIBLE_SEGMENTS
    assert cap == 7200
    assert timeshift_buffer_plugin._compute_segment_counts(1440, 2) == (cap, cap * 2)
    assert timeshift_buffer_plugin._compute_segment_counts(241, 2) == (cap, cap * 2)
    assert timeshift_buffer_plugin._compute_segment_counts(240, 2) == (7200, 14400)
    assert timeshift_buffer_plugin._compute_segment_counts(1440, 12) == (7200, 14400)
    assert timeshift_buffer_plugin._compute_segment_counts(1440, 20) == (4320, 8640)
    assert timeshift_buffer_plugin._compute_segment_counts(1440, 1) == (cap, cap * 2)


# ---------------------------------------------------------------------
# _build_ffmpeg_command
# ---------------------------------------------------------------------


def test_build_ffmpeg_command_omits_headers_flag_when_none():
    cmd = timeshift_buffer_plugin._build_ffmpeg_command(
        "http://example/proxy", None, 2, "/data/live.m3u8", 1800, "seg_%05d.ts"
    )

    assert "-headers" not in cmd


def test_build_ffmpeg_command_places_headers_flag_immediately_before_input():
    """Confirmed live: ffmpeg applies -headers to the input that follows
    it, not globally -- must appear immediately before -i, not just
    somewhere in the argv."""
    cmd = timeshift_buffer_plugin._build_ffmpeg_command(
        "http://example/proxy", "X-Real-IP: 1.2.3.4\r\n", 2, "/data/live.m3u8", 1800, "seg_%05d.ts"
    )

    i_index = cmd.index("-i")
    assert cmd[i_index - 2 : i_index] == ["-headers", "X-Real-IP: 1.2.3.4\r\n"]
    assert cmd[i_index + 1] == "http://example/proxy"


def test_build_ffmpeg_command_never_includes_reset_timestamps():
    """The exact flag this project deliberately removed -- see this
    function's own docstring for the seeking regression it caused."""
    cmd = timeshift_buffer_plugin._build_ffmpeg_command(
        "http://example/proxy", None, 2, "/data/live.m3u8", 1800, "seg_%05d.ts"
    )

    assert "-reset_timestamps" not in cmd


def _mapped_command(**kw):
    return timeshift_buffer_plugin._build_ffmpeg_command(
        "http://example/proxy", None, 2, "/data/live.m3u8", 1800, "seg_%05d.ts", "0:a:u?", **kw
    )


def test_build_ffmpeg_command_uses_the_segment_muxer_with_one_muxer_across_files_and_a_visible_window():
    """The segment muxer (0.8.19), so subtitle streams stay in the MPEG-TS; -individual_header_trailer 0 is what keeps
    one MPEG-TS muxer, and so one run of continuity counters, across the files (see _build_ffmpeg_command's
    docstring and the real-ffmpeg continuity test below)."""
    cmd = _mapped_command()

    assert cmd[cmd.index("-f") + 1] == "segment"
    assert cmd[cmd.index("-segment_format") + 1] == "mpegts"
    assert cmd[cmd.index("-segment_time") + 1] == "2"
    assert cmd[cmd.index("-individual_header_trailer") + 1] == "0"
    assert cmd[cmd.index("-segment_list") + 1] == "/data/live.m3u8"
    assert cmd[cmd.index("-segment_list_type") + 1] == "m3u8"
    assert cmd[cmd.index("-segment_list_size") + 1] == "1800"
    assert cmd[cmd.index("-segment_list_flags") + 1] == "+live"
    assert cmd[cmd.index("-segment_start_number") + 1] == "0"
    assert cmd[-1] == "seg_%05d.ts"
    # nothing of the hls muxer's, and no -segment_wrap, which recycled file names under a reader (0.7.x)
    assert not any(a.startswith("-hls") or a == "-segment_wrap" for a in cmd)


def test_build_ffmpeg_command_flushes_each_segment_before_the_playlist_names_it():
    """The segment muxer renames the playlist before it closes the segment it lists; +flush_packets makes its MPEG-TS
    muxer's flush at the segment's end write every byte first (see _build_ffmpeg_command's comment)."""
    cmd = _mapped_command()

    assert cmd[cmd.index("-fflags") + 1] == "+flush_packets"
    assert cmd.index("-i") < cmd.index("-fflags") < cmd.index("-f")


def test_build_ffmpeg_command_numbers_on_from_the_start_number():
    cmd = _mapped_command(start_number=4711)

    assert cmd[cmd.index("-segment_start_number") + 1] == "4711"


def test_build_ffmpeg_command_uses_stream_copy_not_re_encode():
    cmd = timeshift_buffer_plugin._build_ffmpeg_command(
        "http://example/proxy", None, 2, "/data/live.m3u8", 1800, "seg_%05d.ts"
    )

    assert cmd[cmd.index("-c") + 1] == "copy"


def test_build_ffmpeg_command_maps_the_first_video_every_usable_audio_and_every_subtitle_stream():
    """Without -map, ffmpeg keeps one audio stream, so a channel's other audio languages never reached the buffer.
    Subtitles in the audio map's own spelling, the one this ffmpeg reads; no -map 0. The real-ffmpeg tests below show
    why each stream type is mapped as it is."""
    for audio_map, subtitle_map in zip(
        timeshift_buffer_plugin._AUDIO_MAP_SPELLINGS, ("0:s:u?", "0:s:u:?"), strict=True
    ):
        cmd = timeshift_buffer_plugin._build_ffmpeg_command(
            "http://example/proxy", None, 2, "/data/live.m3u8", 1800, "seg_%05d.ts", audio_map
        )

        maps = [cmd[i + 1] for i, a in enumerate(cmd) if a == "-map"]
        assert maps == ["0:v:0?", audio_map, subtitle_map]
        # output options: after the input, before the output format
        assert cmd.index("-i") < cmd.index("-map") < cmd.index("-f")
        assert cmd[cmd.index("-max_interleave_delta") + 1] == "100K"
        assert cmd.index("-i") < cmd.index("-max_interleave_delta") < cmd.index("-f")


def test_build_ffmpeg_command_without_an_audio_map_is_the_0_8_18_fallback_on_the_hls_muxer():
    """The fallback (an ffmpeg that reads neither spelling, or the restart of a start that found no picture size for its
    video): ffmpeg's own pick of streams with -sn, on the hls muxer, which copies a video stream with no picture size
    where the segment muxer refuses it (see the real-ffmpeg tests below). 0.8.18's fallback argv, plus -start_number for
    a stream-switch restart and the first packet's timestamp."""
    cmd = timeshift_buffer_plugin._build_ffmpeg_command(
        "http://example/proxy", None, 2, "/data/live.m3u8", 1800, "seg_%05d.ts", None, start_number=12
    )

    assert "-map" not in cmd
    assert "-max_interleave_delta" not in cmd
    assert cmd == [
        "ffmpeg", "-nostdin", "-loglevel", "warning", "-i", "http://example/proxy",
        *timeshift_buffer_plugin._FIRST_VIDEO_TIMESTAMP_ARGS, "-sn", "-c", "copy",
        "-f", "hls", "-hls_time", "2", "-hls_list_size", "1800",
        # as many kept past the list as listed: the same margin the reaper's sweep keeps (segment_keep_extra)
        "-hls_delete_threshold", "1800", "-hls_flags", "delete_segments+omit_endlist", "-start_number", "12",
        "-hls_segment_filename", "seg_%05d.ts", "/data/live.m3u8",
    ]  # fmt: skip


def test_build_ffmpeg_command_fallback_delete_margin_is_at_least_one():
    cmd = timeshift_buffer_plugin._build_ffmpeg_command(
        "http://example/proxy", None, 2, "/data/live.m3u8", 1, "seg_%05d.ts", None
    )

    assert cmd[cmd.index("-hls_delete_threshold") + 1] == "1"


_needs_ffmpeg_and_ffprobe = pytest.mark.skipif(
    (shutil.which("ffmpeg") is None or shutil.which("ffprobe") is None) and not os.environ.get("REQUIRE_FFMPEG"),
    reason="ffmpeg/ffprobe not installed",
)


# Lines from real runs of _ffmpeg_maps_audio_with()'s command (2026-11-09, ffmpeg 6.1.1): with `0:a:u?`, and with
# `0:a:u:?`, which 6.1 skips as an invalid specifier, still exiting 0, then picks one stream by default.
_FFMPEG_MAPPED_BOTH = """Stream mapping:
  Stream #0:0 -> #0:0 (copy)
  Stream #0:1 -> #0:1 (copy)
size=N/A time=00:00:00.09 bitrate=N/A speed= 404x
"""
_FFMPEG_DEFAULT_PICK = """[null @ 0x5805e2fa5080] Invalid stream specifier: a:u:.
Stream mapping:
  Stream #0:0 -> #0:0 (copy)
size=N/A time=00:00:00.09 bitrate=N/A speed= 444x
"""


def test_audio_map_maps_audio_needs_both_streams_in_the_mapping_section():
    assert timeshift_buffer_plugin._audio_map_maps_audio(_FFMPEG_MAPPED_BOTH)
    assert not timeshift_buffer_plugin._audio_map_maps_audio(_FFMPEG_DEFAULT_PICK)
    # an input listing names the streams too; only the mapping section counts
    assert not timeshift_buffer_plugin._audio_map_maps_audio(
        "Stream #0:0 -> #0:0 (copy)\nStream #0:1 -> #0:1 (copy)\nStream mapping:\n"
    )
    assert not timeshift_buffer_plugin._audio_map_maps_audio("")


@_needs_ffmpeg_and_ffprobe
def test_the_audio_map_probe_rejects_a_spelling_this_ffmpeg_skips():
    """On the ffmpeg CI installs (6.1), `0:a:u:?` is skipped as invalid with exit 0; the probe must not take it. On
    ffmpeg 8.1 it is the other way round (`0:a:u?` fails to parse), checked live, not here."""
    results = {
        s: timeshift_buffer_plugin._ffmpeg_maps_audio_with(s) for s in timeshift_buffer_plugin._AUDIO_MAP_SPELLINGS
    }
    assert list(results.values()).count(True) == 1, results


def test_select_audio_map_takes_the_first_spelling_that_works_or_none():
    first, second = timeshift_buffer_plugin._AUDIO_MAP_SPELLINGS
    tried = []

    def only(ok):
        return lambda spelling: tried.append(spelling) or spelling in ok

    assert timeshift_buffer_plugin._select_audio_map(only({first, second})) == first
    assert timeshift_buffer_plugin._select_audio_map(only({second})) == second
    tried.clear()
    assert timeshift_buffer_plugin._select_audio_map(only(set())) is None
    assert tried == [first, second]


def test_select_audio_map_is_inconclusive_when_a_spelling_could_not_be_tried():
    first, second = timeshift_buffer_plugin._AUDIO_MAP_SPELLINGS
    unset = timeshift_buffer_plugin._AUDIO_MAP_UNSET

    assert timeshift_buffer_plugin._select_audio_map(lambda s: None if s == first else False) is unset
    assert timeshift_buffer_plugin._select_audio_map(lambda s: False if s == first else None) is unset
    # one that works still wins over one that could not be tried
    assert timeshift_buffer_plugin._select_audio_map(lambda s: None if s == first else True) == second


def test_usable_audio_map_does_not_keep_a_probe_that_could_not_run(monkeypatch):
    """A timeout or fork failure says nothing about the ffmpeg: that start gets the fallback, and the next one probes
    again instead of the worker buffering one audio track until it restarts."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_usable_audio_map_cache", timeshift_buffer_plugin._AUDIO_MAP_UNSET)
    answers = iter([None, None, True])
    probes = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_maps_audio_with", lambda s: probes.append(s) or next(answers))
    logger = _FakeLogger()

    assert timeshift_buffer_plugin._usable_audio_map(logger) is None
    assert timeshift_buffer_plugin._usable_audio_map_cache is timeshift_buffer_plugin._AUDIO_MAP_UNSET
    assert timeshift_buffer_plugin._usable_audio_map(logger) == timeshift_buffer_plugin._AUDIO_MAP_SPELLINGS[0]
    assert timeshift_buffer_plugin._usable_audio_map(logger) == timeshift_buffer_plugin._AUDIO_MAP_SPELLINGS[0]

    assert len(probes) == 3
    assert [lvl for lvl, _ in logger.calls] == ["warning"]


def test_usable_audio_map_probes_once_per_process_and_warns_once_when_none_works(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin, "_usable_audio_map_cache", timeshift_buffer_plugin._AUDIO_MAP_UNSET)
    probes = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_maps_audio_with", lambda s: probes.append(s) or False)
    logger = _FakeLogger()

    assert timeshift_buffer_plugin._usable_audio_map(logger) is None
    assert timeshift_buffer_plugin._usable_audio_map(logger) is None

    assert probes == list(timeshift_buffer_plugin._AUDIO_MAP_SPELLINGS)
    assert [lvl for lvl, _ in logger.calls] == ["warning"]


@pytest.mark.parametrize(
    "error,expected",
    [
        (FileNotFoundError("ffmpeg"), False),
        (BlockingIOError("fork"), None),
        (subprocess.TimeoutExpired("ffmpeg", 5), None),
    ],
    ids=["no-ffmpeg-is-an-answer", "fork-failure-is-not", "timeout-is-not"],
)
def test_ffmpeg_maps_audio_with_tells_a_missing_ffmpeg_from_a_run_that_failed(monkeypatch, error, expected):
    def fail(*a, **kw):
        raise error

    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "run", fail)

    assert timeshift_buffer_plugin._ffmpeg_maps_audio_with("0:a:u?") is expected


def _ts_continuity_breaks(segment_paths):
    """Counts, over every PID in every consecutive pair of segment files, the first packet whose continuity counter
    is not what the previous file's last packet of that PID leads to (a payload packet increments it, an
    adaptation-only one repeats it)."""
    breaks = 0
    last = {}
    for path in segment_paths:
        data = path.read_bytes()
        seen = set()
        for i in range(0, len(data) - 187, 188):
            pid = ((data[i + 1] & 0x1F) << 8) | data[i + 2]
            if pid == 0x1FFF:
                continue
            afc = (data[i + 3] >> 4) & 3
            cc = data[i + 3] & 15
            if pid not in seen:
                seen.add(pid)
                if pid in last:
                    prev_cc, _ = last[pid]
                    expected = (prev_cc + 1) % 16 if afc & 1 else prev_cc
                    if cc != expected:
                        breaks += 1
            last[pid] = (cc, afc)
    return breaks


# CI sets REQUIRE_FFMPEG so a missing ffmpeg is a failure there, not a silent skip of the only guard
# on the continuity-counter fix (the hls muxer in 0.8.0, -individual_header_trailer 0 since 0.8.19).
@pytest.mark.parametrize("mapped", [True, False], ids=["segment-muxer", "hls-fallback"])
@pytest.mark.skipif(
    shutil.which("ffmpeg") is None and not os.environ.get("REQUIRE_FFMPEG"), reason="ffmpeg not installed"
)
def test_buffer_segments_keep_one_continuity_counter_across_files(tmp_path, mapped):
    """The files the addon splices into one byte stream must not each restart the MPEG-TS continuity counters (see
    _build_ffmpeg_command's docstring): the segment muxer's default does, with -individual_header_trailer 0 it does
    not. Runs the real ffmpeg with the plugin's own argv, and the fallback's, over a generated stream."""
    source = tmp_path / "in.ts"
    gen = subprocess.run(
        [
            "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc=duration=14:size=160x120:rate=25",
            "-f", "lavfi", "-i", "sine=duration=14", "-c:v", "libx264", "-g", "25", "-c:a", "aac", "-f", "mpegts",
            str(source),
        ],
        capture_output=True,
    )  # fmt: skip
    if gen.returncode != 0:
        if os.environ.get("REQUIRE_FFMPEG"):
            # CI installs a full ffmpeg and sets this: a skip here would again let the only continuity-counter guard
            # silently not run (the first 0.8.0 sweep found exactly that for a missing binary).
            pytest.fail("this ffmpeg cannot generate the test stream (needs libx264/aac)")
        pytest.skip("this ffmpeg cannot generate the test stream (needs libx264/aac)")

    run = _run_buffer_ffmpeg(source, tmp_path / "chan", **({} if mapped else {"audio_map": None}))
    assert run.returncode == 0, run.stderr.decode(errors="replace")
    out = tmp_path / "chan"

    segments = sorted(out.glob("seg_*.ts"))
    assert len(segments) >= 4
    assert _ts_continuity_breaks(segments) == 0


def _generate_or_skip(args, what):
    gen = subprocess.run(["ffmpeg", "-v", "error", *args], capture_output=True)
    if gen.returncode != 0:
        message = f"this ffmpeg cannot generate {what}: {gen.stderr.decode(errors='replace')[-300:]}"
        if os.environ.get("REQUIRE_FFMPEG"):
            pytest.fail(message)
        pytest.skip(message)


_PROBED = object()


def _run_buffer_ffmpeg(source, out, audio_map=_PROBED, start_number=0, visible=10):
    """The plugin's argv with the audio map the plugin's own probe picks for this ffmpeg, as _start_ffmpeg() does (or
    the one given: None is the fallback argv)."""
    out.mkdir(exist_ok=True)
    if audio_map is _PROBED:
        audio_map = timeshift_buffer_plugin._select_audio_map(timeshift_buffer_plugin._ffmpeg_maps_audio_with)
        assert isinstance(audio_map, str), "this ffmpeg reads neither audio-map spelling"
    cmd = timeshift_buffer_plugin._build_ffmpeg_command(
        str(source), None, 2, str(out / "live.m3u8"), visible, "seg_%05d.ts", audio_map, start_number
    )
    return subprocess.run(cmd, cwd=out, capture_output=True, timeout=60)


def _segment_streams(segment):
    """(codec_type, language) of each stream in one segment file, in order."""
    probe = subprocess.run(
        [
            "ffprobe", "-v", "error", "-show_entries", "stream=codec_type:stream_tags=language", "-of", "json",
            str(segment),
        ],
        capture_output=True,
        check=True,
    )  # fmt: skip
    return [(s["codec_type"], s.get("tags", {}).get("language")) for s in json.loads(probe.stdout)["streams"]]


_TWO_LANGUAGE_SOURCE = [
    "-f", "lavfi", "-i", "testsrc=duration=6:size=160x120:rate=25",
    "-f", "lavfi", "-i", "sine=frequency=440:duration=6",
    "-f", "lavfi", "-i", "sine=frequency=880:duration=6",
]  # fmt: skip


@_needs_ffmpeg_and_ffprobe
def test_buffer_segments_carry_every_audio_track_and_no_data_stream(tmp_path):
    """The real ffmpeg with the plugin's own argv: both audio languages reach the segments (only the first did
    before), and a data stream in the source is left out rather than copied."""
    blob = tmp_path / "data.bin"
    blob.write_bytes(bytes(range(256)) * 64)
    source = tmp_path / "in.ts"
    _generate_or_skip(
        [
            *_TWO_LANGUAGE_SOURCE, "-f", "data", "-i", str(blob),
            "-map", "0", "-map", "1", "-map", "2", "-map", "3",
            "-c:v", "libx264", "-g", "25", "-c:a", "aac", "-c:d", "copy",
            "-metadata:s:a:0", "language=eng", "-metadata:s:a:1", "language=spa", "-f", "mpegts", str(source),
        ],
        "a two-language stream with a data track (needs libx264/aac)",
    )  # fmt: skip

    run = _run_buffer_ffmpeg(source, tmp_path / "chan")

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    assert _segment_streams(tmp_path / "chan" / "seg_00000.ts") == [
        ("video", None),
        ("audio", "eng"),
        ("audio", "spa"),
    ]


def _drop_ts_pid(source, dest, pid):
    data = source.read_bytes()
    kept = bytearray()
    dropped = 0
    for i in range(0, len(data) - 187, 188):
        packet = data[i : i + 188]
        if ((packet[1] & 0x1F) << 8) | packet[2] == pid:
            dropped += 1
            continue
        kept += packet
    dest.write_bytes(bytes(kept))
    return dropped


@_needs_ffmpeg_and_ffprobe
def test_an_audio_track_that_is_declared_but_never_sent_does_not_stop_the_buffer(tmp_path):
    """A track the programme map lists but no packet ever arrives for has no sample rate after probing. Mapped
    without `:u`, measured with ffmpeg 6.1: "sample rate not set", "Could not write header", exit before the first
    segment, where the old unmapped command passed it over. The buffer must still start, with the tracks that are
    there."""
    # (fails on a plain 0:a? map, not on the 0.8.17 command, which mapped nothing)
    full = tmp_path / "full.ts"
    _generate_or_skip(
        [
            *_TWO_LANGUAGE_SOURCE, "-map", "0", "-map", "1", "-map", "2",
            "-c:v", "libx264", "-g", "25", "-c:a", "aac", "-f", "mpegts", str(full),
        ],
        "a two-language stream (needs libx264/aac)",
    )  # fmt: skip
    source = tmp_path / "in.ts"
    # The mpegts muxer numbers elementary streams from 0x100, so the second audio track is 0x102.
    assert _drop_ts_pid(full, source, 0x102) > 0

    run = _run_buffer_ffmpeg(source, tmp_path / "chan")

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    assert [t for t, _ in _segment_streams(tmp_path / "chan" / "seg_00000.ts")] == ["video", "audio"]


@_needs_ffmpeg_and_ffprobe
def test_a_channel_with_no_video_still_buffers_every_audio_track(tmp_path):
    source = tmp_path / "in.ts"
    _generate_or_skip(
        [
            "-f", "lavfi", "-i", "sine=frequency=440:duration=6", "-f", "lavfi", "-i", "sine=frequency=880:duration=6",
            "-map", "0", "-map", "1", "-c:a", "aac", "-f", "mpegts", str(source),
        ],
        "an audio-only stream (needs aac)",
    )  # fmt: skip

    run = _run_buffer_ffmpeg(source, tmp_path / "chan")

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    assert [t for t, _ in _segment_streams(tmp_path / "chan" / "seg_00000.ts")] == ["audio", "audio"]


# Raw elementary-stream inputs ffmpeg's dvbsub and dvbtxt demuxers accept, so a test can put a real dvb_subtitle or
# dvb_teletext stream into a TS without a broadcast capture: an end-of-display-set segment per packet, and a teletext
# PES payload of data_identifier 0x10 plus three 46-byte stuffing units.
_DVBSUB_RAW = bytes.fromhex("20000f8000010000ff") * 200
_TELETEXT_RAW = (b"\x10" + (b"\xff\x2c" + b"\xff" * 44) * 3) * 200


@pytest.mark.parametrize(
    "fmt,raw",
    [("dvbsub", _DVBSUB_RAW), ("dvbtxt", _TELETEXT_RAW)],
    ids=["dvb_subtitle", "dvb_teletext"],
)
@_needs_ffmpeg_and_ffprobe
def test_a_channel_with_a_subtitle_stream_buffers_it(tmp_path, fmt, raw):
    """DVB subtitles and teletext reach every segment, beside both audio tracks, with the continuity counters running
    on across the files. The hls muxer, 0.8.0 to 0.8.18, sent any mapped subtitle stream to a WebVTT muxer, which
    refuses both ("Exactly one WebVTT stream is needed", "Could not write header", no segment): 0.8.17 failed every
    teletext channel this way (ffmpeg's default selection picked it), and 0.8.18 left subtitles out."""
    raw_path = tmp_path / "sub.raw"
    raw_path.write_bytes(raw)
    source = tmp_path / "in.ts"
    _generate_or_skip(
        [
            *_TWO_LANGUAGE_SOURCE, "-f", fmt, "-i", str(raw_path),
            "-map", "0", "-map", "1", "-map", "2", "-map", "3",
            "-c:v", "libx264", "-g", "25", "-c:a", "aac", "-c:s", "copy", "-f", "mpegts", str(source),
        ],
        f"a stream with a {fmt} track (needs libx264/aac)",
    )  # fmt: skip
    assert [t for t, _ in _segment_streams(source)] == ["video", "audio", "audio", "subtitle"]

    run = _run_buffer_ffmpeg(source, tmp_path / "chan")

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    segments = sorted((tmp_path / "chan").glob("seg_*.ts"))
    assert len(segments) >= 2
    for segment in segments:
        assert [t for t, _ in _segment_streams(segment)] == ["video", "audio", "audio", "subtitle"]
    assert _ts_continuity_breaks(segments) == 0


@_needs_ffmpeg_and_ffprobe
def test_the_fallback_argv_still_starts_a_teletext_channel(tmp_path):
    """The fallback (ffmpeg's default pick, on the hls muxer) takes a teletext stream, which failed the start in
    0.8.17; -sn keeps that fixed there."""
    raw_path = tmp_path / "sub.raw"
    raw_path.write_bytes(_TELETEXT_RAW)
    source = tmp_path / "in.ts"
    _generate_or_skip(
        [
            *_TWO_LANGUAGE_SOURCE, "-f", "dvbtxt", "-i", str(raw_path),
            "-map", "0", "-map", "1", "-map", "2", "-map", "3",
            "-c:v", "libx264", "-g", "25", "-c:a", "aac", "-c:s", "copy", "-f", "mpegts", str(source),
        ],
        "a stream with a teletext track (needs libx264/aac)",
    )  # fmt: skip

    run = _run_buffer_ffmpeg(source, tmp_path / "chan", audio_map=None)

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    assert [t for t, _ in _segment_streams(tmp_path / "chan" / "seg_00000.ts")] == ["video", "audio"]


@_needs_ffmpeg_and_ffprobe
def test_a_channel_with_no_audio_still_starts(tmp_path):
    """The reason the audio map must be optional: plain `0:a:u` stops a channel with no audio ("matches no streams").
    Checked on ffmpeg 8.1 in Dispatcharr's container with `0:a:u:?` too (docs/TIMESHIFT.md)."""
    source = tmp_path / "in.ts"
    _generate_or_skip(
        ["-f", "lavfi", "-i", "testsrc=duration=6:size=160x120:rate=25", "-c:v", "libx264", "-g", "25",
         "-f", "mpegts", str(source)],
        "a video-only stream (needs libx264)",
    )  # fmt: skip

    run = _run_buffer_ffmpeg(source, tmp_path / "chan")

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    assert [t for t, _ in _segment_streams(tmp_path / "chan" / "seg_00000.ts")] == ["video"]


def _long_gop_source(tmp_path, keyint_frames, seconds, cut_seconds):
    """A 25 fps H.264 and AAC stream with a keyframe every `keyint_frames`, joined `cut_seconds` in: what ffmpeg reads
    when its connection begins between two keyframes."""
    full = tmp_path / "full.ts"
    _generate_or_skip(
        [
            "-f", "lavfi", "-i", f"testsrc=duration={seconds}:size=160x120:rate=25",
            "-f", "lavfi", "-i", f"sine=duration={seconds}",
            "-c:v", "libx264", "-x264-params", f"keyint={keyint_frames}:min-keyint={keyint_frames}:scenecut=0",
            "-c:a", "aac", "-f", "mpegts", str(full),
        ],
        "a long-GOP stream (needs libx264/aac)",
    )  # fmt: skip
    data = full.read_bytes()
    cut = int(len(data) * cut_seconds / seconds) // 188 * 188
    source = tmp_path / "in.ts"
    source.write_bytes(data[cut:])
    return source


@_needs_ffmpeg_and_ffprobe
def test_a_start_mid_gop_keeps_the_video(tmp_path):
    """A connection that begins between keyframes leaves the video's picture size unknown until the next one. Within
    the probe (ffmpeg's MPEG-TS probe waits up to 7 s for a stream it lacks parameters for) the size is found and the
    video is kept. `0:v:u?` would have dropped it (audio-only segments with no error) where the probe gave up."""
    source = _long_gop_source(tmp_path, keyint_frames=250, seconds=30, cut_seconds=6)  # next keyframe 4 s in

    run = _run_buffer_ffmpeg(source, tmp_path / "chan")

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    segments = sorted((tmp_path / "chan").glob("seg_*.ts"))
    assert segments
    assert [t for t, _ in _segment_streams(segments[-1])] == ["video", "audio"]


def _with_untimed_parameter_sets(source):
    """`source` with its own SPS and PPS put in front of its first video packet, in a PES packet with no timestamp: what
    Dispatcharr 0.35 sends a client whose first video lacks them (build_parameter_set_packets(), ts_nal.py)."""
    data = source.read_bytes()
    pid = 0x100  # ffmpeg's MPEG-TS muxer's first stream
    video = [i for i in range(0, len(data) - 187, 188) if ((data[i + 1] & 0x1F) << 8 | data[i + 2]) == pid]
    first = next(i for i in video if data[i + 1] & 0x40)
    payload = b"".join(data[i + 4 + (1 + data[i + 4] if data[i + 3] & 0x20 else 0) : i + 188] for i in video)
    start = payload.index(b"\x00\x00\x00\x01\x67")
    parameter_sets = payload[start : payload.index(b"\x00\x00\x01", payload.index(b"\x00\x00\x01\x68", start) + 4)]
    pes = b"\x00\x00\x01\xe0" + (len(parameter_sets) + 3).to_bytes(2, "big") + b"\x80\x00\x00" + parameter_sets
    stuffing = 184 - len(pes)
    assert stuffing >= 2, "the parameter sets need more than one packet"
    counter = (data[first + 3] - 1) & 0x0F
    packet = (
        bytes([0x47, 0x40 | pid >> 8, pid & 0xFF, 0x30 | counter, stuffing - 1, 0]) + b"\xff" * (stuffing - 2) + pes
    )
    assert len(packet) == 188
    source.write_bytes(data[:first] + packet + data[first:])
    return source


@_needs_ffmpeg_and_ffprobe
@pytest.mark.parametrize("audio_map", ["0:a:u?", None], ids=["mapped", "fallback"])
def test_a_first_video_packet_with_no_timestamp_does_not_end_the_buffer(tmp_path, monkeypatch, audio_map):
    """Dispatcharr 0.35's join on a keyframe whose first packet lacks the parameter sets. The keyframe then takes the
    missing timestamp of the packet put before it, and without the bitstream filter ffmpeg exits on it ("first pts and
    dts value must be set") with a fraction of a second written: the channel ended as it started. On a keyframe on
    purpose: ffmpeg's stream copy skips the frames before the first keyframe, so a join between two is not refused."""
    source = _with_untimed_parameter_sets(_long_gop_source(tmp_path, keyint_frames=50, seconds=12, cut_seconds=0))

    run = _run_buffer_ffmpeg(source, tmp_path / "chan", audio_map=audio_map)
    monkeypatch.setattr(timeshift_buffer_plugin, "_FIRST_VIDEO_TIMESTAMP_ARGS", [])
    without = _run_buffer_ffmpeg(source, tmp_path / "without", audio_map=audio_map)

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    segments = sorted((tmp_path / "chan").glob("seg_*.ts"))
    assert len(segments) >= 5  # 12 s in 2 s segments
    assert [t for t, _ in _segment_streams(segments[-1])] == ["video", "audio"]
    # the control: the stream this test builds is one ffmpeg refuses
    assert without.returncode != 0
    assert b"first pts and dts value must be set" in without.stderr


def _video_times_from_first_audio(paths):
    """Every video packet's pts over `paths`, in order, counted from the first audio packet's (90 kHz)."""

    def pts(stream):
        out = b"".join(
            subprocess.run(
                [
                    "ffprobe", "-v", "error", "-select_streams", stream, "-show_entries", "packet=pts",
                    "-of", "default=nw=1:nk=1", str(path),
                ],
                capture_output=True,
                check=True,
            ).stdout
            for path in paths
        )  # fmt: skip
        return [int(value) for value in out.split()]

    first_audio = pts("a:0")[0]
    return [value - first_audio for value in pts("v:0")]


@_needs_ffmpeg_and_ffprobe
@pytest.mark.parametrize("audio_map", ["0:a:u?", None], ids=["mapped", "fallback"])
def test_a_healthy_streams_video_keeps_its_timing_against_the_audio(tmp_path, audio_map):
    """ffmpeg 6.1 rounds every video timestamp to the frame period once a video bitstream filter is set without
    -time_base: this stream's video came out 17 ms off its audio."""
    source = _long_gop_source(tmp_path, keyint_frames=50, seconds=12, cut_seconds=0)

    run = _run_buffer_ffmpeg(source, tmp_path / "chan", audio_map=audio_map)

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    segments = sorted((tmp_path / "chan").glob("seg_*.ts"))
    assert _video_times_from_first_audio(segments) == _video_times_from_first_audio([source])


@_needs_ffmpeg_and_ffprobe
def test_a_start_mid_gop_beyond_the_probe_is_refused_and_restarted_on_the_fallback_which_keeps_the_video(tmp_path):
    """No keyframe within the probe: the size stays unknown, the segment muxer refuses the stream ("dimensions not
    set") and ffmpeg exits, where the hls muxer copied it. The plugin restarts such a start on the fallback argv (hls,
    ffmpeg's own pick), which keeps the video; _should_restart_without_audio_map() recognises this ffmpeg's log."""
    source = _long_gop_source(tmp_path, keyint_frames=600, seconds=20, cut_seconds=4)  # no keyframe after the cut

    mapped = _run_buffer_ffmpeg(source, tmp_path / "mapped")
    fallback = _run_buffer_ffmpeg(source, tmp_path / "fallback", audio_map=None)

    log = mapped.stderr.decode(errors="replace")
    assert mapped.returncode != 0 and not list((tmp_path / "mapped").glob("seg_*.ts"))
    state = {"audio_map": "0:a:u?", "started_at": 100.0}
    assert timeshift_buffer_plugin._should_restart_without_audio_map(state, 101.0, 2, log, alive=False)
    assert fallback.returncode == 0, fallback.stderr.decode(errors="replace")
    segments = sorted((tmp_path / "fallback").glob("seg_*.ts"))
    assert segments
    assert [t for t, _ in _segment_streams(segments[-1])] == ["video", "audio"]


@_needs_ffmpeg_and_ffprobe
def test_only_the_first_of_several_video_streams_is_buffered(tmp_path):
    """Dispatcharr's FFmpeg profile (-map 0) on an HLS master source sends every rendition. Kodi plays the first video
    stream when none is flagged default, so buffering the rest would only cost disk and read bandwidth. (ffmpeg's
    default pick, which 0.8.17 used, was the largest; with an explicit map the first is the one that can be named.)"""
    source = tmp_path / "in.ts"
    _generate_or_skip(
        [
            "-f", "lavfi", "-i", "testsrc=duration=6:size=160x120:rate=25",
            "-f", "lavfi", "-i", "testsrc=duration=6:size=320x240:rate=25",
            "-f", "lavfi", "-i", "sine=duration=6",
            "-map", "0", "-map", "1", "-map", "2", "-c:v", "libx264", "-g", "25", "-c:a", "aac",
            "-f", "mpegts", str(source),
        ],
        "a two-rendition stream (needs libx264/aac)",
    )  # fmt: skip

    run = _run_buffer_ffmpeg(source, tmp_path / "chan")

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    assert [t for t, _ in _segment_streams(tmp_path / "chan" / "seg_00000.ts")] == ["video", "audio"]


@_needs_ffmpeg_and_ffprobe
def test_a_video_stream_declared_and_never_sent_fails_the_mapped_argv_but_not_the_restart(tmp_path):
    """What _restart_without_audio_map() is for, on the real ffmpeg: with `-map 0:v:0?` the segment muxer refuses a
    video stream that sends nothing ("dimensions not set") and ffmpeg exits (the hls muxer of 0.8.18 waited on it
    instead, and cut nothing until the input ended). The restart's argv (no audio map) cuts on time. The warning and
    the refusal the trigger looks for are the ones this ffmpeg prints."""
    full = tmp_path / "full.ts"
    _generate_or_skip(
        [
            "-f", "lavfi", "-i", "testsrc=duration=12:size=160x120:rate=25", "-f", "lavfi", "-i", "sine=duration=12",
            "-c:v", "libx264", "-g", "25", "-c:a", "aac", "-f", "mpegts", str(full),
        ],
        "an audio and video stream (needs libx264/aac)",
    )  # fmt: skip
    source = tmp_path / "in.ts"
    assert _drop_ts_pid(full, source, 0x100) > 0  # the video PID: still in the programme map, no packet sent

    mapped = _run_buffer_ffmpeg(source, tmp_path / "mapped")
    restarted = _run_buffer_ffmpeg(source, tmp_path / "restarted", audio_map=None)

    log = mapped.stderr.decode(errors="replace")
    assert mapped.returncode != 0 and not list((tmp_path / "mapped").glob("seg_*.ts"))
    assert timeshift_buffer_plugin._UNSENT_VIDEO_WARNING.search(log)
    assert timeshift_buffer_plugin._NO_PICTURE_SIZE_EXIT.search(log)
    assert restarted.returncode == 0, restarted.stderr.decode(errors="replace")
    assert len(list((tmp_path / "restarted").glob("seg_*.ts"))) >= 4
    assert [t for t, _ in _segment_streams(tmp_path / "restarted" / "seg_00000.ts")] == ["audio"]


# ---------------------------------------------------------------------
# _stream_attribution_headers -- the client_ip path against the real code, and the
# username/JWT branch (Django is imported inside `if username:`) against fake
# `django.contrib.auth` / `rest_framework_simplejwt.tokens` modules in sys.modules,
# the same way recording_edl's test_django_boundary.py reaches its Django glue.
# ---------------------------------------------------------------------


def _install_fake_jwt(monkeypatch, *, users=("alice",), raise_on_mint=False):
    """Fake the two modules the username branch imports. Returns the list of
    `set_exp` lifetimes the fake access token was given."""
    import sys
    import types

    lifetimes = []

    class _Access:
        def __init__(self, username):
            self.username = username
            self.exp = "default-lifetime"

        def set_exp(self, claim="exp", from_time=None, lifetime=None):
            lifetimes.append(lifetime)
            self.exp = lifetime

        def __str__(self):
            return f"jwt-for-{self.username}-exp-{self.exp}"

    class _Refresh:
        def __init__(self, username):
            self.access_token = _Access(username)

        @classmethod
        def for_user(cls, user):
            if raise_on_mint:
                raise RuntimeError("signing key unavailable")
            return cls(user.username)

    class _DoesNotExist(Exception):
        pass

    class _User:
        DoesNotExist = _DoesNotExist

        def __init__(self, username):
            self.username = username

        class objects:  # noqa: N801 -- mimics the Django manager attribute
            @staticmethod
            def get(username):
                if username not in users:
                    raise _DoesNotExist(username)
                return _User(username)

    auth = types.ModuleType("django.contrib.auth")
    auth.get_user_model = lambda: _User
    tokens = types.ModuleType("rest_framework_simplejwt.tokens")
    tokens.RefreshToken = _Refresh
    for name, mod in (
        ("django", types.ModuleType("django")),
        ("django.contrib", types.ModuleType("django.contrib")),
        ("django.contrib.auth", auth),
        ("rest_framework_simplejwt", types.ModuleType("rest_framework_simplejwt")),
        ("rest_framework_simplejwt.tokens", tokens),
    ):
        monkeypatch.setitem(sys.modules, name, mod)
    return lifetimes


def test_stream_attribution_headers_username_gives_one_short_lived_bearer_line(monkeypatch):
    lifetimes = _install_fake_jwt(monkeypatch)
    result = timeshift_buffer_plugin._stream_attribution_headers({"username": "alice"}, _FakeLogger())
    assert result.count("Authorization: Bearer ") == 1
    assert result.endswith("\r\n")
    assert "jwt-for-alice" in result
    # The token is on ffmpeg's command line, readable by every local user through /proc:
    # it must not carry the account's default access lifetime.
    assert len(lifetimes) == 1
    assert lifetimes[0].total_seconds() == timeshift_buffer_plugin._STREAM_TOKEN_LIFETIME_SECONDS
    assert timeshift_buffer_plugin._STREAM_TOKEN_LIFETIME_SECONDS <= 300


def test_stream_attribution_headers_username_and_client_ip_both_appear_in_order(monkeypatch):
    _install_fake_jwt(monkeypatch)
    result = timeshift_buffer_plugin._stream_attribution_headers(
        {"username": "alice", "client_ip": "192.168.1.42"}, _FakeLogger()
    )
    lines = result.split("\r\n")
    assert lines[0].startswith("Authorization: Bearer ")
    assert lines[1] == "X-Real-IP: 192.168.1.42"
    assert lines[2:] == [""]


@pytest.mark.parametrize("failure", ["unknown-user", "mint-error"])
def test_stream_attribution_headers_username_failure_streams_anonymously_and_logs(monkeypatch, failure):
    _install_fake_jwt(monkeypatch, users=("alice",), raise_on_mint=(failure == "mint-error"))
    logger = _FakeLogger()
    username = "nobody" if failure == "unknown-user" else "alice"
    assert timeshift_buffer_plugin._stream_attribution_headers({"username": username}, logger) is None
    assert any(level == "exception" for level, _msg in logger.calls)


def test_stream_attribution_headers_username_failure_still_keeps_a_valid_client_ip(monkeypatch):
    _install_fake_jwt(monkeypatch, users=())
    result = timeshift_buffer_plugin._stream_attribution_headers(
        {"username": "alice", "client_ip": "10.0.0.5"}, _FakeLogger()
    )
    assert result == "X-Real-IP: 10.0.0.5\r\n"


def test_stream_attribution_headers_no_params_returns_none():
    logger = _FakeLogger()
    assert timeshift_buffer_plugin._stream_attribution_headers({}, logger) is None


@pytest.mark.parametrize("key", ["username", "client_ip"])
@pytest.mark.parametrize("value", [5, ["192.168.1.42"], {"a": 1}, True])
def test_stream_attribution_headers_a_value_that_is_not_a_string_is_absent(key, value):
    """The addon always sends strings, but another caller's number, list or object raised AttributeError on .strip()
    before the best-effort blocks, failing start_buffer instead of streaming anonymously (the fuzz sweep's FUZ-3)."""
    assert timeshift_buffer_plugin._stream_attribution_headers({key: value}, _FakeLogger()) is None


def test_stream_attribution_headers_valid_client_ip():
    logger = _FakeLogger()
    result = timeshift_buffer_plugin._stream_attribution_headers({"client_ip": "192.168.1.42"}, logger)
    assert result == "X-Real-IP: 192.168.1.42\r\n"


def test_stream_attribution_headers_valid_ipv6_client_ip():
    """A bare (no zone/scope id) IPv6 address is still legitimate and
    must not be caught by the scope-id-bypass fix below."""
    logger = _FakeLogger()
    result = timeshift_buffer_plugin._stream_attribution_headers({"client_ip": "2001:db8::1"}, logger)
    assert result == "X-Real-IP: 2001:db8::1\r\n"


def test_stream_attribution_headers_rejects_invalid_ip():
    logger = _FakeLogger()
    result = timeshift_buffer_plugin._stream_attribution_headers({"client_ip": "not-an-ip"}, logger)
    assert result is None
    assert any(level == "warning" for level, _msg in logger.calls)


def test_stream_attribution_headers_rejects_header_injection_attempt():
    """The exact documented security fix (docs/TIMESHIFT.md's "client_ip
    header injection" section): an unvalidated client_ip let a caller
    smuggle a second, pipelined request onto ffmpeg's own connection.
    ipaddress.ip_address() alone rejects this specific (IPv4) payload,
    including embedded CRLF-style injection attempts -- see the IPv6
    scope-id regression test below for a payload it does NOT reject on
    its own, which is why this function also checks for "%"/"\\r"/"\\n"
    explicitly rather than relying on ipaddress.ip_address() alone."""
    logger = _FakeLogger()
    malicious = "1.2.3.4\r\nX-Injected: evil"
    result = timeshift_buffer_plugin._stream_attribution_headers({"client_ip": malicious}, logger)
    assert result is None


def test_stream_attribution_headers_rejects_ipv6_scope_id_injection_bypass():
    """Regression test for a real, confirmed bypass of the fix above:
    ipaddress.ip_address()'s own IPv6 zone/scope-id handling (the
    "%..." suffix, e.g. "fe80::1%eth0") only rejects an empty scope id
    or one containing another "%" -- embedded "\\r\\n" passed straight
    through as a "valid" address, reintroducing the exact header-
    smuggling class the fix above exists to close. Confirmed directly:
    ipaddress.ip_address("fe80::1%x\\r\\nX-Injected: evil") does not
    raise ValueError on its own."""
    logger = _FakeLogger()
    malicious = "fe80::1%x\r\nX-Injected: evil"
    result = timeshift_buffer_plugin._stream_attribution_headers({"client_ip": malicious}, logger)
    assert result is None


# ---------------------------------------------------------------------
# _ffmpeg_input_headers -- a Redirect-profile channel's proxy answers with a 302 to the
# provider, and ffmpeg re-sends its -headers there, so neither the account's token nor
# the viewer's address may go on them (docs/CLOSED_ITEMS.md). apps.channels.models is
# faked in sys.modules like the JWT modules above.
# ---------------------------------------------------------------------


def _install_fake_channel_model(monkeypatch, *, redirect=None):
    """Fake the channel lookup. `redirect` maps a channel uuid to whether its profile is
    Redirect; an unknown uuid raises like Channel.DoesNotExist. Returns the uuids looked up."""
    import sys
    import types

    looked_up = []

    class _Profile:
        def __init__(self, is_redirect):
            self._is_redirect = is_redirect

        def is_redirect(self):
            return self._is_redirect

    class _Channel:
        def __init__(self, is_redirect):
            self._profile = _Profile(is_redirect)

        def get_stream_profile(self):
            return self._profile

        class objects:  # noqa: N801 -- mimics the Django manager attribute
            @staticmethod
            def get(uuid):
                looked_up.append(uuid)
                if uuid not in (redirect or {}):
                    raise LookupError(uuid)
                return _Channel(redirect[uuid])

    models = types.ModuleType("apps.channels.models")
    models.Channel = _Channel
    for name, mod in (
        ("apps", types.ModuleType("apps")),
        ("apps.channels", types.ModuleType("apps.channels")),
        ("apps.channels.models", models),
    ):
        monkeypatch.setitem(sys.modules, name, mod)
    return looked_up


_ATTRIBUTED = {"username": "alice", "client_ip": "192.168.1.42"}


def test_a_redirect_channels_buffer_gets_no_token_and_no_viewer_address(monkeypatch):
    lifetimes = _install_fake_jwt(monkeypatch)
    looked_up = _install_fake_channel_model(monkeypatch, redirect={_UUID: True})

    assert timeshift_buffer_plugin._ffmpeg_input_headers(_UUID, dict(_ATTRIBUTED), _FakeLogger()) is None
    assert looked_up == [_UUID]
    assert lifetimes == []  # no token is even minted


def test_a_proxied_channels_buffer_keeps_both_attribution_headers(monkeypatch):
    _install_fake_jwt(monkeypatch)
    _install_fake_channel_model(monkeypatch, redirect={_UUID: False})

    result = timeshift_buffer_plugin._ffmpeg_input_headers(_UUID, dict(_ATTRIBUTED), _FakeLogger())

    assert result == timeshift_buffer_plugin._stream_attribution_headers(dict(_ATTRIBUTED), _FakeLogger())
    assert "Authorization: Bearer jwt-for-alice" in result
    assert "X-Real-IP: 192.168.1.42\r\n" in result


def test_a_channel_whose_profile_cannot_be_looked_up_gets_no_headers(monkeypatch):
    lifetimes = _install_fake_jwt(monkeypatch)
    _install_fake_channel_model(monkeypatch, redirect={})
    logger = _FakeLogger()

    assert timeshift_buffer_plugin._ffmpeg_input_headers(_UUID, dict(_ATTRIBUTED), logger) is None
    assert lifetimes == []
    assert any(level == "exception" and _UUID in msg for level, msg in logger.calls)


def test_a_redirect_channels_ffmpeg_command_carries_no_headers(tmp_path, monkeypatch):
    _install_fake_jwt(monkeypatch)
    _install_fake_channel_model(monkeypatch, redirect={_UUID: True})
    seen = {}
    monkeypatch.setattr(
        timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: seen.setdefault("cmd", cmd) and _FakeProc()
    )

    timeshift_buffer_plugin._start_ffmpeg(_UUID, dict(_ATTRIBUTED), {"storage_path": str(tmp_path)}, _FakeLogger())

    assert "-headers" not in seen["cmd"]
    assert not any("Bearer" in arg or "192.168.1.42" in arg for arg in seen["cmd"])


def test_a_proxied_channels_ffmpeg_command_still_carries_the_headers(tmp_path, monkeypatch):
    _install_fake_jwt(monkeypatch)
    _install_fake_channel_model(monkeypatch, redirect={_UUID: False})
    seen = {}
    monkeypatch.setattr(
        timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: seen.setdefault("cmd", cmd) and _FakeProc()
    )

    timeshift_buffer_plugin._start_ffmpeg(_UUID, dict(_ATTRIBUTED), {"storage_path": str(tmp_path)}, _FakeLogger())

    headers = seen["cmd"][seen["cmd"].index("-headers") + 1]
    assert "Authorization: Bearer jwt-for-alice" in headers


# ---------------------------------------------------------------------
# _apply_heartbeat
# ---------------------------------------------------------------------


# ---------------------------------------------------------------------
# _is_stale_access_token
# ---------------------------------------------------------------------


def test_is_stale_access_token_true_only_on_a_confirmed_mismatch():
    assert timeshift_buffer_plugin._is_stale_access_token({"access_token": "new"}, "old")


def test_is_stale_access_token_false_on_a_match():
    assert not timeshift_buffer_plugin._is_stale_access_token({"access_token": "same"}, "same")


@pytest.mark.parametrize("supplied", [None, "", 123, ["x"]])
def test_is_stale_access_token_false_when_nothing_usable_was_supplied(supplied):
    assert not timeshift_buffer_plugin._is_stale_access_token({"access_token": "tok"}, supplied)


@pytest.mark.parametrize("state", [{}, {"access_token": ""}, {"access_token": None}])
def test_is_stale_access_token_false_when_the_state_predates_access_tokens(state):
    assert not timeshift_buffer_plugin._is_stale_access_token(state, "whatever")


def test_is_stale_access_token_treats_an_unencodable_token_as_a_mismatch():
    """A lone surrogate is valid in a JSON body but cannot be encoded: it raised UnicodeEncodeError out of heartbeat,
    get_live_manifest and stop_buffer (the fuzz sweep's FUZ-1). It cannot be this buffer's token."""
    assert timeshift_buffer_plugin._is_stale_access_token({"access_token": "tok"}, "\ud800")


def test_apply_heartbeat_sets_last_heartbeat():
    state = {"last_heartbeat": 0}
    timeshift_buffer_plugin._apply_heartbeat(state, now=1000)
    assert state["last_heartbeat"] == 1000


def test_apply_heartbeat_does_not_touch_viewers_when_no_viewer_id_given():
    state = {"viewers": ["a"], "viewer_heartbeats": {"a": 0}}
    timeshift_buffer_plugin._apply_heartbeat(state, now=1000)
    assert state["viewers"] == ["a"]
    assert state["viewer_heartbeats"] == {"a": 0}


def test_apply_heartbeat_updates_a_known_viewers_own_heartbeat():
    state = {"viewers": ["a", "b"], "viewer_heartbeats": {"a": 0, "b": 0}}
    timeshift_buffer_plugin._apply_heartbeat(state, now=1000, viewer_id="a")
    assert state["viewer_heartbeats"] == {"a": 1000, "b": 0}


def test_apply_heartbeat_re_adds_a_viewer_no_longer_in_the_list():
    # Regression test: a still-watching viewer pruned by
    # the reaper's viewer prune used to be ignored forever (docs/OPEN_ITEMS.md,
    # 10th-pass audit).
    state = {"viewers": ["a"], "viewer_heartbeats": {"a": 0}}
    timeshift_buffer_plugin._apply_heartbeat(state, now=1000, viewer_id="pruned")
    assert state["viewers"] == ["a", "pruned"]
    assert state["viewer_heartbeats"] == {"a": 0, "pruned": 1000}


def test_apply_heartbeat_ignores_a_viewer_stopped_moments_ago():
    # Regression test: a heartbeat already in flight when the viewer's own stop_buffer landed re-added the viewer, so
    # a later stop from the other viewer was not the last one and the buffer ran until the idle reaper (the plugin
    # integration run's `race` scenario, docs/CLOSED_ITEMS.md).
    state = {"viewers": ["b"], "viewer_heartbeats": {"b": 900}, "last_heartbeat": 900, "stopped_viewers": {"a": 990}}
    timeshift_buffer_plugin._apply_heartbeat(state, now=1000, viewer_id="a")
    assert state["viewers"] == ["b"]
    assert "a" not in state["viewer_heartbeats"]
    assert state["last_heartbeat"] == 900  # a stopped viewer does not keep the buffer alive either


def test_apply_heartbeat_re_adds_a_stopped_viewer_once_its_mark_runs_out():
    ttl = timeshift_buffer_plugin._STOPPED_VIEWER_TTL_SECONDS
    state = {"viewers": [], "stopped_viewers": {"a": 1000}}
    timeshift_buffer_plugin._apply_heartbeat(state, now=1000 + ttl, viewer_id="a")
    assert state["viewers"] == ["a"]


def test_apply_heartbeat_treats_a_mark_from_the_future_as_recent():
    # The shared clock stepped back: refusing the re-add for longer is harmless (a returning viewer calls
    # start_buffer, which clears the mark).
    state = {"viewers": [], "stopped_viewers": {"a": 5000}}
    timeshift_buffer_plugin._apply_heartbeat(state, now=1000, viewer_id="a")
    assert state["viewers"] == []


def test_apply_heartbeat_still_refreshes_a_listed_viewer_with_a_stale_mark():
    state = {"viewers": ["a"], "viewer_heartbeats": {"a": 0}, "stopped_viewers": {"a": 990}}
    timeshift_buffer_plugin._apply_heartbeat(state, now=1000, viewer_id="a")
    assert state["viewer_heartbeats"]["a"] == 1000
    assert state["last_heartbeat"] == 1000


def test_apply_heartbeat_ignores_a_malformed_stop_map():
    for stopped in (["a"], "a", {"a": "soon"}, None):
        state = {"viewers": [], "stopped_viewers": stopped}
        timeshift_buffer_plugin._apply_heartbeat(state, now=1000, viewer_id="a")
        assert state["viewers"] == ["a"], stopped


def test_record_stopped_viewer_marks_and_drops_expired_marks():
    ttl = timeshift_buffer_plugin._STOPPED_VIEWER_TTL_SECONDS
    state = {"stopped_viewers": {"old": 1000 - ttl, "recent": 999, "junk": "x"}}
    timeshift_buffer_plugin._record_stopped_viewer(state, "a", 1000)
    assert state["stopped_viewers"] == {"recent": 999, "a": 1000}
    fresh = timeshift_buffer_plugin._record_stopped_viewer({"stopped_viewers": ["not", "a", "dict"]}, "a", 7)
    assert fresh["stopped_viewers"] == {"a": 7}


def test_clear_stopped_viewer_forgets_the_mark_and_the_empty_map():
    state = {"stopped_viewers": {"a": 1, "b": 2}}
    timeshift_buffer_plugin._clear_stopped_viewer(state, "a")
    assert state["stopped_viewers"] == {"b": 2}
    timeshift_buffer_plugin._clear_stopped_viewer(state, "b")
    assert "stopped_viewers" not in state
    assert timeshift_buffer_plugin._clear_stopped_viewer({}, "a") == {}


def test_apply_heartbeat_re_adds_into_a_state_with_no_viewer_fields_at_all():
    state = {}
    timeshift_buffer_plugin._apply_heartbeat(state, now=1000, viewer_id="v")
    assert state["viewers"] == ["v"]
    assert state["viewer_heartbeats"] == {"v": 1000}


def test_apply_heartbeat_does_not_duplicate_a_viewer_already_present():
    state = {"viewers": ["a"], "viewer_heartbeats": {"a": 0}}
    timeshift_buffer_plugin._apply_heartbeat(state, now=1000, viewer_id="a")
    assert state["viewers"] == ["a"]


def test_apply_heartbeat_returns_the_same_mutated_state():
    state = {}
    assert timeshift_buffer_plugin._apply_heartbeat(state, now=1000) is state


def test_apply_heartbeat_never_overwrites_a_viewer_registered_since_state_was_read():
    """The exact real race this function's own callers are designed to
    avoid: a concurrent start_buffer registers viewer "b" in Redis after
    this handler's own initial read but before its write-back. As long
    as the caller re-reads state immediately before calling this (the
    real call sites do; see _apply_heartbeat's own docstring), "b"
    survives -- this test locks in that _apply_heartbeat itself never
    clobbers a viewers list it wasn't told to touch."""
    fresh_state_after_concurrent_registration = {
        "viewers": ["a", "b"],
        "viewer_heartbeats": {"a": 500, "b": 900},
    }
    timeshift_buffer_plugin._apply_heartbeat(fresh_state_after_concurrent_registration, now=1000)
    assert fresh_state_after_concurrent_registration["viewers"] == ["a", "b"]


# ---------------------------------------------------------------------
# _is_process_alive -- monkeypatch just os.killpg (its one external
# dependency), same technique used elsewhere for a single Redis/Django
# call.
# ---------------------------------------------------------------------


def test_is_process_alive_false_for_falsy_pid():
    assert timeshift_buffer_plugin._is_process_alive(None) is False
    assert timeshift_buffer_plugin._is_process_alive(0) is False


def test_is_process_alive_true_when_killpg_succeeds(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: "1234 (ffmpeg) R 1 ...")
    assert timeshift_buffer_plugin._is_process_alive(1234) is True


def test_is_process_alive_false_when_process_lookup_error(monkeypatch):
    def raise_lookup_error(pid, sig):
        raise ProcessLookupError

    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", raise_lookup_error)
    assert timeshift_buffer_plugin._is_process_alive(1234) is False


def test_is_process_alive_true_on_other_errors_conservatively(monkeypatch):
    """An error other than "no such process" or "not yours" is unexplained, so the process is assumed
    alive rather than risk reaping something still running."""

    def raise_os_error(pid, sig):
        raise OSError("unexpected")

    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", raise_os_error)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "other", 222))
    assert timeshift_buffer_plugin._is_process_alive(1234, 111) is True


def _raise_permission_error(pid, sig):
    raise PermissionError


def test_is_process_alive_false_for_another_users_process_with_a_different_start_time(monkeypatch):
    """The 2026-10-18 audit: a PermissionError (the pid is another user's) returned "alive" before the
    start times were compared, so a buffer whose pid was recycled into such a process never died."""
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", _raise_permission_error)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "other", 222))

    assert timeshift_buffer_plugin._is_process_alive(1234, 111) is False


def test_is_process_alive_true_for_a_permission_error_when_the_start_time_matches(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", _raise_permission_error)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "ffmpeg", 111))

    assert timeshift_buffer_plugin._is_process_alive(1234, 111) is True


def test_is_process_alive_true_for_a_permission_error_it_cannot_check_further(monkeypatch):
    """No recorded start time, or no readable /proc: still the conservative "alive"."""
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", _raise_permission_error)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "other", 222))
    assert timeshift_buffer_plugin._is_process_alive(1234) is True

    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)
    assert timeshift_buffer_plugin._is_process_alive(1234, 111) is True


def test_is_process_alive_false_for_a_zombie(monkeypatch):
    """The real bug this fixes: signal 0 alone can't tell a zombie
    (already exited, not yet reaped by its real parent) apart from a
    genuinely running process -- both answer kill(pid, 0) successfully.
    Reading /proc/<pid>/stat's own state field catches this even when
    this call isn't running in the process's actual parent."""
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: "1234 (ffmpeg) Z 1 ...")
    waitpid_calls = []
    monkeypatch.setattr(
        timeshift_buffer_plugin.os, "waitpid", lambda pid, opts: waitpid_calls.append((pid, opts)) or (0, 0)
    )

    assert timeshift_buffer_plugin._is_process_alive(1234) is False
    assert waitpid_calls == [(1234, timeshift_buffer_plugin.os.WNOHANG)]


def test_is_process_alive_ignores_waitpid_failure_when_not_the_real_parent(monkeypatch):
    """The common case (see this function's own docstring): the
    Redis-tracked pid usually isn't this worker process's own child, so
    waitpid raising ChildProcessError here must not be treated as an
    error -- the zombie verdict from /proc/<pid>/stat still stands."""
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: "1234 (ffmpeg) Z 1 ...")

    def raise_child_process_error(pid, opts):
        raise ChildProcessError

    monkeypatch.setattr(timeshift_buffer_plugin.os, "waitpid", raise_child_process_error)

    assert timeshift_buffer_plugin._is_process_alive(1234) is False


def test_is_process_alive_true_when_proc_stat_unreadable(monkeypatch):
    """Can't confirm zombie state either way (e.g. not actually Linux, or
    a permissions/timing gap) -- same conservative "assume alive" default
    the other-errors case above already uses."""
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)

    assert timeshift_buffer_plugin._is_process_alive(1234) is True


# ---------------------------------------------------------------------
# _parse_proc_pid_stat -- pure parsing of /proc/<pid>/stat's own state
# field (its start time is tested further down, with _stat()).
# ---------------------------------------------------------------------


def _proc_state(stat_text):
    return timeshift_buffer_plugin._parse_proc_pid_stat(stat_text)[0]


def test_parse_proc_pid_stat_reads_the_state_field():
    assert _proc_state("1234 (ffmpeg) Z 1 1234 ...") == "Z"
    assert _proc_state("1234 (ffmpeg) R 1 1234 ...") == "R"
    assert _proc_state("1234 (ffmpeg) T 1 1234 ...") == "T"


def test_parse_proc_pid_stat_handles_comm_containing_spaces_and_parens():
    """comm (the process name in parens) can itself contain spaces or
    parentheses -- this must find the LAST ')' to locate the state field,
    not the first."""
    assert _proc_state("1234 (ffmpeg (child) worker) Z 1 ...") == "Z"
    assert _proc_state("1234 (ffmpeg (child) worker) R 1 ...") == "R"
    assert _proc_state("1234 (x) T) S 1 ...") == "S"


def test_parse_proc_pid_stat_has_no_state_for_malformed_text():
    for text in ("", "no parens here", "1234 (ffmpeg)", "1234 (ffmpeg)   \n"):
        assert timeshift_buffer_plugin._parse_proc_pid_stat(text) == (None, None)


def test_is_stopped_reads_through_the_stubbable_stat_read(monkeypatch):
    """It opened /proc itself until 0.8.20, outside the stub every other /proc reader goes through."""
    texts = {
        1: "1 (ffmpeg) T 1 ...",
        2: "2 (ffmpeg) R 1 ...",
        3: "3 (a) T) R 1 ...",
        4: "garbage",
        5: None,
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", texts.get)
    assert [timeshift_buffer_plugin._is_stopped(pid) for pid in texts] == [True, False, False, False, False]


# ---------------------------------------------------------------------
# _classify_existing_buffer -- the pure decision core of start_buffer's
# reattach/dead-cleanup/refuse-while-stopping branches.
# ---------------------------------------------------------------------


def test_classify_existing_buffer_none_when_nothing_tracked():
    assert timeshift_buffer_plugin._classify_existing_buffer(None, is_alive=False) == "none"


def test_classify_existing_buffer_reattach_when_alive_and_not_stopping():
    assert timeshift_buffer_plugin._classify_existing_buffer({"pid": 1}, is_alive=True) == "reattach"


def test_classify_existing_buffer_dead_when_not_alive():
    assert timeshift_buffer_plugin._classify_existing_buffer({"pid": 1}, is_alive=False) == "dead"


def test_classify_existing_buffer_stopping_when_alive_and_marked_stopping():
    """The real race this fixes: a concurrent start_buffer landing while
    _teardown_buffer() is still mid-SIGTERM/SIGKILL must not reattach to
    (or start a duplicate alongside) a buffer that's already committed to
    going away."""
    assert timeshift_buffer_plugin._classify_existing_buffer({"pid": 1, "stopping": True}, is_alive=True) == "stopping"


def test_classify_existing_buffer_dead_takes_priority_over_stopping_when_not_alive():
    """A crash partway through _teardown_buffer() (after its own
    SIGTERM/SIGKILL sequence finished but before file removal/state
    delete) must still self-heal via the ordinary dead-buffer cleanup
    path, not get stuck permanently reporting "stopping" with no process
    left to ever revive it. No stopping_since here -- an old-format state
    (or one this function otherwise can't time-bound) falls back to this
    same pre-existing behavior."""
    assert timeshift_buffer_plugin._classify_existing_buffer({"pid": 1, "stopping": True}, is_alive=False) == "dead"


def test_classify_existing_buffer_stopping_wins_over_dead_within_the_grace_period_the_real_bug_this_fixes():
    """The actual race this fixes: _stop_ffmpeg() can make the process
    stop testing alive well before _teardown_buffer() actually finishes
    removing its files and deleting its own Redis state. Without
    stopping_since, this used to read as "dead" the instant the process
    exited, letting a concurrent start_buffer spawn a brand-new,
    untracked ffmpeg that the still-in-flight original teardown then
    orphaned by deleting its state out from under it."""
    now = 1000.0
    existing = {"pid": 1, "stopping": True, "stopping_since": now - 5}  # 5s into a 30s grace period
    assert timeshift_buffer_plugin._classify_existing_buffer(existing, is_alive=False, now=now) == "stopping"


def test_classify_existing_buffer_stopping_wins_over_dead_within_the_grace_period_even_while_alive():
    now = 1000.0
    existing = {"pid": 1, "stopping": True, "stopping_since": now - 5}
    assert timeshift_buffer_plugin._classify_existing_buffer(existing, is_alive=True, now=now) == "stopping"


def test_classify_existing_buffer_falls_back_to_dead_once_the_grace_period_elapses():
    """An abandoned teardown (the plugin process itself crashed, not
    just ffmpeg) still needs to self-heal eventually -- once the grace
    period passes, a not-alive buffer goes back to "dead" instead of
    staying stuck reporting "stopping" forever."""
    now = 1000.0
    existing = {"pid": 1, "stopping": True, "stopping_since": now - 31}  # just past the 30s grace period
    assert timeshift_buffer_plugin._classify_existing_buffer(existing, is_alive=False, now=now) == "dead"


def test_classify_existing_buffer_stays_stopping_past_the_grace_period_while_still_alive():
    """An unusually slow teardown (still alive well past the grace
    period) must not be treated as safe to restart alongside -- staying
    "stopping" avoids ever running two ffmpeg processes for the same
    channel at once, the same risk this whole mechanism exists to
    avoid."""
    now = 1000.0
    existing = {"pid": 1, "stopping": True, "stopping_since": now - 31}
    assert timeshift_buffer_plugin._classify_existing_buffer(existing, is_alive=True, now=now) == "stopping"


def test_classify_existing_buffer_reattach_when_config_matches_and_checked():
    existing = {"pid": 1, "http_port": 9192, "storage_path": "/data/timeshift"}
    assert (
        timeshift_buffer_plugin._classify_existing_buffer(
            existing, is_alive=True, expected_http_port=9192, expected_storage_path="/data/timeshift"
        )
        == "reattach"
    )


def test_classify_existing_buffer_stale_config_when_http_port_changed():
    # The real bug this fixes: _ensure_http_server_running() restarts
    # every worker's own file server on a settings change, but the
    # already-running ffmpeg keeps writing under whatever it was
    # actually launched with -- reattaching here would keep handing out
    # a port nothing is listening on for much longer.
    existing = {"pid": 1, "http_port": 9192, "storage_path": "/data/timeshift"}
    assert (
        timeshift_buffer_plugin._classify_existing_buffer(
            existing, is_alive=True, expected_http_port=9999, expected_storage_path="/data/timeshift"
        )
        == "stale_config"
    )


def test_classify_existing_buffer_stale_config_when_storage_path_changed():
    existing = {"pid": 1, "http_port": 9192, "storage_path": "/data/timeshift"}
    assert (
        timeshift_buffer_plugin._classify_existing_buffer(
            existing, is_alive=True, expected_http_port=9192, expected_storage_path="/mnt/new-location"
        )
        == "stale_config"
    )


def test_classify_existing_buffer_treats_a_missing_config_key_as_unknown_not_a_mismatch():
    # Old-format state (written before this field was ever recorded)
    # shouldn't get needlessly torn down just because we can't confirm a
    # match -- only a key that's actually present and disagrees counts.
    existing = {"pid": 1}  # no http_port/storage_path keys at all
    assert (
        timeshift_buffer_plugin._classify_existing_buffer(
            existing, is_alive=True, expected_http_port=9192, expected_storage_path="/data/timeshift"
        )
        == "reattach"
    )


def test_classify_existing_buffer_skips_config_check_when_not_asked_for():
    # expected_http_port/expected_storage_path default to None -- every
    # existing caller that doesn't pass them keeps working unchanged,
    # even against a state dict with no http_port/storage_path keys at
    # all (an old-format state).
    assert timeshift_buffer_plugin._classify_existing_buffer({"pid": 1}, is_alive=True) == "reattach"


def test_classify_existing_buffer_stopping_wins_over_stale_config():
    existing = {"pid": 1, "http_port": 9192, "stopping": True, "stopping_since": 995.0}
    assert (
        timeshift_buffer_plugin._classify_existing_buffer(existing, is_alive=True, now=1000.0, expected_http_port=9999)
        == "stopping"
    )


def test_teardown_buffer_marks_stopping_before_stopping_ffmpeg(monkeypatch):
    """The "stopping" marker must land in Redis before the slow part
    (_stop_ffmpeg's own SIGTERM/poll/SIGKILL sequence) starts -- that's
    the whole point, see _classify_existing_buffer()'s own "stopping"
    case."""
    order = []
    state = {"channel_uuid": _UUID, "pid": 1}

    def fake_set_buffer_state(uuid, s):
        order.append(("set_buffer_state", dict(s)))

    def fake_stop_ffmpeg(s, logger):
        order.append(("stop_ffmpeg", None))

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", fake_set_buffer_state)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", fake_stop_ffmpeg)
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_remove_channel_files", lambda s, logger: order.append(("remove", None))
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_delete_buffer_state", lambda uuid: order.append(("delete", uuid)))

    assert timeshift_buffer_plugin._teardown_buffer(state, _FakeLogger()) is True

    assert [step for step, _ in order] == ["set_buffer_state", "stop_ffmpeg", "remove", "delete"]
    assert order[0][1]["stopping"] is True
    assert isinstance(order[0][1]["stopping_since"], (int, float))


def _teardown_probe(monkeypatch, current_state):
    """Runs _teardown_buffer() with Redis stubbed to answer `current_state`
    and every side effect recorded; returns the ordered list of steps."""
    steps = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: current_state)
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: steps.append("set"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda s, logger: steps.append("stop"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda s, logger: steps.append("remove"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_delete_buffer_state", lambda uuid: steps.append("delete"))
    return steps


def test_teardown_buffer_proceeds_when_redis_holds_the_same_instance(monkeypatch):
    stale = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0, "last_heartbeat": 1.0}
    # Heartbeats and viewers change all the time; they don't make it a different buffer.
    current = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0, "last_heartbeat": 99.0, "viewers": ["a"]}
    steps = _teardown_probe(monkeypatch, current)
    logger = _FakeLogger()

    assert timeshift_buffer_plugin._teardown_buffer(stale, logger) is True
    assert steps == ["set", "stop", "remove", "delete"]
    assert ("info", f"timeshift_buffer: ended the buffer for channel {_UUID} (ffmpeg pid 100)") in logger.calls


def test_teardown_buffer_leaves_a_buffer_a_concurrent_start_replaced(monkeypatch):
    """The race from docs/OPEN_ITEMS.md: get_live_manifest read `stale`, took
    a few seconds building a manifest for a dead ffmpeg, and meanwhile
    start_buffer classified it dead and started a replacement. Tearing down
    from the stale copy used to kill the replacement's directory and state."""
    stale = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0}
    replacement = {"channel_uuid": _UUID, "pid": 200, "started_at": 60.0}
    steps = _teardown_probe(monkeypatch, replacement)
    logger = _FakeLogger()

    assert timeshift_buffer_plugin._teardown_buffer(stale, logger) is False
    assert steps == []  # nothing written, nothing stopped, nothing removed or deleted
    assert any(level == "warning" and "replaced" in msg for level, msg in logger.calls)


def test_teardown_buffer_treats_a_reused_pid_with_a_new_start_time_as_a_different_instance(monkeypatch):
    stale = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0}
    steps = _teardown_probe(monkeypatch, {"channel_uuid": _UUID, "pid": 100, "started_at": 60.0})

    assert timeshift_buffer_plugin._teardown_buffer(stale, _FakeLogger()) is False
    assert steps == []


def test_teardown_buffer_still_cleans_up_when_the_state_is_already_gone(monkeypatch, start_locks):
    """No state at all is not a replacement: the old instance still has an
    ffmpeg to stop and files to remove -- under the channel's start lock."""
    steps = _teardown_probe(monkeypatch, None)

    assert timeshift_buffer_plugin._teardown_buffer({"channel_uuid": _UUID, "pid": 100}, _FakeLogger()) is True
    # Nothing to mark (and nothing resurrected by writing one), but the old instance is still cleaned up.
    assert steps == ["stop", "remove", "delete"]
    assert [kind for kind, _ in start_locks.log] == ["acquire", "release"]
    assert start_locks.held == set()


def test_teardown_of_an_absent_state_leaves_a_buffer_started_in_the_meantime(monkeypatch, start_locks):
    """The fifth sweep's reproducer: Redis held nothing for the channel when the teardown read it, and a
    start_buffer finished before the teardown reached its removal -- new directory, new state. Both used
    to be removed along with the old buffer's."""
    steps = _teardown_probe(monkeypatch, None)
    new_state = {"channel_uuid": _UUID, "pid": 300, "started_at": 99.0}
    current = {"state": None}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: current["state"])
    real_acquire = start_locks.acquire

    def acquire_after_start_finished(channel_uuid):
        current["state"] = new_state  # the start_buffer that held the lock finished first
        return real_acquire(channel_uuid)

    monkeypatch.setattr(timeshift_buffer_plugin, "_acquire_start_buffer_lock", acquire_after_start_finished)
    logger = _FakeLogger()

    old = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0}
    assert timeshift_buffer_plugin._teardown_buffer(old, logger) is False
    assert steps == []  # nothing stopped, removed or deleted
    assert any(level == "warning" and "a new buffer was started" in msg for level, msg in logger.calls)
    assert start_locks.held == set()


def test_teardown_of_an_absent_state_waits_out_a_start_in_progress(monkeypatch, start_locks):
    steps = _teardown_probe(monkeypatch, None)
    start_locks.held.add(_UUID)  # a start_buffer for this channel is mid-flight

    assert timeshift_buffer_plugin._teardown_buffer({"channel_uuid": _UUID, "pid": 100}, _FakeLogger()) is False
    assert steps == []


def test_teardown_from_inside_the_start_lock_does_not_take_it_again(monkeypatch, start_locks):
    # _start_buffer_locked() tears down a stale-config buffer while it already holds the lock.
    steps = _teardown_probe(monkeypatch, None)
    start_locks.held.add(_UUID)

    assert (
        timeshift_buffer_plugin._teardown_buffer(
            {"channel_uuid": _UUID, "pid": 100}, _FakeLogger(), holds_start_lock=True
        )
        is True
    )
    assert steps == ["stop", "remove", "delete"]


def test_teardown_buffer_can_be_repeated_on_a_state_already_marked_stopping(monkeypatch):
    """A second teardown of the same instance (stop_buffer racing the reaper) is allowed through."""
    already = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0, "stopping": True, "stopping_since": 1.0}
    steps = _teardown_probe(monkeypatch, dict(already))

    assert timeshift_buffer_plugin._teardown_buffer(dict(already), _FakeLogger()) is True
    assert steps == ["set", "stop", "remove", "delete"]


# ---------------------------------------------------------------------
# _clear_channel_dir / _start_ffmpeg -- a fresh start must not inherit
# a previous instance's files
# ---------------------------------------------------------------------


def test_clear_channel_dir_removes_a_previous_instances_files(tmp_path):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "live.m3u8").write_text("#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:5000\n")
    (channel_dir / "seg_04999.ts").write_bytes(b"old")
    (channel_dir / "ffmpeg.log").write_bytes(b"old log")

    timeshift_buffer_plugin._clear_channel_dir(channel_dir, _FakeLogger())

    assert not channel_dir.exists()


def test_clear_channel_dir_is_a_noop_when_there_is_nothing_to_clear(tmp_path):
    logger = _FakeLogger()
    timeshift_buffer_plugin._clear_channel_dir(tmp_path / _UUID, logger)

    assert not (tmp_path / _UUID).exists()
    assert logger.calls == []


def test_clear_channel_dir_survives_a_failed_removal(tmp_path, monkeypatch):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    logger = _FakeLogger()

    def _boom(path):
        raise OSError("permission denied")

    monkeypatch.setattr(timeshift_buffer_plugin.shutil, "rmtree", _boom)

    timeshift_buffer_plugin._clear_channel_dir(channel_dir, logger)  # must not raise

    assert any(level == "exception" for level, _ in logger.calls)


class _FakeProc:
    pid = 4242


def test_start_ffmpeg_does_not_inherit_a_leftover_playlist_or_segments(tmp_path, monkeypatch):
    """The bug from docs/OPEN_ITEMS.md, end to end: a directory left behind
    (container restart wiped Redis, storage volume survived) held a stale
    playlist whose sequence numbers were far above the new instance's."""
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "live.m3u8").write_text("#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:5000\n")
    (channel_dir / "seg_04999.ts").write_bytes(b"stale")
    (channel_dir / "ffmpeg.log").write_bytes(b"stale log\n")
    seen = {}

    def fake_popen(cmd, **kwargs):
        # What ffmpeg would find when it starts: the directory as it is at spawn time.
        seen["cwd"] = kwargs["cwd"]
        seen["files"] = sorted(p.name for p in Path(kwargs["cwd"]).iterdir())
        return _FakeProc()

    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", fake_popen)

    state = timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    assert seen["cwd"] == str(channel_dir)
    assert seen["files"] == ["ffmpeg.log"]  # only the fresh log opened for the new process
    assert not (channel_dir / "live.m3u8").exists()
    assert not (channel_dir / "seg_04999.ts").exists()
    assert (channel_dir / "ffmpeg.log").read_bytes() == b""
    assert state["pid"] == 4242


def test_start_ffmpeg_gives_a_leftover_directory_a_fresh_mtime(tmp_path, monkeypatch):
    """A leftover directory kept its old mtime until the first segment closed, so a
    reaper tick could rmtree it as a 300s-old orphan out from under a buffer that was
    only just starting."""
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "seg_00001.ts").write_bytes(b"stale")
    old = time.time() - 3600
    os.utime(channel_dir, (old, old))
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())

    timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    assert time.time() - channel_dir.stat().st_mtime < 60
    # ...so the reaper's orphan scan (min age 300s) leaves it alone.
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    assert timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), 300) == []


def test_start_ffmpeg_works_when_there_is_no_leftover(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())

    state = timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    assert (tmp_path / _UUID).is_dir()
    assert state["channel_uuid"] == _UUID


# ---------------------------------------------------------------------
# _create_http_server -- dual-stack where the host has IPv6
# ---------------------------------------------------------------------


def _has_ipv6_loopback():
    import socket

    if not socket.has_ipv6:
        return False
    try:
        with socket.socket(socket.AF_INET6, socket.SOCK_STREAM) as probe:
            probe.bind(("::1", 0))
        return True
    except OSError:
        return False


def _serve_once(server):
    import threading

    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return thread


def _http_status(host, port, family):
    import socket

    with socket.socket(family, socket.SOCK_STREAM) as conn:
        conn.settimeout(5)
        conn.connect((host, port))
        conn.sendall(b"GET /nothing HTTP/1.0\r\nHost: x\r\n\r\n")
        return conn.recv(64).split(b"\r\n", 1)[0]


@pytest.mark.skipif(not _has_ipv6_loopback(), reason="no IPv6 loopback on this machine")
def test_create_http_server_answers_on_both_ipv4_and_ipv6():
    import socket

    server, bound = timeshift_buffer_plugin._create_http_server(0, _FakeLogger())
    try:
        assert server is not None
        assert "IPv4 and IPv6" in bound
        port = server.server_address[1]
        server.storage_path = "/nonexistent"
        server.plugin_logger = _FakeLogger()
        _serve_once(server)

        assert _http_status("::1", port, socket.AF_INET6).startswith(b"HTTP/1.")
        assert _http_status("127.0.0.1", port, socket.AF_INET).startswith(b"HTTP/1.")
    finally:
        if server is not None:
            server.shutdown()
            server.server_close()


def test_create_http_server_falls_back_to_ipv4_when_there_is_no_ipv6(monkeypatch):
    """A container with IPv6 disabled has no `::` to bind -- the common Docker case."""

    def no_v6(*args, **kwargs):
        raise OSError(97, "Address family not supported by protocol")

    monkeypatch.setattr(timeshift_buffer_plugin, "_BufferHTTPServerV6", no_v6)
    logger = _FakeLogger()

    server, bound = timeshift_buffer_plugin._create_http_server(0, logger)
    try:
        assert server is not None
        assert bound.startswith("0.0.0.0:") and "IPv4 only" in bound
        assert any(level == "info" and "IPv4 only" in msg for level, msg in logger.calls)
    finally:
        if server is not None:
            server.server_close()


def test_create_http_server_reports_a_port_that_is_taken_once(monkeypatch):
    import socket

    holder = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    holder.bind(("0.0.0.0", 0))
    holder.listen(1)
    port = holder.getsockname()[1]
    logger = _FakeLogger()
    monkeypatch.setattr(timeshift_buffer_plugin, "_bind_failure_log_throttle", timeshift_buffer_plugin._LogThrottle())
    try:
        # No SO_REUSEPORT on the holder, so neither the v6 attempt nor the v4 one can share the port.
        server, bound = timeshift_buffer_plugin._create_http_server(port, logger)
        assert server is None and bound is None
        assert sum(1 for level, msg in logger.calls if level == "error" and "couldn't bind" in msg) == 1
    finally:
        holder.close()


def test_a_port_that_stays_taken_is_logged_once_per_interval_not_once_per_call(monkeypatch):
    import socket

    holder = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    holder.bind(("0.0.0.0", 0))
    holder.listen(1)
    port = holder.getsockname()[1]
    logger = _FakeLogger()
    monkeypatch.setattr(timeshift_buffer_plugin, "_bind_failure_log_throttle", timeshift_buffer_plugin._LogThrottle())
    server = None
    try:
        for _ in range(3):
            assert timeshift_buffer_plugin._create_http_server(port, logger) == (None, None)
        assert sum(1 for level, msg in logger.calls if level == "error" and "couldn't bind" in msg) == 1
        assert sum(1 for level, msg in logger.calls if level == "debug" and "still couldn't bind" in msg) == 2
        holder.close()
        # A bind that works clears the throttle, so the next failure is reported at once.
        server, _ = timeshift_buffer_plugin._create_http_server(port, logger)
        assert server is not None
        assert timeshift_buffer_plugin._bind_failure_log_throttle.check(("any", 1)) == (True, 0)
    finally:
        holder.close()
        if server is not None:
            server.server_close()


def test_log_throttle_logs_the_first_then_once_per_interval_and_a_new_key_at_once():
    now = [1000.0]
    throttle = timeshift_buffer_plugin._LogThrottle(interval=300, clock=lambda: now[0])
    assert throttle.check() == (True, 0)
    now[0] = 1100.0
    assert throttle.check() == (False, 0)
    assert throttle.check() == (False, 0)
    now[0] = 1300.0
    assert throttle.check() == (True, 2)
    now[0] = 1301.0
    assert throttle.check((9192, 98)) == (True, 0)
    assert throttle.check((9192, 98)) == (False, 0)
    throttle.reset()
    assert throttle.check((9192, 98)) == (True, 0)


def test_buffer_failed_message_names_a_403_from_the_live_proxy():
    lines = [
        "[http @ 0x1] HTTP error 403 Forbidden",
        "[in#0 @ 0x2] Error opening input: Server returned 403 Forbidden (access denied)",
    ]
    message = timeshift_buffer_plugin._buffer_failed_message(lines)
    assert message.startswith("ffmpeg exited before producing any segments")
    assert "HTTP 403" in message and "Network Access -> Stream Endpoints" in message and "127.0.0.1" in message
    assert "concurrent-stream limit" not in message
    assert message.endswith("last ffmpeg.log lines: " + " | ".join(lines))


@pytest.mark.parametrize(
    ("line", "target"),
    [
        ("[tcp @ 0x1] Connection to tcp://127.0.0.1:9191 failed: Connection refused", "127.0.0.1:9191"),
        ("[tcp @ 0x1] Connection to tcp://web:9191 failed: Connection timed out", "web:9191"),
        ("[tcp @ 0x1] Connection to tcp://[::1]:9191 failed: No route to host", "[::1]:9191"),
        ("[tcp @ 0x1] Connection to tcp://web:9191 failed: Network is unreachable", "web:9191"),
        ("[tcp @ 0x1] Connection to tcp://web:9191 failed: Host is unreachable", "web:9191"),
        ("[tcp @ 0x1] Failed to resolve hostname web: Name or service not known", "web"),
    ],
)
def test_buffer_failed_message_names_a_failed_connection(line, target):
    lines = [line, "[in#0 @ 0x2] Error opening input: Connection refused"]
    message = timeshift_buffer_plugin._buffer_failed_message(lines)
    assert f"could not connect to {target} --" in message
    assert "Internal base URL" in message and "modular install" in message
    assert "concurrent-stream limit" not in message
    assert message.endswith("last ffmpeg.log lines: " + " | ".join(lines))


@pytest.mark.parametrize(
    ("line", "logged"),
    [
        ("Error opening input http://tv.example/live/acct/pw/12.ts", "Error opening input http://tv.example/..."),
        ("[in#0] 'HTTPS://tv.example:8443/x?token=abc': denied", "[in#0] 'HTTPS://tv.example:8443/..."),
        ("http://tv.example?user=acct", "http://tv.example/..."),
        ("Opening http://[::1]:9191/proxy/ts", "Opening http://[::1]:9191/..."),
        # Where the account ends is a guess once there is an '@', so nothing after the scheme is kept.
        ("http://acct@tv.example/a", "http://..."),
        ("http://acct/p@tv.example/a", "http://..."),
        ("http://ac@ct@tv.example/a", "http://..."),
        ("http://acct p@tv.example/a", "http://..."),
        # A quote or a space does not end a path: what follows can still be part of it.
        ("http://tv.example/live/acct's/pw/1.ts", "http://tv.example/..."),
        ("http://tv.example/live/ac ct/pw/1.ts", "http://tv.example/..."),
        ("a http://tv.example/x/1.ts | b | c http://web:9191 d", "a http://tv.example/... | b | c http://web:9191 d"),
        ("Connection to tcp://web:9191 failed: refused", "Connection to tcp://web:9191 failed: refused"),
        ("no address here", "no address here"),
    ],
)
def test_urls_cut_to_host_keeps_only_scheme_and_host(line, logged):
    assert timeshift_buffer_plugin._urls_cut_to_host(line) == logged


def test_buffer_failed_message_names_a_429_as_the_dispatcharr_users_own_limit():
    # ffmpeg 6.1's lines for a 429, captured from a local server.
    lines = [
        "[http @ 0x1] HTTP error 429 Too Many Requests",
        "[in#0 @ 0x2] Error opening input: Server returned 4XX Client Error, but not one of 40{0,1,3,4}",
    ]
    message = timeshift_buffer_plugin._buffer_failed_message(lines)
    assert "HTTP 429" in message and "its own stream limit" in message and "Redirect" in message
    assert "provider-side concurrent-stream limit" not in message
    assert message.endswith("last ffmpeg.log lines: " + " | ".join(lines))
    assert "HTTP 429" not in timeshift_buffer_plugin._buffer_failed_message(["frame=1429 Too Many Requestsly"])


def test_buffer_failed_message_keeps_the_provider_hint_otherwise():
    lines = [f"line {i}" for i in range(8)] + ["Server returned 503 Service Unavailable"]
    message = timeshift_buffer_plugin._buffer_failed_message(lines)
    assert "concurrent-stream limit is the most common cause" in message
    assert "HTTP 403" not in message
    assert message.endswith("last ffmpeg.log lines: " + " | ".join(lines[-5:]))
    assert "last ffmpeg.log lines" not in timeshift_buffer_plugin._buffer_failed_message([])
    # A 403 elsewhere in a number is not a 403 response.
    assert "HTTP 403" not in timeshift_buffer_plugin._buffer_failed_message(["frame=14030 Forbiddenly"])


# ---------------------------------------------------------------------
# _stop_ffmpeg -- monkeypatch os.killpg/time.time/time.sleep, same
# technique as _is_process_alive above, so the real SIGTERM/poll/SIGKILL
# sequence runs without any actual signaling or wall-clock delay.
# ---------------------------------------------------------------------


def test_stop_ffmpeg_does_nothing_without_a_pid(monkeypatch):
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: calls.append((pid, sig)))
    timeshift_buffer_plugin._stop_ffmpeg({}, _FakeLogger())
    assert calls == []


def test_stop_ffmpeg_returns_without_polling_when_sigterm_raises_unexpectedly(monkeypatch):
    """A non-ProcessLookupError from the initial SIGTERM itself (e.g. a
    permissions problem) logs and bails out immediately -- never enters
    the poll loop at all."""

    def raise_permission_error(pid, sig):
        raise PermissionError

    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", raise_permission_error)
    monkeypatch.setattr(
        timeshift_buffer_plugin.time, "time", lambda: (_ for _ in ()).throw(AssertionError("should not poll"))
    )

    logger = _FakeLogger()
    timeshift_buffer_plugin._stop_ffmpeg({"pid": 1234}, logger)
    assert any(level == "exception" for level, _ in logger.calls)


def test_stop_ffmpeg_returns_promptly_when_process_exits_after_sigterm(monkeypatch):
    """The common case: ffmpeg exits cleanly on SIGTERM well within the
    poll deadline -- must return as soon as the poll sees it gone,
    without ever escalating to SIGKILL."""
    calls = []

    def fake_killpg(pid, sig):
        calls.append((pid, sig))
        if sig == 0:
            raise ProcessLookupError

    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", fake_killpg)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1000.0)  # never crosses the deadline itself

    timeshift_buffer_plugin._stop_ffmpeg({"pid": 1234}, _FakeLogger())

    assert calls == [(1234, timeshift_buffer_plugin.signal.SIGTERM), (1234, 0)]


def test_stop_ffmpeg_treats_a_zombie_as_exited_instead_of_waiting_out_the_full_deadline(monkeypatch):
    """The real bug this fixes: a bare os.killpg(pid, 0) check can't tell
    a zombie (already exited, not yet reaped -- this poll's own worker
    isn't generally ffmpeg's real parent) from a genuinely still-running
    process, since signal 0 succeeds against either. The poll used to
    wait out the *entire* 2s deadline and send an unnecessary SIGKILL
    every single time a zombie was involved, regardless of how quickly
    ffmpeg actually exited -- very likely the actual cause behind
    docs/TIMESHIFT.md's own "A plain Stop took ~5s" investigation, which
    attributed the delay to ffmpeg's own slow SIGTERM response instead.
    _is_process_alive() (already zombie-aware, see its own tests) is
    what the poll must go through instead of a bare os.killpg()."""
    killpg_calls = []
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: killpg_calls.append((pid, sig)))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: False)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1000.0)  # never crosses the deadline itself

    timeshift_buffer_plugin._stop_ffmpeg({"pid": 1234}, _FakeLogger())

    # Only the initial SIGTERM -- the poll's own liveness check went
    # through _is_process_alive() (stubbed above to report "not alive"
    # immediately), never a second bare os.killpg() call, and SIGKILL was
    # never reached.
    assert killpg_calls == [(1234, timeshift_buffer_plugin.signal.SIGTERM)]


def test_stop_ffmpeg_escalates_to_sigkill_once_the_deadline_passes(monkeypatch):
    """Confirmed live (see _stop_ffmpeg's own comment): ffmpeg can take
    close to the full deadline to exit on SIGTERM alone with no error --
    escalating to SIGKILL once the deadline passes is safe for this
    stream-copy pipeline specifically."""
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: calls.append((pid, sig)))

    # First call (the `start` timestamp) returns 0; every call afterward
    # (the while-loop condition check) returns far past the 2s deadline,
    # so the poll loop body never runs at all -- this exercises the
    # escalation path without simulating real elapsed time.
    times = iter([0.0, 100.0])
    monkeypatch.setattr(timeshift_buffer_plugin.time, "monotonic", lambda: next(times, 100.0))
    monkeypatch.setattr(timeshift_buffer_plugin.time, "sleep", lambda s: (_ for _ in ()).throw(AssertionError))

    logger = _FakeLogger()
    timeshift_buffer_plugin._stop_ffmpeg({"pid": 1234}, logger)

    assert calls == [(1234, timeshift_buffer_plugin.signal.SIGTERM), (1234, timeshift_buffer_plugin.signal.SIGKILL)]
    assert any(level == "warning" for level, _ in logger.calls)


# ---------------------------------------------------------------------
# _find_orphaned_channel_dirs / _scrub_orphaned_dirs -- monkeypatch just
# _get_buffer_state (the one Redis-dependent call), exercise the real
# filesystem scan/removal logic against tmp_path.
# ---------------------------------------------------------------------


def test_find_orphaned_channel_dirs_skips_tracked_buffers(tmp_path, monkeypatch):
    tracked = tmp_path / _UUID
    tracked.mkdir()
    old_mtime = time.time() - 3600
    os.utime(tracked, (old_mtime, old_mtime))

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: {"channel_uuid": uuid})

    orphans = timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=60)
    assert orphans == []


def test_find_orphaned_channel_dirs_finds_untracked_old_dir(tmp_path, monkeypatch):
    orphan = tmp_path / "22222222-2222-2222-2222-222222222222"
    orphan.mkdir()
    old_mtime = time.time() - 3600
    os.utime(orphan, (old_mtime, old_mtime))

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)

    orphans = timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=60)
    assert [p.name for p in orphans] == [orphan.name]


def test_find_orphaned_channel_dirs_skips_recently_created_dir(tmp_path, monkeypatch):
    """A directory too recent to be sure it isn't just starting up (the
    directory-created-before-state-persisted race in _start_ffmpeg) must
    not be treated as orphaned yet."""
    fresh = tmp_path / "33333333-3333-3333-3333-333333333333"
    fresh.mkdir()  # mtime is "now"

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)

    orphans = timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=60)
    assert orphans == []


def test_find_orphaned_channel_dirs_ignores_a_non_uuid_directory(tmp_path, monkeypatch):
    """Regression test for a real, confirmed, high-severity bug: this
    scan used to treat *any* old, untracked directory under storage_path
    as an orphan, with no check that its name is actually one of the
    UUID-named channel directories this plugin creates -- a user
    pointing storage_path at real, shared, persistent storage (this
    project's own README explicitly encourages persistent storage) could
    have an unrelated directory recursively deleted by the reaper, fully
    unattended. A non-UUID directory name must never be treated as an
    orphan candidate at all, regardless of age or Redis state."""
    unrelated = tmp_path / "recordings"
    unrelated.mkdir()
    old_mtime = time.time() - 3600
    os.utime(unrelated, (old_mtime, old_mtime))

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)

    orphans = timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=60)
    assert orphans == []


def test_find_orphaned_channel_dirs_still_finds_a_real_uuid_orphan_alongside_a_non_uuid_dir(tmp_path, monkeypatch):
    """The fix above must not over-broadly reject every directory -- a
    genuine orphaned buffer directory sitting next to an unrelated,
    non-UUID one must still be found."""
    unrelated = tmp_path / "recordings"
    unrelated.mkdir()
    orphan = tmp_path / "55555555-5555-5555-5555-555555555555"
    orphan.mkdir()
    old_mtime = time.time() - 3600
    os.utime(unrelated, (old_mtime, old_mtime))
    os.utime(orphan, (old_mtime, old_mtime))

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)

    orphans = timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=60)
    assert [p.name for p in orphans] == [orphan.name]


def test_find_orphaned_channel_dirs_ignores_a_non_canonical_uuid_directory(tmp_path, monkeypatch):
    """Tightened beyond plain uuid.UUID() parsing (which is lenient --
    accepts 32-hex-no-hyphens, mixed case, etc.): only the exact
    canonical, lowercase, hyphenated form this plugin itself ever
    creates via _channel_dir() is treated as one of its own directories.
    A 32-hex-no-hyphens name (uuid.UUID()-parseable, but not what this
    plugin ever writes) must not be mistaken for one."""
    non_canonical = tmp_path / "55555555555555555555555555555555"[:32]  # 32 hex chars, no hyphens
    non_canonical.mkdir()
    old_mtime = time.time() - 3600
    os.utime(non_canonical, (old_mtime, old_mtime))

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)

    orphans = timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=60)
    assert orphans == []


# ---------------------------------------------------------------------
# _is_canonical_uuid
# ---------------------------------------------------------------------


def test_is_canonical_uuid_true_for_canonical_form():
    assert timeshift_buffer_plugin._is_canonical_uuid("55555555-5555-5555-5555-555555555555") is True


def test_is_canonical_uuid_false_for_hyphen_less_hex():
    assert timeshift_buffer_plugin._is_canonical_uuid("55555555555555555555555555555555") is False


def test_is_canonical_uuid_false_for_uppercase():
    assert timeshift_buffer_plugin._is_canonical_uuid("aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa".upper()) is False


def test_is_canonical_uuid_false_for_non_uuid_text():
    assert timeshift_buffer_plugin._is_canonical_uuid("recordings") is False
    assert timeshift_buffer_plugin._is_canonical_uuid("") is False


class _StartLocks:
    """Stands in for the per-channel start lock (Redis SET NX): `held` is the set of channels whose
    lock someone else holds; `log` records acquire/release in order."""

    def __init__(self):
        self.held = set()
        self.log = []

    def acquire(self, channel_uuid):
        if channel_uuid in self.held:
            self.log.append(("busy", channel_uuid))
            return None
        self.held.add(channel_uuid)
        self.log.append(("acquire", channel_uuid))
        return "token-" + channel_uuid

    def release(self, channel_uuid, token):
        assert token == "token-" + channel_uuid
        self.held.discard(channel_uuid)
        self.log.append(("release", channel_uuid))

    def renew(self, channel_uuid, token):
        return channel_uuid in self.held and token == "token-" + channel_uuid


@pytest.fixture()
def start_locks(monkeypatch):
    locks = _StartLocks()
    monkeypatch.setattr(timeshift_buffer_plugin, "_acquire_start_buffer_lock", locks.acquire)
    monkeypatch.setattr(timeshift_buffer_plugin, "_release_start_buffer_lock", locks.release)
    monkeypatch.setattr(timeshift_buffer_plugin, "_renew_start_buffer_lock", locks.renew)
    return locks


def test_scrub_orphaned_dirs_removes_and_reports(tmp_path, monkeypatch, start_locks):
    orphan = tmp_path / "44444444-4444-4444-4444-444444444444"
    orphan.mkdir()
    (orphan / "segment0.ts").write_bytes(b"data")
    old_mtime = time.time() - 3600
    os.utime(orphan, (old_mtime, old_mtime))

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)

    logger = _FakeLogger()
    removed = timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), min_age_seconds=60, logger=logger)
    assert removed == [orphan.name]
    assert not orphan.exists()
    assert any(level == "info" for level, _msg in logger.calls)


# ---------------------------------------------------------------------
# _get_live_manifest -- real filesystem (tmp_path), no Redis/Django
# dependency (state is passed in directly, not fetched from Redis).
# ---------------------------------------------------------------------


def _write_playlist(channel_dir: Path, media_sequence: int, segments):
    """segments: list of (filename, content_bytes, duration_str)."""
    channel_dir.mkdir(parents=True, exist_ok=True)
    lines = [f"#EXT-X-MEDIA-SEQUENCE:{media_sequence}"]
    for filename, content, duration in segments:
        (channel_dir / filename).write_bytes(content)
        lines.append(f"#EXTINF:{duration},")
        lines.append(filename)
    (channel_dir / "live.m3u8").write_text("\n".join(lines) + "\n")


def _make_state(tmp_path, channel_uuid=_UUID, access_token="tok1", pid=None):
    return {
        "channel_uuid": channel_uuid,
        "storage_path": str(tmp_path),
        "access_token": access_token,
        "pid": pid,
    }


def test_get_live_manifest_no_playlist_process_dead(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: False)
    state = _make_state(tmp_path, pid=99999)
    with pytest.raises(timeshift_buffer_plugin.BufferFailedError):
        timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())


def test_get_live_manifest_no_playlist_process_alive(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    state = _make_state(tmp_path, pid=os.getpid())
    with pytest.raises(RuntimeError) as exc_info:
        timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert not isinstance(exc_info.value, timeshift_buffer_plugin.BufferFailedError)


def test_get_live_manifest_takes_a_playlist_that_vanishes_before_its_read_as_not_there(tmp_path, monkeypatch):
    """A teardown moves the directory aside between the stat() and the read: the poll used to get the raw OSError, with
    the server's storage path in it, and the log a traceback."""
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0")])
    real_listed = timeshift_buffer_plugin._listed_segments

    def moved_aside_first(*args):
        channel_dir.rename(tmp_path / "moved")
        return real_listed(*args)

    monkeypatch.setattr(timeshift_buffer_plugin, "_listed_segments", moved_aside_first)

    with pytest.raises(RuntimeError, match="live playlist not found") as exc_info:
        timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path), _FakeLogger())

    assert str(tmp_path) not in str(exc_info.value)
    assert not isinstance(exc_info.value, timeshift_buffer_plugin.BufferFailedError)


def test_get_live_manifest_does_not_hide_a_playlist_it_may_not_read(tmp_path, monkeypatch):
    _write_playlist(tmp_path / _UUID, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0")])

    def denied(*args):
        raise PermissionError(errno.EACCES, "denied")

    monkeypatch.setattr(timeshift_buffer_plugin, "_listed_segments", denied)

    with pytest.raises(PermissionError):  # so the poll logs it (_log_manifest_failure())
        timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path), _FakeLogger())


def test_get_live_manifest_returns_the_frozen_manifest_flagged_ended_when_ffmpeg_died_after_producing_segments(
    tmp_path, monkeypatch
):
    """ffmpeg can die well *after* writing its first segment (an upstream drop, a provider-side
    concurrent-stream limit), leaving a valid playlist and every segment on disk that will just
    never gain another. That used to raise BufferFailedError, whose handler tears the whole
    buffer down -- wiping the rewind window of a viewer paused or rewound behind live, who is
    still entitled to play it. Now the frozen manifest comes back, flagged `ended`."""
    channel_dir = tmp_path / _UUID
    _write_playlist(
        channel_dir, media_sequence=0, segments=[("seg0.ts", b"a" * 10, "2.0"), ("seg1.ts", b"b" * 20, "2.0")]
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: False)
    state = _make_state(tmp_path, pid=99999)

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())

    assert manifest["ended"] is True
    assert [seg["filename"] for seg in manifest["segments"]] == ["seg0.ts", "seg1.ts"]
    assert manifest["total_bytes"] == 30


def test_get_live_manifest_is_not_ended_while_ffmpeg_is_running(tmp_path, monkeypatch):
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("seg0.ts", b"a" * 10, "2.0")])
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)

    manifest = timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path, pid=99999), _FakeLogger())

    assert manifest["ended"] is False


def test_get_live_manifest_still_fails_fast_when_ffmpeg_died_before_producing_anything(tmp_path, monkeypatch):
    """Unchanged: with no playlist at all there is nothing to serve, and waiting is pointless."""
    (tmp_path / _UUID).mkdir()
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: False)

    with pytest.raises(timeshift_buffer_plugin.BufferFailedError):
        timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path, pid=99999), _FakeLogger())


def test_get_live_manifest_does_not_check_liveness_without_a_tracked_pid(tmp_path):
    """A missing/falsy pid (older plugin-version state, or a caller that
    never recorded one) can't be confirmed dead -- left alone rather than
    treated as fatal, the same conservative bias _is_process_alive()
    itself already applies to its own inconclusive cases."""
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("seg0.ts", b"a" * 10, "2.0")])
    state = _make_state(tmp_path, pid=None)

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert manifest["segments"][0]["filename"] == "seg0.ts"


def test_get_live_manifest_lists_the_segments_carried_over_from_before_a_stream_switch_first(tmp_path, monkeypatch):
    """The new ffmpeg's live.m3u8 lists only its own segments (the segment muxer has no append_list); earlier.json holds
    the ones from before the switch (_carry_playlist_over()), each under its own sequence, so the addon keeps them."""
    channel_dir = tmp_path / _UUID
    _write_playlist(
        channel_dir,
        media_sequence=14,
        segments=[("seg_00014.ts", b"c" * 30, "2.0"), ("seg_00015.ts", b"d" * 40, "2.0")],
    )
    for name, size in (("seg_00011.ts", 10), ("seg_00012.ts", 20)):
        (channel_dir / name).write_bytes(b"x" * size)
    (channel_dir / "earlier.json").write_text('[[11, "seg_00011.ts", 2000], [12, "seg_00012.ts", 2000]]')
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    state = {**_make_state(tmp_path, pid=99999), "visible_segments": 1800}

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())

    assert [(seg["sequence"], seg["filename"], seg["byte_size"]) for seg in manifest["segments"]] == [
        (11, "seg_00011.ts", 10),
        (12, "seg_00012.ts", 20),
        (14, "seg_00014.ts", 30),
        (15, "seg_00015.ts", 40),
    ]
    assert manifest["media_sequence"] == 11


def test_a_new_earlier_json_is_read_though_the_playlist_is_unchanged(tmp_path, monkeypatch):
    """earlier.json is written before the new ffmpeg's first playlist: a worker that cached the old playlist must see
    it (it lists the same segments then, so nothing changes yet, but the cache must not hide a later rewrite of it)."""
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=14, segments=[("seg_00014.ts", b"c" * 30, "2.0")])
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    state = {**_make_state(tmp_path, pid=99999), "visible_segments": 1800}
    assert [
        seg["sequence"] for seg in timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())["segments"]
    ] == [14]

    (channel_dir / "seg_00013.ts").write_bytes(b"x" * 5)
    (channel_dir / "earlier.json").write_text('[[13, "seg_00013.ts", 2000]]')

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert [seg["sequence"] for seg in manifest["segments"]] == [13, 14]


def test_get_live_manifest_basic(tmp_path):
    channel_dir = tmp_path / _UUID
    _write_playlist(
        channel_dir,
        media_sequence=5,
        segments=[("seg0.ts", b"a" * 100, "2.0"), ("seg1.ts", b"b" * 200, "2.5")],
    )
    state = _make_state(tmp_path)

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())

    assert manifest["media_sequence"] == 5
    assert manifest["total_bytes"] == 300
    assert manifest["total_duration_ms"] == 4500
    # Exactly the four fields the addon reads (LiveManifestParser.cpp); the two offsets went in 0.8.21.
    assert manifest["segments"] == [
        {"filename": "seg0.ts", "sequence": 5, "byte_size": 100, "duration_ms": 2000},
        {"filename": "seg1.ts", "sequence": 6, "byte_size": 200, "duration_ms": 2500},
    ]


def test_get_live_manifest_skips_a_listed_name_with_a_nul(tmp_path):
    """Path.stat() raises ValueError, not OSError, for a name with a NUL in a damaged playlist (the fuzz sweep's FUZ-5):
    the one entry is dropped, as a segment deleted under the listing is, not the whole manifest."""
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("seg0.ts", b"a" * 100, "2.0")])
    with (channel_dir / "live.m3u8").open("a") as playlist:
        playlist.write("#EXTINF:2.0,\nseg\x001.ts\n")

    manifest = timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path), _FakeLogger())

    assert [segment["filename"] for segment in manifest["segments"]] == ["seg0.ts"]


def test_get_live_manifest_malformed_duration_defaults_to_zero(tmp_path):
    """Mirrors recording_edl's own nan/inf regression: a single malformed
    #EXTINF: line (ffmpeg is the only realistic writer and isn't expected
    to emit this, but a parser shouldn't assume that) must not fail the
    whole manifest fetch."""
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("seg0.ts", b"x" * 10, "inf")])
    state = _make_state(tmp_path)

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert manifest["segments"][0]["duration_ms"] == 0


def test_get_live_manifest_extinf_with_a_title_after_the_comma_still_parses_duration(tmp_path):
    """#EXTINF:<duration>,<title> is valid HLS syntax even though
    ffmpeg's own segment muxer (this file's only realistic producer)
    never actually writes a title here -- a parser reading generated
    content shouldn't assume the comma is always trailing with nothing
    after it. Regression test for a real, if narrow, gap: an earlier
    rstrip(",")-only parse left a title attached, silently defaulting
    to duration 0 instead of reading the duration before the comma."""
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir(parents=True)
    (channel_dir / "seg0.ts").write_bytes(b"x" * 10)
    (channel_dir / "live.m3u8").write_text("#EXT-X-MEDIA-SEQUENCE:0\n#EXTINF:6.0,some title\nseg0.ts\n")
    state = _make_state(tmp_path)

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert manifest["segments"][0]["duration_ms"] == 6000


def test_get_live_manifest_drops_segment_missing_from_disk(tmp_path):
    channel_dir = tmp_path / _UUID
    _write_playlist(
        channel_dir,
        media_sequence=0,
        segments=[("seg0.ts", b"x" * 10, "2.0"), ("seg1.ts", b"y" * 10, "2.0")],
    )
    (channel_dir / "seg1.ts").unlink()  # recycled by ffmpeg's -segment_wrap
    state = _make_state(tmp_path)

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert [s["filename"] for s in manifest["segments"]] == ["seg0.ts"]


def test_get_live_manifest_no_segments_raises(tmp_path):
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[])
    state = _make_state(tmp_path)

    with pytest.raises(RuntimeError, match="no segments"):
        timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())


def test_get_live_manifest_cache_reuse_when_playlist_unchanged(tmp_path):
    """If the playlist file's own mtime/size haven't changed at all, a
    non-newest cached entry is trusted outright -- no re-stat. The
    newest (last-listed) entry is still always freshly re-stat'd even on
    this fast, nothing-changed path -- a real bug fixed alongside this
    test (found via a project-wide review): under ffmpeg's own normal
    one-segment-at-a-time behavior, a segment is "newest" for exactly
    the one call where it first appears, then immediately demoted on
    every call after that -- without this, it would only ever get the
    single earliest, highest-risk sample this whole mechanism exists to
    double-check, with no actual second look ever happening."""
    channel_dir = tmp_path / _UUID
    _write_playlist(
        channel_dir,
        media_sequence=0,
        segments=[("seg0.ts", b"a" * 50, "2.0"), ("seg1.ts", b"b" * 60, "2.0")],
    )
    state = _make_state(tmp_path)

    first = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert first["segments"][0]["byte_size"] == 50
    assert first["segments"][1]["byte_size"] == 60

    (channel_dir / "seg0.ts").write_bytes(b"a" * 999)  # non-newest, playlist untouched
    (channel_dir / "seg1.ts").write_bytes(b"b" * 888)  # newest, playlist untouched

    second = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert second["segments"][0]["byte_size"] == 50  # non-newest: still the stale cached value
    assert second["segments"][1]["byte_size"] == 888  # newest: freshly re-stat'd despite the fast path


def test_get_live_manifest_drops_newest_segment_recycled_between_listing_and_the_fast_path_restat(tmp_path):
    """The newest-segment re-stat this fast path now also performs can
    itself race the segment being recycled (ffmpeg's own -segment_wrap)
    -- dropped rather than failing the whole manifest, same handling the
    "playlist changed" branch already gives its own newest-segment stat
    failure."""
    channel_dir = tmp_path / _UUID
    _write_playlist(
        channel_dir,
        media_sequence=0,
        segments=[("seg0.ts", b"a" * 50, "2.0"), ("seg1.ts", b"b" * 60, "2.0")],
    )
    state = _make_state(tmp_path)

    first = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert [s["filename"] for s in first["segments"]] == ["seg0.ts", "seg1.ts"]

    (channel_dir / "seg1.ts").unlink()  # newest recycled, playlist untouched

    second = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert [s["filename"] for s in second["segments"]] == ["seg0.ts"]


def _seeded_cache_segments(ordered):
    """The segment fields of a _manifest_cache entry, built the way _get_live_manifest() builds them, from
    (sequence, filename, byte_size, duration_ms) tuples."""
    segments, total_bytes, total_ms = timeshift_buffer_plugin._manifest_segments(ordered)
    return {"segments": segments, "total_bytes": total_bytes, "total_duration_ms": total_ms}


def test_get_live_manifest_newest_segment_always_restatted(tmp_path):
    """The exact documented race this cache guards against: even when a
    full reparse happens (playlist changed) and the newest segment
    happens to match a cache entry by (sequence, filename), its size is
    always freshly stat()'d, never trusted from cache."""
    channel_dir = tmp_path / _UUID
    _write_playlist(
        channel_dir,
        media_sequence=0,
        segments=[("seg0.ts", b"a" * 50, "2.0"), ("seg1.ts", b"b" * 77, "2.0")],
    )
    state = _make_state(tmp_path, access_token="tok1")

    # Pre-seed a cache entry with a playlist_mtime_ns/size that won't match
    # the real file (forcing a full reparse), a matching instance_token, and
    # a deliberately-wrong cached size for what will be the newest segment.
    timeshift_buffer_plugin._manifest_cache[_UUID] = {
        "instance_token": "tok1",
        "playlist_mtime_ns": 1,
        "playlist_size": 1,
        "media_sequence": 0,
        **_seeded_cache_segments([(0, "seg0.ts", 50, 2000), (1, "seg1.ts", 999999, 2000)]),
    }

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    sizes = {s["filename"]: s["byte_size"] for s in manifest["segments"]}
    assert sizes["seg0.ts"] == 50  # non-newest, correctly reused from cache
    assert sizes["seg1.ts"] == 77  # newest -- real size, not the stale 999999


def test_get_live_manifest_instance_token_mismatch_forces_full_reparse(tmp_path):
    """The exact "Packet corrupt" incident this project's docs describe:
    a channel stopped and restarted gets a brand-new ffmpeg instance
    whose live.m3u8 restarts numbering from scratch, reusing the same
    (sequence, filename) pairs for genuinely different file content. A
    mismatched access_token must invalidate the *whole* cache entry, even
    when the playlist's own mtime/size happen to match exactly."""
    channel_dir = tmp_path / _UUID
    _write_playlist(
        channel_dir,
        media_sequence=0,
        segments=[("seg0.ts", b"a" * 50, "2.0"), ("seg1.ts", b"b" * 77, "2.0")],
    )
    real_stat = (channel_dir / "live.m3u8").stat()
    state = _make_state(tmp_path, access_token="new_instance_token")

    # Cache entry from a *previous* buffer instance -- matches the real
    # playlist's own current stat exactly (as it could plausibly do after
    # a restart that happens to produce a same-sized playlist), but was
    # built from different, unrelated file content.
    timeshift_buffer_plugin._manifest_cache[_UUID] = {
        "instance_token": "old_instance_token",
        "playlist_mtime_ns": real_stat.st_mtime_ns,
        "playlist_size": real_stat.st_size,
        "media_sequence": 0,
        **_seeded_cache_segments([(0, "seg0.ts", 12345, 2000), (1, "seg1.ts", 67890, 2000)]),
    }

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    sizes = {s["filename"]: s["byte_size"] for s in manifest["segments"]}
    assert sizes["seg0.ts"] == 50  # real size, not the stale other-instance value
    assert sizes["seg1.ts"] == 77


# ---------------------------------------------------------------------
# Plugin._resolve_channel_uuid -- a static method, zero Redis dependency.
# ---------------------------------------------------------------------


def test_resolve_channel_uuid_ignores_surrounding_whitespace():
    # A value pasted into the test_channel_uuid setting often has a trailing
    # newline or space; it used to be refused as if no channel was given.
    params = {"channel_uuid": f"  {_UUID}\n"}
    assert timeshift_buffer_plugin.Plugin._resolve_channel_uuid(params, {}) == _UUID
    settings = {"test_channel_uuid": f"{_UUID} "}
    assert timeshift_buffer_plugin.Plugin._resolve_channel_uuid({}, settings) == _UUID


def test_resolve_channel_uuid_refuses_a_whitespace_only_value():
    assert timeshift_buffer_plugin.Plugin._resolve_channel_uuid({"channel_uuid": "  \n"}, {}) is None


def test_resolve_channel_uuid_from_params():
    result = timeshift_buffer_plugin.Plugin._resolve_channel_uuid({"channel_uuid": _UUID}, {})
    assert result == _UUID


def test_resolve_channel_uuid_falls_back_to_test_setting():
    result = timeshift_buffer_plugin.Plugin._resolve_channel_uuid({}, {"test_channel_uuid": _UUID})
    assert result == _UUID


def test_resolve_channel_uuid_params_take_priority_over_setting():
    other_uuid = "22222222-2222-2222-2222-222222222222"
    result = timeshift_buffer_plugin.Plugin._resolve_channel_uuid(
        {"channel_uuid": _UUID}, {"test_channel_uuid": other_uuid}
    )
    assert result == _UUID


def test_resolve_channel_uuid_neither_present():
    assert timeshift_buffer_plugin.Plugin._resolve_channel_uuid({}, {}) is None


def test_resolve_channel_uuid_rejects_non_uuid_value():
    """The exact security-relevant case this validation exists for: a
    caller-supplied value like "../recordings" must be refused before it
    ever reaches a filesystem path -- every action treats this the same
    as a missing channel_uuid."""
    result = timeshift_buffer_plugin.Plugin._resolve_channel_uuid({"channel_uuid": "../recordings"}, {})
    assert result is None


def test_resolve_channel_uuid_empty_string_falls_back_to_setting():
    result = timeshift_buffer_plugin.Plugin._resolve_channel_uuid({"channel_uuid": ""}, {"test_channel_uuid": _UUID})
    assert result == _UUID


def test_resolve_channel_uuid_canonicalizes_a_non_canonical_but_equivalent_value():
    """Regression test for a real gap: uuid.UUID() is deliberately
    lenient (uppercase, {braced}, hyphen-less forms all parse), but
    returning the caller-supplied value verbatim meant the same real
    channel could resolve to a different _channel_dir() path / Redis key
    depending on which equivalent-but-differently-formatted UUID string
    happened to be supplied -- fragmenting one channel's buffer state
    across what this plugin would otherwise treat as separate channels."""
    canonical = "aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa"

    uppercase = timeshift_buffer_plugin.Plugin._resolve_channel_uuid({"channel_uuid": canonical.upper()}, {})
    assert uppercase == canonical

    hyphen_less = timeshift_buffer_plugin.Plugin._resolve_channel_uuid({"channel_uuid": canonical.replace("-", "")}, {})
    assert hyphen_less == canonical


# ---------------------------------------------------------------------
# Plugin.run() dispatch -- every action handler, via monkeypatching the
# module-level Redis-touching and process-management functions each one
# calls, the same technique recording_edl's own Plugin.run() tests use.
# run() itself unconditionally calls _ensure_http_server_running()/
# _ensure_reaper_running() before ever dispatching, so _run() below
# always stubs those to no-ops first.
# ---------------------------------------------------------------------

_OTHER_UUID = "22222222-2222-2222-2222-222222222222"


def _run(
    monkeypatch, action, params, settings_overrides, tmp_path, *, acquire_lock=None, release_lock=None, renew_lock=None
):
    monkeypatch.setattr(timeshift_buffer_plugin, "_ensure_http_server_running", lambda *a, **k: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_ensure_reaper_running", lambda *a, **k: None)
    # start_buffer's own per-channel lock (see _acquire_start_buffer_lock()'s
    # own comment) -- stubbed to always-succeeds/no-op by default so every
    # existing start_buffer test doesn't also need to mock Redis lock
    # acquisition just to reach the logic it's actually testing.
    # acquire_lock/release_lock (keyword-only params, not a plain
    # monkeypatch.setattr the caller does itself before calling _run())
    # are how the lock's own dedicated tests below override this default
    # -- setattr-ing *after* this function's own calls would just get
    # clobbered right back by them, since whichever setattr for a given
    # attribute runs last always wins regardless of which caller's own
    # source line it's written on.
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_acquire_start_buffer_lock", acquire_lock or (lambda channel_uuid: "test-token")
    )
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_release_start_buffer_lock", release_lock or (lambda channel_uuid, token: None)
    )
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_renew_start_buffer_lock", renew_lock or (lambda channel_uuid, token: True)
    )
    settings_dict = {"storage_path": str(tmp_path), **settings_overrides}
    logger = _FakeLogger()
    result = timeshift_buffer_plugin.Plugin().run(action, params, {"logger": logger, "settings": settings_dict})
    return result, logger


def test_run_unknown_action_returns_error(monkeypatch, tmp_path):
    result, _logger = _run(monkeypatch, "not_a_real_action", {}, {}, tmp_path)
    assert result == {"status": "error", "message": "Unknown action: not_a_real_action"}


def test_run_survives_a_storage_path_that_cannot_be_created(monkeypatch, tmp_path):
    # A plain file at the exact storage_path location: Path.mkdir(exist_ok=True)
    # still raises FileExistsError, since the existing entry isn't a
    # directory -- the same class of "one bad setting blocks every action,
    # including the recovery ones" bug the earlier _int_setting()/
    # _str_setting() fixes address. stop_all doesn't need storage_path to
    # exist at all, so it must still succeed.
    bad_path = tmp_path / "not_a_directory"
    bad_path.write_text("i am a file, not a directory")
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: iter([]))

    result, logger = _run(monkeypatch, "stop_all", {}, {"storage_path": str(bad_path)}, tmp_path)

    assert result == {"status": "ok", "message": "No buffers were running", "stopped": []}
    assert any(level == "warning" and "couldn't create storage_path" in msg for level, msg in logger.calls)


# -- start_buffer --------------------------------------------------------


def test_run_start_buffer_requires_channel_uuid(monkeypatch, tmp_path):
    result, _logger = _run(monkeypatch, "start_buffer", {}, {}, tmp_path)
    assert result["status"] == "error"
    assert "channel_uuid is required" in result["message"]


def test_run_start_buffer_reattaches_to_running_buffer(monkeypatch, tmp_path):
    existing_state = {
        "channel_uuid": _UUID,
        "pid": 12345,
        "http_port": 9192,
        "playlist_route": f"/{_UUID}/live.m3u8",
        "access_token": "tok123",
        "viewers": [],
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(existing_state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: saved.update(state))

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["status"] == "ok"
    assert result["already_running"] is True
    assert result["access_token"] == "tok123"
    assert result["http_port"] == 9192
    # Named on the start too, so the cold start's polls skip Dispatcharr's task queue.
    assert result["segment_route_prefix"] == f"/{_UUID}/"
    assert result["manifest_route_name"] == "manifest.json"
    assert "Reattached" in result["message"]
    assert saved  # state was persisted (heartbeat refresh)


def test_run_start_buffer_registers_new_viewer_on_reattach(monkeypatch, tmp_path):
    existing_state = {
        "channel_uuid": _UUID,
        "pid": 1,
        "http_port": 9192,
        "playlist_route": f"/{_UUID}/live.m3u8",
        "access_token": "tok",
        "viewers": ["viewer-a"],
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(existing_state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: saved.update(state))

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID, "viewer_id": "viewer-b"}, {}, tmp_path)

    assert result["status"] == "ok"
    assert set(saved["viewers"]) == {"viewer-a", "viewer-b"}
    assert "viewer-b" in saved["viewer_heartbeats"]
    assert "(2 viewer(s))" in result["message"]


def test_run_start_buffer_retrofits_missing_access_token(monkeypatch, tmp_path):
    """State written by a plugin version older than the access-token
    requirement (no access_token key at all) self-heals on the next
    start_buffer rather than staying permanently unreachable."""
    existing_state = {
        "channel_uuid": _UUID,
        "pid": 1,
        "http_port": 9192,
        "playlist_route": f"/{_UUID}/live.m3u8",
        "viewers": [],
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(existing_state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: saved.update(state))

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["status"] == "ok"
    assert result["access_token"]
    assert saved["access_token"] == result["access_token"]


def test_run_start_buffer_refuses_to_reattach_while_stopping(monkeypatch, tmp_path):
    """The real race this fixes: a concurrent start_buffer landing while
    _teardown_buffer() is still mid-SIGTERM/SIGKILL (state marked
    "stopping", process still testing alive) must refuse rather than
    reattach to -- or start a duplicate alongside -- a buffer that's
    about to have its files removed and state deleted out from under
    it."""
    stopping_state = {
        "channel_uuid": _UUID,
        "pid": 12345,
        "http_port": 9192,
        "stopping": True,
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(stopping_state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    removed = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda state, logger: removed.append(state))
    started = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: started.append(1) or {})

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["status"] == "error"
    assert result["retryable"] is True
    assert "stopping" in result["message"]
    assert removed == []
    assert started == []


def test_run_start_buffer_cleans_up_dead_buffer_and_starts_fresh(monkeypatch, tmp_path):
    """Confirmed live this matters: a buffer whose ffmpeg already died
    must not be treated as "existing" forever -- start_buffer cleans up
    its stale state and starts genuinely fresh instead of reattaching."""
    dead_state = {"channel_uuid": _UUID, "pid": 999, "http_port": 9192}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(dead_state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: False)
    removed = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda state, logger: removed.append(state))
    deleted = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_delete_buffer_state", lambda uuid: deleted.append(uuid))
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    fake_new_state = {
        "channel_uuid": _UUID,
        "pid": 5555,
        "http_port": 9192,
        "playlist_route": f"/{_UUID}/live.m3u8",
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: dict(fake_new_state))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: saved.update(state))

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["status"] == "ok"
    assert result["already_running"] is False
    assert result["segment_route_prefix"] == f"/{_UUID}/"
    assert result["manifest_route_name"] == "manifest.json"
    assert len(removed) == 1
    assert deleted == [_UUID]


@pytest.mark.parametrize("outcome", ["replaced", "contended"])
def test_run_start_buffer_backs_off_when_a_dead_buffers_state_changes_under_it(monkeypatch, tmp_path, outcome):
    """The dead buffer's state is deleted only while it is still that instance; a state that was replaced, or kept
    changing (contended), may belong to a start that took the lock since, so its files are left alone and the caller
    retries."""
    dead_state = {"channel_uuid": _UUID, "pid": 999, "http_port": 9192}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(dead_state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: False)
    monkeypatch.setattr(timeshift_buffer_plugin, "_delete_buffer_state_if_instance", lambda uuid, state: outcome)
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_remove_channel_files", lambda state, logger: pytest.fail("must not remove files")
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: pytest.fail("must not start"))

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["status"] == "error"
    assert result["retryable"] is True


def test_run_start_buffer_tears_down_and_restarts_a_buffer_with_a_stale_http_port(monkeypatch, tmp_path):
    """The real bug this fixes: a settings change to http_port left an
    already-running buffer's own stored port stale -- reattaching would
    keep handing callers a port nothing (eventually) listens on anymore.
    Unlike a dead buffer, the process is still alive, so this must go
    through a real teardown (stop ffmpeg, remove its old files, delete
    its state), not just a state cleanup, before starting fresh."""
    stale_state = {"channel_uuid": _UUID, "pid": 12345, "http_port": 9192, "storage_path": str(tmp_path)}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(stale_state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    torn_down = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_teardown_buffer", lambda state, logger, **kw: torn_down.append(state)
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    fake_new_state = {
        "channel_uuid": _UUID,
        "pid": 5555,
        "http_port": 9999,
        "storage_path": str(tmp_path),
        "playlist_route": f"/{_UUID}/live.m3u8",
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: dict(fake_new_state))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: saved.update(state))

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {"http_port": 9999}, tmp_path)

    assert result["status"] == "ok"
    assert result["already_running"] is False
    assert result["http_port"] == 9999
    assert len(torn_down) == 1
    assert torn_down[0]["channel_uuid"] == _UUID


def test_run_start_buffer_rejects_when_at_max_concurrent(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: ["k1", "k2"])

    result, _logger = _run(
        monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {"max_concurrent_buffers": 2}, tmp_path
    )

    assert result["status"] == "error"
    assert "max_concurrent_buffers" in result["message"]


def test_run_start_buffer_reports_missing_ffmpeg(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])

    def _raise_not_found(*a, **k):
        raise FileNotFoundError()

    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", _raise_not_found)

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result == {"status": "error", "message": "ffmpeg not found in this container"}


def test_run_start_buffer_reports_generic_start_failure(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])

    def _raise_runtime(*a, **k):
        raise RuntimeError("disk full")

    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", _raise_runtime)

    result, logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result == {"status": "error", "message": "disk full"}
    assert any(level == "exception" for level, _msg in logger.calls)


def test_run_start_buffer_starts_fresh_buffer(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    fake_state = {
        "channel_uuid": _UUID,
        "pid": 123,
        "http_port": 9192,
        "playlist_route": f"/{_UUID}/live.m3u8",
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: dict(fake_state))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: saved.update(state))

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)

    assert result["status"] == "ok"
    assert result["already_running"] is False
    assert result["access_token"]
    assert saved["viewers"] == ["v1"] and saved["known_viewers"] == ["v1"]
    assert "v1" in saved["viewer_heartbeats"]


def test_run_start_buffer_refuses_when_another_call_already_holds_the_lock(monkeypatch, tmp_path):
    """Fixes a real, live-confirmed race (see docs/OPEN_ITEMS.md's own
    entry): without the lock this test overrides _run()'s own default
    stub to simulate contention for, two near-simultaneous start_buffer
    calls for the same channel could each spawn their own ffmpeg
    process, leaving one permanently orphaned."""
    get_buffer_state_calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: get_buffer_state_calls.append(uuid))

    result, _logger = _run(
        monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {}, tmp_path, acquire_lock=lambda channel_uuid: None
    )

    assert result == {
        "status": "error",
        "retryable": True,
        "message": "Another start_buffer call for this channel is already in progress -- retry in a moment",
    }
    # Never even reached the classify-then-spawn logic -- refused before
    # the first Redis read, not just before the eventual ffmpeg spawn.
    assert get_buffer_state_calls == []


def test_run_start_buffer_records_the_viewers_kodi_version(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    fake_state = {"channel_uuid": _UUID, "pid": 123, "http_port": 9192, "playlist_route": f"/{_UUID}/live.m3u8"}
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: dict(fake_state))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: saved.update(state))

    params = {"channel_uuid": _UUID, "viewer_id": "v1", "kodi_version": 21}
    result, _logger = _run(monkeypatch, "start_buffer", params, {}, tmp_path)

    assert result["status"] == "ok"
    assert saved["viewer_kodi_versions"] == {"v1": 21}


def test_run_start_buffer_reattach_records_the_kodi_version_and_keeps_an_unlisted_viewers(monkeypatch, tmp_path):
    # "gone" is not listed: a viewer the reaper pruned, whose next poll re-adds it without a version (0.8.19).
    store = _shared_state(
        monkeypatch,
        {
            "channel_uuid": _UUID,
            "pid": 12345,
            "http_port": 9192,
            "playlist_route": f"/{_UUID}/live.m3u8",
            "access_token": "tok123",
            "viewers": ["v2"],
            "viewer_kodi_versions": {"v2": 21, "gone": 22},
        },
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)

    params = {"channel_uuid": _UUID, "viewer_id": "v1", "kodi_version": 22}
    result, _logger = _run(monkeypatch, "start_buffer", params, {}, tmp_path)

    assert result["already_running"] is True
    assert store["s"]["viewer_kodi_versions"] == {"v2": 21, "gone": 22, "v1": 22}


def test_run_start_buffer_releases_the_lock_even_when_the_locked_call_errors(monkeypatch, tmp_path):
    """The finally block around _start_buffer_locked() must release the
    lock on every path, not just a successful one -- otherwise a single
    failed call (ffmpeg missing, a generic exception, ...) would leave
    this channel permanently unable to start a buffer until the lock's
    own TTL expired."""
    release_calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])

    def _raise(*_a, **_k):
        raise RuntimeError("simulated failure")

    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", _raise)

    result, _logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _UUID},
        {},
        tmp_path,
        acquire_lock=lambda channel_uuid: "tok",
        release_lock=lambda channel_uuid, token: release_calls.append((channel_uuid, token)),
    )

    assert result["status"] == "error"
    # the count-and-register slot lock (released first, it is the inner one) and the channel lock
    assert release_calls == [(timeshift_buffer_plugin._START_SLOT_LOCK_ID, "tok"), (_UUID, "tok")]


# -- stop_buffer -----------------------------------------------------------


def test_run_stop_buffer_requires_channel_uuid(monkeypatch, tmp_path):
    result, _logger = _run(monkeypatch, "stop_buffer", {}, {}, tmp_path)
    assert result["status"] == "error"
    assert "channel_uuid is required" in result["message"]


def test_run_stop_buffer_no_buffer_running(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)

    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result == {"status": "ok", "message": "no buffer was running"}


def test_run_stop_buffer_removes_one_of_several_viewers(monkeypatch, tmp_path):
    """Reference-counted stop: confirmed live this matters -- an
    unconditional stop on every Close() used to kill a second viewer's
    still-active buffer the moment a first viewer also stopped watching."""
    now = time.time()
    state = {"channel_uuid": _UUID, "viewers": ["v1", "v2"], "viewer_heartbeats": {"v1": now, "v2": now}}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: saved.update(s))

    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)

    assert result["status"] == "ok"
    assert "still active for other viewers" in result["message"]
    assert result["remaining_viewers"] == 1
    assert saved["viewers"] == ["v2"]


def test_run_stop_buffer_tears_down_when_last_viewer_leaves(monkeypatch, tmp_path):
    state = {"channel_uuid": _UUID, "viewers": ["v1"], "viewer_heartbeats": {"v1": 100}}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: None)
    teardown_calls = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardown_calls.append(s["channel_uuid"])
    )

    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)

    assert result == {"status": "ok", "message": "Buffer stopped"}
    assert teardown_calls == [_UUID]


def test_run_stop_buffer_unconditional_stop_without_viewer_id(monkeypatch, tmp_path):
    """A caller with no viewer_id (an older client, or a manual test
    button) can't be reference-counted at all, so it always falls
    through to an unconditional stop."""
    state = {"channel_uuid": _UUID, "viewers": ["v1", "v2"]}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    teardown_calls = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardown_calls.append(s["channel_uuid"])
    )

    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result == {"status": "ok", "message": "Buffer stopped"}
    assert teardown_calls == [_UUID]


# -- heartbeat ---------------------------------------------------------


def test_run_heartbeat_requires_channel_uuid(monkeypatch, tmp_path):
    result, _logger = _run(monkeypatch, "heartbeat", {}, {}, tmp_path)
    assert result["status"] == "error"
    assert "channel_uuid is required" in result["message"]


def test_run_heartbeat_no_buffer_running(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)

    result, _logger = _run(monkeypatch, "heartbeat", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result == {"status": "error", "message": "no buffer running for this channel"}


def test_run_heartbeat_refreshes_buffer_and_known_viewer(monkeypatch, tmp_path):
    state = {"channel_uuid": _UUID, "viewers": ["v1"], "last_heartbeat": 0}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: saved.update(s))

    result, _logger = _run(monkeypatch, "heartbeat", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)

    assert result == {"status": "ok", "message": f"Heartbeat refreshed for channel {_UUID}"}
    assert saved["last_heartbeat"] > 0
    assert "v1" in saved.get("viewer_heartbeats", {})


def test_run_heartbeat_re_adds_an_unregistered_viewer_id(monkeypatch, tmp_path):
    """A viewer_id not in the buffer's viewers (e.g. one the reaper
    pruned while still watching) is re-registered by its own heartbeat."""
    state = {"channel_uuid": _UUID, "viewers": ["v1"], "last_heartbeat": 0}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: saved.update(s))

    result, _logger = _run(monkeypatch, "heartbeat", {"channel_uuid": _UUID, "viewer_id": "unknown"}, {}, tmp_path)

    assert result["status"] == "ok"
    assert saved["viewers"] == ["v1", "unknown"]
    assert "unknown" in saved["viewer_heartbeats"]


def _shared_state(monkeypatch, state):
    """One in-memory buffer state that _get_buffer_state and _set_buffer_state both see, like Redis between requests."""
    store = {"s": copy.deepcopy(state)}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: copy.deepcopy(store["s"]))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.update(s=copy.deepcopy(s)))
    return store


def test_run_heartbeat_after_the_viewers_own_stop_does_not_re_add_it(monkeypatch, tmp_path):
    store = _shared_state(
        monkeypatch, {"channel_uuid": _UUID, "viewers": ["v1", "v2"], "viewer_heartbeats": {"v1": 1, "v2": 1}}
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1000.0)

    _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)
    result, _logger = _run(monkeypatch, "heartbeat", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)

    assert result["status"] == "ok"
    assert store["s"]["viewers"] == ["v2"]
    assert store["s"]["stopped_viewers"] == {"v1": 1000.0}


def test_run_heartbeat_with_a_replaced_buffers_token_does_not_join_the_replacement(monkeypatch, tmp_path):
    # Viewer A's buffer was reaped while it was paused and B started a new one; A's overdue heartbeat carries the old
    # token. Joining B's buffer would leave it running after B's stop, since A's own stop is declined as stale.
    initial = {"channel_uuid": _UUID, "access_token": "new", "viewers": ["b"], "viewer_heartbeats": {"b": 5}}
    store = _shared_state(monkeypatch, initial)

    result, _logger = _run(
        monkeypatch, "heartbeat", {"channel_uuid": _UUID, "viewer_id": "a", "access_token": "old"}, {}, tmp_path
    )

    assert result["status"] == "error"
    assert result["fatal"] is True
    assert "replaced" in result["message"]
    assert store["s"] == initial


def test_run_heartbeat_with_the_current_token_is_recorded(monkeypatch, tmp_path):
    store = _shared_state(monkeypatch, {"channel_uuid": _UUID, "access_token": "tok", "viewers": ["a"]})

    result, _logger = _run(
        monkeypatch, "heartbeat", {"channel_uuid": _UUID, "viewer_id": "a", "access_token": "tok"}, {}, tmp_path
    )

    assert result["status"] == "ok"
    assert "a" in store["s"]["viewer_heartbeats"]


def test_run_stop_of_an_unlisted_viewer_still_blocks_its_late_heartbeat(monkeypatch, tmp_path):
    # The integration run's `race` case: this viewer's start_buffer was refused while another start held the lock, so
    # it was never listed; its stop and its heartbeat still race.
    store = _shared_state(monkeypatch, {"channel_uuid": _UUID, "viewers": ["v1"], "viewer_heartbeats": {"v1": 1}})
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1000.0)

    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "v0"}, {}, tmp_path)
    assert result["remaining_viewers"] == 1
    _run(monkeypatch, "heartbeat", {"channel_uuid": _UUID, "viewer_id": "v0"}, {}, tmp_path)

    assert store["s"]["viewers"] == ["v1"]


def test_run_start_buffer_reattach_clears_the_viewers_stop_mark(monkeypatch, tmp_path):
    store = _shared_state(
        monkeypatch,
        {
            "channel_uuid": _UUID,
            "pid": 12345,
            "http_port": 9192,
            "playlist_route": f"/{_UUID}/live.m3u8",
            "access_token": "tok123",
            "viewers": ["v2"],
            "stopped_viewers": {"v1": 990.0},
        },
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1000.0)

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)

    assert result["already_running"] is True
    assert store["s"]["viewers"] == ["v2", "v1"]
    assert "stopped_viewers" not in store["s"]


# -- get_live_manifest -------------------------------------------------


def test_run_get_live_manifest_requires_channel_uuid(monkeypatch, tmp_path):
    result, _logger = _run(monkeypatch, "get_live_manifest", {}, {}, tmp_path)
    assert result["status"] == "error"
    assert "channel_uuid is required" in result["message"]


def test_run_get_live_manifest_no_buffer_running(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)

    result, _logger = _run(monkeypatch, "get_live_manifest", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["status"] == "error"
    assert "call start_buffer first" in result["message"]
    # fatal: true here too, not just the BufferFailedError case below --
    # by the time a caller is polling get_live_manifest, start_buffer
    # already wrote this state synchronously, so its absence means the
    # buffer was deliberately torn down, not a startup race; nothing will
    # resurrect it on its own.
    assert result["fatal"] is True


def test_run_get_live_manifest_fatal_buffer_failure_tears_down(monkeypatch, tmp_path):
    """fatal: true is what lets a caller (pvr.dispatcharr-unofficial's own
    cold-start retry loop) stop retrying immediately instead of waiting
    out its full budget against a buffer that will never recover --
    also self-heals here rather than waiting for a future start_buffer."""
    state = {"channel_uuid": _UUID}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))

    def _raise_fatal(*a, **k):
        raise timeshift_buffer_plugin.BufferFailedError("ffmpeg exited: http://tv.example/acct/1.ts")

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", _raise_fatal)
    teardown_calls = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardown_calls.append(s["channel_uuid"])
    )

    result, logger = _run(monkeypatch, "get_live_manifest", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result == {"status": "error", "fatal": True, "message": "ffmpeg exited: http://tv.example/acct/1.ts"}
    assert teardown_calls == [_UUID]
    # The teardown deletes ffmpeg.log, so Dispatcharr's log is the only place on the server that keeps the reason.
    warnings = [message for level, message in logger.calls if level == "warning"]
    assert warnings == [
        f"timeshift_buffer: the buffer for channel {_UUID} failed: ffmpeg exited: http://tv.example/..."
    ]


def test_run_get_live_manifest_logs_no_failure_while_the_buffer_is_being_restarted(monkeypatch, tmp_path):
    def _raise_fatal(*a, **k):
        raise timeshift_buffer_plugin.BufferFailedError("ffmpeg exited")

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: {"channel_uuid": _UUID})
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", _raise_fatal)
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: False)

    result, logger = _run(monkeypatch, "get_live_manifest", {"channel_uuid": _UUID}, {}, tmp_path)

    assert "fatal" not in result
    assert not [message for level, message in logger.calls if level == "warning"]


def test_run_get_live_manifest_for_an_ended_buffer_serves_the_manifest_and_does_not_tear_it_down(monkeypatch, tmp_path):
    """The whole point of the change: a dead ffmpeg with content already on disk is reported
    (`ended`), not destroyed, so a viewer paused or rewound behind live keeps their buffer."""
    state = {"channel_uuid": _UUID, "http_port": 9192, "viewers": [], "viewer_heartbeats": {}}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    manifest = {
        "media_sequence": 0,
        "segments": [
            {
                "filename": "seg0.ts",
                "sequence": 0,
                "byte_size": 10,
                "duration_ms": 2000,
            }
        ],
        "total_bytes": 10,
        "total_duration_ms": 2000,
        "ended": True,
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", lambda s, logger: manifest)
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_update_buffer_state", lambda uuid, mutate, initial=None: ("updated", state)
    )
    teardown_calls = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardown_calls.append(s["channel_uuid"])
    )

    result, _logger = _run(monkeypatch, "get_live_manifest", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["status"] == "ok"
    assert result["ended"] is True
    assert "no further segments" in result["message"]
    assert teardown_calls == []
    # Names the file server's manifest route, which the addon polls instead from then on.
    assert result["manifest_route_name"] == "manifest.json"


def test_a_manifest_poll_through_the_file_server_adds_no_viewer_the_buffer_does_not_know(monkeypatch):
    """The manifest route needs only the buffer's token, so its poll treats viewers as a segment read does: a listed or
    known one is refreshed, an unknown one is not added. The action, which needs a Dispatcharr login, adds one."""
    stored = {
        "access_token": "tok",
        "viewers": ["v1"],
        "known_viewers": ["v1", "pruned"],
        "viewer_heartbeats": {"v1": 1.0},
    }
    written = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1000.0)
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_update_buffer_state",
        lambda uuid, mutate, initial=None: written.append(mutate(copy.deepcopy(stored))),
    )
    touch = timeshift_buffer_plugin.Plugin._touch_after_manifest_poll

    touch(_UUID, "tok", "new", from_file_server=True)
    assert written[-1]["viewers"] == ["v1"] and written[-1]["last_heartbeat"] == 1000.0
    touch(_UUID, "tok", "v1", from_file_server=True)
    assert written[-1]["viewer_heartbeats"]["v1"] == 1000.0
    touch(_UUID, "tok", "pruned", from_file_server=True)
    assert written[-1]["viewers"] == ["v1", "pruned"]
    touch(_UUID, "stale", "v1", from_file_server=True)
    assert written[-1] is None  # a replaced buffer's token writes nothing, as for the action
    touch(_UUID, "tok", "new")
    assert written[-1]["viewers"] == ["v1", "new"]


def test_a_manifest_route_poll_adds_no_viewer_but_the_actions_poll_does(monkeypatch):
    """The whole poll, not just its write: the flag must reach _touch_after_manifest_poll() on the answered path."""
    stored = {
        "channel_uuid": _UUID,
        "access_token": "tok",
        "http_port": 9192,
        "viewers": ["v1"],
        "viewer_heartbeats": {"v1": 1.0},
    }
    manifest = {"media_sequence": 0, "segments": [], "total_bytes": 0, "total_duration_ms": 0, "ended": False}
    written = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: copy.deepcopy(stored))
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", lambda state, logger: manifest)
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1000.0)
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_update_buffer_state",
        lambda uuid, mutate, initial=None: written.append(mutate(copy.deepcopy(stored))),
    )
    monkeypatch.setattr(timeshift_buffer_plugin.Plugin, "_follow_stream_switch", staticmethod(lambda *a: None))
    poll = timeshift_buffer_plugin.Plugin._answer_live_manifest_poll

    answer = poll(_UUID, "new", "tok", {}, _FakeLogger(), from_file_server=True)
    assert answer["status"] == "ok"
    assert "new" not in written[-1]["viewers"]
    poll(_UUID, "new", "tok", {}, _FakeLogger())
    assert "new" in written[-1]["viewers"]


def test_the_manifest_route_reads_the_latest_actions_settings_from_redis(monkeypatch):
    """A process's own copy of the settings moves only when an action runs there, and with the addon on the route
    actions are few; the route reads the latest action's settings, whichever process ran it."""

    class _KV:
        def __init__(self):
            self.data = {}

        def set(self, key, value, ex=None):
            self.data[key] = value.encode() if isinstance(value, str) else value

        def get(self, key):
            return self.data.get(key)

    kv = _KV()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: kv)
    monkeypatch.setattr(timeshift_buffer_plugin, "_latest_settings_dict", {"segment_seconds": 2})
    assert timeshift_buffer_plugin._route_settings() == {"segment_seconds": 2}  # nothing published yet
    timeshift_buffer_plugin._publish_settings({"segment_seconds": 6, "storage_path": "/data/ts"})
    assert timeshift_buffer_plugin._route_settings() == {"segment_seconds": 6, "storage_path": "/data/ts"}
    # Unreadable or gone: the newest settings this process knew of, not its own older copy (0.8.20, the branch's
    # review: every listener follows these since then, and moved back to an old storage_path).
    kv.data[timeshift_buffer_plugin._REDIS_SETTINGS_KEY] = b"not json"
    assert timeshift_buffer_plugin._route_settings() == {"segment_seconds": 6, "storage_path": "/data/ts"}
    kv.data[timeshift_buffer_plugin._REDIS_SETTINGS_KEY] = json.dumps({"segment_seconds": 4}).encode()
    assert timeshift_buffer_plugin._route_settings() == {"segment_seconds": 4}  # another process's action
    del kv.data[timeshift_buffer_plugin._REDIS_SETTINGS_KEY]  # the day's TTL ran out, or Redis was flushed
    assert timeshift_buffer_plugin._route_settings() == {"segment_seconds": 4}

    def down():
        raise ConnectionError("redis down")

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", down)
    timeshift_buffer_plugin._publish_settings({"segment_seconds": 8})  # best effort, never raises
    assert timeshift_buffer_plugin._route_settings() == {"segment_seconds": 8}


def test_run_get_live_manifest_plain_runtime_error_does_not_tear_down(monkeypatch, tmp_path):
    """Distinguished from BufferFailedError above: a buffer that's just
    still cold-starting shouldn't be torn down on a retryable error."""
    state = {"channel_uuid": _UUID}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: None)  # the poll's heartbeat

    def _raise_runtime(*a, **k):
        raise RuntimeError("live playlist not found")

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", _raise_runtime)
    teardown_calls = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardown_calls.append(s["channel_uuid"])
    )

    result, _logger = _run(monkeypatch, "get_live_manifest", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result == {"status": "error", "message": "live playlist not found"}
    assert teardown_calls == []


def test_a_manifest_failure_that_repeats_is_logged_once_per_channel_until_it_works_again(monkeypatch):
    """A cold start asks ten times a second, and each failed poll used to log a traceback."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_manifest_failure_log_throttles", {})
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: {"http_port": 9192})
    monkeypatch.setattr(timeshift_buffer_plugin, "_update_buffer_state", lambda *a, **k: ("written", {}))
    monkeypatch.setattr(timeshift_buffer_plugin.Plugin, "_follow_stream_switch", staticmethod(lambda *a: None))
    manifest = {"media_sequence": 0, "segments": [], "total_bytes": 0, "total_duration_ms": 0, "ended": False}
    failure = [PermissionError(errno.EACCES, "denied")]

    def build(state, logger):
        if failure[0] is not None:
            raise failure[0]
        return manifest

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", build)
    logger = _FakeLogger()

    def poll(uuid=_UUID):
        return timeshift_buffer_plugin.Plugin._answer_live_manifest_poll(uuid, None, None, {}, logger)

    answers = [poll() for _ in range(100)]
    assert all(a["status"] == "error" and "fatal" not in a for a in answers)
    assert len(logger.calls) == 1 and logger.calls[0][0] == "exception"
    poll(_OTHER_UUID)
    assert len(logger.calls) == 2 and _OTHER_UUID in logger.calls[1][1]  # another channel's is not swallowed
    failure[0] = OSError(errno.EIO, "I/O error")
    poll()
    assert len(logger.calls) == 3 and "99 similar failure(s)" in logger.calls[2][1]  # nor another fault
    failure[0] = None
    assert poll()["status"] == "ok"
    assert set(timeshift_buffer_plugin._manifest_failure_log_throttles) == {_OTHER_UUID}
    failure[0] = OSError(errno.EIO, "I/O error")
    poll()
    assert len(logger.calls) == 4  # it had worked in between


def test_run_get_live_manifest_success_message_and_heartbeat(monkeypatch, tmp_path):
    state = {"channel_uuid": _UUID, "http_port": 9192, "last_heartbeat": 0}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    fake_manifest = {
        "media_sequence": 0,
        "segments": [{"filename": "seg0.ts"}, {"filename": "seg1.ts"}],
        "total_bytes": 12345,
        "total_duration_ms": 4000,
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", lambda s, logger: fake_manifest)
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: saved.update(s))

    result, _logger = _run(monkeypatch, "get_live_manifest", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["status"] == "ok"
    assert result["http_port"] == 9192
    assert result["segment_route_prefix"] == f"/{_UUID}/"
    assert result["total_bytes"] == 12345
    assert "2 segment(s)" in result["message"]
    assert "12345 bytes" in result["message"]
    assert "4.0s buffered" in result["message"]
    assert saved["last_heartbeat"] > 0


def test_run_get_live_manifest_does_not_clobber_a_viewer_registered_during_the_build(monkeypatch, tmp_path):
    """Regression test for a real, confirmed race (see _apply_heartbeat's
    own docstring): _get_live_manifest() can take a while (up to
    ~1,800 stat() calls on a cold worker), long enough for a concurrent
    start_buffer to register a new viewer in Redis before this handler's
    own write-back. Simulates that interleaving by mutating the shared,
    in-memory "Redis" store from inside the mocked _get_live_manifest()
    call itself -- the same technique a real concurrent request would
    produce, just made deterministic."""
    store = {_UUID: {"channel_uuid": _UUID, "http_port": 9192, "last_heartbeat": 0, "viewers": ["a"]}}
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]) if uuid in store else None
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.__setitem__(uuid, s))

    def racing_manifest_build(_state, _logger):
        # A concurrent start_buffer registers viewer "b" while this
        # (slow) call is still in progress.
        store[_UUID]["viewers"] = ["a", "b"]
        return {"media_sequence": 0, "segments": [], "total_bytes": 0, "total_duration_ms": 0}

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", racing_manifest_build)

    result, _logger = _run(monkeypatch, "get_live_manifest", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["status"] == "ok"
    assert store[_UUID]["viewers"] == ["a", "b"]  # viewer "b" survives this handler's own write-back
    assert store[_UUID]["last_heartbeat"] > 0


def test_run_get_live_manifest_does_not_join_a_replacement_started_during_the_build(monkeypatch, tmp_path):
    # The token matched when the request came in; another viewer's start replaced the buffer while the manifest was
    # being built. The write-back must not register the caller on the new buffer.
    store = {_UUID: {"channel_uuid": _UUID, "http_port": 9192, "access_token": "old", "viewers": ["a"]}}
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: copy.deepcopy(store[uuid]) if uuid in store else None
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.__setitem__(uuid, s))
    replacement = {"channel_uuid": _UUID, "http_port": 9193, "access_token": "new", "viewers": ["b"]}

    def replaced_mid_build(_state, _logger):
        store[_UUID] = copy.deepcopy(replacement)
        return {"media_sequence": 0, "segments": [], "total_bytes": 0, "total_duration_ms": 0}

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", replaced_mid_build)

    _run(
        monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "viewer_id": "a", "access_token": "old"}, {}, tmp_path
    )

    assert store[_UUID] == replacement


def test_run_get_live_manifest_refreshes_the_calling_viewers_own_heartbeat(monkeypatch, tmp_path):
    """Real, confirmed bug this fixes (found live 2026-09-28, see
    docs/OPEN_ITEMS.md): get_live_manifest used to only ever refresh the
    buffer-wide last_heartbeat, never the specific viewer's own
    viewer_heartbeats entry -- even though this is the *only* action a
    paused client still calls (via the addon's own GetStreamTimes()
    polling), since the addon's per-viewer heartbeat action only ever
    fires from ReadLiveTimeshiftStream(), which a pause stops calling
    entirely. A paused viewer's own per-viewer heartbeat went stale and
    got pruned by the reaper regardless of how often get_live_manifest
    itself was still being called."""
    store = {
        _UUID: {
            "channel_uuid": _UUID,
            "http_port": 9192,
            "last_heartbeat": 0,
            "viewers": ["a", "b"],
            "viewer_heartbeats": {"a": 0, "b": 0},
        }
    }
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]) if uuid in store else None
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.__setitem__(uuid, s))
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_get_live_manifest",
        lambda s, logger: {"media_sequence": 0, "segments": [], "total_bytes": 0, "total_duration_ms": 0},
    )

    result, _logger = _run(monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "viewer_id": "a"}, {}, tmp_path)

    assert result["status"] == "ok"
    assert store[_UUID]["viewer_heartbeats"]["a"] > 0  # the calling viewer's own heartbeat is refreshed
    assert store[_UUID]["viewer_heartbeats"]["b"] == 0  # a different viewer's own heartbeat is untouched


def _not_ready_poll_store(monkeypatch, on_build=None):
    store = {
        _UUID: {
            "channel_uuid": _UUID,
            "http_port": 9192,
            "access_token": "tok",
            "last_heartbeat": 0,
            "viewers": ["a"],
            "viewer_heartbeats": {"a": 0},
        }
    }
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: copy.deepcopy(store[uuid]) if uuid in store else None
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.__setitem__(uuid, s))
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 500.0)

    def not_ready(_state, _logger):
        if on_build:
            on_build(store)
        raise RuntimeError("live playlist not found -- the buffer may not have produced any segments yet")

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", not_ready)
    monkeypatch.setattr(
        timeshift_buffer_plugin.Plugin, "_restart_if_stuck_on_unsent_video", staticmethod(lambda *a: False)
    )
    return store


def test_run_get_live_manifest_not_ready_poll_counts_as_activity(monkeypatch, tmp_path):
    """A buffer still waiting for its first playlist is being watched by whoever polls it: before 0.8.19 a "not ready"
    answer refreshed nothing, so the reaper ended a slow-starting buffer idle_timeout_seconds after its start while
    the addon was still polling (seen live 2026-11-13 with an upstream that answered 18 s late)."""
    store = _not_ready_poll_store(monkeypatch)

    result, _logger = _run(
        monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "viewer_id": "a", "access_token": "tok"}, {}, tmp_path
    )

    assert result == {
        "status": "error",
        "message": "live playlist not found -- the buffer may not have produced any segments yet",
    }
    assert store[_UUID]["last_heartbeat"] == 500.0
    assert store[_UUID]["viewer_heartbeats"]["a"] == 500.0


def test_run_get_live_manifest_not_ready_poll_does_not_join_a_replacement(monkeypatch, tmp_path):
    replacement = {"channel_uuid": _UUID, "http_port": 9193, "access_token": "new", "viewers": ["b"]}
    store = _not_ready_poll_store(monkeypatch, on_build=lambda s: s.__setitem__(_UUID, copy.deepcopy(replacement)))

    _run(
        monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "viewer_id": "a", "access_token": "tok"}, {}, tmp_path
    )

    assert store[_UUID] == replacement


def test_run_get_live_manifest_not_ready_poll_does_not_resurrect_a_buffer_torn_down_meanwhile(monkeypatch, tmp_path):
    store = _not_ready_poll_store(monkeypatch, on_build=lambda s: s.pop(_UUID))

    _run(
        monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "viewer_id": "a", "access_token": "tok"}, {}, tmp_path
    )

    assert _UUID not in store


def test_run_get_live_manifest_re_adds_a_viewer_id_this_buffer_does_not_know_about(monkeypatch, tmp_path):
    """Same re-add behavior as heartbeat (see _apply_heartbeat's own
    docstring) -- a paused viewer only ever calls get_live_manifest."""
    store = {_UUID: {"channel_uuid": _UUID, "http_port": 9192, "last_heartbeat": 0, "viewers": ["a"]}}
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]) if uuid in store else None
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.__setitem__(uuid, s))
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_get_live_manifest",
        lambda s, logger: {"media_sequence": 0, "segments": [], "total_bytes": 0, "total_duration_ms": 0},
    )

    result, _logger = _run(
        monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "viewer_id": "unknown"}, {}, tmp_path
    )

    assert result["status"] == "ok"
    assert store[_UUID]["viewers"] == ["a", "unknown"]
    assert "unknown" in store[_UUID]["viewer_heartbeats"]


def test_run_get_live_manifest_does_not_resurrect_a_buffer_torn_down_during_the_build(monkeypatch, tmp_path):
    """Regression test for a real, confirmed gap: a concurrent teardown
    (stop_buffer, the idle reaper, or this same action's own fatal-error
    branch) can delete this buffer's Redis state while _get_live_manifest()
    is still building the response. The old `_get_buffer_state(...) or
    state` fallback would then write the stale top-of-function state back
    to Redis with a freshly refreshed heartbeat, resurrecting an
    already-deleted buffer. The manifest itself is still returned to the
    caller either way -- only the write-back must be skipped."""
    store = {_UUID: {"channel_uuid": _UUID, "http_port": 9192, "last_heartbeat": 0}}
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]) if uuid in store else None
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.__setitem__(uuid, s))

    def racing_manifest_build(_state, _logger):
        # A concurrent teardown deletes this buffer's state while this
        # (slow) call is still in progress.
        del store[_UUID]
        return {"media_sequence": 0, "segments": [], "total_bytes": 0, "total_duration_ms": 0}

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", racing_manifest_build)

    result, _logger = _run(monkeypatch, "get_live_manifest", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["status"] == "ok"
    assert _UUID not in store  # stays torn down -- not resurrected by this handler's own write-back


# -- list_buffers --------------------------------------------------------


def test_run_list_buffers_none_active(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: iter([]))

    result, _logger = _run(monkeypatch, "list_buffers", {}, {}, tmp_path)

    assert result == {"status": "ok", "message": "No active buffers", "buffers": []}


def test_run_list_buffers_summarizes_active_buffers(monkeypatch, tmp_path):
    fake_states = [
        {
            "channel_uuid": _UUID,
            "started_at": 0,
            "last_heartbeat": 0,
            "http_port": 9192,
            "playlist_route": f"/{_UUID}/live.m3u8",
            "viewers": ["v1", "v2"],
        }
    ]
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: iter(fake_states))

    result, _logger = _run(monkeypatch, "list_buffers", {}, {}, tmp_path)

    assert result["status"] == "ok"
    assert "1 active buffer(s)" in result["message"]
    assert _UUID[:8] in result["message"]
    assert "2 viewer(s)" in result["message"]
    assert result["buffers"][0]["viewers"] == 2


# -- stop_all --------------------------------------------------------------


def test_run_stop_all_no_buffers(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: iter([]))

    result, _logger = _run(monkeypatch, "stop_all", {}, {}, tmp_path)

    assert result == {"status": "ok", "message": "No buffers were running", "stopped": []}


def test_run_stop_all_tears_down_every_buffer(monkeypatch, tmp_path):
    fake_states = [{"channel_uuid": _UUID}, {"channel_uuid": _OTHER_UUID}]
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: iter(fake_states))
    teardown_calls = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardown_calls.append(s["channel_uuid"])
    )

    result, _logger = _run(monkeypatch, "stop_all", {}, {}, tmp_path)

    assert result["status"] == "ok"
    assert "Stopped 2 buffer(s)" in result["message"]
    assert set(result["stopped"]) == {_UUID, _OTHER_UUID}
    assert len(teardown_calls) == 2


# -- scrub_orphaned_buffers --------------------------------------------


def test_run_scrub_orphaned_buffers_none_found(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])

    result, _logger = _run(monkeypatch, "scrub_orphaned_buffers", {}, {}, tmp_path)

    assert result == {"status": "ok", "message": "No orphaned directories found", "removed": []}


def test_run_scrub_orphaned_buffers_reports_removed_count(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: ["a", "b"])

    result, _logger = _run(monkeypatch, "scrub_orphaned_buffers", {}, {}, tmp_path)

    assert result["status"] == "ok"
    assert result["message"] == "Removed 2 orphaned directories"


# ---------------------------------------------------------------------
# _reaper_loop -- monkeypatch _redis() to a fake in-memory client and every
# other Redis-touching function it calls (_iter_buffer_states/
# _set_buffer_state/_scrub_orphaned_dirs), same technique as Plugin.run()'s
# own tests above. A one-shot fake stop_event runs exactly one real tick
# synchronously (its .wait(15) sets itself rather than actually sleeping),
# so this exercises the real per-tick leadership/prune/reap/scrub logic
# without a background thread or real Redis/time.sleep.
#
# _FakeReaperRedisClient itself is also reused below by the
# _acquire_start_buffer_lock()/_release_start_buffer_lock() tests --
# same underlying SET NX EX primitive as the reaper's own leader
# election, just per-channel/short-lived instead of singleton/
# continuously-renewed, so one fake client naturally covers both.
# ---------------------------------------------------------------------


class _OneShotStopEvent:
    def __init__(self):
        self._done = False

    def is_set(self):
        return self._done

    def wait(self, _timeout):
        self._done = True


class _FakeMonotonic:
    """The reaper's monotonic clock in the tests: moves only when a test (or a ticking stop event) moves it."""

    def __init__(self, start=100_000.0):
        self.now = start

    def __call__(self):
        return self.now


class _TickingStopEvent:
    """Runs `ticks` real reaper ticks; each wait() between them moves the fake monotonic clock on by `step`
    seconds (the real loop waits 15 s)."""

    def __init__(self, clock, ticks, step=15.0, on_wait=None):
        self._clock, self._left, self._step, self._on_wait = clock, ticks, step, on_wait
        self._waits = 0

    def is_set(self):
        return self._left <= 0

    def wait(self, _timeout):
        self._left -= 1
        self._waits += 1
        self._clock.now += self._step
        if self._on_wait is not None:
            self._on_wait(self._waits)


def _drive_reaper(monkeypatch, states_for_tick, ticks, *, idle=30, step=15.0, client=None, on_wait=None, tracker=None):
    """Runs `ticks` real _reaper_loop ticks, `step` monotonic seconds apart. `states_for_tick(i)` gives the buffer
    states tick `i` (0-based) reads. Returns (teardown calls as (state, kwargs), the tracker, the clock)."""
    client = client if client is not None else _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1000.0)
    calls = {"tick": -1}

    def iter_states():
        calls["tick"] += 1
        return states_for_tick(calls["tick"])

    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", iter_states)
    monkeypatch.setattr(timeshift_buffer_plugin, "_cap_ffmpeg_log", lambda channel_dir: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
    teardowns = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardowns.append((dict(s), kw))
    )
    clock = _FakeMonotonic()
    tracker = tracker if tracker is not None else timeshift_buffer_plugin._IdleTracker(clock=clock)
    settings_getter = lambda: {"idle_timeout_seconds": idle, "storage_path": "/data/timeshift"}  # noqa: E731
    timeshift_buffer_plugin._reaper_loop(
        settings_getter, _FakeLogger(), _TickingStopEvent(tracker._clock, ticks, step, on_wait), idle_tracker=tracker
    )
    return teardowns, tracker, tracker._clock


class _FakeReaperRedisClient:
    def __init__(self, leader_value=None):
        self.store = {}
        if leader_value is not None:
            self.store[timeshift_buffer_plugin._REDIS_LEADER_KEY] = leader_value
        self.expire_calls = []

    def set(self, key, value, nx=False, ex=None):  # noqa: ARG002 -- ex unused, matches real redis-py signature
        if nx and key in self.store:
            return False
        self.store[key] = value
        return True

    def get(self, key):
        return self.store.get(key)

    def expire(self, key, ttl):
        self.expire_calls.append((key, ttl))

    def delete(self, key):
        self.store.pop(key, None)

    def sadd(self, key, *members):
        self.store.setdefault(key, set()).update(m.encode() for m in members)  # redis-py answers bytes

    def smembers(self, key):
        return set(self.store.get(key, ()))


# ---------------------------------------------------------------------
# _acquire_start_buffer_lock / _release_start_buffer_lock -- reuse the
# same fake in-memory client as the reaper tests below, since this is
# the same SET NX EX primitive, just per-channel/short-lived instead of
# singleton/continuously-renewed.
# ---------------------------------------------------------------------


def test_acquire_start_buffer_lock_succeeds_when_free(monkeypatch):
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)

    token = timeshift_buffer_plugin._acquire_start_buffer_lock(_UUID)

    assert token is not None
    assert client.store[timeshift_buffer_plugin._start_buffer_lock_key(_UUID)] == token


def test_acquire_start_buffer_lock_fails_when_already_held(monkeypatch):
    client = _FakeReaperRedisClient()
    client.store[timeshift_buffer_plugin._start_buffer_lock_key(_UUID)] = "someone-else"
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)

    assert timeshift_buffer_plugin._acquire_start_buffer_lock(_UUID) is None


def test_acquire_start_buffer_lock_is_independent_per_channel(monkeypatch):
    """The real bug this whole mechanism fixes is scoped to ONE channel
    at a time -- two different channels starting simultaneously must
    never contend with each other's own lock."""
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)

    token_a = timeshift_buffer_plugin._acquire_start_buffer_lock(_UUID)
    token_b = timeshift_buffer_plugin._acquire_start_buffer_lock(_OTHER_UUID)

    assert token_a is not None
    assert token_b is not None
    assert token_a != token_b


def test_release_start_buffer_lock_removes_it_when_token_matches(monkeypatch):
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    token = timeshift_buffer_plugin._acquire_start_buffer_lock(_UUID)

    timeshift_buffer_plugin._release_start_buffer_lock(_UUID, token)

    assert timeshift_buffer_plugin._start_buffer_lock_key(_UUID) not in client.store


def test_release_start_buffer_lock_does_not_remove_a_lock_a_different_caller_now_holds(monkeypatch):
    """Fixes a real, confirmed gap this fix's own comment already
    documents: a caller whose own hold outlived the lock's TTL (a slow
    ffmpeg spawn, a delayed request) must not blow away a *different*
    caller's own legitimately-acquired lock on release -- that would let
    two callers' own locked sections overlap after all."""
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    stale_token = timeshift_buffer_plugin._acquire_start_buffer_lock(_UUID)
    # Simulate the stale token's own TTL expiring, then a different
    # caller legitimately acquiring the now-free lock.
    del client.store[timeshift_buffer_plugin._start_buffer_lock_key(_UUID)]
    fresh_token = timeshift_buffer_plugin._acquire_start_buffer_lock(_UUID)
    assert fresh_token != stale_token

    timeshift_buffer_plugin._release_start_buffer_lock(_UUID, stale_token)

    # The fresh, still-valid lock must survive the stale caller's own
    # (too-late) release attempt.
    assert client.store[timeshift_buffer_plugin._start_buffer_lock_key(_UUID)] == fresh_token


def test_reaper_loop_skips_work_when_not_leader(monkeypatch):
    """Another process already holds the leader key under a different
    token -- this tick must do nothing at all, not just skip reaping."""
    client = _FakeReaperRedisClient(leader_value="someone-else")
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    iter_calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: iter_calls.append(1) or [])
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: (_ for _ in ()).throw(AssertionError)
    )

    timeshift_buffer_plugin._reaper_loop(lambda: {}, _FakeLogger(), _OneShotStopEvent())

    assert iter_calls == []


def test_reaper_loop_renews_ttl_when_already_leader(monkeypatch):
    """A leader key that already holds *this* process's own token (set by
    an earlier tick) must be renewed, not treated as someone else's lock."""
    my_token = f"{timeshift_buffer_plugin.os.getpid()}:1000.0"
    client = _FakeReaperRedisClient(leader_value=my_token)
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1000.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])

    timeshift_buffer_plugin._reaper_loop(lambda: {"idle_timeout_seconds": 30}, _FakeLogger(), _OneShotStopEvent())

    assert client.expire_calls == [
        (timeshift_buffer_plugin._REDIS_LEADER_KEY, timeshift_buffer_plugin._REDIS_LEADER_TTL)
    ]


def test_reaper_loop_logs_and_continues_on_unexpected_error(monkeypatch):
    """An exception mid-tick (e.g. a transient Redis error) must not
    crash the loop -- it's caught, logged, and the loop still reaches
    its between-tick wait() so a real thread would try again."""
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1000.0)

    def raise_error():
        raise RuntimeError("boom")

    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", raise_error)

    logger = _FakeLogger()
    stop_event = _OneShotStopEvent()
    timeshift_buffer_plugin._reaper_loop(lambda: {"idle_timeout_seconds": 30}, logger, stop_event)

    assert any(level == "exception" for level, _ in logger.calls)
    assert stop_event.is_set()  # reached wait(15) despite the exception


def _reaper_ticks_over(monkeypatch, states, ticks):
    """Runs `ticks` reaper ticks over `states`, every one of them idle (the tracker last saw each heartbeat value 100 s
    earlier on its clock). Returns (the uuids each step reached, the logger)."""
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1000.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: iter(states))
    clock = _FakeMonotonic()
    tracker = timeshift_buffer_plugin._IdleTracker(clock=clock)
    for state in states:
        tracker.age(("buffer", state["channel_uuid"]), state.get("last_heartbeat", 0))
    clock.now += 100
    reached = {"sweep": [], "teardown": [], "scrub": 0}
    monkeypatch.setattr(timeshift_buffer_plugin, "_cap_ffmpeg_log", lambda channel_dir: None)
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_sweep_stray_segments",
        lambda state, logger: reached["sweep"].append(state["channel_uuid"]),
    )
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_teardown_buffer",
        lambda state, logger, abort_if=None: reached["teardown"].append(state["channel_uuid"]),
    )
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_scrub_orphaned_dirs",
        lambda *a, **k: reached.__setitem__("scrub", reached["scrub"] + 1),
    )
    logger = _FakeLogger()
    timeshift_buffer_plugin._reaper_loop(lambda: {"idle_timeout_seconds": 30}, logger, _NStopEvent(ticks), tracker)
    return reached, logger


def _healthy(uuid):
    return {"channel_uuid": uuid, "storage_path": "/x", "last_heartbeat": 1}


def _broken(uuid):
    """Raises in its viewer prune: `viewer_heartbeats` of the wrong type."""
    return {"channel_uuid": uuid, "storage_path": "/x", "viewers": ["v"], "viewer_heartbeats": ["not", "a", "dict"]}


def test_one_buffers_failure_does_not_stop_the_reaper_tick_for_the_others(monkeypatch):
    """A failure on one buffer used to end the whole tick: the buffers after it went without their segment sweep (since
    0.8.19 the only thing that deletes old segments) and their idle teardown, and the orphan scrub did not run, on every
    tick while the failure repeated."""
    reached, logger = _reaper_ticks_over(monkeypatch, [_healthy("a" * 8), _broken("b" * 8), _healthy("c" * 8)], ticks=1)

    assert reached["sweep"] == ["a" * 8, "b" * 8, "c" * 8]
    assert reached["teardown"] == ["a" * 8, "c" * 8]
    assert reached["scrub"] == 1
    failures = [msg for level, msg in logger.calls if level == "exception"]
    assert len(failures) == 1 and "b" * 8 in failures[0] and "goes on with the other buffers" in failures[0]
    assert not any("reaper tick failed" in msg for _level, msg in logger.calls)


def test_a_repeating_buffer_failure_is_logged_once_per_interval_for_each_channel(monkeypatch):
    """Two channels failing on every tick are each named once, not only the first (one throttle shared by every
    channel named only the first for as long as it failed)."""
    reached, logger = _reaper_ticks_over(monkeypatch, [_broken("b" * 8), _healthy("c" * 8), _broken("d" * 8)], ticks=3)

    assert reached["sweep"] == ["b" * 8, "c" * 8, "d" * 8] * 3
    assert reached["scrub"] == 3
    failures = [msg for level, msg in logger.calls if level == "exception"]
    assert len(failures) == 2
    assert "b" * 8 in failures[0] and "d" * 8 in failures[1]


def test_iter_buffer_states_skips_a_channel_that_is_not_a_string(monkeypatch):
    """The reaper keys its tracker and log throttles by the channel: an unhashable one (a list) ended every tick before
    the per-buffer guard, as its state is read before it."""
    values = {
        "k1": json.dumps({"channel_uuid": ["a", "b"]}),
        "k2": json.dumps({"channel_uuid": {"x": 1}}),
        "k3": json.dumps({"channel_uuid": _UUID}),
    }

    class _Client:
        def get(self, key):
            return values[key]

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _Client())
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: list(values))
    logged = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_log_unreadable_state_once", logged.append)

    assert [state["channel_uuid"] for state in timeshift_buffer_plugin._iter_buffer_states()] == [_UUID]
    assert logged == ["k1", "k2"]


def test_iter_buffer_states_skips_a_deeply_nested_value(monkeypatch):
    """A value json.loads() cannot parse without RecursionError must cost only itself (the fuzz sweep's FUZ-5)."""
    values = {"k1": "[" * 100_000, "k2": json.dumps({"channel_uuid": _UUID})}

    class _Client:
        def get(self, key):
            return values[key]

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _Client())
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: list(values))
    logged = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_log_unreadable_state_once", logged.append)

    assert [state["channel_uuid"] for state in timeshift_buffer_plugin._iter_buffer_states()] == [_UUID]
    assert logged == ["k1"]


def test_iter_buffer_states_skips_a_key_that_vanished_between_listing_and_read(monkeypatch):
    """A buffer torn down between the key listing and its read: get() answers None, which json.loads() raises TypeError
    on, not the ValueError caught for an unreadable state."""
    values = {"k1": None, "k2": json.dumps({"channel_uuid": _UUID})}

    class _Client:
        def get(self, key):
            return values[key]

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _Client())
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: list(values))
    monkeypatch.setattr(timeshift_buffer_plugin, "_log_unreadable_state_once", lambda key: None)

    assert [state["channel_uuid"] for state in timeshift_buffer_plugin._iter_buffer_states()] == [_UUID]


def test_ensure_reaper_running_updates_settings_even_when_already_running(monkeypatch):
    """Real bug this fixes (found via a project-wide review): a settings
    change made after the reaper thread's first start must still reach
    it. _ensure_reaper_running() used to only ever wire up a fresh
    settings_getter closure on the very first call -- every later call's
    own settings_dict was simply discarded once the thread was already
    alive, so a change to idle_timeout_seconds/storage_path in
    Dispatcharr's own Plugin Settings UI never reached the reaper thread
    until the worker process itself restarted."""

    class _FakeAliveThread:
        def is_alive(self):
            return True

    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_thread", _FakeAliveThread())
    monkeypatch.setattr(timeshift_buffer_plugin, "_latest_settings_dict", {"idle_timeout_seconds": 30})

    timeshift_buffer_plugin._ensure_reaper_running({"idle_timeout_seconds": 99}, _FakeLogger())

    assert timeshift_buffer_plugin._latest_settings_dict == {"idle_timeout_seconds": 99}


def test_ensure_reaper_running_starts_a_thread_whose_getter_reads_the_live_global(monkeypatch):
    """The reaper thread's own getter (built the first time the thread
    actually starts) must read _latest_settings_dict fresh each call, not
    close over the settings_dict object passed to *this* particular
    call -- otherwise the fix above would have nothing to update."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_thread", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_latest_settings_dict", {})

    captured_getter = {}

    class _FakeThread:
        def __init__(self, target, args, name, daemon):
            captured_getter["fn"] = args[0]

        def start(self):
            pass

        def is_alive(self):
            return True

    monkeypatch.setattr(timeshift_buffer_plugin.threading, "Thread", _FakeThread)

    timeshift_buffer_plugin._ensure_reaper_running({"idle_timeout_seconds": 1}, _FakeLogger())
    assert captured_getter["fn"]() == {"idle_timeout_seconds": 1}

    # A later call with a different dict, even without the thread ever
    # being "alive" again in this test, is still visible through the
    # same getter -- confirming it reads the live global, not a snapshot.
    timeshift_buffer_plugin._ensure_reaper_running({"idle_timeout_seconds": 2}, _FakeLogger())
    assert captured_getter["fn"]() == {"idle_timeout_seconds": 2}


def test_the_reapers_getter_prefers_the_settings_any_process_last_ran_with(monkeypatch):
    """2026-11-21 sweep: leadership is sticky and actions are rare since the addon polls the manifest route, so the
    elected reaper read its own process's copy and kept an old idle_timeout_seconds and storage_path until an action
    happened to run there. It reads the latest action's settings, whichever process ran it."""
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_thread", None)
    captured_getter = {}

    class _FakeThread:
        def __init__(self, target, args, name, daemon):
            captured_getter["fn"] = args[0]

        def start(self):
            pass

        def is_alive(self):
            return True

    monkeypatch.setattr(timeshift_buffer_plugin.threading, "Thread", _FakeThread)
    timeshift_buffer_plugin._ensure_reaper_running({"idle_timeout_seconds": 30}, _FakeLogger())

    timeshift_buffer_plugin._publish_settings({"idle_timeout_seconds": 120})  # an action in another process

    assert captured_getter["fn"]() == {"idle_timeout_seconds": 120}


class _FakeListener:
    def __init__(self, port):
        self.server_port = port
        self.closed = False

    def serve_forever(self):
        pass

    def shutdown(self):
        pass

    def server_close(self):
        self.closed = True


@pytest.mark.parametrize(
    ("settings", "restarted"),
    [
        ({"storage_path": "/data/old", "http_port": 9192}, False),
        ({"storage_path": "/data/new", "http_port": 9192}, True),
        ({"storage_path": "/data/old", "http_port": 9300}, True),
    ],
)
def test_every_workers_reaper_restarts_its_listener_when_the_settings_moved_on(monkeypatch, settings, restarted):
    """2026-11-21 sweep: a worker's listener took storage_path and port only from an action in its own process, so
    after a change the workers that had run none served the old root, and with SO_REUSEPORT their share of segment
    reads answered 404. Each reaper tick compares, leader or not."""
    client = _FakeReaperRedisClient(leader_value="someone-else")
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", None)
    old = _FakeListener(9192)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server", old)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_thread", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_storage_path", "/data/old")
    monkeypatch.setattr(timeshift_buffer_plugin, "_create_http_server", lambda port, logger: (_FakeListener(port), "x"))

    timeshift_buffer_plugin._reaper_loop(lambda: settings, _FakeLogger(), _OneTickEvent())

    assert old.closed is restarted
    assert timeshift_buffer_plugin._http_server_storage_path == settings["storage_path"]
    assert timeshift_buffer_plugin._http_server.server_port == settings["http_port"]


@pytest.mark.parametrize("set_during_the_restart", [False, True])
def test_a_stopped_reaper_never_restarts_its_listener(monkeypatch, set_during_the_restart):
    """The branch's review: an earlier import's reaper still sees its module's _http_server, which
    _stop_orphaned_threads() shut down without clearing, and a listener it bound after the sweep looked would never be
    stopped. Checked before the restart and again after it."""
    old = _FakeListener(9192)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server", old)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_thread", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_storage_path", "/data/old")
    stop_event = threading.Event()
    created = []

    def create(port, logger):
        created.append(_FakeListener(port))
        if set_during_the_restart:
            stop_event.set()  # the sweep, while this bound
        return created[-1], "x"

    monkeypatch.setattr(timeshift_buffer_plugin, "_create_http_server", create)
    if not set_during_the_restart:
        stop_event.set()

    timeshift_buffer_plugin._refresh_http_server("/data/new", 9192, _FakeLogger(), stop_event)

    if set_during_the_restart:
        assert [listener.closed for listener in created] == [True]
        assert timeshift_buffer_plugin._http_server is None
    else:
        assert created == []
        assert timeshift_buffer_plugin._http_server is old


def test_the_reaper_never_starts_a_listener_that_is_not_running(monkeypatch):
    """A stop() or a stop token stopped it, or the bind failed: only run() starts one."""
    client = _FakeReaperRedisClient(leader_value="someone-else")
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server", None)
    created = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_create_http_server", lambda port, logger: created.append(port) or (None, None)
    )

    timeshift_buffer_plugin._reaper_loop(lambda: {"storage_path": "/data/new"}, _FakeLogger(), _OneTickEvent())

    assert created == []
    assert timeshift_buffer_plugin._http_server is None


# ---------------------------------------------------------------------
# Plugin.stop() -- monkeypatch _iter_buffer_states/_teardown_buffer/
# _scrub_orphaned_dirs/_stop_http_server (the module-level calls
# _stop_all()/_scrub_orphaned_buffers()/stop() itself make) to confirm
# the real teardown order: reaper stop event first, then _stop_all(),
# then a scrub of anything already-orphaned, then the HTTP server last.
# ---------------------------------------------------------------------


class _FakeStopEvent:
    def __init__(self, calls):
        self._calls = calls

    def set(self):
        self._calls.append("reaper_stop_event.set")


def test_plugin_stop_runs_in_the_documented_order(monkeypatch):
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", _FakeStopEvent(calls))
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [])
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: calls.append("scrub_orphaned_dirs") or []
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: calls.append("stop_http_server"))

    timeshift_buffer_plugin.Plugin().stop({"logger": _FakeLogger(), "settings": {}})

    assert calls == ["reaper_stop_event.set", "scrub_orphaned_dirs", "stop_http_server"]


def test_plugin_stop_tears_down_every_tracked_buffer_before_scrubbing(monkeypatch):
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", None)
    state = {"channel_uuid": _UUID}
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [state])
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_teardown_buffer",
        lambda s, logger, **kw: calls.append(("teardown", s["channel_uuid"])),
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: calls.append("scrub") or [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: calls.append("http_server"))

    timeshift_buffer_plugin.Plugin().stop({"logger": _FakeLogger(), "settings": {}})

    # The second teardown is the pass after the last stop token (see the disable-race tests below).
    assert calls == [("teardown", _UUID), "scrub", "http_server", ("teardown", _UUID)]


def test_plugin_stop_tolerates_a_reaper_that_never_started(monkeypatch):
    """_reaper_stop_event stays None until _ensure_reaper_running() has
    actually been called at least once (e.g. run() was never invoked) --
    stop() must not crash trying to .set() it."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: None)

    timeshift_buffer_plugin.Plugin().stop({"logger": _FakeLogger(), "settings": {}})  # must not raise


def test_plugin_stop_does_not_tear_down_buffers_on_a_plain_reload(monkeypatch):
    """The real bug this fixes: Dispatcharr's own PluginReloadAPIView calls
    stop_all_plugins(reason="reload") on ANY plugin install/enable/disable/
    delete, not just this one -- tearing down every live buffer on that
    alone used to end playback server-wide for every viewer with
    server-side timeshift active, even though nothing about this plugin
    itself was being disabled or deleted."""
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", _FakeStopEvent(calls))
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: calls.append("teardown"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [{"channel_uuid": _UUID}])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: calls.append("scrub") or [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: calls.append("stop_http_server"))

    timeshift_buffer_plugin.Plugin().stop({"logger": _FakeLogger(), "settings": {}, "reason": "reload"})

    # The reaper still stops and the HTTP server still shuts down (this
    # module instance's own in-process objects), but no buffer teardown
    # or orphan scrub -- those touch state shared across every worker.
    assert calls == ["reaper_stop_event.set", "stop_http_server"]


@pytest.mark.parametrize("reason", ["disable", "delete", "shutdown", None])
def test_plugin_stop_still_tears_down_buffers_for_every_other_reason(monkeypatch, reason):
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", _FakeStopEvent(calls))
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: calls.append("teardown"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [{"channel_uuid": _UUID}])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: calls.append("scrub") or [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: calls.append("stop_http_server"))

    context = {"logger": _FakeLogger(), "settings": {}}
    if reason is not None:
        context["reason"] = reason
    timeshift_buffer_plugin.Plugin().stop(context)

    assert calls == ["reaper_stop_event.set", "teardown", "scrub", "stop_http_server", "teardown"]


# ---------------------------------------------------------------------
# The stop token (2026-11-14 sweep): Dispatcharr calls stop() on a disable or delete in one worker only, so stop()
# writes a fresh token to Redis and every other worker's reaper, finding a token its worker never adopted, stops that
# worker's file server and itself. Workers adopt the token on every run().
# ---------------------------------------------------------------------

_STOP_KEY = timeshift_buffer_plugin._REDIS_STOP_TOKEN_KEY


class _OneTickEvent(threading.Event):
    """Ends a real _reaper_loop after one tick; records whether the loop got as far as its between-tick wait."""

    def __init__(self):
        super().__init__()
        self.waits = []

    def wait(self, timeout=None):
        self.waits.append(timeout)
        self.set()
        return True


def _stub_reaper_work(monkeypatch, calls):
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_stop_http_server_locked", lambda logger: calls.append("stop_http_server")
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: calls.append("reap") or [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: calls.append("scrub") or [])
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_start_stop_sweep",
        lambda settings_getter, logger: calls.append(("sweep", settings_getter())),
    )


@pytest.mark.parametrize("leader_value", [None, "someone-else"])
@pytest.mark.parametrize("adopted", [None, "disable:old"])
def test_reaper_loop_stops_its_worker_on_a_stop_token_it_never_adopted(monkeypatch, leader_value, adopted):
    client = _FakeReaperRedisClient(leader_value=leader_value)
    client.store[_STOP_KEY] = b"disable:new"
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", adopted)
    calls = []
    _stub_reaper_work(monkeypatch, calls)
    stop_event = _OneTickEvent()

    timeshift_buffer_plugin._reaper_loop(lambda: {"idle_timeout_seconds": 30}, _FakeLogger(), stop_event)

    # no reaping or scrubbing; the sweep reads the reaper's own settings
    assert calls == ["stop_http_server", ("sweep", {"idle_timeout_seconds": 30})]
    assert stop_event.is_set()
    assert stop_event.waits == []  # left at once, not after another 15 s tick
    assert client.store.get(timeshift_buffer_plugin._REDIS_LEADER_KEY) == leader_value  # took no leadership


class _StopSweepRig:
    """Buffer directories in tmp_path as a Celery container's worker sees them after a disable in the web container:
    `alive` pids are the ffmpegs visible here, `store` the state left in Redis. Time passes only in the sweep's
    sleep."""

    def __init__(self, monkeypatch, tmp_path):
        self.root = tmp_path / "timeshift"
        self.root.mkdir()
        self.store = _state_store(monkeypatch, {})
        self.alive = set()
        self.stopped = []
        self.now = 1000.0
        self.on_sleep = lambda: None
        self.logger = _FakeLogger()
        self.redis = _FakeReaperRedisClient()
        monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: self.redis)
        monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: pid in self.alive)
        monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", self._stop)
        monkeypatch.setattr(timeshift_buffer_plugin.time, "monotonic", lambda: self.now)
        monkeypatch.setattr(timeshift_buffer_plugin.time, "sleep", self._sleep)

    def _stop(self, state, logger, first_signal=signal.SIGTERM):
        self.stopped.append(state["pid"])
        self.alive.discard(state["pid"])

    def _sleep(self, seconds):
        self.now += seconds
        if seconds:  # not the sleep of none before the first look, which would hide what that look sees
            self.on_sleep()

    def buffer(self, name, pid, running=True, state=False, root=None):
        entry = (root or self.root) / name
        entry.mkdir(parents=True)
        (entry / "seg_00000.ts").write_bytes(b"G" * 188)
        (entry / "ffmpeg.owner.json").write_text(json.dumps({"pid": pid, "pid_start_ticks": 7, "started_at": 1.0}))
        if running:
            self.alive.add(pid)
        if state:
            self.store[name] = {"channel_uuid": name, "pid": pid, "started_at": 1.0}
        return entry

    def sweep(self, *first_look_after):
        timeshift_buffer_plugin._sweep_after_stop(
            lambda: {"storage_path": str(self.root)}, self.logger, *first_look_after
        )


_UUID_B = "bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb"


def test_a_stop_in_another_container_has_its_ffmpeg_ended_here(monkeypatch, tmp_path, start_locks):
    """Confirmed live on a modular Dispatcharr 0.35.0: stop() ran in the web container, deleted the state and could
    neither signal the ffmpeg nor remove its files, and it ran on for as long as the plugin stayed disabled."""
    rig = _StopSweepRig(monkeypatch, tmp_path)
    rig.buffer(_UUID, 1111)
    rig.buffer(_UUID_B, 2222)
    held_at_removal = []
    remove_tree = timeshift_buffer_plugin._remove_tree

    def recorded(path, logger):
        held_at_removal.append(set(start_locks.held))
        return remove_tree(path, logger)

    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_tree", recorded)

    rig.sweep()

    assert sorted(rig.stopped) == [1111, 2222]
    assert list(rig.root.iterdir()) == []  # the tombstones too
    assert held_at_removal == [set(), set()]  # large ones outlast the lock's TTL (_deferred_removals())
    assert rig.now == 1000.0  # nothing left: no second look
    assert start_locks.held == set()


def test_the_sweep_waits_for_a_stop_that_has_not_deleted_the_state_yet(monkeypatch, tmp_path, start_locks):
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_UUID, 1111, state=True)
    stopped_before_the_state_went = []

    def web_gets_to_it():
        if rig.now >= 1020.0:
            stopped_before_the_state_went.extend(rig.stopped)
            rig.store.pop(_UUID, None)

    rig.on_sleep = web_gets_to_it

    rig.sweep()

    assert stopped_before_the_state_went == []
    assert rig.stopped == [1111] and not entry.exists()
    assert rig.now == 1020.0


@pytest.mark.parametrize("starting", [False, True], ids=["playing", "starting"])
def test_the_sweep_leaves_a_buffer_a_re_enabled_plugin_started(monkeypatch, tmp_path, start_locks, starting):
    """A quick disable and enable: another worker's new buffer has state, and one still starting holds the lock."""
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_UUID, 1111, state=not starting)
    if starting:
        start_locks.held.add(_UUID)

    rig.sweep()

    assert rig.stopped == [] and entry.exists()
    assert rig.now == 1000.0 + timeshift_buffer_plugin._STOP_SWEEP_SECONDS  # then it gives up looking


def test_the_sweep_leaves_a_buffer_whose_state_lands_before_it_gets_the_lock(monkeypatch, tmp_path, start_locks):
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_UUID, 1111)
    acquire = start_locks.acquire

    def a_start_finishes_first(uuid):
        rig.store[uuid] = {"channel_uuid": uuid, "pid": 1111, "started_at": 1.0}
        return acquire(uuid)

    monkeypatch.setattr(timeshift_buffer_plugin, "_acquire_start_buffer_lock", a_start_finishes_first)

    rig.sweep()

    assert rig.stopped == [] and entry.exists()


def test_the_sweep_takes_only_this_plugins_directories(monkeypatch, tmp_path, start_locks):
    """The storage path may be shared: neither another folder nor a uuid-named one without an owner file is touched."""
    rig = _StopSweepRig(monkeypatch, tmp_path)
    (rig.root / "recordings").mkdir()
    (rig.root / "recordings" / "ffmpeg.owner.json").write_text('{"pid": 1111, "pid_start_ticks": 7}')
    (rig.root / _UUID).mkdir()
    rig.alive.add(1111)

    rig.sweep()

    assert rig.stopped == []
    assert sorted(p.name for p in rig.root.iterdir()) == sorted(["recordings", _UUID])


def test_the_sweep_leaves_a_buffer_whose_ffmpeg_is_not_here(monkeypatch, tmp_path, start_locks):
    """Another Dispatcharr in its own container may share the storage path: its live buffer has an owner file, no state
    in this Redis and a pid nobody here can see. The first version deleted it (found by the branch's review)."""
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_UUID, 1111, running=False)

    rig.sweep()

    assert entry.exists() and (entry / "seg_00000.ts").exists()
    assert rig.now == 1000.0  # and nothing to wait for


def test_the_sweep_waits_for_a_buffer_whose_ffmpeg_is_being_replaced(monkeypatch, tmp_path, start_locks):
    """Its ffmpeg has exited and a poll is starting another (the restart without the audio map) as the plugin is
    stopped: the first look finds a state and no live ffmpeg, and the stop then deletes the state under the new one."""
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_UUID, 1111, state=True, running=False)

    def replaced_then_stopped():
        rig.on_sleep = lambda: None
        rig.store.clear()
        (entry / "ffmpeg.owner.json").write_text(json.dumps({"pid": 2222, "pid_start_ticks": 7, "started_at": 2.0}))
        rig.alive.add(2222)

    rig.on_sleep = replaced_then_stopped

    rig.sweep()

    assert rig.stopped == [2222] and not entry.exists()


def test_the_sweep_leaves_a_buffer_whose_state_cannot_be_read(monkeypatch, tmp_path, start_locks):
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_UUID, 1111)

    def unreadable(uuid):
        raise ValueError("not JSON")

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", unreadable)

    rig.sweep()

    assert rig.stopped == [] and entry.exists()


def _stop_elsewhere(monkeypatch, states):
    """stop() as the web container runs it: it finds these states and can end nothing."""
    with monkeypatch.context() as patch:
        patch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", None)
        patch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: list(states))
        patch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda state, logger, **kw: None)
        patch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
        patch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: None)
        timeshift_buffer_plugin.Plugin().stop({"logger": _FakeLogger(), "settings": {}, "reason": "disable"})


def test_the_sweep_ends_a_buffer_in_a_storage_path_the_setting_no_longer_names(monkeypatch, tmp_path, start_locks):
    """Started before Storage path was changed: only its state named the old path, and stop() deletes the state."""
    rig = _StopSweepRig(monkeypatch, tmp_path)
    old_root = tmp_path / "old"
    old = rig.buffer(_UUID, 1111, root=old_root)
    current = rig.buffer(_UUID_B, 2222)
    _stop_elsewhere(
        monkeypatch,
        [
            {"channel_uuid": _UUID, "storage_path": str(old_root)},
            {"channel_uuid": _UUID_B, "storage_path": str(rig.root)},
            {"channel_uuid": "odd", "storage_path": 7},
            {"channel_uuid": "none"},
        ],
    )

    rig.sweep()

    assert sorted(rig.stopped) == [1111, 2222]
    assert not old.exists() and not current.exists()
    assert (
        timeshift_buffer_plugin._REDIS_STOPPED_PATHS_KEY,
        timeshift_buffer_plugin._REDIS_STOP_TOKEN_TTL,
    ) in rig.redis.expire_calls


def test_the_stopped_storage_paths_are_there_before_the_token_and_add_up(monkeypatch):
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    seen_with_token = []
    real_set = client.set

    def set_and_look(key, value, **kw):
        if key == _STOP_KEY:
            seen_with_token.append(client.smembers(timeshift_buffer_plugin._REDIS_STOPPED_PATHS_KEY))
        return real_set(key, value, **kw)

    client.set = set_and_look

    _stop_elsewhere(monkeypatch, [{"channel_uuid": _UUID, "storage_path": "/a"}])
    _stop_elsewhere(monkeypatch, [{"channel_uuid": _UUID, "storage_path": "/b"}])
    _stop_elsewhere(monkeypatch, [])

    assert seen_with_token[0] == {b"/a"}
    assert seen_with_token[2] == {b"/a", b"/b"} and seen_with_token[-1] == {b"/a", b"/b"}


def test_a_stop_goes_on_when_the_storage_paths_cannot_be_recorded(monkeypatch):
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)

    def refused(*a):
        raise ConnectionError("redis blinked")

    client.sadd = refused

    _stop_elsewhere(monkeypatch, [{"channel_uuid": _UUID, "storage_path": "/a"}])

    assert client.store[_STOP_KEY].startswith("disable:")


def test_the_sweep_ends_an_old_paths_buffer_whose_channel_plays_again_in_the_new_path(
    monkeypatch, tmp_path, start_locks
):
    """A quick disable and re-enable, and the channel reopened before the sweep looks (found by the branch's review)."""
    rig = _StopSweepRig(monkeypatch, tmp_path)
    old_root = tmp_path / "old"
    old = rig.buffer(_UUID, 1111, root=old_root)
    _stop_elsewhere(monkeypatch, [{"channel_uuid": _UUID, "storage_path": str(old_root)}])
    new = rig.buffer(_UUID, 3333, state=True)
    rig.store[_UUID]["storage_path"] = str(rig.root)

    rig.sweep()

    assert rig.stopped == [1111] and not old.exists()
    assert rig.alive == {3333} and new.exists()


@pytest.mark.parametrize("case", ["alias", "alias-other-pid", "no-path", "path-gone", "same-ffmpeg"])
def test_the_sweep_takes_no_live_buffer_for_an_old_paths(monkeypatch, tmp_path, start_locks, case):
    """The same folder under another spelling, or a state that does not say where: never a leftover."""
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_UUID, 1111, state=True)
    alias = tmp_path / "alias"
    alias.symlink_to(rig.root)
    elsewhere = tmp_path / "elsewhere"
    (elsewhere / _UUID).mkdir(parents=True)
    if case != "no-path":
        paths = {"path-gone": tmp_path / "gone", "same-ffmpeg": elsewhere}
        rig.store[_UUID]["storage_path"] = str(paths.get(case, alias))
    if case != "same-ffmpeg" and case != "alias":
        rig.store[_UUID]["pid"] = 2222  # as just after a restart, say
    rig.redis.sadd(timeshift_buffer_plugin._REDIS_STOPPED_PATHS_KEY, str(alias), f"{rig.root}/")

    rig.sweep()

    assert rig.stopped == [] and entry.exists()


def test_two_storage_paths_that_cannot_be_looked_in_are_logged_once_each(monkeypatch, tmp_path, start_locks):
    rig = _StopSweepRig(monkeypatch, tmp_path)
    rig.redis.sadd(timeshift_buffer_plugin._REDIS_STOPPED_PATHS_KEY, "/a", "/b")

    def denied(storage_path, given_up, logger):
        raise PermissionError(errno.EACCES, "denied")

    monkeypatch.setattr(timeshift_buffer_plugin, "_end_untracked_buffers", denied)

    rig.sweep()

    assert len([c for c in rig.logger.calls if c[0] == "exception"]) == 3  # the current path, /a and /b


def test_the_sweep_goes_on_past_a_storage_path_it_cannot_look_in(monkeypatch, tmp_path, start_locks):
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_UUID, 1111, root=tmp_path / "old")
    rig.redis.sadd(timeshift_buffer_plugin._REDIS_STOPPED_PATHS_KEY, str(tmp_path / "old"))
    real = timeshift_buffer_plugin._end_untracked_buffers

    def current_is_unreadable(storage_path, given_up, logger):
        if storage_path == str(rig.root):
            raise PermissionError(errno.EACCES, "denied")
        return real(storage_path, given_up, logger)

    monkeypatch.setattr(timeshift_buffer_plugin, "_end_untracked_buffers", current_is_unreadable)

    rig.sweep()

    assert rig.stopped == [1111] and not entry.exists()
    assert rig.now == 1000.0 + timeshift_buffer_plugin._STOP_SWEEP_SECONDS  # the other may still become readable
    assert len([c for c in rig.logger.calls if c[0] == "exception"]) == 1


_TOMBSTONE = f".{_UUID}.removing-0123abcd"


def test_the_sweep_ends_what_a_stop_renamed_and_could_not_empty(monkeypatch, tmp_path, start_locks):
    """stop() may write to the storage folder but not to the channel's: renamed, state deleted, files still there. The
    hls fallback's ffmpeg goes on in it, and neither a new start nor the scrub, which waits for it to go idle, ends
    it."""
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_TOMBSTONE, 1111)

    rig.sweep()

    assert rig.stopped == [1111] and not entry.exists()


def test_the_sweep_leaves_a_removal_in_progress_until_it_goes_idle(monkeypatch, tmp_path, start_locks):
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_TOMBSTONE, 1111, running=False)
    present = []

    def goes_idle_later():
        present.append(entry.exists())
        if len(present) == 3:
            os.utime(entry, (time.time() - 60, time.time() - 60))

    rig.on_sleep = goes_idle_later

    rig.sweep()

    assert present == [True, True, True] and not entry.exists()


def test_the_sweep_tries_a_removal_that_fails_only_once(monkeypatch, tmp_path, start_locks):
    rig = _StopSweepRig(monkeypatch, tmp_path)
    tombstone = rig.buffer(_TOMBSTONE, 1111)
    os.utime(tombstone, (time.time() - 60, time.time() - 60))  # idle, so nothing else holds back a second try
    rig.buffer(_UUID_B, 2222, state=True)  # keeps it looking until the deadline
    attempts = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_tree", lambda path, logger: attempts.append(path) and False)

    rig.sweep()

    assert [path.name for path in attempts] == [_TOMBSTONE]
    assert rig.now == 1000.0 + timeshift_buffer_plugin._STOP_SWEEP_SECONDS


def test_the_sweep_retries_after_a_redis_error(monkeypatch, tmp_path, start_locks):
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_UUID, 1111)
    reads = []

    def blips_once(uuid):
        reads.append(uuid)
        if len(reads) == 1:
            raise ConnectionError("redis blinked")
        return None

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", blips_once)

    rig.sweep()

    assert rig.stopped == [1111] and not entry.exists()
    assert rig.now == 1000.0 + timeshift_buffer_plugin._STOP_SWEEP_INTERVAL_SECONDS


def test_the_sweep_after_an_action_adopts_a_stop_gives_that_action_time_first(monkeypatch, tmp_path, start_locks):
    rig = _StopSweepRig(monkeypatch, tmp_path)
    entry = rig.buffer(_UUID, 1111)
    seen = []
    rig.on_sleep = lambda: seen.append((rig.now, list(rig.stopped)))

    rig.sweep(5)

    assert seen[0] == (1005.0, [])
    assert rig.stopped == [1111] and not entry.exists()


@pytest.mark.parametrize(
    "adopted,stored,sweeps",
    [
        pytest.param(None, b"disable:new", 1, id="first-action-of-a-fresh-import"),
        pytest.param("disable:old", b"disable:new", 1, id="stopped-since-the-last-action"),
        pytest.param("disable:new", b"disable:new", 0, id="already-adopted"),
        pytest.param("disable:old", None, 0, id="token-expired"),
        pytest.param(None, None, 0, id="never-stopped"),
    ],
)
def test_an_action_that_adopts_a_stop_sweeps_for_its_leftovers(monkeypatch, stop_sweeps, adopted, stored, sweeps):
    """Seen live: after a quick disable and re-enable the first action's fresh import ends the old reaper before it
    reads the token, so nothing swept, and the stopped buffers ran on until the orphan scrub took them."""
    client = _FakeReaperRedisClient()
    if stored is not None:
        client.store[_STOP_KEY] = stored
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", adopted)

    timeshift_buffer_plugin._adopt_stop_token(_FakeLogger())

    assert len(stop_sweeps) == sweeps
    assert all(
        getter is timeshift_buffer_plugin._route_settings and first_look_after > 0
        for getter, _logger, first_look_after in stop_sweeps
    )
    assert timeshift_buffer_plugin._adopted_stop_token == (stored.decode() if stored else None)


def test_the_sweep_runs_beside_the_reaper_not_on_it(monkeypatch):
    """_ensure_reaper_running() starts no reaper while the old thread is alive, so a sweep on that thread would leave a
    worker of a quickly re-enabled plugin without one."""
    ran = threading.Event()
    seen = []
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_sweep_after_stop",
        lambda *a: (seen.append(threading.current_thread()), ran.set()),
    )

    _REAL_START_STOP_SWEEP(dict, _FakeLogger())

    assert ran.wait(5)
    assert seen[0] is not threading.current_thread() and seen[0].daemon
    assert seen[0].name != timeshift_buffer_plugin._REAPER_THREAD_NAME


@pytest.mark.parametrize("stored", [None, b"disable:seen"])
def test_reaper_loop_keeps_running_without_a_new_stop_token(monkeypatch, stored):
    client = _FakeReaperRedisClient()
    if stored is not None:
        client.store[_STOP_KEY] = stored
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", "disable:seen")
    calls = []
    _stub_reaper_work(monkeypatch, calls)
    stop_event = _OneTickEvent()

    timeshift_buffer_plugin._reaper_loop(lambda: {"idle_timeout_seconds": 30}, _FakeLogger(), stop_event)

    assert calls == ["reap", "scrub"]
    assert stop_event.waits == [15]


@pytest.mark.parametrize("reason", ["disable", "delete", "shutdown", None])
def test_plugin_stop_writes_a_fresh_stop_token_before_and_after_tearing_down(monkeypatch, reason):
    client = _FakeReaperRedisClient()
    client.store[_STOP_KEY] = "disable:earlier"
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", None)

    def teardown(state, logger, **kw):
        calls.append(("teardown", client.store[_STOP_KEY]))

    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", teardown)
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [{"channel_uuid": _UUID}])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_stop_http_server", lambda logger: calls.append(("listener", client.store[_STOP_KEY]))
    )

    context = {"logger": _FakeLogger(), "settings": {}}
    if reason is not None:
        context["reason"] = reason
    timeshift_buffer_plugin.Plugin().stop(context)

    (_, during), (_, at_listener), (_, second_pass) = calls
    assert during.startswith(f"{reason}:") and during != "disable:earlier"  # written before the teardown
    assert at_listener == during
    last = client.store[_STOP_KEY]
    assert last.startswith(f"{reason}:") and last != during  # and a new one once stop() is done
    assert second_pass == last  # and the buffers scanned again after it


def test_plugin_stop_writes_no_stop_token_on_a_reload(monkeypatch):
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: None)

    timeshift_buffer_plugin.Plugin().stop({"logger": _FakeLogger(), "settings": {}, "reason": "reload"})

    assert _STOP_KEY not in client.store


def test_plugin_stop_still_tears_down_when_the_stop_token_cannot_be_written(monkeypatch):
    class _NoWrites(_FakeReaperRedisClient):
        def set(self, key, value, nx=False, ex=None):
            raise ConnectionError("redis refused the write")

    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _NoWrites())
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: calls.append("teardown"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [{"channel_uuid": _UUID}])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: calls.append("scrub") or [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: calls.append("stop_http_server"))
    logger = _FakeLogger()

    timeshift_buffer_plugin.Plugin().stop({"logger": logger, "settings": {}, "reason": "disable"})

    assert calls == ["teardown", "scrub", "stop_http_server", "teardown"]
    assert any(level == "exception" and "other workers" in msg for level, msg in logger.calls)


def _run_lifecycle_only(monkeypatch, client, order=None):
    """Plugin.run() with its real token adoption and everything else it does before dispatching stubbed."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_orphaned_threads", lambda logger: None)

    def ensure(name):
        def record(*a, **k):
            if order is not None:
                order.append((name, timeshift_buffer_plugin._adopted_stop_token))

        return record

    monkeypatch.setattr(timeshift_buffer_plugin, "_ensure_http_server_running", ensure("http"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_ensure_reaper_running", ensure("reaper"))
    monkeypatch.setattr(timeshift_buffer_plugin.Path, "mkdir", lambda *a, **k: None)
    return timeshift_buffer_plugin.Plugin().run("no_such_action", {}, {"settings": {}, "logger": _FakeLogger()})


def test_run_adopts_the_stop_token_before_ensuring_its_threads(monkeypatch):
    """A worker whose reaper outlived a quick disable and re-enable takes the new token on its first action, so its
    reaper does not then stop the listener that action relied on; a reaper run() starts never sees a token its worker
    has not adopted."""
    client = _FakeReaperRedisClient()
    client.store[_STOP_KEY] = b"disable:new"
    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", "disable:old")
    order = []

    _run_lifecycle_only(monkeypatch, client, order)

    assert order == [("http", "disable:new"), ("reaper", "disable:new")]


@pytest.mark.parametrize("params", [[1], "x", 5])
def test_run_treats_params_that_are_not_a_dict_as_empty(monkeypatch, params):
    """Dispatcharr passes any truthy params through unchanged (`params or {}`): a list, string or number raised
    AttributeError at the first params.get() (the fuzz sweep's FUZ-2). Now it is an ordinary missing-channel error."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _FakeReaperRedisClient())
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_orphaned_threads", lambda logger: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_ensure_http_server_running", lambda *a, **k: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_ensure_reaper_running", lambda *a, **k: None)
    monkeypatch.setattr(timeshift_buffer_plugin.Path, "mkdir", lambda *a, **k: None)

    result = timeshift_buffer_plugin.Plugin().run("heartbeat", params, {"settings": {}, "logger": _FakeLogger()})

    assert result["status"] == "error"
    assert "channel_uuid is required" in result["message"]


def test_an_action_racing_the_teardown_still_stops_once_stop_returns(monkeypatch):
    """The 0.8.19 review's race: stop() runs before Dispatcharr commits the disable, so an action can reach run() in
    any worker while the teardown runs, the stopping worker included (its reaper already ended, so the real
    _ensure_reaper_running() starts a new one there). Such an action adopts the first token. The first version of this
    fix deleted its marker at exactly that point; the second kept the racing worker running. stop()'s last write must
    leave a token that worker never adopted, and one a worker that adopted only the earlier token also stops on."""
    client = _FakeReaperRedisClient()
    client.store[_STOP_KEY] = "disable:earlier"
    started = []

    class _FakeThread:
        def __init__(self, target, args, name, daemon):
            pass

        def start(self):
            started.append(True)

        def is_alive(self):
            return True

    scans = []

    def racing_action():
        scans.append(True)
        # The first is for the storage paths, before any token; the third, after the last token, is not raced.
        if len(scans) == 2:
            monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_thread", None)
            timeshift_buffer_plugin.Plugin().run("no_such_action", {}, {"settings": {}, "logger": _FakeLogger()})
        return [{"channel_uuid": _UUID}]

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", "disable:earlier")
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", None)
    monkeypatch.setattr(timeshift_buffer_plugin.threading, "Thread", _FakeThread)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_orphaned_threads", lambda logger: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_ensure_http_server_running", lambda *a, **k: None)
    monkeypatch.setattr(timeshift_buffer_plugin.Path, "mkdir", lambda *a, **k: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", racing_action)
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: None)

    timeshift_buffer_plugin.Plugin().stop({"logger": _FakeLogger(), "settings": {}, "reason": "disable"})

    assert started == [True]  # the racing action started a reaper in the stopping worker
    raced = timeshift_buffer_plugin._adopted_stop_token
    assert raced.startswith("disable:") and raced != "disable:earlier"  # and adopted the first token
    assert timeshift_buffer_plugin._is_new_stop_token(client.store[_STOP_KEY], raced)
    assert timeshift_buffer_plugin._is_new_stop_token(client.store[_STOP_KEY], "disable:earlier")


def test_reaper_keeps_the_listener_of_an_action_that_adopted_while_it_decided(monkeypatch):
    """The review's second finding: a run() that adopts the new token between the reaper's read and its stopping the
    listener relied on that listener. The reaper re-checks under the server lock and carries on with its tick."""
    client = _FakeReaperRedisClient()
    client.store[_STOP_KEY] = "disable:new"
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", "disable:old")
    calls = []
    _stub_reaper_work(monkeypatch, calls)

    class _AdoptOnAcquire:
        def __enter__(self):
            timeshift_buffer_plugin._adopted_stop_token = "disable:new"  # the racing run(), done adopting

        def __exit__(self, *exc):
            return False

    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_lock", _AdoptOnAcquire())
    stop_event = _OneTickEvent()

    timeshift_buffer_plugin._reaper_loop(lambda: {"idle_timeout_seconds": 30}, _FakeLogger(), stop_event)

    assert calls == ["reap", "scrub"]
    assert stop_event.waits == [15]


def test_plugin_stop_tears_down_a_buffer_registered_between_its_first_scan_and_its_last_token(monkeypatch):
    """2026-11-21 sweep: a start_buffer in another worker that adopted the first token and registered its buffer after
    stop()'s scan lost its reaper to the last token, and with the segment muxer nothing deleted its old segments, so it
    filled the disk until Dispatcharr restarted. stop() scans again after that token."""
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", None)
    registered = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: list(registered))

    def scrub_while_a_start_registers(*a, **k):
        registered.append({"channel_uuid": _UUID, "pid": 4242})
        return []

    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", scrub_while_a_start_registers)
    torn_down = []
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_teardown_buffer",
        lambda s, logger, **kw: torn_down.append((s["pid"], client.store[_STOP_KEY])),
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: None)

    timeshift_buffer_plugin.Plugin().stop({"logger": _FakeLogger(), "settings": {}, "reason": "disable"})

    assert torn_down == [(4242, client.store[_STOP_KEY])]  # after the last token


@pytest.mark.parametrize(("failures", "expected"), [(1, True), (2, False)])
def test_the_start_side_token_check_asks_again_after_one_failed_read(monkeypatch, failures, expected):
    """The branch's review: a start that kept its buffer on one failed read could still lose its reaper, which reads
    the token again at its next tick. Asked twice; only Redis staying unreadable keeps the buffer unchecked."""
    client = _FakeReaperRedisClient()
    client.store[_STOP_KEY] = "disable:new"
    reads = []

    def flaky():
        reads.append(True)
        if len(reads) <= failures:
            raise ConnectionError("redis blinked")
        return client

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", flaky)
    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", "disable:old")

    assert timeshift_buffer_plugin._stopped_since_adopted() is expected
    assert len(reads) == 2


class _UnreadableStopToken(_FakeReaperRedisClient):
    def get(self, key):
        if key == _STOP_KEY:
            raise ConnectionError("redis is unreachable")
        return super().get(key)


@pytest.mark.parametrize(
    ("client_class", "disabled_meanwhile", "stops"),
    [
        (_FakeReaperRedisClient, True, True),
        (_FakeReaperRedisClient, False, False),
        (_UnreadableStopToken, True, False),  # the reaper cannot read it either, so it keeps running
    ],
)
def test_start_buffer_stops_its_own_buffer_when_the_plugin_was_disabled_while_it_started(
    monkeypatch, tmp_path, client_class, disabled_meanwhile, stops
):
    """The other half of the disable-race fix: a start that registers after stop()'s second scan and whose worker
    adopted only an earlier token would have no reaper, so it stops its own buffer, after the state write."""
    client = client_class()
    client.store[_STOP_KEY] = "disable:old"
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_orphaned_threads", lambda logger: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    order = []

    def start_ffmpeg(*a, **k):
        if disabled_meanwhile:
            client.store[_STOP_KEY] = "disable:new"
        return {"channel_uuid": _UUID, "pid": 123, "http_port": 9192, "playlist_route": f"/{_UUID}/live.m3u8"}

    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", start_ffmpeg)
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: order.append("registered"))
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_teardown_buffer",
        lambda s, logger, **kw: order.append(("teardown", s["pid"], kw.get("holds_start_lock"))),
    )

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)

    if stops:
        assert order == ["registered", ("teardown", 123, True)]
        assert result == {"status": "error", "message": "The plugin was disabled while this buffer was starting"}
    else:
        assert order == ["registered"]
        assert result["status"] == "ok"


def test_run_keeps_the_adopted_token_when_redis_cannot_be_read(monkeypatch):
    class _NoReads(_FakeReaperRedisClient):
        def get(self, key):
            raise ConnectionError("redis is unreachable")

    monkeypatch.setattr(timeshift_buffer_plugin, "_adopted_stop_token", "disable:old")
    order = []

    result = _run_lifecycle_only(monkeypatch, _NoReads(), order)

    assert order == [("http", "disable:old"), ("reaper", "disable:old")]
    assert result["status"] == "error"  # the unknown action still reaches dispatch


# -- _resolve_viewer_id ----------------------------------------------------


def test_resolve_viewer_id_passes_through_a_non_empty_string():
    assert timeshift_buffer_plugin._resolve_viewer_id({"viewer_id": "viewer-a"}) == "viewer-a"


def test_resolve_viewer_id_normalizes_an_integer_to_its_string_form():
    assert timeshift_buffer_plugin._resolve_viewer_id({"viewer_id": 123}) == "123"


def test_resolve_viewer_id_rejects_missing_empty_bool_and_non_scalar_values():
    for params in (
        {},
        {"viewer_id": None},
        {"viewer_id": ""},
        {"viewer_id": True},
        {"viewer_id": ["a"]},
        {"viewer_id": {"a": 1}},
        {"viewer_id": 1.5},
    ):
        assert timeshift_buffer_plugin._resolve_viewer_id(params) is None, params


def test_run_start_buffer_with_an_unhashable_viewer_id_still_saves_its_state(monkeypatch, tmp_path):
    """Regression: a JSON-array viewer_id raised TypeError at the
    viewer_heartbeats write -- after _start_ffmpeg() had already spawned
    ffmpeg, but before its state was saved, leaving an ffmpeg process
    nothing could ever stop."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    fake_state = {"channel_uuid": _UUID, "pid": 123, "http_port": 9192, "playlist_route": f"/{_UUID}/live.m3u8"}
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: dict(fake_state))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: saved.update(state))

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID, "viewer_id": ["a"]}, {}, tmp_path)

    assert result["status"] == "ok"
    assert saved["pid"] == 123
    assert saved["viewers"] == []


def test_integer_viewer_id_is_still_prunable_after_a_redis_json_round_trip(monkeypatch, tmp_path):
    """Regression: an int viewer_id stayed an int in `viewers` but came back from Redis as a str key in
    `viewer_heartbeats` (JSON object keys are always strings), so the stale-viewer check never found its heartbeat and
    treated it as permanently fresh."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    fake_state = {"channel_uuid": _UUID, "pid": 123, "http_port": 9192, "playlist_route": f"/{_UUID}/live.m3u8"}
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: dict(fake_state))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: saved.update(state))

    _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID, "viewer_id": 123}, {}, tmp_path)

    round_tripped = json.loads(json.dumps(saved))
    clock = _FakeMonotonic()
    tracker = timeshift_buffer_plugin._IdleTracker(clock=clock)
    assert timeshift_buffer_plugin._stale_viewers(round_tripped, _UUID, 30, tracker) == {}
    clock.now += 31
    last_seen = round_tripped["viewer_heartbeats"]["123"]
    assert timeshift_buffer_plugin._stale_viewers(round_tripped, _UUID, 30, tracker) == {"123": last_seen}


def test_run_get_live_manifest_reports_fatal_without_tearing_down_when_the_buffer_was_replaced(monkeypatch, tmp_path):
    """Regression test (docs/OPEN_ITEMS.md, 11th-pass audit): viewer A's
    buffer died and viewer B's start_buffer replaced it with a fresh one
    (new access_token) before A's next poll. A must get fatal: true -- and
    B's healthy buffer must NOT be torn down on A's behalf."""
    store = {
        _UUID: {"channel_uuid": _UUID, "http_port": 9192, "last_heartbeat": 0, "viewers": ["b"], "access_token": "B"}
    }
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]) if uuid in store else None
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.__setitem__(uuid, s))
    torn_down = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: torn_down.append(s))
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_get_live_manifest",
        lambda s, logger: pytest.fail("must not build a manifest for a replaced buffer"),
    )

    result, _logger = _run(
        monkeypatch,
        "get_live_manifest",
        {"channel_uuid": _UUID, "viewer_id": "a", "access_token": "A"},
        {},
        tmp_path,
    )

    assert result["status"] == "error"
    assert result["fatal"] is True
    assert torn_down == []
    assert store[_UUID]["viewers"] == ["b"]


# ---------------------------------------------------------------------
# _update_buffer_state / _cas_buffer_state -- atomic read-modify-write of
# a buffer's state (docs/CLOSED_ITEMS.md: "Redis viewer/heartbeat writes are
# unguarded read-modify-write"), against a fake Redis whose eval() has the
# real script's semantics and which can be made to lose races on demand.
# ---------------------------------------------------------------------


class _FakeStateRedis:
    """get/set/delete/eval over a dict. `before_eval(key)` runs just before
    each eval(), standing in for another request's write landing between this
    caller's read and its write."""

    def __init__(self):
        self.store = {}
        self.before_eval = None
        self.eval_calls = 0
        self.eval_error = None

    def get(self, key):
        return self.store.get(key)

    def set(self, key, value, ex=None, nx=False):  # noqa: ARG002
        self.store[key] = value
        return True

    def delete(self, key):
        self.store.pop(key, None)

    def eval(self, script, numkeys, key, expected, new=None, ttl=None):  # noqa: ARG002
        self.eval_calls += 1
        if self.eval_error is not None:
            raise self.eval_error
        if self.before_eval is not None:
            self.before_eval(key)
        if self.store.get(key) == expected:
            if script == timeshift_buffer_plugin._CAD_SCRIPT:
                del self.store[key]
            else:
                self.store[key] = new
            return 1
        return 0


@pytest.fixture
def state_redis(monkeypatch):
    client = _FakeStateRedis()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_cas_buffer_state", _REAL_CAS)
    monkeypatch.setattr(timeshift_buffer_plugin, "_compare_and_delete_buffer_state", _REAL_CAD)
    return client


def _stored(client, uuid=_UUID):
    return json.loads(client.store[timeshift_buffer_plugin._buffer_key(uuid)])


def _seed(client, state, uuid=_UUID):
    client.store[timeshift_buffer_plugin._buffer_key(uuid)] = json.dumps(state)


def test_last_viewer_stop_follows_a_restart_adopted_mid_teardown(state_redis, monkeypatch):
    """The 2026-11-14 sweep: a stream-switch restart in another worker adopting its new ffmpeg between the last
    viewer's stop and its teardown made the teardown decline as "replaced", and the new ffmpeg ran on with no viewers
    until the reaper's idle check."""
    _seed(
        state_redis,
        {
            "channel_uuid": _UUID,
            "pid": 111,
            "started_at": 1000.0,
            "last_heartbeat": 1000.0,
            "storage_path": "/nonexistent",
            "http_port": 9192,
            "playlist_route": f"/{_UUID}/live.m3u8",
            "access_token": "tok",
            "viewers": ["A"],
            "viewer_heartbeats": {"A": 1000.0},
        },
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1001.0)
    stopped = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger, first_signal=None: stopped.append(state["pid"])
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda state, logger: None)
    real_teardown = timeshift_buffer_plugin._teardown_buffer
    adopted = []

    def teardown_after_adoption(state, logger, **kw):
        if not adopted:  # the restart's adopt() (_restart_ffmpeg_locked()) lands once, just before the first teardown
            fresh = _stored(state_redis)
            fresh["restarted_from"] = {"pid": fresh["pid"], "started_at": fresh["started_at"]}
            fresh["pid"], fresh["started_at"] = 222, 1000.5
            _seed(state_redis, fresh)
            adopted.append(True)
        return real_teardown(state, logger, **kw)

    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", teardown_after_adoption)

    result = timeshift_buffer_plugin.Plugin()._stop_buffer(
        {"channel_uuid": _UUID, "viewer_id": "A", "access_token": "tok"}, {}, _FakeLogger()
    )

    assert result["message"] == "Buffer stopped"
    assert stopped == [222]
    assert timeshift_buffer_plugin._buffer_key(_UUID) not in state_redis.store


def test_last_viewer_stop_does_not_follow_a_restart_that_has_a_viewer_again(state_redis, monkeypatch):
    _seed(
        state_redis,
        {
            "channel_uuid": _UUID,
            "pid": 111,
            "started_at": 1000.0,
            "last_heartbeat": 1000.0,
            "storage_path": "/nonexistent",
            "access_token": "tok",
            "viewers": ["A"],
            "viewer_heartbeats": {"A": 1000.0},
        },
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1001.0)
    stopped = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger, first_signal=None: stopped.append(state["pid"])
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda state, logger: None)
    real_teardown = timeshift_buffer_plugin._teardown_buffer
    adopted = []

    def teardown_after_adoption_and_a_new_viewer(state, logger, **kw):
        if not adopted:
            fresh = _stored(state_redis)
            fresh["restarted_from"] = {"pid": fresh["pid"], "started_at": fresh["started_at"]}
            fresh["pid"], fresh["started_at"] = 222, 1000.5
            fresh["viewers"] = ["B"]
            _seed(state_redis, fresh)
            adopted.append(True)
        return real_teardown(state, logger, **kw)

    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", teardown_after_adoption_and_a_new_viewer)

    result = timeshift_buffer_plugin.Plugin()._stop_buffer(
        {"channel_uuid": _UUID, "viewer_id": "A", "access_token": "tok"}, {}, _FakeLogger()
    )

    assert result["message"] == "viewer removed; buffer still active for other viewers"
    assert stopped == []
    assert _stored(state_redis)["pid"] == 222


def test_update_buffer_state_writes_the_mutated_state(state_redis):
    _seed(state_redis, {"channel_uuid": _UUID, "pid": 1, "last_heartbeat": 1})

    outcome, state = timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: {**s, "last_heartbeat": 99})

    assert outcome == "written"
    assert state["last_heartbeat"] == 99
    assert _stored(state_redis) == {"channel_uuid": _UUID, "pid": 1, "last_heartbeat": 99}


def test_update_buffer_state_never_resurrects_a_deleted_state(state_redis):
    """Consequence (c) in docs/OPEN_ITEMS.md: a heartbeat read just before a teardown
    deleted the state was written back afterwards with a fresh TTL."""
    _seed(state_redis, {"channel_uuid": _UUID, "pid": 1})

    def teardown_lands_first(key):
        state_redis.store.pop(key, None)

    state_redis.before_eval = teardown_lands_first

    outcome, state = timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: {**s, "last_heartbeat": 5})

    assert (outcome, state) == ("absent", None)
    assert timeshift_buffer_plugin._buffer_key(_UUID) not in state_redis.store


def test_update_buffer_state_reports_absent_without_calling_the_mutator(state_redis):
    called = []

    outcome, _ = timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: called.append(1) or s)

    assert outcome == "absent"
    assert called == []
    assert state_redis.eval_calls == 0


def test_update_buffer_state_declines_without_writing(state_redis):
    _seed(state_redis, {"channel_uuid": _UUID, "pid": 1})
    before = dict(state_redis.store)

    outcome, state = timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: None)

    assert (outcome, state) == ("declined", None)
    assert state_redis.store == before
    assert state_redis.eval_calls == 0


def test_update_buffer_state_retries_against_the_state_another_writer_stored(state_redis):
    """Consequence (a): a heartbeat's read-modify-write used to overwrite a viewer registration that
    landed between its read and its write. Now the heartbeat loses the race, re-reads, and keeps both."""
    _seed(state_redis, {"channel_uuid": _UUID, "pid": 1, "viewers": ["a"], "last_heartbeat": 1})
    raced = []

    def viewer_registers_first(key):
        if raced:
            return
        raced.append(1)
        other = json.loads(state_redis.store[key])
        other["viewers"].append("b")
        state_redis.store[key] = json.dumps(other)

    state_redis.before_eval = viewer_registers_first
    mutator_runs = []

    def heartbeat(s):
        mutator_runs.append(list(s["viewers"]))
        s["last_heartbeat"] = 50
        return s

    outcome, _ = timeshift_buffer_plugin._update_buffer_state(_UUID, heartbeat)

    assert outcome == "written"
    assert mutator_runs == [["a"], ["a", "b"]]  # the second run saw the other writer's change
    assert _stored(state_redis)["viewers"] == ["a", "b"]
    assert _stored(state_redis)["last_heartbeat"] == 50


def test_update_buffer_state_keeps_a_stopping_marker_a_heartbeat_would_have_overwritten(state_redis):
    """Consequence (b): a heartbeat overwriting the "stopping" marker let a concurrent start_buffer
    reattach to a buffer that was mid-teardown."""
    _seed(state_redis, {"channel_uuid": _UUID, "pid": 1})
    raced = []

    def teardown_marks_first(key):
        if raced:
            return
        raced.append(1)
        other = json.loads(state_redis.store[key])
        other["stopping"] = True
        state_redis.store[key] = json.dumps(other)

    state_redis.before_eval = teardown_marks_first

    timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: timeshift_buffer_plugin._apply_heartbeat(s, 7))

    assert _stored(state_redis)["stopping"] is True
    assert _stored(state_redis)["last_heartbeat"] == 7


def test_update_buffer_state_gives_up_after_repeated_lost_races(state_redis):
    _seed(state_redis, {"channel_uuid": _UUID, "n": 0})

    def someone_always_writes_first(key):
        other = json.loads(state_redis.store[key])
        other["n"] += 1
        state_redis.store[key] = json.dumps(other)

    state_redis.before_eval = someone_always_writes_first
    runs = []

    outcome, state = timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: runs.append(1) or s)

    assert (outcome, state) == ("contended", None)
    assert len(runs) == timeshift_buffer_plugin._STATE_UPDATE_ATTEMPTS


def test_update_buffer_state_compares_against_the_exact_stored_text(state_redis):
    """The compare is against the raw text read, not a re-serialization -- a stored value formatted
    differently from what json.dumps would produce (older writer, manual edit) must still update."""
    state_redis.store[timeshift_buffer_plugin._buffer_key(_UUID)] = '{"channel_uuid":  "%s",   "pid": 1}' % _UUID

    outcome, _ = timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: {**s, "pid": 2})

    assert outcome == "written"
    assert _stored(state_redis)["pid"] == 2


def test_get_buffer_state_remembers_its_raw_text(state_redis):
    state_redis.store[timeshift_buffer_plugin._buffer_key(_UUID)] = b'{"pid": 3}'

    state = timeshift_buffer_plugin._get_buffer_state(_UUID)

    assert state == {"pid": 3}
    assert state.raw == b'{"pid": 3}'


def test_cas_buffer_state_falls_back_to_a_plain_write_when_scripts_are_refused(state_redis, monkeypatch):
    class ResponseError(Exception):
        pass

    state_redis.eval_error = ResponseError("unknown command 'eval'")
    monkeypatch.setattr(timeshift_buffer_plugin, "_cas_fallback_logged", False)
    _seed(state_redis, {"channel_uuid": _UUID, "pid": 1})

    outcome, _ = timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: {**s, "pid": 2})

    assert outcome == "written"
    assert _stored(state_redis)["pid"] == 2


class _CountingGets(_FakeStateRedis):
    def __init__(self):
        super().__init__()
        self.get_calls = 0

    def get(self, key):
        self.get_calls += 1
        return super().get(key)


@pytest.fixture
def counting_state_redis(monkeypatch):
    client = _CountingGets()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_cas_buffer_state", _REAL_CAS)
    monkeypatch.setattr(timeshift_buffer_plugin, "_cas_fallback_logged", False)
    return client


def test_update_buffer_state_writes_from_a_current_initial_without_reading_again(counting_state_redis):
    _seed(counting_state_redis, {"channel_uuid": _UUID, "pid": 1})
    initial = timeshift_buffer_plugin._get_buffer_state(_UUID)
    counting_state_redis.get_calls = 0

    outcome, written = timeshift_buffer_plugin._update_buffer_state(
        _UUID, lambda s: s.update(pid=2) or s, initial=initial
    )

    assert outcome == "written"
    assert written["pid"] == 2
    assert _stored(counting_state_redis)["pid"] == 2
    assert counting_state_redis.get_calls == 0
    assert counting_state_redis.eval_calls == 1
    assert initial == {"channel_uuid": _UUID, "pid": 1}  # mutate got a copy: the caller still uses its own


def test_update_buffer_state_rereads_when_the_initial_is_out_of_date(counting_state_redis):
    _seed(counting_state_redis, {"channel_uuid": _UUID, "pid": 1, "viewers": []})
    initial = timeshift_buffer_plugin._get_buffer_state(_UUID)
    _seed(counting_state_redis, {"channel_uuid": _UUID, "pid": 1, "viewers": ["registered meanwhile"]})
    counting_state_redis.get_calls = 0

    outcome, _ = timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: s.update(pid=2) or s, initial=initial)

    assert outcome == "written"
    assert _stored(counting_state_redis) == {"channel_uuid": _UUID, "pid": 2, "viewers": ["registered meanwhile"]}
    assert counting_state_redis.get_calls == 1
    assert counting_state_redis.eval_calls == 2


def test_update_buffer_state_never_resurrects_a_state_deleted_after_the_initial_read(counting_state_redis):
    _seed(counting_state_redis, {"channel_uuid": _UUID, "pid": 1})
    initial = timeshift_buffer_plugin._get_buffer_state(_UUID)
    timeshift_buffer_plugin._delete_buffer_state(_UUID)

    outcome, _ = timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: s.update(pid=2) or s, initial=initial)

    assert outcome == "absent"
    assert timeshift_buffer_plugin._buffer_key(_UUID) not in counting_state_redis.store


def test_update_buffer_state_ignores_an_initial_without_its_raw_text(counting_state_redis):
    """A plain dict (no `raw`) cannot be compared byte for byte with what Redis holds: it is read again."""
    _seed(counting_state_redis, {"channel_uuid": _UUID, "pid": 1})
    counting_state_redis.get_calls = 0

    outcome, _ = timeshift_buffer_plugin._update_buffer_state(
        _UUID, lambda s: s.update(pid=2) or s, initial={"channel_uuid": _UUID, "pid": 7}
    )

    assert outcome == "written"
    assert counting_state_redis.get_calls == 1
    assert _stored(counting_state_redis)["pid"] == 2


def test_update_buffer_state_reads_again_once_this_redis_has_refused_the_script(counting_state_redis, monkeypatch):
    """The unguarded fallback write would store a state built from the older read, so the initial is not used."""

    class ResponseError(Exception):
        pass

    counting_state_redis.eval_error = ResponseError("unknown command 'eval'")
    monkeypatch.setattr(timeshift_buffer_plugin, "_cas_fallback_logged", True)
    _seed(counting_state_redis, {"channel_uuid": _UUID, "pid": 1, "viewers": []})
    initial = timeshift_buffer_plugin._get_buffer_state(_UUID)
    _seed(counting_state_redis, {"channel_uuid": _UUID, "pid": 1, "viewers": ["registered meanwhile"]})
    counting_state_redis.get_calls = 0

    outcome, _ = timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: s.update(pid=2) or s, initial=initial)

    assert outcome == "written"
    assert counting_state_redis.get_calls == 1
    assert _stored(counting_state_redis)["viewers"] == ["registered meanwhile"]


def test_cas_buffer_state_propagates_a_connection_error(state_redis):
    class ConnectionError_(Exception):
        pass

    state_redis.eval_error = ConnectionError_("redis went away")
    _seed(state_redis, {"channel_uuid": _UUID, "pid": 1})

    with pytest.raises(ConnectionError_):
        timeshift_buffer_plugin._update_buffer_state(_UUID, lambda s: {**s, "pid": 2})


# ---- the callers that used to GET-then-SET


def test_teardown_buffer_marks_stopping_atomically_and_keeps_a_concurrent_viewer_out(state_redis, monkeypatch):
    """The teardown's own marker goes through the same compare-and-set, so a heartbeat can't overwrite it."""
    state = {"channel_uuid": _UUID, "pid": 1, "started_at": 5.0, "storage_path": "/x"}
    _seed(state_redis, state)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda s, logger: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda s, logger: None)
    marked = []

    def record_marker(key):
        marked.append(json.loads(state_redis.store[key]).get("stopping"))

    state_redis.before_eval = record_marker

    assert timeshift_buffer_plugin._teardown_buffer(dict(state), _FakeLogger()) is True
    # The marker was written by the first eval, after the read, over an unmarked state; the second is the delete's
    # compare, which found the marked state still there.
    assert marked == [None, True]
    assert timeshift_buffer_plugin._buffer_key(_UUID) not in state_redis.store  # and the state was then deleted


def test_teardown_buffer_abort_if_stops_it_before_anything_is_touched(state_redis, monkeypatch):
    """stop_buffer/the reaper decide from an earlier copy; a viewer or heartbeat that arrived since
    must win. The predicate runs against the freshest state, atomically with the marker."""
    state = {"channel_uuid": _UUID, "pid": 1, "started_at": 5.0, "viewers": []}
    fresh = {**state, "viewers": ["late"]}
    _seed(state_redis, fresh)
    steps = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda s, logger: steps.append("stop"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda s, logger: steps.append("remove"))
    logger = _FakeLogger()

    result = timeshift_buffer_plugin._teardown_buffer(state, logger, abort_if=lambda cur: bool(cur.get("viewers")))

    assert result is False
    assert steps == []
    assert "stopping" not in _stored(state_redis)  # no marker either
    assert any("wanted again" in msg for _level, msg in logger.calls)


def test_teardown_buffer_abort_if_lets_a_genuinely_unwanted_buffer_through(state_redis, monkeypatch):
    state = {"channel_uuid": _UUID, "pid": 1, "started_at": 5.0, "viewers": []}
    _seed(state_redis, state)
    steps = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda s, logger: steps.append("stop"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda s, logger: steps.append("remove"))

    result = timeshift_buffer_plugin._teardown_buffer(
        dict(state), _FakeLogger(), abort_if=lambda cur: bool(cur.get("viewers"))
    )

    assert result is True
    assert steps == ["stop", "remove"]


def test_run_stop_buffer_leaves_the_buffer_when_a_viewer_attached_before_the_teardown(monkeypatch, tmp_path):
    state = {"channel_uuid": _UUID, "viewers": ["v1"], "viewer_heartbeats": {"v1": 100}}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: None)
    captured = {}

    def refused(s, logger, abort_if=None):
        captured["abort_if"] = abort_if
        return False

    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", refused)

    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)

    assert result["status"] == "ok"
    assert "still active" in result["message"]
    # What it asked the teardown to re-check: viewers on the freshest state.
    assert captured["abort_if"]({"viewers": ["new"]}) is True
    assert captured["abort_if"]({"viewers": []}) is False


def test_run_start_buffer_refuses_to_reattach_to_a_buffer_marked_stopping(monkeypatch, tmp_path):
    """The classification read says alive and unmarked; the teardown marked it a moment later. The attach
    re-checks the freshest state, so a stale classification can't hand out a buffer about to be removed."""
    reads = iter(
        [
            {
                "channel_uuid": _UUID,
                "pid": 7,
                "http_port": 9192,
                "storage_path": str(tmp_path),
                "playlist_route": "/x",
                "access_token": "t",
                "viewers": [],
            },
            {
                "channel_uuid": _UUID,
                "pid": 7,
                "http_port": 9192,
                "storage_path": str(tmp_path),
                "playlist_route": "/x",
                "access_token": "t",
                "viewers": [],
                "stopping": True,
                "stopping_since": time.time(),
            },
        ]
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: next(reads))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: pytest.fail("must not write"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)

    result, _logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _UUID, "viewer_id": "v1"},
        {"storage_path": str(tmp_path)},
        tmp_path,
    )

    assert result["status"] == "error"
    assert result["retryable"] is True


def test_run_heartbeat_reports_a_missing_buffer_without_writing(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: pytest.fail("must not write"))

    result, _logger = _run(monkeypatch, "heartbeat", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result == {"status": "error", "message": "no buffer running for this channel"}


# ---------------------------------------------------------------------
# The reaper ages heartbeats on its own monotonic clock (0.8.14): a host clock step cannot make a watched buffer look
# idle, and a really idle one is still reaped after a step backwards. _drive_reaper() runs real ticks against a fake
# monotonic clock; the stamps in the states are whatever the test says they are, because only whether they CHANGE
# matters.
# ---------------------------------------------------------------------


def test_idle_tracker_a_new_key_or_a_changed_value_is_age_zero_and_an_unchanged_one_ages():
    clock = _FakeMonotonic(50.0)
    tracker = timeshift_buffer_plugin._IdleTracker(clock=clock)
    assert tracker.age("k", 7.0) == 0.0
    clock.now += 12.5
    assert tracker.age("k", 7.0) == pytest.approx(12.5)
    clock.now += 10
    assert tracker.age("k", 7.0) == pytest.approx(22.5)
    assert tracker.age("k", 8.0) == 0.0  # the value moved: a heartbeat
    clock.now += 3
    assert tracker.age("k", 8.0) == pytest.approx(3.0)


def test_idle_tracker_a_value_that_moves_backwards_still_counts_as_a_heartbeat():
    clock = _FakeMonotonic()
    tracker = timeshift_buffer_plugin._IdleTracker(clock=clock)
    tracker.age("k", 5000.0)
    clock.now += 40
    assert tracker.age("k", 100.0) == 0.0  # a stamp from a clock that was stepped back


def test_idle_tracker_keys_are_independent_and_retain_and_clear_forget():
    clock = _FakeMonotonic()
    tracker = timeshift_buffer_plugin._IdleTracker(clock=clock)
    tracker.age("a", 1)
    clock.now += 20
    tracker.age("b", 1)
    clock.now += 5
    assert tracker.age("a", 1) == pytest.approx(25)
    assert tracker.age("b", 1) == pytest.approx(5)
    tracker.retain({"b"})
    assert tracker.age("a", 1) == 0.0  # forgotten, so seen afresh
    assert tracker.age("b", 1) == pytest.approx(5)
    tracker.clear()
    assert tracker.age("b", 1) == 0.0


def test_the_reaper_never_reaps_on_its_first_sight_of_a_buffer_however_old_the_stamp(monkeypatch):
    teardowns, _tracker, _clock = _drive_reaper(
        monkeypatch, lambda i: [{"channel_uuid": "abc", "last_heartbeat": 0}], ticks=1
    )
    assert teardowns == []


def test_the_reaper_reaps_a_buffer_whose_heartbeat_has_not_changed_for_longer_than_the_idle_timeout(monkeypatch):
    state = {"channel_uuid": "abc", "last_heartbeat": 500.0}
    teardowns, _tracker, _clock = _drive_reaper(monkeypatch, lambda i: [dict(state)], ticks=4, step=15.0)
    # ticks at 0, 15, 30, 45 s: ages 0, 15, 30 (exactly the timeout: kept), 45 (reaped)
    assert len(teardowns) == 1 and teardowns[0][0]["channel_uuid"] == "abc"


def test_reaper_loop_keeps_a_buffer_whose_heartbeat_is_exactly_the_idle_timeout_old(monkeypatch):
    state = {"channel_uuid": "abc", "last_heartbeat": 500.0}
    kept, _t, _c = _drive_reaper(monkeypatch, lambda i: [dict(state)], ticks=3, step=15.0)  # ages 0, 15, 30
    assert kept == []
    reaped, _t, _c = _drive_reaper(monkeypatch, lambda i: [dict(state)], ticks=3, step=15.5)  # ages 0, 15.5, 31
    assert len(reaped) == 1


def test_reaper_loop_scrubs_each_tick_even_while_it_keeps_every_buffer(monkeypatch):
    scrubbed = []
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1000.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: scrubbed.append(a) or [])
    clock = _FakeMonotonic()
    timeshift_buffer_plugin._reaper_loop(
        lambda: {"idle_timeout_seconds": 30, "storage_path": "/data/timeshift"},
        _FakeLogger(),
        _TickingStopEvent(clock, 3),
        idle_tracker=timeshift_buffer_plugin._IdleTracker(clock=clock),
    )
    assert len(scrubbed) == 3


def test_a_wall_clock_step_forward_does_not_reap_a_buffer_whose_viewer_is_about_to_heartbeat(monkeypatch):
    """The regression the open item described: the viewer's last heartbeat is seconds old on the monotonic clock, then
    the host clock (and Redis TIME with it) steps an hour forward before the next heartbeat lands. Subtracting the two
    stamps read the heartbeat as an hour old and stopped the buffer under a viewer that was still watching."""
    state = {
        "channel_uuid": _UUID,
        "last_heartbeat": 9_990.0,
        "viewers": ["a"],
        "viewer_heartbeats": {"a": 9_990.0},
    }
    clock_state = {"redis": 10_000.0}

    class _SteppedRedis(_TimedFakeRedis):
        def time(self):
            return (int(clock_state["redis"]), 0)

    client = _SteppedRedis(10_000.0)

    def step(waits):
        clock_state["redis"] += 3600 + 15  # the step, on top of the 15 s that really passed

    teardowns, _t, _c = _drive_reaper(monkeypatch, lambda i: [dict(state)], ticks=2, client=client, on_wait=step)
    assert teardowns == []  # 15 s on the reaper's clock, whatever the wall clock says


def test_a_wall_clock_step_backwards_does_not_hide_a_buffer_that_really_is_idle(monkeypatch):
    """With subtraction, a heartbeat stamped in the future (the clock went back) made `now - last_heartbeat` negative
    and the idle buffer was kept until the clock caught up: hours, holding a provider slot."""
    state = {"channel_uuid": _UUID, "last_heartbeat": 50_000.0}  # stamped before the clock went back to ~100
    clock_state = {"redis": 100.0}
    client = type("C", (_TimedFakeRedis,), {"time": lambda self: (int(clock_state["redis"]), 0)})(100.0)
    teardowns, _t, _c = _drive_reaper(monkeypatch, lambda i: [dict(state)], ticks=4, client=client)
    assert len(teardowns) == 1


def test_a_watched_buffer_whose_stamps_run_backwards_after_a_step_is_kept(monkeypatch):
    stamps = [5_000.0, 100.0, 115.0, 130.0, 145.0, 160.0]  # the clock went back after the first tick
    teardowns, _t, _c = _drive_reaper(
        monkeypatch, lambda i: [{"channel_uuid": _UUID, "last_heartbeat": stamps[i]}], ticks=6
    )
    assert teardowns == []


def test_the_reaper_prunes_a_viewer_whose_own_heartbeat_stopped_while_the_buffer_stays_alive(monkeypatch):
    store = {
        "abc": {
            "channel_uuid": "abc",
            "last_heartbeat": 1000.0,
            "viewers": ["a", "b"],
            "viewer_heartbeats": {"a": 900.0, "b": 1000.0},
        }
    }

    def states(i):
        # the buffer keeps being fetched by "b" (its stamps move); "a" went silent
        state = {
            "channel_uuid": "abc",
            "last_heartbeat": 1000.0 + i,
            "viewers": ["a", "b"],
            "viewer_heartbeats": {"a": 900.0, "b": 1000.0 + i},
        }
        store["abc"] = {
            **state,
            "viewers": list(store["abc"]["viewers"]),
            "viewer_heartbeats": dict(state["viewer_heartbeats"]),
        }
        return [state]

    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: saved.update({uuid: s}))
    teardowns, _t, _c = _drive_reaper(monkeypatch, states, ticks=4, step=15.0)
    assert teardowns == []
    assert saved["abc"]["viewers"] == ["b"]  # "a" pruned once its stamp had not moved for longer than 30 s


def test_reaper_loop_prune_write_back_uses_a_freshly_read_copy(monkeypatch):
    """The same race _apply_heartbeat's docstring describes, for the reaper's prune write-back: a viewer that
    registered after _iter_buffer_states() read must survive, and so must one whose heartbeat moved in the gap."""

    def states(i):
        return [
            {
                "channel_uuid": "abc",
                "last_heartbeat": 1000.0 + i,
                "viewers": ["a", "c"],
                "viewer_heartbeats": {"a": 900.0, "c": 950.0},  # both silent
            }
        ]

    # By the time the reaper writes back, "b" has registered and "c" has heartbeated (its stamp moved).
    fresh_store = {
        "abc": {
            "channel_uuid": "abc",
            "last_heartbeat": 1050.0,
            "viewers": ["a", "b", "c"],
            "viewer_heartbeats": {"a": 900.0, "b": 1050.0, "c": 1049.0},
        }
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(fresh_store[uuid]))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: saved.update({uuid: s}))
    _drive_reaper(monkeypatch, states, ticks=4, step=15.0)
    assert saved["abc"]["viewers"] == ["b", "c"]  # only "a", still at the stamp the reaper saw, was dropped


def _stale_last_viewer_store(**overrides):
    base = {
        "channel_uuid": "abc",
        "pid": 7,
        "last_heartbeat": 1000.0,
        "viewers": ["ghost"],
        "viewer_heartbeats": {"ghost": 900.0},  # never moves again: a viewer that crashed without stopping
    }
    base.update(overrides)
    return base


def test_the_reaper_keeps_a_buffer_whose_viewers_all_went_stale_while_its_segments_are_still_being_read(monkeypatch):
    """The viewer's API heartbeats fail (a 429, the addon skipping one on an expired token) while its segment reads go
    on refreshing the buffer-wide heartbeat: it is still watching. The reaper drops the stale viewer but must not end
    the buffer; before 0.8.15 it did, in the same tick, and playback stopped."""
    store = {"abc": _stale_last_viewer_store()}

    def states(i):
        # the buffer-wide stamp keeps moving: segment reads are still arriving
        store["abc"] = {**store["abc"], "last_heartbeat": 1000.0 + i}
        return [dict(store["abc"])]

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.update({uuid: s}))
    teardowns, _t, _c = _drive_reaper(monkeypatch, states, ticks=6, step=15.0)
    assert teardowns == []
    assert store["abc"]["viewers"] == []  # the stale viewer itself is still dropped
    assert store["abc"]["viewer_heartbeats"] == {}


def test_the_reaper_ends_a_buffer_whose_viewers_and_buffer_wide_heartbeat_all_went_stale_exactly_once(monkeypatch):
    """Nobody reads segments any more and the last viewer is silent too (it crashed): the buffer-wide idle check ends
    the buffer, once, with the abort_if that spares it if a heartbeat lands before the stopping marker."""
    store = {"abc": _stale_last_viewer_store()}

    def states(i):
        return [dict(store["abc"])]  # nothing moves

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.update({uuid: s}))
    teardowns, _t, _c = _drive_reaper(monkeypatch, states, ticks=4, step=15.0)  # ages 0, 15, 30, 45
    assert len(teardowns) == 1
    state, kwargs = teardowns[0]
    assert state["channel_uuid"] == "abc"
    assert kwargs["abort_if"]({"viewers": [], "last_heartbeat": state["last_heartbeat"] + 1}) is True  # a heartbeat
    assert kwargs["abort_if"]({"viewers": [], "last_heartbeat": state["last_heartbeat"]}) is False
    assert store["abc"]["viewers"] == []


def test_the_reaper_ends_a_buffer_left_with_a_stale_viewer_once_segment_reads_stop(monkeypatch):
    """The phantom-viewer case 0.8.14 sped up: the last real viewer stopped, leaving a crashed one behind. The phantom
    is dropped once stale; the buffer ends when the buffer-wide heartbeat has not moved for the idle timeout."""
    store = {"abc": _stale_last_viewer_store()}
    stamps = [1000.0, 1001.0, 1002.0, 1002.0, 1002.0, 1002.0]  # the last segment read lands before the third tick

    def states(i):
        store["abc"] = {**store["abc"], "last_heartbeat": stamps[i]}
        return [dict(store["abc"])]

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.update({uuid: s}))
    teardowns, _t, _c = _drive_reaper(monkeypatch, states, ticks=6, step=15.0)
    # stamp 1002.0 is first seen at tick 2; its ages at ticks 3, 4, 5 are 15, 30 (kept) and 45 (reaped)
    assert len(teardowns) == 1 and teardowns[0][0]["last_heartbeat"] == 1002.0
    assert store["abc"]["viewers"] == []


def test_the_reaper_writes_nothing_back_when_the_stale_viewer_heartbeated_before_the_drop(monkeypatch):
    def states(i):
        return [_stale_last_viewer_store(last_heartbeat=1000.0 + i)]

    fresh = {"abc": _stale_last_viewer_store(viewer_heartbeats={"ghost": 1040.0})}  # it moved in the gap
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(fresh[uuid]))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: saved.update({uuid: s}))
    teardowns, _t, _c = _drive_reaper(monkeypatch, states, ticks=4, step=15.0)
    assert teardowns == []
    assert saved == {}  # the drop found nothing to remove and declined, rather than rewriting an unchanged state


def test_the_reaper_keeps_a_buffer_when_a_stale_viewer_is_dropped_but_another_remains(monkeypatch):
    store = {
        "abc": _stale_last_viewer_store(viewers=["ghost", "live"], viewer_heartbeats={"ghost": 900.0, "live": 1000.0})
    }

    def states(i):
        store["abc"] = {
            **store["abc"],
            "last_heartbeat": 1000.0 + i,
            "viewer_heartbeats": {"ghost": 900.0, "live": 1000.0 + i},
        }
        return [dict(store["abc"])]

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.update({uuid: s}))
    teardowns, _t, _c = _drive_reaper(monkeypatch, states, ticks=4, step=15.0)
    assert teardowns == []
    assert store["abc"]["viewers"] == ["live"]


def test_the_reaper_does_not_end_a_buffer_that_never_had_a_registered_viewer(monkeypatch):
    """A caller without a viewer_id (an older addon, the manual test button) leaves `viewers` empty by design; only a
    drop that EMPTIES the list may end the buffer early, never an already-empty one."""
    store = {"abc": _stale_last_viewer_store(viewers=[], viewer_heartbeats={})}

    def states(i):
        store["abc"] = {**store["abc"], "last_heartbeat": 1000.0 + i}
        return [dict(store["abc"])]

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.update({uuid: s}))
    teardowns, _t, _c = _drive_reaper(monkeypatch, states, ticks=4, step=15.0)
    assert teardowns == []


def test_the_reaper_does_not_end_a_buffer_when_a_viewer_registered_before_the_stale_one_was_dropped(monkeypatch):
    """The drop runs against a freshly read copy: a viewer that registered since the tick read its states is in it, so
    the list is not empty and nothing is torn down."""

    def states(i):
        return [_stale_last_viewer_store(last_heartbeat=1000.0 + i)]

    fresh = {
        "abc": _stale_last_viewer_store(
            viewers=["ghost", "newcomer"], viewer_heartbeats={"ghost": 900.0, "newcomer": 1040.0}
        )
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(fresh[uuid]))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: fresh.update({uuid: s}))
    teardowns, _t, _c = _drive_reaper(monkeypatch, states, ticks=4, step=15.0)
    assert teardowns == []
    assert fresh["abc"]["viewers"] == ["newcomer"]


def test_drop_stale_viewers_only_removes_a_viewer_whose_stamp_is_still_the_one_that_was_seen():
    state = {"viewers": ["a", "b", "c"], "viewer_heartbeats": {"a": 1.0, "b": 2.0, "c": 3.0}}
    assert timeshift_buffer_plugin._drop_stale_viewers(state, {"a": 1.0, "b": 99.0, "z": 5.0}) is True
    assert state["viewers"] == ["b", "c"]
    assert state["viewer_heartbeats"] == {"b": 2.0, "c": 3.0}
    assert timeshift_buffer_plugin._drop_stale_viewers(state, {"b": 99.0}) is False  # moved since: kept
    assert timeshift_buffer_plugin._drop_stale_viewers({}, {"a": 1.0}) is False


def test_stale_viewers_treats_a_viewer_with_no_recorded_heartbeat_as_fresh_and_untracked():
    clock = _FakeMonotonic()
    tracker = timeshift_buffer_plugin._IdleTracker(clock=clock)
    state = {"viewers": ["new", "old"], "viewer_heartbeats": {"old": 5.0}}
    assert timeshift_buffer_plugin._stale_viewers(state, "abc", 30, tracker) == {}
    clock.now += 100
    assert timeshift_buffer_plugin._stale_viewers(state, "abc", 30, tracker) == {"old": 5.0}


def test_the_teardown_recheck_aborts_when_the_heartbeat_value_has_moved_and_ignores_any_clock(monkeypatch):
    state = {"channel_uuid": "abc", "last_heartbeat": 500.0}
    teardowns, _t, _c = _drive_reaper(monkeypatch, lambda i: [dict(state)], ticks=4)
    abort_if = teardowns[0][1]["abort_if"]
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 9e9)  # no wall clock is consulted
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _TimedFakeRedis(1.0))
    assert abort_if({"last_heartbeat": 501.0}) is True  # a heartbeat landed since: someone is watching
    assert abort_if({"last_heartbeat": 3.0}) is True  # even a stamp from a clock stepped back
    assert abort_if({"last_heartbeat": 500.0}) is False  # unchanged: still idle
    assert abort_if({}) is True  # the stamp vanished from the state: not what the reaper judged


def test_a_reaper_that_loses_leadership_forgets_what_it_saw(monkeypatch):
    """After a term as a follower it must not judge a buffer by a value it remembers from long ago: it starts the
    buffer's age again from the first sight in its next term."""
    state = {"channel_uuid": "abc", "last_heartbeat": 500.0}
    client = _FakeReaperRedisClient()
    other = f"someone-else:{1000.0}"

    def on_wait(waits):
        key = timeshift_buffer_plugin._REDIS_LEADER_KEY
        if waits == 2:  # between tick 2 and tick 3 another worker takes the lease
            client.store[key] = other
        if waits == 4:  # and it is free again before tick 5
            client.store.pop(key, None)

    teardowns, _t, _c = _drive_reaper(
        monkeypatch, lambda i: [dict(state)], ticks=6, step=14.0, client=client, on_wait=on_wait
    )
    # Ticks 1-2 as leader (ages 0, 14), 3-4 as follower (cleared), 5-6 as leader again (ages 0, 14): never > 30.
    assert teardowns == []


def test_a_buffer_that_disappears_and_returns_is_seen_afresh(monkeypatch):
    state = {"channel_uuid": "abc", "last_heartbeat": 500.0}

    def states(i):
        return [] if i in (2, 3) else [dict(state)]

    teardowns, _t, _c = _drive_reaper(monkeypatch, states, ticks=6, step=14.0)
    assert teardowns == []  # tick 5 starts its age again at 0; without retain() it would be 56 s old


def test_the_reaper_skips_a_state_that_has_no_channel_uuid(monkeypatch):
    teardowns, _t, _c = _drive_reaper(monkeypatch, lambda i: [{"last_heartbeat": 0}], ticks=5)
    assert teardowns == []


# ---------------------------------------------------------------------
# _stop_orphaned_threads -- listener/reaper threads an earlier import of
# the module left running (docs/CLOSED_ITEMS.md: "Plugin reload leaks
# timeshift_buffer's listener and reaper per worker")
# ---------------------------------------------------------------------


class _FakeServer:
    def __init__(self, shutdown_error=None):
        self.calls = []
        self.shutdown_error = shutdown_error

    def shutdown(self):
        self.calls.append("shutdown")
        if self.shutdown_error:
            raise self.shutdown_error

    def server_close(self):
        self.calls.append("server_close")


@pytest.fixture
def parked_threads():
    """Starts real threads under given names that sit until released, and
    guarantees they are released and joined afterwards."""
    import threading

    release = threading.Event()
    started = []

    def start(name, **attrs):
        thread = threading.Thread(target=release.wait, name=name, daemon=True)
        for key, value in attrs.items():
            setattr(thread, key, value)
        thread.start()
        started.append(thread)
        return thread

    yield start
    release.set()
    for thread in started:
        thread.join(timeout=5)


@pytest.fixture
def fresh_sweep(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin, "_orphans_swept", False)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_thread", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_thread", None)


def test_stop_orphaned_threads_shuts_down_a_listener_an_earlier_import_left(parked_threads, fresh_sweep):
    server = _FakeServer()
    parked_threads(timeshift_buffer_plugin._HTTP_THREAD_NAME, tsb_server=server)
    logger = _FakeLogger()

    timeshift_buffer_plugin._stop_orphaned_threads(logger)

    assert server.calls == ["shutdown", "server_close"]
    assert any("file server left running" in msg for _level, msg in logger.calls)


def test_stop_orphaned_threads_stops_a_reaper_an_earlier_import_left(parked_threads, fresh_sweep):
    import threading

    stop_event = threading.Event()
    parked_threads(timeshift_buffer_plugin._REAPER_THREAD_NAME, tsb_stop_event=stop_event)

    timeshift_buffer_plugin._stop_orphaned_threads(_FakeLogger())

    assert stop_event.is_set()


def test_stop_orphaned_threads_leaves_this_imports_own_threads_alone(parked_threads, monkeypatch, fresh_sweep):
    import threading

    server = _FakeServer()
    stop_event = threading.Event()
    own_http = parked_threads(timeshift_buffer_plugin._HTTP_THREAD_NAME, tsb_server=server)
    own_reaper = parked_threads(timeshift_buffer_plugin._REAPER_THREAD_NAME, tsb_stop_event=stop_event)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_thread", own_http)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_thread", own_reaper)

    timeshift_buffer_plugin._stop_orphaned_threads(_FakeLogger())

    assert server.calls == []
    assert not stop_event.is_set()


def test_stop_orphaned_threads_ignores_unrelated_threads(parked_threads, fresh_sweep):
    server = _FakeServer()
    parked_threads("some_other_plugins_http", tsb_server=server)

    timeshift_buffer_plugin._stop_orphaned_threads(_FakeLogger())

    assert server.calls == []


def test_stop_orphaned_threads_reports_threads_from_an_older_plugin_version_once(parked_threads, fresh_sweep):
    """Threads started before the handles existed can't be stopped from here."""
    parked_threads(timeshift_buffer_plugin._HTTP_THREAD_NAME)
    parked_threads(timeshift_buffer_plugin._REAPER_THREAD_NAME)
    logger = _FakeLogger()

    timeshift_buffer_plugin._stop_orphaned_threads(logger)

    warnings = [msg for level, msg in logger.calls if level == "warning"]
    assert len(warnings) == 1
    assert "2 file server/reaper thread(s)" in warnings[0]
    assert "restart" in warnings[0]


def test_stop_orphaned_threads_keeps_going_when_one_listener_wont_stop(parked_threads, fresh_sweep):
    bad = _FakeServer(shutdown_error=OSError("already closed"))
    good = _FakeServer()
    parked_threads(timeshift_buffer_plugin._HTTP_THREAD_NAME, tsb_server=bad)
    parked_threads(timeshift_buffer_plugin._HTTP_THREAD_NAME, tsb_server=good)
    logger = _FakeLogger()

    timeshift_buffer_plugin._stop_orphaned_threads(logger)

    assert good.calls == ["shutdown", "server_close"]
    assert any(level == "exception" for level, _msg in logger.calls)


def test_stop_orphaned_threads_finds_a_listener_an_old_reaper_bound_before_its_event_was_set(
    parked_threads, monkeypatch, fresh_sweep
):
    """The branch's review: an earlier import's reaper restarting its listener (_refresh_http_server()) while the sweep
    runs. The sweep sets the reapers' events first and enumerates the listeners afterwards, so a listener bound before
    the event was set is in that list; one bound after it is closed by the reaper itself."""
    server = _FakeServer()

    class _BindsWhenStopped(threading.Event):
        def set(self):
            parked_threads(timeshift_buffer_plugin._HTTP_THREAD_NAME, tsb_server=server)  # bound just before
            super().set()

    parked_threads(timeshift_buffer_plugin._REAPER_THREAD_NAME, tsb_stop_event=_BindsWhenStopped())

    timeshift_buffer_plugin._stop_orphaned_threads(_FakeLogger())

    assert server.calls == ["shutdown", "server_close"]


def test_stop_orphaned_threads_runs_once_per_import(parked_threads, fresh_sweep):
    first = _FakeServer()
    parked_threads(timeshift_buffer_plugin._HTTP_THREAD_NAME, tsb_server=first)
    timeshift_buffer_plugin._stop_orphaned_threads(_FakeLogger())

    later = _FakeServer()
    parked_threads(timeshift_buffer_plugin._HTTP_THREAD_NAME, tsb_server=later)
    timeshift_buffer_plugin._stop_orphaned_threads(_FakeLogger())

    assert first.calls == ["shutdown", "server_close"]
    assert later.calls == []


def test_run_sweeps_orphans_before_starting_its_own_listener_and_reaper(monkeypatch, tmp_path):
    order = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_orphaned_threads", lambda logger: order.append("sweep"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_ensure_http_server_running", lambda *a, **k: order.append("http"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_ensure_reaper_running", lambda *a, **k: order.append("reaper"))
    monkeypatch.setattr(timeshift_buffer_plugin.Plugin, "_list_buffers", lambda self: {"status": "ok"})

    timeshift_buffer_plugin.Plugin().run(
        "list_buffers", {}, {"logger": _FakeLogger(), "settings": {"storage_path": str(tmp_path)}}
    )

    assert order == ["sweep", "http", "reaper"]


def test_started_threads_carry_the_handles_a_later_import_needs(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_thread", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_storage_path", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_thread", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_loop", lambda *a, **k: None)
    logger = _FakeLogger()

    timeshift_buffer_plugin._ensure_http_server_running(str(tmp_path), 0, logger)
    timeshift_buffer_plugin._ensure_reaper_running({}, logger)
    try:
        http_thread = timeshift_buffer_plugin._http_server_thread
        assert http_thread.name == timeshift_buffer_plugin._HTTP_THREAD_NAME
        assert http_thread.tsb_server is timeshift_buffer_plugin._http_server
        reaper_thread = timeshift_buffer_plugin._reaper_thread
        assert reaper_thread.name == timeshift_buffer_plugin._REAPER_THREAD_NAME
        assert reaper_thread.tsb_stop_event is timeshift_buffer_plugin._reaper_stop_event
    finally:
        timeshift_buffer_plugin._stop_http_server(logger)


def test_a_reloaded_copy_of_the_module_stops_the_previous_copys_real_listener(tmp_path):
    """The whole mechanism with real objects: two separate imports of the plugin file (what
    Dispatcharr's reload does), the first having started a listener; the second one's sweep must
    close it even though it shares none of the first's module globals."""
    import socket

    def load(name):
        spec = importlib.util.spec_from_file_location(name, _PLUGIN_PATH)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module

    old_copy = load("timeshift_buffer_plugin_old_copy")
    new_copy = load("timeshift_buffer_plugin_new_copy")
    logger = _FakeLogger()
    try:
        old_copy._ensure_http_server_running(str(tmp_path), 0, logger)
        port = old_copy._http_server.server_address[1]
        with socket.create_connection(("127.0.0.1", port), timeout=5):
            pass  # reachable before the "reload"

        assert new_copy._http_server is None  # the fresh import knows nothing of it
        new_copy._stop_orphaned_threads(logger)

        with pytest.raises(OSError):
            socket.create_connection(("127.0.0.1", port), timeout=2)
    finally:
        old_copy._stop_http_server(logger)


# ---------------------------------------------------------------------------
# Startup checks are serialized (docs/CLOSED_ITEMS.md, "HTTP-server and reaper startup checks are unlocked")
# ---------------------------------------------------------------------------


class _StubHTTPServer:
    """Stands in for the bound file server in the tests of the server lock, which are about the lock, not the socket.
    A real bind on a port picked beforehand could fail on a shared CI runner when something took the port in between,
    and every caller then found no server and tried again (docs/CLOSED_ITEMS.md, "timeshift_buffer:
    test_concurrent_first_calls_start_exactly_one_http_server can fail on a busy CI runner")."""

    def __init__(self, port):
        self.server_port = port
        self._stopped = threading.Event()

    def serve_forever(self):
        self._stopped.wait(timeout=30)

    def shutdown(self):
        self._stopped.set()

    def server_close(self):
        pass


def _stub_create_http_server(port, logger):
    return _StubHTTPServer(port), f"stub:{port}"


_STUB_PORT = 19192  # never bound; any value works, but 0 would never match the "config unchanged" check


def _logged_errors(logger):
    return [msg for level, msg in logger.calls if level in ("error", "exception")]


def _run_concurrently(target, count=8):
    errors = []
    barrier = threading.Barrier(count)

    def worker():
        try:
            barrier.wait(timeout=5)
            target()
        except Exception as exc:  # pragma: no cover - surfaced below
            errors.append(exc)

    threads = [threading.Thread(target=worker) for _ in range(count)]
    for t in threads:
        t.start()
    for t in threads:
        t.join(timeout=10)
    assert not errors, errors


def test_concurrent_first_calls_start_exactly_one_http_server(monkeypatch, tmp_path):
    created = []

    def slow_create(port, logger):
        created.append(1)
        time.sleep(0.05)  # widens the window an unlocked check-then-create loses in
        return _stub_create_http_server(port, logger)

    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_thread", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_storage_path", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_create_http_server", slow_create)
    logger = _FakeLogger()
    try:
        _run_concurrently(
            lambda: timeshift_buffer_plugin._ensure_http_server_running(str(tmp_path), _STUB_PORT, logger)
        )
        assert _logged_errors(logger) == []
        assert len(created) == 1
        assert timeshift_buffer_plugin._http_server is not None
    finally:
        timeshift_buffer_plugin._stop_http_server(logger)


def test_a_config_change_restarts_the_http_server_without_deadlocking(monkeypatch, tmp_path):
    """_ensure_http_server_running() holds the lock while calling the stop path on a config
    change, so the lock has to be reentrant."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_thread", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_http_server_storage_path", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_create_http_server", _stub_create_http_server)
    logger = _FakeLogger()
    other = tmp_path / "other"
    other.mkdir()
    port = _STUB_PORT
    try:
        timeshift_buffer_plugin._ensure_http_server_running(str(tmp_path), port, logger)
        first = timeshift_buffer_plugin._http_server
        done = threading.Event()

        def restart():
            timeshift_buffer_plugin._ensure_http_server_running(str(other), port, logger)
            done.set()

        t = threading.Thread(target=restart, daemon=True)
        t.start()
        assert done.wait(timeout=10), "restart on a storage_path change deadlocked"
        assert _logged_errors(logger) == []
        assert timeshift_buffer_plugin._http_server is not first
        assert timeshift_buffer_plugin._http_server_storage_path == str(other)
    finally:
        timeshift_buffer_plugin._stop_http_server(logger)


def test_concurrent_first_calls_start_exactly_one_reaper(monkeypatch):
    started = []

    class SlowEvent(threading.Event):
        def __init__(self):
            time.sleep(0.05)  # widens the window an unlocked check-then-start loses in
            super().__init__()

    def fake_loop(getter, logger, stop_event):
        started.append(stop_event)
        stop_event.wait(timeout=10)

    fake_threading = types.SimpleNamespace(Event=SlowEvent, Thread=threading.Thread)
    monkeypatch.setattr(timeshift_buffer_plugin, "threading", fake_threading)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_thread", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_loop", fake_loop)
    logger = _FakeLogger()
    try:
        _run_concurrently(lambda: timeshift_buffer_plugin._ensure_reaper_running({}, logger))
        time.sleep(0.2)
        assert len(started) == 1
        assert timeshift_buffer_plugin._reaper_thread.tsb_stop_event is started[0]
    finally:
        if timeshift_buffer_plugin._reaper_stop_event is not None:
            timeshift_buffer_plugin._reaper_stop_event.set()
        for e in started:
            e.set()


# ---------------------------------------------------------------------------
# A recycled pid is not our ffmpeg (docs/CLOSED_ITEMS.md, "timeshift_buffer trusts a Redis-stored pid")
# ---------------------------------------------------------------------------

# Field 22 is the start time: after ") " come state (3), ppid (4) ... so it is the 20th token.
_STAT_FIELDS_AFTER_COMM = "S 1 4242 4242 0 -1 4194560 100 0 0 0 5 3 0 0 20 0 1 0 {ticks} 1000 200 18446744073709551615"


def _stat(pid, comm, ticks):
    return f"{pid} ({comm}) " + _STAT_FIELDS_AFTER_COMM.format(ticks=ticks)


def _start_ticks_of(stat_text):
    return timeshift_buffer_plugin._parse_proc_pid_stat(stat_text)[1]


def test_proc_start_ticks_reads_field_22():
    assert timeshift_buffer_plugin._parse_proc_pid_stat(_stat(4242, "ffmpeg", 987654)) == ("S", 987654)


def test_proc_start_ticks_survives_a_comm_with_spaces_and_parentheses():
    assert _start_ticks_of(_stat(7, "weird (name) x", 555)) == 555


def test_proc_start_ticks_is_none_for_text_it_cannot_read():
    for text in ("", "garbage", "1234 (ffmpeg) Z 1 ...", "1 (x) S 1 2", _stat(1, "x", "notanumber")):
        assert _start_ticks_of(text) is None
    # The state is still read from a line too short for a start time.
    assert timeshift_buffer_plugin._parse_proc_pid_stat("1234 (ffmpeg) Z 1 ...") == ("Z", None)


@pytest.mark.parametrize(
    ("recorded", "actual", "differ"),
    [(111, 111, False), (111, 222, True), (None, 222, False), (111, None, False), (None, None, False), (0, 1, True)],
)
def test_start_ticks_differ_only_when_both_are_known_and_different(recorded, actual, differ):
    assert timeshift_buffer_plugin._start_ticks_differ(recorded, actual) is differ


def test_pid_taken_by_another_process_reads_proc_only_with_a_recorded_start_time(monkeypatch):
    reads = []
    stats = {1: _stat(1, "ffmpeg", 111), 2: _stat(2, "other", 222), 3: None}
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: reads.append(pid) or stats[pid])
    taken = timeshift_buffer_plugin._pid_taken_by_another_process

    assert taken(1, None) is False and reads == []
    assert taken(1, 111) is False
    assert taken(2, 111) is True
    assert taken(3, 111) is False  # gone or unreadable: not provably someone else's
    assert reads == [1, 2, 3]


def test_signal_tracked_ffmpeg_and_stop_ffmpeg_leave_a_recycled_pid_alone(monkeypatch):
    signals = []
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: signals.append((pid, sig)))
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "other", 222))
    state = {"pid": 4242, "pid_start_ticks": 111}

    assert timeshift_buffer_plugin._signal_tracked_ffmpeg(state, signal.SIGSTOP) is False
    timeshift_buffer_plugin._stop_ffmpeg(state, _FakeLogger())
    assert signals == []

    assert timeshift_buffer_plugin._signal_tracked_ffmpeg({"pid": 4242, "pid_start_ticks": 222}, signal.SIGSTOP)
    assert signals == [(4242, signal.SIGSTOP)]


def test_start_ffmpeg_records_the_processes_start_time(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "ffmpeg", 31337))

    state = timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    assert state["pid"] == 4242
    assert state["pid_start_ticks"] == 31337


def test_start_ffmpeg_records_none_when_proc_is_unreadable(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)

    state = timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    assert state["pid_start_ticks"] is None


def test_is_process_alive_false_when_the_pid_belongs_to_a_different_process(monkeypatch):
    """The pid answers signal 0 and is not a zombie -- but its start time is not the one recorded,
    so it is somebody else's, and ours is gone."""
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "gunicorn", 222))
    waitpid_calls = []
    monkeypatch.setattr(timeshift_buffer_plugin.os, "waitpid", lambda *a: waitpid_calls.append(a) or (0, 0))

    assert timeshift_buffer_plugin._is_process_alive(4242, 111) is False
    assert waitpid_calls == []  # never reaps a process that is not ours


def test_is_process_alive_true_when_the_start_time_matches(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "ffmpeg", 111))

    assert timeshift_buffer_plugin._is_process_alive(4242, 111) is True


def test_is_process_alive_without_a_recorded_start_time_behaves_as_before(monkeypatch):
    """State written by an older plugin version, or on a host with no readable /proc."""
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "anything", 999))

    assert timeshift_buffer_plugin._is_process_alive(4242) is True
    assert timeshift_buffer_plugin._is_process_alive(4242, None) is True


def test_is_process_alive_still_treats_a_matching_zombie_as_dead(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: None)
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "ffmpeg", 111).replace(" S ", " Z ", 1)
    )
    monkeypatch.setattr(timeshift_buffer_plugin.os, "waitpid", lambda *a: (0, 0))

    assert timeshift_buffer_plugin._is_process_alive(4242, 111) is False


def test_stop_ffmpeg_does_not_signal_a_pid_that_now_belongs_to_another_process(monkeypatch):
    """The failure this exists for: Redis still holds the state, the pid has been reused by an
    unrelated process, and SIGTERM then SIGKILL would take that process group down."""
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: calls.append((pid, sig)))
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "gunicorn", 222))
    logger = _FakeLogger()

    timeshift_buffer_plugin._stop_ffmpeg({"pid": 4242, "pid_start_ticks": 111}, logger)

    assert calls == []


def test_stop_ffmpeg_signals_the_pid_when_the_start_time_matches(monkeypatch):
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: calls.append((pid, sig)))
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: _stat(pid, "ffmpeg", 111))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *a: False)

    timeshift_buffer_plugin._stop_ffmpeg({"pid": 4242, "pid_start_ticks": 111}, _FakeLogger())

    assert calls == [(4242, timeshift_buffer_plugin.signal.SIGTERM)]


def test_stop_ffmpeg_without_a_recorded_start_time_signals_as_before(monkeypatch):
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: calls.append((pid, sig)))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *a: False)

    timeshift_buffer_plugin._stop_ffmpeg({"pid": 4242}, _FakeLogger())

    assert calls == [(4242, timeshift_buffer_plugin.signal.SIGTERM)]


def test_stop_ffmpeg_still_signals_when_the_process_is_already_gone(monkeypatch):
    """No /proc entry at all is not a mismatch -- the existing "already gone" handling applies."""
    calls = []

    def killpg(pid, sig):
        calls.append((pid, sig))
        raise ProcessLookupError

    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", killpg)
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)

    timeshift_buffer_plugin._stop_ffmpeg({"pid": 4242, "pid_start_ticks": 111}, _FakeLogger())

    assert calls[0] == (4242, timeshift_buffer_plugin.signal.SIGTERM)  # then the liveness poll's own signal 0


# ---------------------------------------------------------------------
# _same_buffer_instance
# ---------------------------------------------------------------------


def test_same_buffer_instance_matches_on_pid_and_started_at_only():
    same = timeshift_buffer_plugin._same_buffer_instance
    a = {"pid": 100, "started_at": 1700000000.5, "viewers": {"v1": 1.0}, "stopping": True}
    b = {"pid": 100, "started_at": 1700000000.5, "viewers": {}, "last_heartbeat": 1700000900.0}
    # Everything but pid/started_at is rewritten all the time and must not matter.
    assert same(a, b)
    assert not same(a, {**b, "pid": 101})
    assert not same(a, {**b, "started_at": 1700000001.0})


def test_same_buffer_instance_is_false_when_either_side_lacks_the_identity():
    same = timeshift_buffer_plugin._same_buffer_instance
    full = {"pid": 100, "started_at": 1700000000.5}
    assert not same({}, full)
    assert not same(full, {"started_at": 1700000000.5})
    # Two states that both carry no identity compare equal: a teardown of such
    # a broken state is allowed to proceed, which is what a caller wants.
    assert same({}, {"viewers": {}})


# ---------------------------------------------------------------------
# _parse_live_playlist_lines
# ---------------------------------------------------------------------


def test_parse_live_playlist_lines_reads_the_media_sequence_and_numbers_entries_from_it():
    lines = ["#EXTM3U", "#EXT-X-MEDIA-SEQUENCE:40", "#EXTINF:2.0,", "seg_00040.ts", "#EXTINF:1.5,", "seg_00041.ts"]
    media_sequence, parsed = timeshift_buffer_plugin._parse_live_playlist_lines(lines)
    assert media_sequence == 40
    assert parsed == [(40, "seg_00040.ts", 2000), (41, "seg_00041.ts", 1500)]


def test_parse_live_playlist_lines_defaults_a_missing_or_unreadable_media_sequence_to_zero():
    assert timeshift_buffer_plugin._parse_live_playlist_lines(["#EXTINF:2.0,", "a.ts"]) == (0, [(0, "a.ts", 2000)])
    assert timeshift_buffer_plugin._parse_live_playlist_lines(["#EXT-X-MEDIA-SEQUENCE:x", "#EXTINF:2.0,", "a.ts"]) == (
        0,
        [(0, "a.ts", 2000)],
    )


def test_parse_live_playlist_lines_tolerates_a_title_and_a_malformed_duration():
    lines = ["#EXTINF:6.0,some title", "a.ts", "#EXTINF:inf,", "b.ts", "#EXTINF:abc,", "c.ts"]
    _, parsed = timeshift_buffer_plugin._parse_live_playlist_lines(lines)
    assert parsed == [(0, "a.ts", 6000), (1, "b.ts", 0), (2, "c.ts", 0)]


def test_parse_live_playlist_lines_skips_an_extinf_with_no_uri_and_keeps_the_numbering():
    # An #EXTINF: followed by a tag, or by a blank line, names no file: skipped
    # whole, and (unlike a file dropped later for being missing) not counted.
    lines = ["#EXTINF:2.0,", "#EXT-X-ENDLIST", "#EXTINF:2.0,", "", "#EXTINF:2.0,", "z.ts"]
    assert timeshift_buffer_plugin._parse_live_playlist_lines(lines) == (0, [(0, "z.ts", 2000)])


def test_parse_live_playlist_lines_handles_an_empty_or_tag_only_playlist():
    assert timeshift_buffer_plugin._parse_live_playlist_lines([]) == (0, [])
    assert timeshift_buffer_plugin._parse_live_playlist_lines(["#EXTM3U", "#EXT-X-MEDIA-SEQUENCE:3"]) == (3, [])


# ---------------------------------------------------------------------
# _buffers_summary
# ---------------------------------------------------------------------


def test_buffers_summary_for_no_buffers():
    assert timeshift_buffer_plugin._buffers_summary([]) == "No active buffers"


def test_buffers_summary_names_each_buffer_by_a_uuid_prefix_with_viewers_and_age():
    buffers = [
        {"channel_uuid": "0123456789abcdef-x", "viewers": 2, "age_seconds": 61},
        {"channel_uuid": "fedcba9876543210-y", "viewers": 0, "age_seconds": 5},
    ]
    assert timeshift_buffer_plugin._buffers_summary(buffers) == (
        "2 active buffer(s): 01234567 (2 viewer(s), 61s old), fedcba98 (0 viewer(s), 5s old)"
    )


# ---------------------------------------------------------------------
# The ffmpeg owner file and the buffer whose Redis state was lost (the 2026-10-04 third
# hardening sweep): the reaper and the orphan scrub only looked at Redis-tracked buffers or at
# directories idle for 300 s, and a running hls muxer rewrites its directory every few seconds,
# so an ffmpeg left running by a Redis restart held its provider slot indefinitely and the next
# start_buffer put a second ffmpeg into the same directory.
# ---------------------------------------------------------------------

_ORPHAN_UUID = "55555555-5555-5555-5555-555555555555"


def _write_owner(channel_dir, pid=4242, ticks=777, started_at=None):
    channel_dir.mkdir(parents=True, exist_ok=True)
    (channel_dir / timeshift_buffer_plugin._OWNER_FILE_NAME).write_text(
        json.dumps({"pid": pid, "pid_start_ticks": ticks, "started_at": started_at if started_at else time.time()})
    )


def test_start_ffmpeg_records_an_owner_file_naming_the_new_process(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())
    monkeypatch.setattr(timeshift_buffer_plugin, "_proc_start_ticks", lambda pid: 987654)

    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 5000.0)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 222.0)

    state = timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    owner = timeshift_buffer_plugin._read_owner_file(tmp_path / _UUID)
    # The state's start time is the shared clock's, the owner file's is this host's: the orphan scrub compares the
    # owner file's age with time.time(), and with Redis on another host the two clocks differ by that host's skew.
    assert state["started_at"] == 5000.0
    assert owner == {"pid": 4242, "pid_start_ticks": 987654, "started_at": 222.0}
    assert not list((tmp_path / _UUID).glob("*.tmp"))


@pytest.mark.parametrize(
    "content",
    [
        "",
        "not json",
        "[]",
        '{"pid": "4242"}',
        '{"pid": true}',
        '{"pid": 1}',
        '{"pid": 0}',
        '{"pid": -5}',
        '{"pid_start_ticks": 5}',
    ],
)
def test_read_owner_file_ignores_anything_unusable(tmp_path, content):
    (tmp_path / timeshift_buffer_plugin._OWNER_FILE_NAME).write_text(content)
    assert timeshift_buffer_plugin._read_owner_file(tmp_path) is None


def test_read_owner_file_is_none_when_absent(tmp_path):
    assert timeshift_buffer_plugin._read_owner_file(tmp_path) is None


def test_read_owner_file_an_integer_start_too_large_for_a_float_is_unknown(tmp_path):
    """float() of a 400-digit integer raises OverflowError, which escaped the damage-tolerant reader (the fuzz sweep's
    FUZ-5)."""
    (tmp_path / timeshift_buffer_plugin._OWNER_FILE_NAME).write_text('{"pid": 4242, "started_at": 1' + "0" * 400 + "}")
    owner = timeshift_buffer_plugin._read_owner_file(tmp_path)
    assert owner == {"pid": 4242, "pid_start_ticks": None, "started_at": None}


def test_read_owner_file_deeply_nested_json_is_unusable(tmp_path):
    """json.loads raises RecursionError, not ValueError, on deep nesting: a damaged owner file must not fail every
    start of the channel (the fuzz sweep's FUZ-5, found again by the pre-merge review)."""
    (tmp_path / timeshift_buffer_plugin._OWNER_FILE_NAME).write_text("[" * 100000)
    assert timeshift_buffer_plugin._read_owner_file(tmp_path) is None


def test_read_owner_file_tolerates_missing_or_mistyped_optional_fields(tmp_path):
    (tmp_path / timeshift_buffer_plugin._OWNER_FILE_NAME).write_text(
        '{"pid": 4242, "pid_start_ticks": "x", "started_at": "yesterday"}'
    )
    assert timeshift_buffer_plugin._read_owner_file(tmp_path) == {
        "pid": 4242,
        "pid_start_ticks": None,
        "started_at": None,
    }


def test_an_untracked_directory_with_a_long_running_ffmpeg_is_an_orphan_despite_a_fresh_mtime(tmp_path, monkeypatch):
    orphan = tmp_path / _ORPHAN_UUID
    _write_owner(orphan, started_at=time.time() - 3600)  # ffmpeg has been running for an hour...
    (orphan / "seg_00001.ts").write_bytes(b"x")  # ...and just closed a segment: the mtime is fresh
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)

    orphans = timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=300)
    assert [p.name for p in orphans] == [_ORPHAN_UUID]


def test_an_untracked_directory_whose_ffmpeg_only_just_started_is_left_alone(tmp_path, monkeypatch):
    # The window between spawning ffmpeg and persisting its state in Redis.
    young = tmp_path / _ORPHAN_UUID
    _write_owner(young, started_at=time.time() - 5)
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)

    assert timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=300) == []


def test_a_tracked_buffer_is_never_an_orphan_however_old_its_ffmpeg(tmp_path, monkeypatch):
    tracked = tmp_path / _ORPHAN_UUID
    _write_owner(tracked, started_at=time.time() - 36000)
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: {"channel_uuid": uuid})
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)

    assert timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=300) == []


def test_a_dead_owner_leaves_the_old_mtime_rule_in_charge(tmp_path, monkeypatch):
    orphan = tmp_path / _ORPHAN_UUID
    _write_owner(orphan, started_at=time.time() - 3600)
    (orphan / "seg_00001.ts").write_bytes(b"x")  # fresh mtime, but nothing is writing any more
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: False)

    assert timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=300) == []


def test_an_owner_file_without_a_start_time_is_never_acted_on(tmp_path, monkeypatch):
    # With no recorded start time a recycled pid cannot be told from the ffmpeg.
    orphan = tmp_path / _ORPHAN_UUID
    _write_owner(orphan, ticks=None, started_at=time.time() - 3600)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)
    stopped = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger: stopped.append(state))

    assert timeshift_buffer_plugin._reap_untracked_ffmpeg(orphan, _FakeLogger()) is False
    assert stopped == []


def test_scrubbing_an_orphan_stops_its_ffmpeg_before_removing_the_directory(tmp_path, monkeypatch, start_locks):
    orphan = tmp_path / _ORPHAN_UUID
    _write_owner(orphan, pid=4321, ticks=555, started_at=time.time() - 3600)
    (orphan / "seg_00001.ts").write_bytes(b"x")
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)
    events = []

    def fake_stop(state, logger):
        events.append(("stop", state["pid"], state["pid_start_ticks"], orphan.exists()))

    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", fake_stop)

    removed = timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), min_age_seconds=300, logger=_FakeLogger())

    assert removed == [_ORPHAN_UUID]
    assert events == [("stop", 4321, 555, True)]  # stopped while the directory was still there
    assert not orphan.exists()


def test_a_fresh_start_stops_an_untracked_ffmpeg_before_clearing_its_directory(tmp_path, monkeypatch):
    channel_dir = tmp_path / _UUID
    _write_owner(channel_dir, pid=9999, ticks=111)
    (channel_dir / "seg_00001.ts").write_bytes(b"stale")
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: pid == 9999)
    order = []

    def fake_stop(state, logger):
        order.append(("stop", state["pid"], (channel_dir / "seg_00001.ts").exists()))

    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", fake_stop)

    def fake_popen(cmd, **kwargs):
        order.append(("spawn", sorted(p.name for p in Path(kwargs["cwd"]).iterdir())))
        return _FakeProc()

    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", fake_popen)

    timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    # Stopped first, while the old files were still there; the new process started in a cleared directory.
    assert order == [("stop", 9999, True), ("spawn", ["ffmpeg.log"])]


def test_a_fresh_start_with_no_owner_file_or_a_dead_one_stops_nothing(tmp_path, monkeypatch):
    channel_dir = tmp_path / _UUID
    _write_owner(channel_dir, pid=9999, ticks=111)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: False)
    stopped = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger: stopped.append(state))
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())

    timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    assert stopped == []


_ORPHAN_UUID_B = "66666666-6666-6666-6666-666666666666"


def test_the_scrub_takes_each_channels_start_lock_and_releases_it(tmp_path, monkeypatch, start_locks):
    for uuid_ in (_ORPHAN_UUID, _ORPHAN_UUID_B):
        _write_owner(tmp_path / uuid_, pid=5000, ticks=1, started_at=time.time() - 3600)
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger: None)

    removed = timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), 300, _FakeLogger())

    assert sorted(removed) == sorted([_ORPHAN_UUID, _ORPHAN_UUID_B])
    kinds = [kind for kind, _ in start_locks.log]
    assert kinds == ["acquire", "release", "acquire", "release"]
    assert start_locks.held == set()


def test_the_scrub_skips_a_channel_whose_start_is_in_progress(tmp_path, monkeypatch, start_locks):
    _write_owner(tmp_path / _ORPHAN_UUID, pid=5000, ticks=1, started_at=time.time() - 3600)
    start_locks.held.add(_ORPHAN_UUID)  # a start_buffer for this channel holds the lock
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)
    stopped = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger: stopped.append(state["pid"]))

    assert timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), 300, _FakeLogger()) == []
    assert stopped == []
    assert (tmp_path / _ORPHAN_UUID).is_dir()


def test_the_scrub_releases_the_lock_when_removing_fails(tmp_path, monkeypatch, start_locks):
    _write_owner(tmp_path / _ORPHAN_UUID, pid=5000, ticks=1, started_at=time.time() - 3600)
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger: None)

    def failing(*_a):
        raise OSError("busy")

    # Neither moved aside nor removed in place: not reported, and the lock is still released.
    monkeypatch.setattr(timeshift_buffer_plugin.os, "rename", failing)
    monkeypatch.setattr(timeshift_buffer_plugin.shutil, "rmtree", failing)
    assert timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), 300, _FakeLogger()) == []
    assert start_locks.held == set()
    assert (tmp_path / _ORPHAN_UUID).is_dir()


def test_an_orphan_moved_aside_but_not_removed_is_left_to_the_tombstone_scrub(tmp_path, monkeypatch, start_locks):
    _write_owner(tmp_path / _ORPHAN_UUID, pid=5000, ticks=1, started_at=time.time() - 3600)
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger: None)

    def failing_rmtree(path):
        raise OSError("busy")

    monkeypatch.setattr(timeshift_buffer_plugin.shutil, "rmtree", failing_rmtree)
    assert timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), 300, _FakeLogger()) == [_ORPHAN_UUID]
    assert start_locks.held == set()
    assert [p.name for p in tmp_path.iterdir() if timeshift_buffer_plugin._is_tombstone_name(p.name)]


def test_a_start_that_finishes_while_the_scrub_stops_an_earlier_orphan_is_left_alone(
    tmp_path, monkeypatch, start_locks
):
    """The reproducer from the 2026-10-04 fourth sweep: two orphans (every buffer is one after a Redis
    loss); stopping the first takes seconds, and a start_buffer for the second finishes meanwhile --
    new ffmpeg, new owner file, new Redis state. The stale list used to stop that new ffmpeg and
    delete its directory."""
    pids = {_ORPHAN_UUID: 1001, _ORPHAN_UUID_B: 2000}
    for uuid_, pid in pids.items():
        _write_owner(tmp_path / uuid_, pid=pid, ticks=1, started_at=time.time() - 3600)
    uuid_of_pid = {pid: uuid_ for uuid_, pid in pids.items()}
    tracked = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: tracked.get(uuid))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)
    stopped = []
    started = {}

    def fake_stop(state, logger):
        stopped.append(state["pid"])
        if len(stopped) == 1:
            # ...meanwhile start_buffer for the OTHER channel completes (the scrub's directory order
            # is the filesystem's, so which one is first is not fixed).
            other = _ORPHAN_UUID_B if uuid_of_pid[state["pid"]] == _ORPHAN_UUID else _ORPHAN_UUID
            started["uuid"] = other
            _write_owner(tmp_path / other, pid=3000, ticks=2, started_at=time.time())
            tracked[other] = {"channel_uuid": other, "pid": 3000}

    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", fake_stop)

    removed = timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), 300, _FakeLogger())

    second = started["uuid"]
    first = _ORPHAN_UUID if second == _ORPHAN_UUID_B else _ORPHAN_UUID_B
    assert removed == [first]
    assert stopped == [pids[first]]  # never the new pid 3000, nor the second's old one
    assert (tmp_path / second).is_dir()
    assert timeshift_buffer_plugin._read_owner_file(tmp_path / second)["pid"] == 3000


def test_live_owner_checks_liveness_against_the_recorded_start_ticks(tmp_path, monkeypatch):
    _write_owner(tmp_path, pid=4242, ticks=777, started_at=time.time() - 3600)
    seen = []

    def alive(pid, ticks=None):
        seen.append((pid, ticks))
        return ticks == 777  # alive only as the process that started at tick 777

    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", alive)
    assert timeshift_buffer_plugin._live_owner(tmp_path)["pid"] == 4242
    assert seen == [(4242, 777)]
    # A pid reused by another process (a different start time) is not the owner, and so does not
    # override the directory's own age either.
    _write_owner(tmp_path, pid=4242, ticks=888, started_at=time.time() - 3600)
    assert timeshift_buffer_plugin._live_owner(tmp_path) is None


# ---------------------------------------------------------------------
# The reaper's Redis client and error log (the 2026-10-04 fifth hardening sweep)
# ---------------------------------------------------------------------


class _NStopEvent:
    """Lets the reaper loop run `ticks` ticks, then ends it."""

    def __init__(self, ticks):
        self.ticks_left = ticks

    def is_set(self):
        return self.ticks_left <= 0

    def wait(self, _timeout):
        self.ticks_left -= 1


def test_reaper_loop_survives_a_tick_with_no_redis_client_and_recovers(monkeypatch):
    # The client used to be fetched once at thread start, outside the try: a None (or a connection that
    # later died) then failed every tick for the life of the worker, and the thread never restarted.
    client = _FakeReaperRedisClient()
    answers = iter([None, RuntimeError("redis is down"), client])

    def redis_now():
        answer = next(answers)
        if isinstance(answer, Exception):
            raise answer
        return answer

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", redis_now)
    iter_calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: iter_calls.append(1) or [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])

    timeshift_buffer_plugin._reaper_loop(lambda: {"idle_timeout_seconds": 30}, _FakeLogger(), _NStopEvent(3))

    assert iter_calls == [1]  # the third tick got a client and did the real work


def test_reaper_loop_logs_a_repeating_failure_once_and_reports_recovery(monkeypatch):
    client = _FakeReaperRedisClient()
    outcomes = iter([RuntimeError("down")] * 5 + [client])

    def redis_now():
        outcome = next(outcomes)
        if isinstance(outcome, Exception):
            raise outcome
        return outcome

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", redis_now)
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
    logger = _FakeLogger()

    timeshift_buffer_plugin._reaper_loop(lambda: {"idle_timeout_seconds": 30}, logger, _NStopEvent(6))

    failures = [msg for level, msg in logger.calls if level == "exception"]
    assert len(failures) == 1  # five failing ticks, one traceback
    recovered = [msg for level, msg in logger.calls if level == "info" and "recovered after 4" in msg]
    assert len(recovered) == 1


def test_should_log_reaper_error_is_the_first_then_once_per_interval():
    f = timeshift_buffer_plugin._should_log_reaper_error
    assert f(None, 0.0, 300)
    assert not f(100.0, 399.9, 300)
    assert f(100.0, 400.0, 300)
    assert f(100.0, 10_000.0, 300)
    assert not f(100.0, 100.0, 300)


@pytest.mark.parametrize(
    ("held_by", "leads", "renewed"),
    [(None, True, False), ("me:1.0", True, True), (b"me:1.0", True, True), ("other:2.0", False, False)],
)
def test_claim_reaper_leadership_takes_a_free_lease_renews_its_own_and_leaves_anothers(held_by, leads, renewed):
    client = _FakeReaperRedisClient(leader_value=held_by)
    key, ttl = timeshift_buffer_plugin._REDIS_LEADER_KEY, timeshift_buffer_plugin._REDIS_LEADER_TTL

    assert timeshift_buffer_plugin._claim_reaper_leadership(client, "me:1.0") is leads

    assert client.expire_calls == ([(key, ttl)] if renewed else [])
    assert client.store[key] == (held_by if held_by is not None else "me:1.0")


def test_log_throttle_reset_gives_the_count_it_drops():
    now = [0.0]
    throttle = timeshift_buffer_plugin._LogThrottle(interval=300, clock=lambda: now[0])
    assert throttle.reset() == 0
    assert throttle.check() == (True, 0)
    assert throttle.check() == (False, 0)
    assert throttle.check() == (False, 0)
    assert throttle.reset() == 2
    assert throttle.reset() == 0
    assert throttle.check() == (True, 0)  # logged at once after a reset, inside the interval


# ---------------------------------------------------------------------
# Mutation survivors from the 2026-10-04 fifth hardening sweep
# ---------------------------------------------------------------------


@pytest.mark.parametrize(
    "name,servable",
    [
        ("live.m3u8", True),
        ("seg_00001.ts", True),
        ("seg_0.ts", True),
        ("live.m3u8.tmp", False),  # ffmpeg's real temp name while it rewrites the playlist
        ("seg_.ts", False),
        ("seg_1.ts.bak", False),
        ("xseg_1.ts", False),
        ("seg_1.tsx", False),
        ("seg_a.ts", False),
        ("ffmpeg.log", False),
        ("ffmpeg.owner.json", False),
        ("", False),
    ],
)
def test_is_servable_name(name, servable):
    assert timeshift_buffer_plugin._is_servable_name(name) is servable


def test_proc_start_ticks_needs_the_full_set_of_fields():
    def ticks(text):
        return timeshift_buffer_plugin._parse_proc_pid_stat(text)[1]

    # After the last ")" the fields are state (3) .. starttime (22): 20 fields end exactly at starttime.
    twenty = "1 (ffmpeg) S " + " ".join(str(n) for n in range(4, 22))
    assert len(twenty.rsplit(")", 1)[1].split()) == 19  # one short: no starttime
    assert ticks(twenty) is None
    full = "1 (ffmpeg) S " + " ".join(str(n) for n in range(4, 23))
    assert len(full.rsplit(")", 1)[1].split()) == 20
    assert ticks(full) == 22  # field 22 of the stat line, index 19 after the comm
    assert ticks("garbage with no paren") is None
    assert ticks("1 (x) S " + " ".join(["a"] * 25)) is None  # non-numeric starttime


def test_classify_existing_buffer_stopping_grace_boundary():
    now = 1000.0
    grace = timeshift_buffer_plugin._TEARDOWN_GRACE_SECONDS
    classify = timeshift_buffer_plugin._classify_existing_buffer

    def state(age):
        return {"stopping": True, "stopping_since": now - age}

    # Strictly inside the grace period: still "stopping"; at exactly the period it has lapsed.
    assert classify(state(grace - 0.001), True, now=now) == "stopping"
    assert classify(state(grace), True, now=now) == "stopping"  # alive: a stale marker on a live ffmpeg
    assert classify(state(grace), False, now=now) == "dead"
    assert classify(state(grace - 0.001), False, now=now) == "stopping"


def test_stale_viewers_keeps_a_viewer_exactly_at_the_idle_timeout():
    clock = _FakeMonotonic()
    tracker = timeshift_buffer_plugin._IdleTracker(clock=clock)
    state = {"viewers": ["a"], "viewer_heartbeats": {"a": 5.0}}
    assert timeshift_buffer_plugin._stale_viewers(state, _UUID, 30, tracker) == {}
    clock.now += 30.0
    assert timeshift_buffer_plugin._stale_viewers(state, _UUID, 30, tracker) == {}  # exactly 30 s old: kept
    clock.now += 0.1
    assert timeshift_buffer_plugin._stale_viewers(state, _UUID, 30, tracker) == {"a": 5.0}  # just past it


def test_an_orphan_exactly_at_the_minimum_age_is_one(tmp_path, monkeypatch):
    orphan = tmp_path / _ORPHAN_UUID
    orphan.mkdir()
    now = 10_000.0
    os.utime(orphan, (now - 300, now - 300))
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    assert timeshift_buffer_plugin._is_untracked_orphan(orphan, 300, now) is True
    assert timeshift_buffer_plugin._is_untracked_orphan(orphan, 300, now - 0.5) is False


# ---------------------------------------------------------------------
# Mutation survivors from the 2026-10-04 sixth hardening sweep
# ---------------------------------------------------------------------


def test_run_stop_buffer_leaves_other_viewers_to_the_reaper_even_when_their_stamps_look_old(monkeypatch, tmp_path):
    """stop_buffer removes only the viewer that is stopping. Another viewer whose stamp is far behind the shared clock
    (a crashed viewer, or every viewer after a host clock step) is not judged here: a request worker can only subtract
    two stamps, and the reaper, which ages them on a monotonic clock, decides (the old version pruned them in this
    request, so a clock step dropped viewers that were still watching)."""
    now = time.time()
    state = {"channel_uuid": _UUID, "viewers": ["A", "B"], "viewer_heartbeats": {"A": now, "B": now - 1000}}
    written = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: written.update(s))
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_cas_buffer_state", lambda uuid, expected, updated: written.update(updated) or True
    )
    teardown_calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardown_calls.append(s))

    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "A"}, {}, tmp_path)

    assert result == {
        "status": "ok",
        "message": "viewer removed; buffer still active for other viewers",
        "remaining_viewers": 1,
    }
    assert teardown_calls == []
    assert written["viewers"] == ["B"]
    assert written["viewer_heartbeats"] == {"B": now - 1000}


def test_a_stale_config_teardown_does_not_retake_the_start_lock_it_already_holds(monkeypatch, start_locks):
    """_start_buffer_locked() runs inside the channel's start lock. If the state has vanished by the time it
    tears a stale-config buffer down, the teardown must still stop that ffmpeg and remove its (old
    storage_path) files -- taking the lock again would find it held and skip both, leaking the process."""
    existing = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0, "http_port": 1111, "storage_path": "/old"}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: existing)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_update_buffer_state", lambda uuid, fn, initial=None: ("absent", None)
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    steps = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda s, logger: steps.append("stop"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda s, logger: steps.append("remove"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_delete_buffer_state", lambda uuid: steps.append("delete"))

    def stop_here(*a, **k):
        raise RuntimeError("fresh start reached")

    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", stop_here)
    start_locks.held.add(_UUID)  # the lock _start_buffer() holds around this call

    with contextlib.suppress(RuntimeError):
        timeshift_buffer_plugin.Plugin()._start_buffer_locked(
            _UUID, "token-" + _UUID, {}, {"http_port": 9192, "storage_path": "/new"}, _FakeLogger()
        )

    assert steps == ["stop", "remove", "delete"]
    # never tried to take the channel's lock again (the global start-slot lock is a different lock, and is taken
    # for the fresh start that follows)
    slot = timeshift_buffer_plugin._START_SLOT_LOCK_ID
    assert [kind for kind, uuid in start_locks.log if kind != "busy" and uuid != slot] == []


def test_reaper_loop_reports_a_new_failure_after_a_recovery(monkeypatch):
    # fail, recover, fail again within the log interval: the second failure is a new incident and
    # gets its own traceback rather than being swallowed by the first one's suppression window.
    client = _FakeReaperRedisClient()
    outcomes = iter([RuntimeError("down"), client, RuntimeError("down again")])

    def redis_now():
        outcome = next(outcomes)
        if isinstance(outcome, Exception):
            raise outcome
        return outcome

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", redis_now)
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
    logger = _FakeLogger()

    timeshift_buffer_plugin._reaper_loop(lambda: {"idle_timeout_seconds": 30}, logger, _NStopEvent(3))

    assert len([m for level, m in logger.calls if level == "exception"]) == 2


def test_build_ffmpeg_command_never_reads_stdin():
    cmd = timeshift_buffer_plugin._build_ffmpeg_command(
        "http://127.0.0.1:9191/proxy/ts/stream/x", None, 2, Path("/tmp/p/live.m3u8"), 30, "seg_%05d.ts"
    )
    # A backgrounded ffmpeg that reads the terminal can be suspended by SIGTTIN.
    assert "-nostdin" in cmd
    assert cmd.index("-nostdin") < cmd.index("-i")


# ---------------------------------------------------------------------
# The atomic start-lock release (the 2026-10-04 seventh hardening sweep)
# ---------------------------------------------------------------------


class _ScriptingLockClient(_FakeReaperRedisClient):
    """A fake Redis whose eval() runs the compare-and-delete the release script does, and which counts
    plain get()/delete() calls so a test can tell the atomic path from the two-step one."""

    def __init__(self):
        super().__init__()
        self.get_calls = 0
        self.delete_calls = 0
        self.scripts = []

    def get(self, key):
        self.get_calls += 1
        return super().get(key)

    def delete(self, key):
        self.delete_calls += 1
        super().delete(key)

    def eval(self, script, numkeys, *args):
        self.scripts.append(script)
        key, token = args
        if self.store.get(key) == token:
            self.store.pop(key)
            return 1
        return 0


def test_release_start_buffer_lock_is_one_atomic_script_when_redis_allows_it(monkeypatch):
    client = _ScriptingLockClient()
    key = timeshift_buffer_plugin._start_buffer_lock_key(_UUID)
    client.store[key] = "mine"
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)

    timeshift_buffer_plugin._release_start_buffer_lock(_UUID, "mine")

    assert key not in client.store
    assert len(client.scripts) == 1
    assert (client.get_calls, client.delete_calls) == (0, 0)  # no GET-then-DEL window


def test_release_start_buffer_lock_never_removes_someone_elses_lock_by_script(monkeypatch):
    client = _ScriptingLockClient()
    key = timeshift_buffer_plugin._start_buffer_lock_key(_UUID)
    client.store[key] = "the-next-holder"
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)

    timeshift_buffer_plugin._release_start_buffer_lock(_UUID, "mine")

    assert client.store[key] == "the-next-holder"


def test_release_start_buffer_lock_falls_back_when_redis_refuses_scripts(monkeypatch):
    class ResponseError(Exception):
        pass

    class _NoScripts(_FakeReaperRedisClient):
        def eval(self, *args):
            raise ResponseError("unknown command 'eval'")

    client = _NoScripts()
    key = timeshift_buffer_plugin._start_buffer_lock_key(_UUID)
    client.store[key] = "mine"
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)

    timeshift_buffer_plugin._release_start_buffer_lock(_UUID, "mine")
    assert key not in client.store

    client.store[key] = "other"
    timeshift_buffer_plugin._release_start_buffer_lock(_UUID, "mine")
    assert client.store[key] == "other"


def test_release_start_buffer_lock_propagates_a_connection_error(monkeypatch):
    class _Down(_FakeReaperRedisClient):
        def eval(self, *args):
            raise ConnectionError("redis is down")

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _Down())
    with pytest.raises(ConnectionError):
        timeshift_buffer_plugin._release_start_buffer_lock(_UUID, "mine")


# ---------------------------------------------------------------------
# _get_live_manifest / _parse_live_playlist_lines mutation survivors (the 2026-10-04 seventh sweep)
# ---------------------------------------------------------------------


def test_the_newest_segments_size_is_remembered_when_it_is_re_sampled_on_the_fast_path(tmp_path):
    """The documented "Packet corrupt" incident: the newest segment first sampled before it was fully
    flushed. The fast path (playlist unchanged) re-stats it and must UPDATE the cache, or the next
    segment's arrival makes it a non-newest entry reused at its stale, too-small size."""
    channel_dir = tmp_path / _UUID
    state = _make_state(tmp_path)
    _write_playlist(channel_dir, 0, [("seg0.ts", b"a" * 10, "2.0"), ("seg1.ts", b"b" * 5, "2.0")])
    first = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert [s["byte_size"] for s in first["segments"]] == [10, 5]

    (channel_dir / "seg1.ts").write_bytes(b"b" * 50)  # finished flushing; the playlist is untouched
    second = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())  # the fast path
    assert [s["byte_size"] for s in second["segments"]] == [10, 50]

    _write_playlist(
        channel_dir, 0, [("seg0.ts", b"a" * 10, "2.0"), ("seg1.ts", b"b" * 50, "2.0"), ("seg2.ts", b"c", "2.0")]
    )
    third = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert [s["byte_size"] for s in third["segments"]] == [10, 50, 1]  # seg1 reused at 50, not 5


def test_a_state_with_no_access_token_never_trusts_the_manifest_cache(tmp_path):
    channel_dir = tmp_path / _UUID
    state = _make_state(tmp_path, access_token=None)
    _write_playlist(channel_dir, 0, [("seg0.ts", b"a" * 10, "2.0"), ("seg1.ts", b"b" * 5, "2.0")])
    playlist = channel_dir / "live.m3u8"
    stat = playlist.stat()
    timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())

    (channel_dir / "seg0.ts").write_bytes(b"a" * 99)  # a different instance's file under the same names
    os.utime(playlist, ns=(stat.st_atime_ns, stat.st_mtime_ns))  # playlist looks unchanged

    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert manifest["segments"][0]["byte_size"] == 99  # re-stat'd, not served from the cache


def test_a_reused_sequence_under_a_different_filename_is_re_stated(tmp_path):
    channel_dir = tmp_path / _UUID
    state = _make_state(tmp_path)
    _write_playlist(channel_dir, 0, [("seg0.ts", b"a" * 10, "2.0"), ("seg1.ts", b"b" * 5, "2.0")])
    timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())

    _write_playlist(channel_dir, 0, [("other0.ts", b"x" * 77, "2.0"), ("seg1.ts", b"b" * 5, "2.0")])
    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())

    assert [(s["filename"], s["byte_size"]) for s in manifest["segments"]] == [("other0.ts", 77), ("seg1.ts", 5)]


def test_ended_is_false_for_a_state_with_no_pid_and_liveness_uses_the_start_ticks(tmp_path, monkeypatch):
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, 0, [("seg0.ts", b"a" * 10, "2.0")])
    seen = []

    def alive(pid, ticks=None):
        seen.append((pid, ticks))
        return ticks == 111  # only the ffmpeg that started at tick 111 is "alive"

    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", alive)
    no_pid = _make_state(tmp_path, pid=None)
    assert timeshift_buffer_plugin._get_live_manifest(no_pid, _FakeLogger())["ended"] is False
    assert seen == []  # nothing to check without a pid

    live_state = dict(_make_state(tmp_path, pid=4242), pid_start_ticks=111)
    assert timeshift_buffer_plugin._get_live_manifest(live_state, _FakeLogger())["ended"] is False
    recycled = dict(_make_state(tmp_path, pid=4242), pid_start_ticks=222)  # the pid now belongs to another process
    assert timeshift_buffer_plugin._get_live_manifest(recycled, _FakeLogger())["ended"] is True
    assert (4242, 111) in seen and (4242, 222) in seen


def test_a_recycled_pid_with_no_playlist_is_a_failed_buffer(tmp_path, monkeypatch):
    (tmp_path / _UUID).mkdir()
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: ticks == 111)
    recycled = dict(_make_state(tmp_path, pid=4242), pid_start_ticks=222)
    with pytest.raises(timeshift_buffer_plugin.BufferFailedError):
        timeshift_buffer_plugin._get_live_manifest(recycled, _FakeLogger())
    still_ours = dict(_make_state(tmp_path, pid=4242), pid_start_ticks=111)
    with pytest.raises(RuntimeError) as exc_info:
        timeshift_buffer_plugin._get_live_manifest(still_ours, _FakeLogger())
    assert not isinstance(exc_info.value, timeshift_buffer_plugin.BufferFailedError)


def test_parse_live_playlist_lines_takes_the_first_media_sequence_and_strips_filenames():
    lines = [
        "#EXTM3U",
        "#EXT-X-MEDIA-SEQUENCE:7",
        "#EXT-X-MEDIA-SEQUENCE:900",
        "#EXTINF:2.0,",
        "seg7.ts   ",
        "#EXTINF:2.0,",
        "seg8.ts",
    ]
    media_sequence, parsed = timeshift_buffer_plugin._parse_live_playlist_lines(lines)
    assert media_sequence == 7
    assert parsed == [(7, "seg7.ts", 2000), (8, "seg8.ts", 2000)]


# ---------------------------------------------------------------------
# The eighth hardening sweep's Python findings and surviving mutations
# ---------------------------------------------------------------------


def test_a_wall_clock_step_does_not_disturb_the_sigterm_deadline(monkeypatch):
    """The 2 s SIGTERM grace runs on the monotonic clock: an NTP step of the wall clock (here a jump of a
    day forward, which used to SIGKILL at once) must not matter to a process that exits promptly."""
    calls = []

    def fake_killpg(pid, sig):
        calls.append((pid, sig))
        if sig == 0:
            raise ProcessLookupError

    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", fake_killpg)
    wall = iter([0.0, 86400.0, 86400.0, 86400.0])
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: next(wall, 86400.0))

    timeshift_buffer_plugin._stop_ffmpeg({"pid": 1234}, _FakeLogger())

    assert calls == [(1234, timeshift_buffer_plugin.signal.SIGTERM), (1234, 0)]  # no SIGKILL


def test_stop_ffmpeg_gives_a_slow_process_the_full_two_second_grace(monkeypatch):
    """A process that is still alive 1.5 s after SIGTERM and gone by 1.7 s is never SIGKILLed: the
    escalation deadline is 2 s, not shorter."""
    calls = []
    clock = {"now": 0.0}
    monkeypatch.setattr(timeshift_buffer_plugin.time, "monotonic", lambda: clock["now"])
    monkeypatch.setattr(timeshift_buffer_plugin.time, "sleep", lambda s: clock.__setitem__("now", clock["now"] + s))
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: calls.append((pid, sig)))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: clock["now"] < 1.7)

    timeshift_buffer_plugin._stop_ffmpeg({"pid": 1234}, _FakeLogger())

    assert calls == [(1234, timeshift_buffer_plugin.signal.SIGTERM)]


def test_a_subclass_of_response_error_still_falls_back_for_the_lock_release_and_the_cas(monkeypatch):
    # An ACL without @scripting answers NOPERM, which redis-py raises as NoPermissionError, a SUBCLASS of
    # ResponseError: matching the class name exactly re-raised it.
    class ResponseError(Exception):
        pass

    class NoPermissionError(ResponseError):
        pass

    class _Denied(_FakeReaperRedisClient):
        def eval(self, *args):
            raise NoPermissionError("NOPERM this user has no permissions to run the 'eval' command")

    assert timeshift_buffer_plugin._is_redis_response_error(NoPermissionError("x"))
    assert timeshift_buffer_plugin._is_redis_response_error(ResponseError("x"))
    assert not timeshift_buffer_plugin._is_redis_response_error(ConnectionError("x"))
    assert not timeshift_buffer_plugin._is_redis_response_error(ValueError("x"))

    client = _Denied()
    key = timeshift_buffer_plugin._start_buffer_lock_key(_UUID)
    client.store[key] = "mine"
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    timeshift_buffer_plugin._release_start_buffer_lock(_UUID, "mine")  # must not raise
    assert key not in client.store


def test_int_setting_tolerates_non_numeric_values_and_an_infinite_float():
    f = timeshift_buffer_plugin._int_setting
    assert f({"k": None}, "k", 5) == 5
    assert f({"k": []}, "k", 5) == 5
    assert f({"k": {}}, "k", 5) == 5
    assert f({"k": ""}, "k", 5) == 5
    assert f({"k": float("inf")}, "k", 5) == 5  # int(inf) raises OverflowError
    assert f({"k": float("nan")}, "k", 5) == 5
    assert f({"k": "7"}, "k", 5) == 7


def test_a_scope_id_in_client_ip_is_rejected_on_its_own():
    # "%" alone, with no CRLF, must be refused by the "%" guard itself (an IPv6 zone is never a remote
    # client's attribution address).
    for value in ("fe80::1%eth0", "fe80::1%1", "::1%"):
        assert timeshift_buffer_plugin._stream_attribution_headers({"client_ip": value}, _FakeLogger()) is None


def test_build_ffmpeg_command_pins_the_log_level():
    cmd = timeshift_buffer_plugin._build_ffmpeg_command(
        "http://127.0.0.1:9191/proxy/ts/stream/x", None, 2, Path("/tmp/p/live.m3u8"), 30, "seg_%05d.ts"
    )
    i = cmd.index("-loglevel")
    assert cmd[i + 1] == "warning"


@pytest.mark.parametrize(
    "state,zombie",
    [("Z", True), ("S", False), ("R", False), ("D", False), ("X", False), ("T", False)],
)
def test_is_process_alive_takes_only_state_z_for_a_zombie(monkeypatch, state, zombie):
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: None)
    monkeypatch.setattr(timeshift_buffer_plugin.os, "waitpid", lambda pid, flags: (0, 0))
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: f"123 (ffmpeg) {state} 1 2 3")
    assert timeshift_buffer_plugin._is_process_alive(123) is not zombie


# ---------------------------------------------------------------------
# Mutation survivors from the 2026-10-04 ninth hardening sweep
# ---------------------------------------------------------------------


def test_an_untracked_teardown_leaves_a_buffer_restarted_with_the_same_pid_alone(monkeypatch):
    # A restarted buffer can be handed a recycled pid: only pid AND started_at together identify the
    # instance, so the same pid with a different start time is a NEW buffer that owns the directory.
    old = {"channel_uuid": "abc", "pid": 4242, "started_at": 100.0}
    restarted = {"channel_uuid": "abc", "pid": 4242, "started_at": 200.0}
    monkeypatch.setattr(timeshift_buffer_plugin, "_acquire_start_buffer_lock", lambda uuid: "token")
    monkeypatch.setattr(timeshift_buffer_plugin, "_release_start_buffer_lock", lambda uuid, token: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: restarted)
    stopped = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda s, logger: stopped.append(s))
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda s, logger: stopped.append("files"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_delete_buffer_state", lambda uuid: stopped.append("state"))

    assert timeshift_buffer_plugin._teardown_untracked_buffer(old, _FakeLogger()) is False
    assert stopped == []

    # The very same instance is torn down.
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(old))
    assert timeshift_buffer_plugin._teardown_untracked_buffer(old, _FakeLogger()) is True
    assert stopped == [old, "files", "state"]


def test_a_directory_with_an_old_mtime_but_a_freshly_started_owner_is_not_an_orphan(tmp_path, monkeypatch):
    # The owner's start time, not the directory's age, decides while its ffmpeg is alive: taking the
    # older of the two would reap a buffer in the window between spawning ffmpeg and saving its state.
    directory = tmp_path / _ORPHAN_UUID
    _write_owner(directory, started_at=time.time() - 5)
    long_ago = time.time() - 10_000
    os.utime(directory, (long_ago, long_ago))
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)

    assert timeshift_buffer_plugin._is_untracked_orphan(directory, 300, time.time()) is False
    assert timeshift_buffer_plugin._find_orphaned_channel_dirs(str(tmp_path), min_age_seconds=300) == []


# ---------------------------------------------------------------------
# The 2026-10-05 tenth hardening sweep
# ---------------------------------------------------------------------


def test_the_manual_test_button_prints_the_playlist_url_with_the_buffers_token(monkeypatch, tmp_path):
    """The file server answers 403 without ?token=, and the Plugins page shows only the message, so a
    manual check following the README always failed. The button calls with empty params."""
    existing = {
        "channel_uuid": _UUID,
        "pid": 1,
        "http_port": 9192,
        "playlist_route": f"/{_UUID}/live.m3u8",
        "access_token": "tok123",
        "viewers": [],
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(existing))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: None)

    result, _logger = _run(monkeypatch, "start_buffer", {}, {"test_channel_uuid": _UUID}, tmp_path)

    assert result["status"] == "ok"
    assert f":9192/{_UUID}/live.m3u8?token=tok123" in result["message"]


def test_an_api_caller_never_gets_the_token_in_the_message(monkeypatch, tmp_path):
    # The addon gets the token as a field and its message is logged.
    existing = {
        "channel_uuid": _UUID,
        "pid": 1,
        "http_port": 9192,
        "playlist_route": f"/{_UUID}/live.m3u8",
        "access_token": "tok123",
        "viewers": [],
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(existing))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: None)

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {}, tmp_path)

    assert result["access_token"] == "tok123"
    assert "tok123" not in result["message"]


def test_a_freshly_started_manual_buffer_also_prints_the_url(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    new_state = {"channel_uuid": _UUID, "pid": 5555, "http_port": 9192, "playlist_route": f"/{_UUID}/live.m3u8"}
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: dict(new_state))
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: saved.update(state))

    result, _logger = _run(monkeypatch, "start_buffer", {}, {"test_channel_uuid": _UUID}, tmp_path)

    assert result["already_running"] is False
    assert f"?token={saved['access_token']}" in result["message"]
    assert result["access_token"] == saved["access_token"]


def test_parse_proc_pid_stat_with_nothing_after_the_command_name():
    assert timeshift_buffer_plugin._parse_proc_pid_stat("123 (ffmpeg)")[0] is None
    assert timeshift_buffer_plugin._parse_proc_pid_stat("123 (ffmpeg) Z 1")[0] == "Z"


def test_a_regular_file_named_like_a_channel_is_not_an_orphan_directory(tmp_path, monkeypatch):
    path = tmp_path / _ORPHAN_UUID
    path.write_text("not a directory")
    long_ago = time.time() - 10_000
    os.utime(path, (long_ago, long_ago))
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    assert timeshift_buffer_plugin._is_untracked_orphan(path, 300, time.time()) is False


def test_a_candidate_whose_stat_fails_is_not_an_orphan(monkeypatch):
    class _Vanished:
        name = _ORPHAN_UUID

        def is_dir(self):
            return True

        def stat(self):
            raise OSError("gone")

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    assert timeshift_buffer_plugin._is_untracked_orphan(_Vanished(), 300, time.time()) is False


# ---------------------------------------------------------------------
# The 2026-10-05 twelfth hardening sweep
# ---------------------------------------------------------------------


def test_the_manifest_cache_is_bounded_and_keeps_the_most_recently_used_channels(tmp_path, monkeypatch):
    limit = timeshift_buffer_plugin._MANIFEST_CACHE_MAX_ENTRIES
    uuids = [f"00000000-0000-4000-8000-{i:012d}" for i in range(limit + 3)]
    for uuid in uuids:
        _write_playlist(tmp_path / uuid, media_sequence=0, segments=[("seg0.ts", b"x" * 10, "2.0")])
        timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path, channel_uuid=uuid), _FakeLogger())
    cache = timeshift_buffer_plugin._manifest_cache
    assert len(cache) == limit
    assert list(cache) == uuids[-limit:]  # the three least recently used were dropped

    # An evicted channel rebuilds correctly on its next call, and becomes the most recently used.
    manifest = timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path, channel_uuid=uuids[0]), _FakeLogger())
    assert manifest["segments"][0]["byte_size"] == 10
    assert list(cache)[-1] == uuids[0]
    assert len(cache) == limit
    # Touching an entry that is already cached moves it to the end instead of evicting another.
    timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path, channel_uuid=uuids[-2]), _FakeLogger())
    assert len(cache) == limit


def test_remembering_a_cached_channel_again_makes_it_the_most_recently_used(monkeypatch):
    # Least recently used, not first in: without the pop before the insert a channel in active use kept its
    # original slot and was the first to go (nothing failed -- it only rebuilt its manifest every time).
    monkeypatch.setattr(timeshift_buffer_plugin, "_manifest_cache", {})
    monkeypatch.setattr(timeshift_buffer_plugin, "_MANIFEST_CACHE_MAX_ENTRIES", 3)
    remember = timeshift_buffer_plugin._remember_manifest
    for key in ("a", "b", "c"):
        remember(key, {"n": 0})
    remember("a", {"n": 1})
    assert list(timeshift_buffer_plugin._manifest_cache) == ["b", "c", "a"]
    assert timeshift_buffer_plugin._manifest_cache["a"] == {"n": 1}  # the new entry replaced the old
    remember("d", {"n": 0})
    assert list(timeshift_buffer_plugin._manifest_cache) == ["c", "a", "d"]  # "b", not the one just reused, went


def test_a_playlist_rewritten_to_the_same_size_with_a_new_mtime_is_reparsed(tmp_path):
    # ffmpeg's sliding window makes a same-size rewrite the normal case, so the mtime is what has to
    # tell the cache the list changed.
    channel_dir = tmp_path / _UUID
    _write_playlist(
        channel_dir, media_sequence=0, segments=[("seg0.ts", b"a" * 10, "2.0"), ("seg1.ts", b"b" * 20, "2.0")]
    )
    state = _make_state(tmp_path)
    first = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert [s["filename"] for s in first["segments"]] == ["seg0.ts", "seg1.ts"]

    playlist = channel_dir / "live.m3u8"
    old_size = playlist.stat().st_size
    (channel_dir / "seg2.ts").write_bytes(b"c" * 30)
    playlist.write_text("#EXT-X-MEDIA-SEQUENCE:1\n#EXTINF:2.0,\nseg1.ts\n#EXTINF:2.0,\nseg2.ts\n")
    assert playlist.stat().st_size == old_size
    later = playlist.stat().st_mtime_ns + 5_000_000_000
    os.utime(playlist, ns=(later, later))

    second = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert [s["filename"] for s in second["segments"]] == ["seg1.ts", "seg2.ts"]
    assert second["media_sequence"] == 1


def test_a_listed_segment_that_is_gone_does_not_drop_the_ones_after_it(tmp_path):
    channel_dir = tmp_path / _UUID
    _write_playlist(
        channel_dir,
        media_sequence=10,
        segments=[("seg1.ts", b"a" * 10, "2.0"), ("seg2.ts", b"b" * 10, "2.0"), ("seg3.ts", b"c" * 10, "2.0")],
    )
    (channel_dir / "seg2.ts").unlink()
    manifest = timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path), _FakeLogger())
    assert [(s["filename"], s["sequence"]) for s in manifest["segments"]] == [("seg1.ts", 10), ("seg3.ts", 12)]


def test_a_trailing_extinf_with_no_uri_after_it_yields_no_entry_and_no_error():
    media_sequence, entries = timeshift_buffer_plugin._parse_live_playlist_lines(
        ["#EXT-X-MEDIA-SEQUENCE:3", "#EXTINF:2.0,", "seg3.ts", "#EXTINF:2.0,"]
    )
    assert media_sequence == 3
    assert [e[1] for e in entries] == ["seg3.ts"]


def test_stop_buffer_reports_a_contended_state_write_as_retryable(monkeypatch, tmp_path):
    state = {"channel_uuid": _UUID, "viewers": ["v1", "v2"], "viewer_heartbeats": {}}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_update_buffer_state", lambda uuid, mutate, initial=None: ("contended", None)
    )
    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)
    assert result["status"] == "error"
    assert result["retryable"] is True


# ---------------------------------------------------------------------
# max_concurrent_buffers across channels (the global start-slot lock)
# ---------------------------------------------------------------------


def test_run_start_buffer_refuses_when_another_start_holds_the_slot_lock(monkeypatch, tmp_path):
    """The count of running buffers and the registration of a new one are one step: a start for a different
    channel that finds the slot lock taken answers retryable, before counting or spawning anything."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    spawned = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: spawned.append(1))
    counted = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: counted.append(1) or [])

    def acquire(channel_uuid):
        return None if channel_uuid == timeshift_buffer_plugin._START_SLOT_LOCK_ID else "tok"

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {}, tmp_path, acquire_lock=acquire)

    assert result["status"] == "error"
    assert result["retryable"] is True
    assert spawned == [] and counted == []


def test_run_start_buffer_releases_the_slot_lock_on_every_path(monkeypatch, tmp_path):
    for outcome in ("at_max", "no_ffmpeg", "boom"):
        released = []
        monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
        monkeypatch.setattr(
            timeshift_buffer_plugin,
            "_list_buffer_keys",
            lambda outcome=outcome: ["k"] * (9 if outcome == "at_max" else 0),
        )

        def start(*a, outcome=outcome, **k):
            raise FileNotFoundError() if outcome == "no_ffmpeg" else RuntimeError("boom")

        monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", start)
        _run(
            monkeypatch,
            "start_buffer",
            {"channel_uuid": _UUID},
            {},
            tmp_path,
            acquire_lock=lambda channel_uuid: "t",
            release_lock=lambda channel_uuid, token, released=released: released.append(channel_uuid),
        )
        assert timeshift_buffer_plugin._START_SLOT_LOCK_ID in released, outcome


def test_start_slot_lock_id_cannot_be_a_channel_uuid():
    # _channel_dir() validates uuids, so the reserved name can never collide with a real channel's own lock key.
    with pytest.raises(ValueError):
        timeshift_buffer_plugin._channel_dir("/data/timeshift", timeshift_buffer_plugin._START_SLOT_LOCK_ID)


# ---------------------------------------------------------------------
# _cap_ffmpeg_log
# ---------------------------------------------------------------------


def test_cap_ffmpeg_log_leaves_a_small_log_alone(tmp_path):
    log = tmp_path / "ffmpeg.log"
    log.write_bytes(b"line one\nline two\n")
    assert timeshift_buffer_plugin._cap_ffmpeg_log(tmp_path, max_bytes=1000, keep_bytes=100) is False
    assert log.read_bytes() == b"line one\nline two\n"


def test_cap_ffmpeg_log_exactly_at_the_cap_is_not_trimmed(tmp_path):
    (tmp_path / "ffmpeg.log").write_bytes(b"x" * 1000)
    assert timeshift_buffer_plugin._cap_ffmpeg_log(tmp_path, max_bytes=1000, keep_bytes=100) is False
    (tmp_path / "ffmpeg.log").write_bytes(b"x" * 1001)
    assert timeshift_buffer_plugin._cap_ffmpeg_log(tmp_path, max_bytes=1000, keep_bytes=100) is True


def test_cap_ffmpeg_log_keeps_the_last_whole_lines_and_a_marker(tmp_path):
    log = tmp_path / "ffmpeg.log"
    lines = [b"warning number %05d\n" % i for i in range(200)]
    log.write_bytes(b"".join(lines))
    assert timeshift_buffer_plugin._cap_ffmpeg_log(tmp_path, max_bytes=1000, keep_bytes=100) is True
    data = log.read_bytes()
    assert data.startswith(b"[timeshift_buffer: ffmpeg.log exceeded 1000 bytes")
    body = data.split(b"\n", 1)[1]
    assert body.endswith(lines[-1])
    assert all(line in lines for line in body.splitlines(keepends=True))  # only whole original lines
    assert len(body) <= 100


def test_cap_ffmpeg_log_keeps_writing_at_the_end_for_a_writer_that_holds_the_file_open(tmp_path):
    log = tmp_path / "ffmpeg.log"
    with open(log, "ab") as writer:  # what ffmpeg's stdout is: O_APPEND
        writer.write(b"y" * 5000 + b"\n")
        writer.flush()
        assert timeshift_buffer_plugin._cap_ffmpeg_log(tmp_path, max_bytes=1000, keep_bytes=100) is True
        writer.write(b"after the trim\n")
        writer.flush()
    data = log.read_bytes()
    assert data.endswith(b"after the trim\n")
    assert b"\x00" not in data  # no sparse hole where the old offset would have landed


def test_cap_ffmpeg_log_ignores_a_missing_log_and_a_missing_directory(tmp_path):
    assert timeshift_buffer_plugin._cap_ffmpeg_log(tmp_path) is False
    assert timeshift_buffer_plugin._cap_ffmpeg_log(tmp_path / "nope") is False


def test_reaper_loop_trims_the_ffmpeg_log_of_each_tracked_buffer(monkeypatch, tmp_path):
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1000.0)
    state = {"channel_uuid": _UUID, "last_heartbeat": 999}
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [state])
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
    capped = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_cap_ffmpeg_log", lambda channel_dir: capped.append(channel_dir))

    settings_getter = lambda: {"idle_timeout_seconds": 30, "storage_path": str(tmp_path)}  # noqa: E731
    timeshift_buffer_plugin._reaper_loop(settings_getter, _FakeLogger(), _OneShotStopEvent())

    assert capped == [timeshift_buffer_plugin._channel_dir(str(tmp_path), _UUID)]


def test_reaper_loop_survives_a_state_with_an_unusable_uuid_when_trimming(monkeypatch, tmp_path):
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1000.0)
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_iter_buffer_states", lambda: [{"channel_uuid": "../x", "last_heartbeat": 999}]
    )
    scrubbed = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: scrubbed.append(1) or [])

    settings_getter = lambda: {"idle_timeout_seconds": 30, "storage_path": str(tmp_path)}  # noqa: E731
    timeshift_buffer_plugin._reaper_loop(settings_getter, _FakeLogger(), _OneShotStopEvent())

    assert scrubbed == [1]  # the tick went on to its scrub


def test_a_start_for_another_channel_during_a_start_cannot_pass_the_count(monkeypatch, tmp_path, start_locks):
    """max_concurrent_buffers = 1 with two different channels starting at once: while the first is between its
    count and its state write, the second must be told to retry rather than count the same (empty) set and
    spawn too. Before the global slot lock both saw room."""
    registered = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: list(registered))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: registered.append(uuid))
    inner = []

    def start_ffmpeg(channel_uuid, params, settings, logger, still_held=None):
        if channel_uuid == _UUID:  # the first start is mid-spawn: a second channel's start arrives now
            inner.append(
                _run(
                    monkeypatch,
                    "start_buffer",
                    {"channel_uuid": _OTHER_UUID},
                    {"max_concurrent_buffers": 1},
                    tmp_path,
                    acquire_lock=start_locks.acquire,
                    release_lock=start_locks.release,
                )[0]
            )
        return {"http_port": 1, "playlist_route": "/x", "pid": 1}

    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", start_ffmpeg)

    first, _logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _UUID},
        {"max_concurrent_buffers": 1},
        tmp_path,
        acquire_lock=start_locks.acquire,
        release_lock=start_locks.release,
    )

    assert first["status"] == "ok"
    assert inner[0]["status"] == "error" and inner[0]["retryable"] is True
    assert registered == [_UUID]
    assert start_locks.held == set()  # everything released

    # once the first is registered, the same call is refused on the count itself, not as a lock miss
    again, _logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _OTHER_UUID},
        {"max_concurrent_buffers": 1},
        tmp_path,
        acquire_lock=start_locks.acquire,
        release_lock=start_locks.release,
    )
    assert again["status"] == "error" and "retryable" not in again and "max_concurrent_buffers" in again["message"]


# ---------------------------------------------------------------------
# _shared_now: cross-worker timestamps are Redis's clock, not each host's wall clock
# ---------------------------------------------------------------------


class _TimedFakeRedis(_FakeReaperRedisClient):
    def __init__(self, now, **kwargs):
        super().__init__(**kwargs)
        self.now = now

    def time(self):
        return (int(self.now), int((self.now % 1) * 1_000_000))


def test_shared_now_reads_redis_time(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _TimedFakeRedis(1234.5))
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 9999.0)
    assert timeshift_buffer_plugin._shared_now() == pytest.approx(1234.5)


def test_shared_now_falls_back_to_the_wall_clock_when_redis_cannot_say(monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 777.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: None)
    assert timeshift_buffer_plugin._shared_now() == 777.0
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _FakeReaperRedisClient())  # no TIME command
    assert timeshift_buffer_plugin._shared_now() == 777.0

    def broken():
        raise RuntimeError("redis is down")

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", broken)
    assert timeshift_buffer_plugin._shared_now() == 777.0

    class _TimeFails(_FakeReaperRedisClient):
        def time(self):
            raise ConnectionError("gone")

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _TimeFails())
    assert timeshift_buffer_plugin._shared_now() == 777.0


# -- the shared clock carried forward between readings (_shared_clock_reading(), 2026-11-22 refactoring sweep) --

_reading = timeshift_buffer_plugin._shared_clock_reading


def test_shared_clock_reading_carries_a_reading_forward_on_the_monotonic_clock():
    client = object()
    assert _reading((client, 1_000.0, 50.0), client, 50.0, 5.0) == pytest.approx(1_000.0)
    assert _reading((client, 1_000.0, 50.0), client, 54.9, 5.0) == pytest.approx(1_004.9)


def test_shared_clock_reading_asks_again_when_it_must():
    client = object()
    assert _reading(None, client, 50.0, 5.0) is None  # nothing read yet
    assert _reading((client, 1_000.0, 50.0), client, 55.0, 5.0) is None  # the reading is resync_seconds old
    assert _reading((client, 1_000.0, 50.0), client, 49.9, 5.0) is None  # a monotonic clock that went back
    assert _reading((client, 1_000.0, 50.0), object(), 51.0, 5.0) is None  # another client, maybe another server


class _CountingClock(_FakeReaperRedisClient):
    def __init__(self, now):
        super().__init__()
        self.now = now
        self.time_calls = 0

    def time(self):
        self.time_calls += 1
        return (int(self.now), int(round((self.now % 1) * 1_000_000)))


def test_shared_now_asks_redis_once_per_resync_interval(monkeypatch):
    client = _CountingClock(10_000.0)
    monotonic = [500.0]
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "monotonic", lambda: monotonic[0])
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1.0)  # never consulted while Redis answers
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_clock_sync", None)
    interval = timeshift_buffer_plugin._SHARED_CLOCK_RESYNC_SECONDS

    assert timeshift_buffer_plugin._shared_now() == pytest.approx(10_000.0)
    client.now = 99_999.0  # the Redis host's clock is stepped: not seen until the next reading
    monotonic[0] = 500.0 + interval - 0.5
    assert timeshift_buffer_plugin._shared_now() == pytest.approx(10_000.0 + interval - 0.5)
    assert client.time_calls == 1
    monotonic[0] = 500.0 + interval
    assert timeshift_buffer_plugin._shared_now() == pytest.approx(99_999.0)
    assert client.time_calls == 2


def test_shared_now_asks_a_new_client_at_once(monkeypatch):
    first, second = _CountingClock(10_000.0), _CountingClock(20_000.0)
    current = [first]
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: current[0])
    monkeypatch.setattr(timeshift_buffer_plugin.time, "monotonic", lambda: 500.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_clock_sync", None)

    assert timeshift_buffer_plugin._shared_now() == pytest.approx(10_000.0)
    current[0] = second
    assert timeshift_buffer_plugin._shared_now() == pytest.approx(20_000.0)
    assert (first.time_calls, second.time_calls) == (1, 1)


def test_shared_now_does_not_remember_a_failed_reading(monkeypatch):
    class _FailsOnce(_CountingClock):
        def time(self):
            self.time_calls += 1
            if self.time_calls == 1:
                raise ConnectionError("gone")
            return super().time()

    client = _FailsOnce(10_000.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "monotonic", lambda: 500.0)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 777.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_clock_sync", None)

    assert timeshift_buffer_plugin._shared_now() == 777.0  # this process's wall clock, as before
    assert timeshift_buffer_plugin._shared_now() == pytest.approx(10_000.0)  # and Redis is asked again at once


def test_a_stepped_host_wall_clock_does_not_make_the_reaper_tear_down_a_watched_buffer(monkeypatch):
    """The buffer's last heartbeat was written 10 s ago on the shared clock. This worker's own wall clock has been
    stepped an hour forward (a VM resume, a manual change): with time.time() the reaper read the heartbeat as an
    hour old and tore the buffer down under its viewer."""
    client = _TimedFakeRedis(10_000.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 10_000.0 + 3600)  # the stepped host clock
    state = {"channel_uuid": _UUID, "last_heartbeat": 9_990.0, "viewers": ["a"], "viewer_heartbeats": {"a": 9_990.0}}
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [state])
    monkeypatch.setattr(timeshift_buffer_plugin, "_cap_ffmpeg_log", lambda channel_dir: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
    teardown_calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardown_calls.append(s))

    settings_getter = lambda: {"idle_timeout_seconds": 30, "storage_path": "/data/timeshift"}  # noqa: E731
    timeshift_buffer_plugin._reaper_loop(settings_getter, _FakeLogger(), _OneShotStopEvent())

    assert teardown_calls == []
    assert state["viewers"] == ["a"]  # and the viewer was not pruned as stale either


def test_a_heartbeat_is_stamped_with_the_shared_clock(monkeypatch):
    client = _TimedFakeRedis(5_000.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1.0)  # a host clock that disagrees entirely
    stamped = {}
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_update_buffer_state",
        lambda uuid, fn, initial=None: stamped.update(
            fn({"viewers": ["v"], "viewer_heartbeats": {}, "last_heartbeat": 0})
        )
        or ("ok", stamped),
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: {"channel_uuid": uuid})
    result, _logger = _run(monkeypatch, "heartbeat", {"channel_uuid": _UUID, "viewer_id": "v"}, {}, Path("/tmp"))
    assert stamped["last_heartbeat"] == pytest.approx(5_000.0)
    assert stamped["viewer_heartbeats"]["v"] == pytest.approx(5_000.0)


def test_a_reattach_stamps_the_viewer_and_the_buffer_with_the_shared_clock(monkeypatch, tmp_path):
    client = _TimedFakeRedis(20_000.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 3.0)  # a host clock that disagrees entirely
    existing = {
        "channel_uuid": _UUID,
        "pid": 1,
        "http_port": 9192,
        "playlist_route": f"/{_UUID}/live.m3u8",
        "access_token": "tok",
        "viewers": [],
        "viewer_heartbeats": {},
    }
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(existing))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, state: None)
    saved = {}

    def update(uuid, fn):
        written = fn(dict(existing))
        saved.update(written)
        return ("written", written)

    monkeypatch.setattr(timeshift_buffer_plugin, "_update_buffer_state", update)

    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID, "viewer_id": "v"}, {}, tmp_path)

    assert result["status"] == "ok"
    assert saved["last_heartbeat"] == pytest.approx(20_000.0)
    assert saved["viewer_heartbeats"]["v"] == pytest.approx(20_000.0)


def _use_shared_clock(monkeypatch, shared_now, host_now=3.0):
    """Redis says `shared_now`; this process's own wall clock says something else entirely."""
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _TimedFakeRedis(shared_now))
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: host_now)


def test_a_new_buffer_is_stamped_with_the_shared_clock(monkeypatch, tmp_path):
    _use_shared_clock(monkeypatch, 40_000.0)
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())
    state = timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())
    assert state["last_heartbeat"] == pytest.approx(40_000.0)
    assert state["started_at"] == pytest.approx(40_000.0)


def test_the_first_viewer_of_a_new_buffer_is_stamped_with_the_shared_clock(monkeypatch, tmp_path):
    _use_shared_clock(monkeypatch, 41_000.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_start_ffmpeg",
        lambda *a, **k: {"http_port": 1, "playlist_route": "/x", "pid": 1, "last_heartbeat": 41_000.0},
    )
    saved = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: saved.update(s))
    result, _logger = _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID, "viewer_id": "v"}, {}, tmp_path)
    assert result["status"] == "ok"
    assert saved["viewer_heartbeats"]["v"] == pytest.approx(41_000.0)


def test_get_live_manifest_stamps_the_calling_viewer_with_the_shared_clock(monkeypatch, tmp_path):
    _use_shared_clock(monkeypatch, 42_000.0)
    store = {
        _UUID: {
            "channel_uuid": _UUID,
            "http_port": 9192,
            "last_heartbeat": 0,
            "viewers": ["a"],
            "viewer_heartbeats": {"a": 0},
        }
    }
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(store[uuid]) if uuid in store else None
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.__setitem__(uuid, s))
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_get_live_manifest",
        lambda s, logger: {"media_sequence": 0, "segments": [], "total_bytes": 0, "total_duration_ms": 0},
    )
    result, _logger = _run(monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "viewer_id": "a"}, {}, tmp_path)
    assert result["status"] == "ok"
    assert store[_UUID]["last_heartbeat"] == pytest.approx(42_000.0)
    assert store[_UUID]["viewer_heartbeats"]["a"] == pytest.approx(42_000.0)


def test_a_teardown_marks_stopping_with_the_shared_clock(monkeypatch):
    _use_shared_clock(monkeypatch, 43_000.0)
    state = {"channel_uuid": _UUID, "pid": 1, "started_at": 1.0}
    marked = {}
    outcomes = iter(["written", "contended"])

    def update(uuid, fn, initial=None):
        marked.update(fn(dict(state)) or {})
        return (next(outcomes), None)

    monkeypatch.setattr(timeshift_buffer_plugin, "_update_buffer_state", update)
    written = {}
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: written.update(s))
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda s, logger: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda s, logger: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_delete_buffer_state", lambda uuid: None)

    # the atomic marker the update function writes...
    timeshift_buffer_plugin._teardown_buffer(dict(state), _FakeLogger(), holds_start_lock=True)
    assert marked["stopping_since"] == pytest.approx(43_000.0)

    # ...and the direct write it falls back to when the atomic one lost the race ten times
    timeshift_buffer_plugin._teardown_buffer(dict(state), _FakeLogger(), holds_start_lock=True)
    assert written["stopping_since"] == pytest.approx(43_000.0)


def test_the_stopping_grace_is_measured_on_the_shared_clock(monkeypatch):
    _use_shared_clock(monkeypatch, 44_000.0, host_now=44_000.0 + 3600)  # the host clock has been stepped an hour
    existing = {"stopping": True, "stopping_since": 43_995.0}  # five seconds ago, shared clock
    assert timeshift_buffer_plugin._classify_existing_buffer(existing, is_alive=False) == "stopping"


def test_list_buffers_ages_are_on_the_shared_clock(monkeypatch, tmp_path):
    _use_shared_clock(monkeypatch, 45_000.0, host_now=45_000.0 + 3600)
    state = {"channel_uuid": _UUID, "started_at": 44_900.0, "last_heartbeat": 44_990.0, "viewers": ["a"]}
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: [state])
    result, _logger = _run(monkeypatch, "list_buffers", {}, {}, tmp_path)
    assert result["buffers"][0]["age_seconds"] == 100
    assert result["buffers"][0]["idle_seconds"] == 10


# ---------------------------------------------------------------------
# The 16th hardening sweep (0.8.12): stop() always stops the file server, an unreadable state does not stop the reaper,
# listing uses SCAN, and the log trim follows the buffer's own storage path.
# ---------------------------------------------------------------------


def test_plugin_stop_still_stops_the_http_server_when_redis_is_down(monkeypatch):
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_reaper_stop_event", None)

    def redis_down():
        raise ConnectionError("redis is unreachable")

    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", redis_down)
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: calls.append("stop_http_server"))

    with pytest.raises(ConnectionError):
        timeshift_buffer_plugin.Plugin().stop({"logger": _FakeLogger(), "settings": {}, "reason": "disable"})

    assert calls == ["stop_http_server"]  # the listener of a disabled plugin does not outlive it


class _FakeScanRedis:
    """A client that answers SCAN (scan_iter) and GET, and refuses KEYS."""

    def __init__(self, values):
        self.values = values
        self.scans = []

    def scan_iter(self, match=None, count=None):
        self.scans.append((match, count))
        text = lambda k: k.decode() if isinstance(k, bytes) else k  # noqa: E731
        return iter([k for k in self.values if text(k).startswith(match.rstrip("*"))])

    def keys(self, pattern):
        raise AssertionError("KEYS blocks the whole Redis; use SCAN")

    def get(self, key):
        return self.values.get(key)


def test_listing_buffer_keys_uses_scan_not_keys(monkeypatch):
    client = _FakeScanRedis(
        {"timeshift_buffer:buffer:a": b"{}", b"timeshift_buffer:buffer:b": b"{}", "other:key": b"{}"}
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    keys = timeshift_buffer_plugin._list_buffer_keys()
    assert keys == ["timeshift_buffer:buffer:a", "timeshift_buffer:buffer:b"]  # bytes keys are decoded
    assert client.scans and client.scans[0][0] == timeshift_buffer_plugin._buffer_key("*")


def test_a_key_that_scan_returns_twice_is_listed_once(monkeypatch):
    # SCAN guarantees at least once, and a repeat would count one buffer twice against max_concurrent_buffers.
    class _Repeating(_FakeScanRedis):
        def scan_iter(self, match=None, count=None):
            keys = list(super().scan_iter(match=match, count=count))
            return iter(keys + keys[:1] + [k.decode() if isinstance(k, bytes) else k for k in keys])

    client = _Repeating({"timeshift_buffer:buffer:a": b"{}", b"timeshift_buffer:buffer:b": b"{}"})
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    assert timeshift_buffer_plugin._list_buffer_keys() == ["timeshift_buffer:buffer:a", "timeshift_buffer:buffer:b"]


def test_one_unreadable_state_does_not_stop_the_others_from_being_read(monkeypatch):
    prefix = timeshift_buffer_plugin._buffer_key("")
    values = {
        prefix + "good1": b'{"channel_uuid": "good1", "pid": 1}',
        prefix + "badjson": b"{not json",
        prefix + "notadict": b"[1, 2]",
        prefix + "nouuid": b'{"pid": 5}',
        prefix + "emptyuuid": b'{"channel_uuid": ""}',
        prefix + "gone": b"",
        prefix + "good2": b'{"channel_uuid": "good2"}',
    }
    client = _FakeScanRedis(values)
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_unreadable_state_keys_logged", set())

    states = list(timeshift_buffer_plugin._iter_buffer_states())

    assert [s["channel_uuid"] for s in states] == ["good1", "good2"]


def test_an_unreadable_state_is_logged_once_not_on_every_tick(monkeypatch, caplog):
    prefix = timeshift_buffer_plugin._buffer_key("")
    client = _FakeScanRedis({prefix + "bad": b"{not json"})
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin, "_unreadable_state_keys_logged", set())
    with caplog.at_level("WARNING"):
        for _ in range(3):
            assert list(timeshift_buffer_plugin._iter_buffer_states()) == []
    assert sum("unreadable buffer state" in r.getMessage() for r in caplog.records) == 1


def test_the_reaper_trims_the_log_under_the_buffers_own_storage_path(monkeypatch):
    client = _FakeReaperRedisClient()
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)
    monkeypatch.setattr(timeshift_buffer_plugin.time, "time", lambda: 1000.0)
    states = [
        {"channel_uuid": _UUID, "last_heartbeat": 1000.0, "storage_path": "/old/place"},
        {"channel_uuid": _ORPHAN_UUID, "last_heartbeat": 1000.0},  # a state from before the field existed
    ]
    monkeypatch.setattr(timeshift_buffer_plugin, "_iter_buffer_states", lambda: states)
    monkeypatch.setattr(timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda *a, **k: [])
    trimmed = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_cap_ffmpeg_log", lambda channel_dir: trimmed.append(str(channel_dir))
    )

    settings_getter = lambda: {"idle_timeout_seconds": 30, "storage_path": "/new/place"}  # noqa: E731
    timeshift_buffer_plugin._reaper_loop(settings_getter, _FakeLogger(), _OneShotStopEvent())

    assert trimmed == [f"/old/place/{_UUID}", f"/new/place/{_ORPHAN_UUID}"]


# ---------------------------------------------------------------------------
# 2026-10-18 audit: a corrupt state stops the scrub, client disconnects, setting caps
# ---------------------------------------------------------------------------


def test_scrub_skips_a_channel_whose_state_is_not_valid_json_and_scrubs_the_rest(tmp_path, monkeypatch, start_locks):
    """_get_buffer_state() raises ValueError on a value that is not JSON; that ended the whole scrub."""
    corrupt = tmp_path / "55555555-5555-5555-5555-555555555555"
    orphan = tmp_path / "66666666-6666-6666-6666-666666666666"
    old_mtime = time.time() - 3600
    for d in (corrupt, orphan):
        d.mkdir()
        os.utime(d, (old_mtime, old_mtime))

    def get_state(uuid):
        if uuid == corrupt.name:
            raise ValueError("Expecting value: line 1 column 1 (char 0)")
        return None

    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", get_state)

    removed = timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), min_age_seconds=60, logger=_FakeLogger())

    assert removed == [orphan.name]
    assert corrupt.exists()


def _handle_error_while(exc):
    logger = _FakeLogger()
    server = types.SimpleNamespace(plugin_logger=logger)
    try:
        raise exc
    except Exception:
        timeshift_buffer_plugin._BufferHTTPServer.handle_error(server, None, ("192.0.2.1", 50000))
    return logger


@pytest.mark.parametrize(
    "exc", [BrokenPipeError(32, "Broken pipe"), ConnectionResetError(104, "reset"), TimeoutError()]
)
def test_http_server_logs_a_client_that_went_away_as_one_debug_line(exc, capsys):
    logger = _handle_error_while(exc)

    assert logger.calls == [("debug", f"timeshift_buffer http: client went away mid-response ({type(exc).__name__})")]
    assert capsys.readouterr().err == ""  # socketserver's default printed a traceback here


def test_http_server_logs_any_other_handler_error_through_the_plugin_logger(capsys):
    logger = _handle_error_while(RuntimeError("bug"))

    assert [level for level, _msg in logger.calls] == ["exception"]
    assert capsys.readouterr().err == ""


def test_start_buffer_caps_max_concurrent_buffers(monkeypatch, tmp_path):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [f"k{i}" for i in range(64)])

    result, _logger = _run(
        monkeypatch, "start_buffer", {"channel_uuid": _UUID}, {"max_concurrent_buffers": 10**9}, tmp_path
    )

    assert result["status"] == "error"
    assert "(64)" in result["message"]


def test_start_ffmpeg_caps_buffer_minutes_at_a_day(tmp_path, monkeypatch):
    commands = []
    monkeypatch.setattr(
        timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: commands.append(cmd) or _FakeProc()
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)

    timeshift_buffer_plugin._start_ffmpeg(
        _UUID, {}, {"storage_path": str(tmp_path), "buffer_minutes": 10**7, "segment_seconds": 20}, _FakeLogger()
    )

    # 20-second segments, so the day is what binds here and not _MAX_VISIBLE_SEGMENTS.
    cmd = commands[0]
    assert cmd[cmd.index("-segment_list_size") + 1] == str(24 * 60 * 60 // 20)


def test_start_ffmpeg_caps_segment_seconds_inside_the_addons_cold_start(tmp_path, monkeypatch):
    commands = []
    monkeypatch.setattr(
        timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: commands.append(cmd) or _FakeProc()
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)

    timeshift_buffer_plugin._start_ffmpeg(
        _UUID, {}, {"storage_path": str(tmp_path), "buffer_minutes": 1, "segment_seconds": 3600}, _FakeLogger()
    )

    cmd = commands[0]
    assert cmd[cmd.index("-segment_time") + 1] == "20"
    assert cmd[cmd.index("-segment_list_size") + 1] == "3"


def test_start_ffmpeg_caps_the_listed_segments_and_says_so(tmp_path, monkeypatch):
    commands = []
    monkeypatch.setattr(
        timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: commands.append(cmd) or _FakeProc()
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)
    logger = _FakeLogger()

    timeshift_buffer_plugin._start_ffmpeg(
        _UUID, {}, {"storage_path": str(tmp_path), "buffer_minutes": 1440, "segment_seconds": 2}, logger
    )

    cmd = commands[0]
    assert cmd[cmd.index("-segment_list_size") + 1] == "7200"
    warnings = [message for level, message in logger.calls if level == "warning"]
    assert len(warnings) == 1
    assert "more than 7200 segments; buffering 240 minutes" in warnings[0]


def test_start_ffmpeg_does_not_warn_at_exactly_the_cap(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())
    monkeypatch.setattr(timeshift_buffer_plugin, "_read_proc_pid_stat", lambda pid: None)
    logger = _FakeLogger()

    timeshift_buffer_plugin._start_ffmpeg(
        _UUID, {}, {"storage_path": str(tmp_path), "buffer_minutes": 1440, "segment_seconds": 12}, logger
    )

    assert not [c for c in logger.calls if c[0] == "warning"]


def test_scrub_action_caps_the_idle_timeout(monkeypatch, tmp_path):
    ages = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_scrub_orphaned_dirs", lambda path, min_age, logger: ages.append(min_age) or []
    )

    _run(monkeypatch, "scrub_orphaned_buffers", {}, {"idle_timeout_seconds": 10**9}, tmp_path)

    assert ages == [300]


def test_reaper_caps_the_idle_timeout(monkeypatch):
    state = {"channel_uuid": "abc", "last_heartbeat": 500.0}
    teardowns, _tracker, _clock = _drive_reaper(monkeypatch, lambda i: [dict(state)], ticks=2, step=301.0, idle=10**9)
    assert len(teardowns) == 1


# ---------------------------------------------------------------------------
# 2026-10-18 audit: a teardown that outlasts its grace period must not delete a restarted buffer
# ---------------------------------------------------------------------------


def test_a_slow_teardown_leaves_the_state_of_a_buffer_started_during_its_removal(state_redis, monkeypatch):
    """The segment removal outlasted _TEARDOWN_GRACE_SECONDS, a start_buffer classified the old buffer dead and wrote
    its own state, and the old teardown's unconditional delete then removed that."""
    old = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0, "access_token": "old"}
    new = {"channel_uuid": _UUID, "pid": 200, "started_at": 60.0, "access_token": "new"}
    _seed(state_redis, old)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda s, logger: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda s, logger: _seed(state_redis, new))
    logger = _FakeLogger()

    assert timeshift_buffer_plugin._teardown_buffer(dict(old), logger) is True

    assert _stored(state_redis) == new
    assert any(level == "warning" and "restarted while its old buffer" in msg for level, msg in logger.calls)


def test_delete_buffer_state_if_instance_outcomes(state_redis):
    instance = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0}
    assert timeshift_buffer_plugin._delete_buffer_state_if_instance(_UUID, instance) == "absent"

    _seed(state_redis, {**instance, "last_heartbeat": 9.0, "stopping": True})
    assert timeshift_buffer_plugin._delete_buffer_state_if_instance(_UUID, instance) == "deleted"
    assert state_redis.store == {}

    state_redis.store[timeshift_buffer_plugin._buffer_key(_UUID)] = "not json"
    assert timeshift_buffer_plugin._delete_buffer_state_if_instance(_UUID, instance) == "replaced"
    assert state_redis.store  # left for its TTL


def test_delete_buffer_state_if_instance_retries_a_heartbeat_that_lands_in_between(state_redis):
    instance = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0}
    _seed(state_redis, {**instance, "last_heartbeat": 1.0})
    heartbeats = iter([2.0])

    def heartbeat_once(key):
        beat = next(heartbeats, None)
        if beat is not None:
            state_redis.store[key] = json.dumps({**instance, "last_heartbeat": beat})

    state_redis.before_eval = heartbeat_once

    assert timeshift_buffer_plugin._delete_buffer_state_if_instance(_UUID, instance) == "deleted"
    assert state_redis.eval_calls == 2


def test_delete_buffer_state_if_instance_falls_back_to_a_plain_delete_without_scripting(state_redis, monkeypatch):
    instance = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0}
    _seed(state_redis, instance)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_redis_response_error", lambda exc: True)
    state_redis.eval_error = RuntimeError("unknown command 'EVAL'")

    assert timeshift_buffer_plugin._delete_buffer_state_if_instance(_UUID, instance) == "deleted"
    assert state_redis.store == {}


def test_remove_channel_files_leaves_a_directory_recreated_while_it_was_removing(tmp_path, monkeypatch):
    """The old rmtree ran on the channel directory itself; a start_buffer after the grace period recreated it for a
    new ffmpeg, and the old rmtree removed that too."""
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "seg_00001.ts").write_bytes(b"old")
    real_rmtree = shutil.rmtree

    def rmtree_while_a_new_buffer_starts(path, *args, **kwargs):
        channel_dir.mkdir(exist_ok=True)
        (channel_dir / "seg_00000.ts").write_bytes(b"new")
        real_rmtree(path, *args, **kwargs)

    monkeypatch.setattr(timeshift_buffer_plugin.shutil, "rmtree", rmtree_while_a_new_buffer_starts)

    timeshift_buffer_plugin._remove_channel_files({"storage_path": str(tmp_path), "channel_uuid": _UUID}, _FakeLogger())

    assert [p.name for p in channel_dir.iterdir()] == ["seg_00000.ts"]
    assert [p.name for p in tmp_path.iterdir()] == [_UUID]  # the moved-aside copy is gone


def test_remove_channel_files_removes_in_place_when_it_cannot_move_the_directory(tmp_path, monkeypatch):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "seg_00001.ts").write_bytes(b"old")

    def refuse(src, dst):
        raise PermissionError("rename refused")

    monkeypatch.setattr(timeshift_buffer_plugin.os, "rename", refuse)
    logger = _FakeLogger()

    timeshift_buffer_plugin._remove_channel_files({"storage_path": str(tmp_path), "channel_uuid": _UUID}, logger)

    assert not channel_dir.exists()
    assert [level for level, _msg in logger.calls] == ["exception"]


def test_a_removal_cut_short_leaves_a_tombstone_the_scrub_recognises_and_removes(tmp_path, monkeypatch, start_locks):
    """The tombstone was named `.<uuid>.<hex>` while the scrub looked for `.<uuid>.removing-<hex>`, so the leftover of a
    removal cut short was never cleaned up (found by the 2026-10-21 live check). Uses the name the removal really
    makes rather than one written out here."""
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "seg_00001.ts").write_bytes(b"old")
    real_rmtree = shutil.rmtree
    monkeypatch.setattr(timeshift_buffer_plugin.shutil, "rmtree", lambda path, *a, **kw: None)  # the worker died

    timeshift_buffer_plugin._remove_channel_files({"storage_path": str(tmp_path), "channel_uuid": _UUID}, _FakeLogger())

    (leftover,) = tmp_path.iterdir()
    assert timeshift_buffer_plugin._is_tombstone_name(leftover.name)
    monkeypatch.setattr(timeshift_buffer_plugin.shutil, "rmtree", real_rmtree)
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    old_mtime = time.time() - 3600
    os.utime(leftover, (old_mtime, old_mtime))

    removed = timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), min_age_seconds=60, logger=_FakeLogger())

    assert removed == [leftover.name]
    assert list(tmp_path.iterdir()) == []


def test_scrub_removes_an_idle_tombstone_and_keeps_a_busy_one_and_other_dot_directories(
    tmp_path, monkeypatch, start_locks
):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    idle = tmp_path / f".{_UUID}.removing-0123abcd"
    busy = tmp_path / ".22222222-2222-2222-2222-222222222222.removing-89abcdef"
    other = tmp_path / ".snapshots"
    near_misses = [tmp_path / f".{_UUID}.removing-0123abcd.bak", tmp_path / f".{'-' * 36}.removing-0123abcd"]
    for d in (idle, busy, other, *near_misses):
        d.mkdir()
        (d / "seg_00001.ts").write_bytes(b"x")
    old_mtime = time.time() - 3600
    for d in (idle, other, *near_misses):
        os.utime(d, (old_mtime, old_mtime))

    removed = timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), min_age_seconds=60, logger=_FakeLogger())

    assert removed == [idle.name]
    assert sorted(p.name for p in tmp_path.iterdir()) == sorted([busy.name, other.name, *(d.name for d in near_misses)])


def test_is_tombstone_name():
    assert timeshift_buffer_plugin._is_tombstone_name(f".{_UUID}.removing-0123abcd")
    for name in (
        _UUID,
        f"{_UUID}.removing-0123abcd",
        f".{_UUID}.removing-0123",
        ".X.removing-0123abcd",
        ".git",
        f".{_UUID}.removing-0123abcd.bak",  # a near miss: only the whole name is a tombstone's
        f".{'-' * 36}.removing-0123abcd",  # 36 characters of the class, but not a uuid
    ):
        assert not timeshift_buffer_plugin._is_tombstone_name(name)


@pytest.mark.parametrize("viewer_id", ["v1", None])
def test_run_stop_buffer_with_a_stale_token_leaves_the_replacement_buffer_alone(monkeypatch, tmp_path, viewer_id):
    """A stop that arrives after its caller's buffer was replaced: the replacement has another token."""
    state = {"channel_uuid": _UUID, "pid": 200, "started_at": 60.0, "access_token": "new", "viewers": ["v1"]}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: pytest.fail("must not write"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda *a, **k: pytest.fail("must not tear down"))
    params = {"channel_uuid": _UUID, "access_token": "old"}
    if viewer_id:
        params["viewer_id"] = viewer_id

    result, _logger = _run(monkeypatch, "stop_buffer", params, {}, tmp_path)

    assert result == {"status": "ok", "message": "this caller's buffer was already replaced; nothing stopped"}


def test_run_stop_buffer_rechecks_the_token_inside_the_atomic_update(monkeypatch, tmp_path):
    """Replaced between stop_buffer's first read and its update: the update declines."""
    old = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0, "access_token": "old", "viewers": ["v1"]}
    new = {"channel_uuid": _UUID, "pid": 200, "started_at": 60.0, "access_token": "new", "viewers": ["v9"]}
    reads = iter([old])
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(next(reads, new)))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: pytest.fail("must not write"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda *a, **k: pytest.fail("must not tear down"))

    result, _logger = _run(
        monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "v1", "access_token": "old"}, {}, tmp_path
    )

    assert result["message"] == "this caller's buffer was already replaced; nothing stopped"


def test_run_stop_buffer_with_the_current_token_still_stops(monkeypatch, tmp_path):
    state = {"channel_uuid": _UUID, "pid": 100, "started_at": 5.0, "access_token": "tok", "viewers": ["v1"]}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(state))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: state.update(s))
    torn_down = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **k: torn_down.append(s) or True)

    result, _logger = _run(
        monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "v1", "access_token": "tok"}, {}, tmp_path
    )

    assert result == {"status": "ok", "message": "Buffer stopped"}
    assert len(torn_down) == 1


# ---------------------------------------------------------------------
# Removals under the start lock (2026-10-23 sweep): only moved aside under
# it, removed after its release
# ---------------------------------------------------------------------


def _record_removals(monkeypatch, start_locks, during=None):
    """Wraps shutil.rmtree to record (name, locks held) per call; `during()` runs inside the first removal."""
    real_rmtree = shutil.rmtree
    calls = []

    def rmtree(path, *a, **k):
        calls.append((Path(path).name, set(start_locks.held)))
        if during is not None and len(calls) == 1:
            during()
        real_rmtree(path, *a, **k)

    monkeypatch.setattr(timeshift_buffer_plugin.shutil, "rmtree", rmtree)
    return calls


def _start(tmp_path, settings=None):
    return timeshift_buffer_plugin.Plugin().run(
        "start_buffer",
        {"channel_uuid": _UUID},
        {"logger": _FakeLogger(), "settings": {"storage_path": str(tmp_path), **(settings or {})}},
    )


def test_a_start_during_a_dead_buffers_removal_reattaches_instead_of_starting_a_second_ffmpeg(
    tmp_path, monkeypatch, state_redis, start_locks
):
    """The reproducer: the 30 s start lock is never renewed, and the dead-buffer cleanup removed its directory while
    holding it. A removal that outlived the TTL let a second start take the lock, classify the same dead buffer, and
    spawn its own ffmpeg; the first then deleted the second's state and spawned another beside it. Here the locks
    expire inside the removal and a second start runs there."""
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "seg_00001.ts").write_bytes(b"old")
    dead = {"channel_uuid": _UUID, "pid": 999, "started_at": 1.0, "http_port": 9192, "storage_path": str(tmp_path)}
    _seed(state_redis, dead)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: pid == _FakeProc.pid)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    spawned = []
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: spawned.append(1) or _FakeProc())
    second = []

    def expire_the_locks_and_start_again():
        start_locks.held.clear()
        second.append(_start(tmp_path))

    removals = _record_removals(monkeypatch, start_locks, during=expire_the_locks_and_start_again)

    first, _logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _UUID},
        {},
        tmp_path,
        acquire_lock=start_locks.acquire,
        release_lock=start_locks.release,
    )

    assert first["status"] == "ok" and first["already_running"] is False
    assert second[0]["status"] == "ok" and second[0]["already_running"] is True
    assert spawned == [1]
    assert _stored(state_redis)["pid"] == _FakeProc.pid
    assert [timeshift_buffer_plugin._is_tombstone_name(name) for name, _held in removals] == [True]
    assert channel_dir.is_dir()


def _running_buffer(tmp_path, monkeypatch, state_redis):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "seg_00001.ts").write_bytes(b"old")
    state = {"channel_uuid": _UUID, "pid": 999, "started_at": 1.0, "storage_path": str(tmp_path), "viewers": ["v1"]}
    _seed(state_redis, state)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: pid == _FakeProc.pid)
    return channel_dir


def test_the_last_viewers_stop_answers_before_the_files_are_deleted(tmp_path, monkeypatch, state_redis, start_locks):
    """Kodi waits for the answer before it opens the next channel, and a full buffer took seconds to delete. Once it has
    it, the channel can start again: its name and its state are free."""
    channel_dir = _running_buffer(tmp_path, monkeypatch, state_redis)
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_in_background", _REAL_REMOVE_IN_BACKGROUND)
    real_rmtree = shutil.rmtree
    let_it_finish, finished = threading.Event(), threading.Event()

    def slow_rmtree(path, *a, **k):
        assert let_it_finish.wait(10)
        real_rmtree(path, *a, **k)
        finished.set()

    monkeypatch.setattr(timeshift_buffer_plugin.shutil, "rmtree", slow_rmtree)

    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)

    assert result["status"] == "ok"
    assert not channel_dir.exists() and timeshift_buffer_plugin._get_buffer_state(_UUID) is None
    (tombstone,) = tmp_path.iterdir()
    assert timeshift_buffer_plugin._is_tombstone_name(tombstone.name) and (tombstone / "seg_00001.ts").exists()
    # a daemon, or a worker told to exit would wait for it
    assert [t.daemon for t in threading.enumerate() if t.name == "timeshift_buffer_removal"] == [True]

    let_it_finish.set()
    assert finished.wait(10)
    assert list(tmp_path.iterdir()) == []


@pytest.mark.parametrize("raises", [False, True], ids=["answers", "raises"])
@pytest.mark.parametrize(
    "action", ["start_buffer", "stop_buffer", "heartbeat", "get_live_manifest", "list_buffers", "stop_all"]
)
def test_every_action_but_the_scrub_leaves_its_removals_to_the_background(
    tmp_path, monkeypatch, background_removals, action, raises
):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()

    def act(self, *_args):
        timeshift_buffer_plugin._move_aside_and_remove(channel_dir, _FakeLogger())
        if raises:
            raise RuntimeError("boom")
        return {"status": "ok"}

    monkeypatch.setattr(timeshift_buffer_plugin.Plugin, "_run_action", act)

    with pytest.raises(RuntimeError, match="boom") if raises else contextlib.nullcontext():
        _run(monkeypatch, action, {}, {}, tmp_path)

    assert len(background_removals) == 1 and list(tmp_path.iterdir()) == []


def test_an_action_with_nothing_to_remove_starts_no_thread(tmp_path, monkeypatch, state_redis):
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_in_background", lambda *a: pytest.fail("started a thread"))
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])

    result, _logger = _run(monkeypatch, "list_buffers", {}, {}, tmp_path)

    assert result["status"] == "ok"


def test_a_removal_is_done_at_once_when_no_thread_can_be_started(tmp_path, monkeypatch):
    def refuse(self):
        raise RuntimeError("can't start new thread")

    monkeypatch.setattr(timeshift_buffer_plugin.threading.Thread, "start", refuse)
    tombstone = tmp_path / _TOMBSTONE
    tombstone.mkdir()

    _REAL_REMOVE_IN_BACKGROUND([tombstone], _FakeLogger())

    assert not tombstone.exists()


def test_the_scrub_action_deletes_before_it_answers_and_reports_a_directory_once(
    tmp_path, monkeypatch, state_redis, start_locks, background_removals
):
    orphan = tmp_path / _UUID
    orphan.mkdir()
    os.utime(orphan, (time.time() - 3600, time.time() - 3600))

    result, _logger = _run(monkeypatch, "scrub_orphaned_buffers", {}, {}, tmp_path)

    assert result["removed"] == [_UUID]
    assert list(tmp_path.iterdir()) == [] and background_removals == []


def test_the_plugins_own_stop_deletes_before_it_returns(
    tmp_path, monkeypatch, state_redis, start_locks, background_removals
):
    """Nobody waits for a disable the way Kodi does for a channel change, and what follows it may be the end of the
    process."""
    _running_buffer(tmp_path, monkeypatch, state_redis)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_http_server", lambda logger: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [f"timeshift_buffer:buffer:{_UUID}"])

    timeshift_buffer_plugin.Plugin().stop(
        {"logger": _FakeLogger(), "settings": {"storage_path": str(tmp_path)}, "reason": "disable"}
    )

    assert list(tmp_path.iterdir()) == [] and background_removals == []


@pytest.mark.parametrize(
    "case",
    ["dead", "stale_config", "leftover"],
)
def test_every_removal_a_start_makes_runs_after_it_releases_its_locks(
    case, tmp_path, monkeypatch, state_redis, start_locks, background_removals
):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "seg_00001.ts").write_bytes(b"old")
    old = {"channel_uuid": _UUID, "pid": 999, "started_at": 1.0, "http_port": 9192, "storage_path": str(tmp_path)}
    if case == "stale_config":
        old["http_port"] = 1111
    if case != "leftover":
        _seed(state_redis, old)
    alive = {_FakeProc.pid} | ({999} if case == "stale_config" else set())
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: pid in alive)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger: alive.discard(state["pid"]))
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())
    removals = _record_removals(monkeypatch, start_locks)

    result, _logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _UUID},
        {},
        tmp_path,
        acquire_lock=start_locks.acquire,
        release_lock=start_locks.release,
    )

    assert result["status"] == "ok" and result["already_running"] is False
    assert len(removals) == 1
    name, held = removals[0]
    assert [path.name for path in background_removals] == [name]  # nor does the start wait for it
    assert timeshift_buffer_plugin._is_tombstone_name(name)
    assert held == set()
    assert not (channel_dir / "seg_00001.ts").exists()
    assert [p.name for p in tmp_path.iterdir()] == [_UUID]  # the tombstone is gone too


def test_a_dead_buffer_replaced_while_starting_is_left_to_its_new_owner(tmp_path, monkeypatch, start_locks):
    """Should a start outlive its lock anyway, the dead-buffer cleanup deletes the state only while it is still the
    dead instance (it used to delete whatever was there), and leaves the directory alone when it is not."""
    dead = {"channel_uuid": _UUID, "pid": 999, "started_at": 1.0, "http_port": 9192, "storage_path": str(tmp_path)}
    replacement = {"channel_uuid": _UUID, "pid": 5555, "started_at": 60.0, "http_port": 9192}
    reads = iter([dead])
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: dict(next(reads, replacement)))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: False)
    monkeypatch.setattr(timeshift_buffer_plugin, "_delete_buffer_state", lambda uuid: pytest.fail("must not delete"))
    removed = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_channel_files", lambda s, logger: removed.append(s))
    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", lambda *a, **k: pytest.fail("must not start"))

    result, _logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _UUID},
        {},
        tmp_path,
        acquire_lock=start_locks.acquire,
        release_lock=start_locks.release,
    )

    assert result["status"] == "error" and result["retryable"] is True
    assert removed == []
    assert start_locks.held == set()


def test_an_untracked_teardown_removes_the_files_after_releasing_the_lock(tmp_path, monkeypatch, start_locks):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "seg_00001.ts").write_bytes(b"old")
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda state, logger: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_delete_buffer_state", lambda uuid: None)
    removals = _record_removals(monkeypatch, start_locks)

    state = {"channel_uuid": _UUID, "pid": 100, "storage_path": str(tmp_path)}
    assert timeshift_buffer_plugin._teardown_untracked_buffer(state, _FakeLogger()) is True

    assert [held for _name, held in removals] == [set()]
    assert list(tmp_path.iterdir()) == []


def test_the_orphan_scrub_removes_after_releasing_each_lock(tmp_path, monkeypatch, start_locks):
    orphan = tmp_path / _ORPHAN_UUID
    orphan.mkdir()
    old_mtime = time.time() - 3600
    os.utime(orphan, (old_mtime, old_mtime))
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    removals = _record_removals(monkeypatch, start_locks)

    assert timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), 60, _FakeLogger()) == [_ORPHAN_UUID]

    assert [held for _name, held in removals] == [set()]
    assert list(tmp_path.iterdir()) == []


def test_a_nested_deferral_leaves_the_removal_to_the_outermost(tmp_path):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    logger = _FakeLogger()

    with timeshift_buffer_plugin._deferred_removals(logger):
        with timeshift_buffer_plugin._deferred_removals(logger):
            assert timeshift_buffer_plugin._move_aside_and_remove(channel_dir, logger) is True
        tombstones = list(tmp_path.iterdir())
        assert len(tombstones) == 1 and timeshift_buffer_plugin._is_tombstone_name(tombstones[0].name)

    assert list(tmp_path.iterdir()) == []


def test_a_directory_that_cannot_be_moved_aside_is_removed_at_once_even_when_deferring(tmp_path, monkeypatch):
    """Deferred under its original name, the removal would take whatever the next start put there."""
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    logger = _FakeLogger()

    def refuse(*_a):
        raise OSError("cross-device")

    monkeypatch.setattr(timeshift_buffer_plugin.os, "rename", refuse)
    with timeshift_buffer_plugin._deferred_removals(logger):
        assert timeshift_buffer_plugin._move_aside_and_remove(channel_dir, logger) is True
        assert not channel_dir.exists()


def test_an_orphan_whose_ffmpeg_cannot_be_stopped_is_skipped_and_the_scrub_goes_on(tmp_path, monkeypatch, start_locks):
    """_stop_ffmpeg()'s final SIGKILL suppresses only ProcessLookupError: an EPERM from it must cost one entry, not
    the rest of the pass and the tombstone scrub after it."""
    stuck = tmp_path / _ORPHAN_UUID
    other = tmp_path / _ORPHAN_UUID_B
    _write_owner(stuck, pid=5000, ticks=1, started_at=time.time() - 3600)
    other.mkdir()
    tombstone = tmp_path / f".{_UUID}.removing-0123abcd"
    tombstone.mkdir()
    old_mtime = time.time() - 3600
    for d in (other, tombstone):
        os.utime(d, (old_mtime, old_mtime))
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: True)

    def refuse(state, logger):
        raise PermissionError("not ours")

    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", refuse)
    logger = _FakeLogger()

    removed = timeshift_buffer_plugin._scrub_orphaned_dirs(str(tmp_path), 300, logger)

    assert removed == [_ORPHAN_UUID_B, tombstone.name]
    assert stuck.is_dir()
    assert start_locks.held == set()
    assert any(level == "exception" for level, _ in logger.calls)


# ---------------------------------------------------------------------
# A start parked past its start lock (another greenlet's blocking work on the same gevent worker) must not stop a
# later start's ffmpeg or write over its state: _renew_start_buffer_lock() before the spawn and before the state write.
# ---------------------------------------------------------------------


class _RenewingLockClient(_FakeReaperRedisClient):
    """A fake Redis whose eval() runs the compare-and-expire the renewal script does."""

    def __init__(self):
        super().__init__()
        self.scripts = []

    def eval(self, script, numkeys, *args):
        self.scripts.append(script)
        key, token, ttl = args
        if self.store.get(key) == token:
            self.expire_calls.append((key, ttl))
            return 1
        return 0


def test_renew_start_buffer_lock_extends_a_lock_still_held(monkeypatch):
    client = _RenewingLockClient()
    key = timeshift_buffer_plugin._start_buffer_lock_key(_UUID)
    client.store[key] = "mine"
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)

    assert timeshift_buffer_plugin._renew_start_buffer_lock(_UUID, "mine") is True
    assert client.expire_calls == [(key, timeshift_buffer_plugin._START_BUFFER_LOCK_TTL)]
    assert len(client.scripts) == 1


@pytest.mark.parametrize("holder", ["the-next-start", None])
def test_renew_start_buffer_lock_reports_a_lock_taken_or_expired_as_lost(monkeypatch, holder):
    client = _RenewingLockClient()
    key = timeshift_buffer_plugin._start_buffer_lock_key(_UUID)
    if holder:
        client.store[key] = holder
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)

    assert timeshift_buffer_plugin._renew_start_buffer_lock(_UUID, "mine") is False
    assert client.expire_calls == []
    assert client.store.get(key) == holder


def test_renew_start_buffer_lock_falls_back_when_redis_refuses_scripts(monkeypatch):
    class ResponseError(Exception):
        pass

    class NoPermissionError(ResponseError):
        pass

    class _NoScripts(_FakeReaperRedisClient):
        def eval(self, *args):
            raise NoPermissionError("NOPERM")

    client = _NoScripts()
    key = timeshift_buffer_plugin._start_buffer_lock_key(_UUID)
    client.store[key] = b"mine"
    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: client)

    assert timeshift_buffer_plugin._renew_start_buffer_lock(_UUID, "mine") is True
    assert client.expire_calls == [(key, timeshift_buffer_plugin._START_BUFFER_LOCK_TTL)]

    client.store[key] = b"other"
    client.expire_calls.clear()
    assert timeshift_buffer_plugin._renew_start_buffer_lock(_UUID, "mine") is False
    assert client.expire_calls == []


def test_renew_start_buffer_lock_propagates_a_connection_error(monkeypatch):
    class _Down(_FakeReaperRedisClient):
        def eval(self, *args):
            raise ConnectionError("redis is down")

    monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: _Down())
    with pytest.raises(ConnectionError):
        timeshift_buffer_plugin._renew_start_buffer_lock(_UUID, "mine")


def _fresh_start_spies(monkeypatch):
    """A fresh start with nothing running; returns the lists the spawn, the stop and the state write append to."""
    calls = {"spawned": [], "stopped": [], "written": []}
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1000.0)

    def start_ffmpeg(channel_uuid, params, settings, logger, still_held=None):
        calls["spawned"].append(channel_uuid)
        return {"http_port": 9192, "playlist_route": "/x", "pid": 4242, "pid_start_ticks": 77}

    monkeypatch.setattr(timeshift_buffer_plugin, "_start_ffmpeg", start_ffmpeg)
    monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", lambda s, logger: calls["stopped"].append(dict(s)))
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: calls["written"].append(uuid))
    return calls


@pytest.mark.parametrize("lost", [_UUID, timeshift_buffer_plugin._START_SLOT_LOCK_ID])
def test_a_start_that_lost_a_lock_before_spawning_stops_and_spawns_nothing(monkeypatch, tmp_path, start_locks, lost):
    calls = _fresh_start_spies(monkeypatch)
    renewals = []

    def renew(channel_uuid, token):
        renewals.append(channel_uuid)
        return channel_uuid != lost

    result, logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _UUID},
        {},
        tmp_path,
        acquire_lock=start_locks.acquire,
        release_lock=start_locks.release,
        renew_lock=renew,
    )

    assert result["status"] == "error" and result["retryable"] is True
    assert calls == {"spawned": [], "stopped": [], "written": []}
    # both renewed even when the first is already lost: the other one is still worth keeping until the release
    assert sorted(renewals) == sorted([_UUID, timeshift_buffer_plugin._START_SLOT_LOCK_ID])
    assert start_locks.held == set()
    assert any(level == "warning" and "start lock" in msg for level, msg in logger.calls)


@pytest.mark.parametrize("lost", [_UUID, timeshift_buffer_plugin._START_SLOT_LOCK_ID])
def test_a_start_that_lost_a_lock_after_spawning_stops_its_own_ffmpeg_and_writes_no_state(
    monkeypatch, tmp_path, start_locks, lost
):
    calls = _fresh_start_spies(monkeypatch)

    def renew(channel_uuid, token):
        # held at the check before the spawn, gone by the one before the state write
        return channel_uuid != lost or not calls["spawned"]

    result, _logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _UUID},
        {},
        tmp_path,
        acquire_lock=start_locks.acquire,
        release_lock=start_locks.release,
        renew_lock=renew,
    )

    assert result["status"] == "error" and result["retryable"] is True
    assert calls["spawned"] == [_UUID]
    assert [(s["pid"], s["pid_start_ticks"]) for s in calls["stopped"]] == [(4242, 77)]
    assert calls["written"] == []
    assert start_locks.held == set()


def test_a_start_that_cannot_ask_after_spawning_stops_its_own_ffmpeg(monkeypatch, tmp_path, start_locks):
    calls = _fresh_start_spies(monkeypatch)

    def renew(channel_uuid, token):
        if calls["spawned"]:
            raise ConnectionError("redis is down")
        return True

    with pytest.raises(ConnectionError):
        _run(
            monkeypatch,
            "start_buffer",
            {"channel_uuid": _UUID},
            {},
            tmp_path,
            acquire_lock=start_locks.acquire,
            release_lock=start_locks.release,
            renew_lock=renew,
        )

    assert len(calls["stopped"]) == 1 and calls["written"] == []


def test_a_start_whose_state_write_fails_stops_its_own_ffmpeg(monkeypatch, tmp_path, start_locks):
    # Unguarded, a Redis error here left the new ffmpeg running, holding its upstream connection, with no state for
    # anything to find it by until the next start_buffer or the orphan scrub (2026-11-28 bug sweep).
    calls = _fresh_start_spies(monkeypatch)

    def failing_write(uuid, s):
        raise ConnectionError("redis is down")

    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", failing_write)
    with pytest.raises(ConnectionError):
        _run(
            monkeypatch,
            "start_buffer",
            {"channel_uuid": _UUID},
            {},
            tmp_path,
            acquire_lock=start_locks.acquire,
            release_lock=start_locks.release,
            renew_lock=start_locks.renew,
        )

    assert calls["spawned"] == [_UUID]
    assert [(s["pid"], s["pid_start_ticks"]) for s in calls["stopped"]] == [(4242, 77)]
    assert start_locks.held == set()


def test_a_start_still_holding_its_locks_renews_both_before_the_spawn_and_before_the_state_write(
    monkeypatch, tmp_path, start_locks
):
    calls = _fresh_start_spies(monkeypatch)
    order = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: order.append("write"))

    def renew(channel_uuid, token):
        order.append(("spawned" if calls["spawned"] else "before", channel_uuid))
        return start_locks.renew(channel_uuid, token)

    result, _logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _UUID},
        {},
        tmp_path,
        acquire_lock=start_locks.acquire,
        release_lock=start_locks.release,
        renew_lock=renew,
    )

    slot = timeshift_buffer_plugin._START_SLOT_LOCK_ID
    assert result["status"] == "ok"
    assert order == [("before", _UUID), ("before", slot), ("spawned", _UUID), ("spawned", slot), "write"]
    assert calls["stopped"] == []


def test_start_ffmpeg_writes_the_owner_file_before_its_first_redis_call(tmp_path, monkeypatch):
    """The first Redis call after the spawn can park this greenlet; a later start that clears the directory
    meanwhile must find this ffmpeg named in the owner file, not have this file land on top of its own after."""
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())
    monkeypatch.setattr(timeshift_buffer_plugin, "_proc_start_ticks", lambda pid: 987654)
    owner_at_first_redis_call = []

    def shared_now():
        if not owner_at_first_redis_call:
            owner_at_first_redis_call.append(timeshift_buffer_plugin._read_owner_file(tmp_path / _UUID))
        return 5000.0

    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", shared_now)

    timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    assert owner_at_first_redis_call[0] is not None and owner_at_first_redis_call[0]["pid"] == 4242


def test_start_ffmpeg_reads_the_attribution_headers_before_the_reap_and_the_clear(tmp_path, monkeypatch):
    """The headers can query Dispatcharr's database, which may yield; from the clear to the spawn nothing should."""
    order = []
    monkeypatch.setattr(
        timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: order.append("spawn") or _FakeProc()
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_proc_start_ticks", lambda pid: 1)
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_input_headers", lambda *a: order.append("headers") or None)
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_reap_untracked_ffmpeg", lambda d, logger: order.append("reap") or False
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_clear_channel_dir", lambda d, logger: order.append("clear"))

    timeshift_buffer_plugin._start_ffmpeg(_UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger())

    assert order == ["headers", "reap", "clear", "spawn"]


def test_a_start_whose_reap_waited_past_its_locks_clears_and_spawns_nothing(tmp_path, monkeypatch):
    """Stopping an untracked ffmpeg waits on it, a yield under gevent: the locks are checked again after it, and
    lost, the directory (by then possibly a later start's) is left as it is."""
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "live.m3u8").write_text("a later start's playlist")
    spawned = []
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: spawned.append(1))
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_input_headers", lambda *a: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reap_untracked_ffmpeg", lambda d, logger: True)

    with pytest.raises(timeshift_buffer_plugin._StartLocksLost):
        timeshift_buffer_plugin._start_ffmpeg(
            _UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger(), still_held=lambda: False
        )

    assert spawned == []
    assert (channel_dir / "live.m3u8").read_text() == "a later start's playlist"


def test_a_start_whose_first_audio_map_probe_outlasted_its_locks_clears_and_spawns_nothing(tmp_path, monkeypatch):
    """The once-per-process audio-map probe runs ffmpeg, a yield under gevent: the locks are checked after it as after
    a reap, and only when it actually ran."""
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    (channel_dir / "live.m3u8").write_text("a later start's playlist")
    spawned = []
    monkeypatch.setattr(
        timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: spawned.append(cmd) or _FakeProc()
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_input_headers", lambda *a: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reap_untracked_ffmpeg", lambda d, logger: False)
    monkeypatch.setattr(timeshift_buffer_plugin, "_usable_audio_map_cache", timeshift_buffer_plugin._AUDIO_MAP_UNSET)
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_maps_audio_with", lambda s: True)

    with pytest.raises(timeshift_buffer_plugin._StartLocksLost):
        timeshift_buffer_plugin._start_ffmpeg(
            _UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger(), still_held=lambda: False
        )
    assert spawned == []
    assert (channel_dir / "live.m3u8").read_text() == "a later start's playlist"

    # probed now: a later start does not ask again, and passes the spelling on
    timeshift_buffer_plugin._start_ffmpeg(
        _UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger(), still_held=lambda: pytest.fail("asked")
    )
    assert timeshift_buffer_plugin._AUDIO_MAP_SPELLINGS[0] in spawned[0]


def test_a_reap_that_stopped_nothing_does_not_ask_for_the_locks_again(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())
    monkeypatch.setattr(timeshift_buffer_plugin, "_proc_start_ticks", lambda pid: 1)
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_input_headers", lambda *a: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_reap_untracked_ffmpeg", lambda d, logger: False)
    asked = []

    timeshift_buffer_plugin._start_ffmpeg(
        _UUID, {}, {"storage_path": str(tmp_path)}, _FakeLogger(), still_held=lambda: asked.append(1) or False
    )

    assert asked == []


def test_a_start_whose_reap_waited_past_its_locks_answers_retryable(monkeypatch, tmp_path, start_locks):
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_list_buffer_keys", lambda: [])
    spawned, written = [], []
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: spawned.append(1))
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_input_headers", lambda *a: None)
    monkeypatch.setattr(timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: written.append(uuid))
    reaped = []

    def reap(channel_dir, logger):
        reaped.append(1)
        return True

    monkeypatch.setattr(timeshift_buffer_plugin, "_reap_untracked_ffmpeg", reap)

    result, _logger = _run(
        monkeypatch,
        "start_buffer",
        {"channel_uuid": _UUID},
        {},
        tmp_path,
        acquire_lock=start_locks.acquire,
        release_lock=start_locks.release,
        renew_lock=lambda channel_uuid, token: not reaped,  # held until the reap's wait
    )

    assert result["status"] == "error" and result["retryable"] is True
    assert spawned == [] and written == []
    assert start_locks.held == set()


def test_an_owner_file_naming_another_running_ffmpeg_is_not_replaced(tmp_path, monkeypatch):
    """Popen can park a start before its owner file is written; a later start's file must survive it."""
    _write_owner(tmp_path, pid=5555, ticks=888, started_at=1.0)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: pid == 5555)
    logger = _FakeLogger()

    timeshift_buffer_plugin._write_owner_file(tmp_path, 4242, 777, 2.0, logger)

    assert timeshift_buffer_plugin._read_owner_file(tmp_path)["pid"] == 5555
    assert not list(tmp_path.glob("*.tmp"))
    assert any(level == "warning" and "another running ffmpeg" in msg for level, msg in logger.calls)


def test_an_owner_file_that_cannot_be_written_does_not_fail_the_start(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: False)

    def refuse(*_a, **_k):
        raise PermissionError("read-only")

    monkeypatch.setattr(timeshift_buffer_plugin.os, "replace", refuse)
    logger = _FakeLogger()

    timeshift_buffer_plugin._write_owner_file(tmp_path, 4242, 777, 2.0, logger)

    assert any(level == "exception" and "owner file" in msg for level, msg in logger.calls)


def test_an_owner_file_naming_a_dead_ffmpeg_or_the_same_one_is_replaced(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: pid == 4242)

    _write_owner(tmp_path, pid=5555, ticks=888, started_at=1.0)  # no longer running
    timeshift_buffer_plugin._write_owner_file(tmp_path, 4242, 777, 2.0, _FakeLogger())
    assert timeshift_buffer_plugin._read_owner_file(tmp_path) == {
        "pid": 4242,
        "pid_start_ticks": 777,
        "started_at": 2.0,
    }

    timeshift_buffer_plugin._write_owner_file(tmp_path, 4242, 777, 3.0, _FakeLogger())  # its own, rewritten
    assert timeshift_buffer_plugin._read_owner_file(tmp_path)["started_at"] == 3.0


# ---------------------------------------------------------------------
# File-server reads that name their viewer (0.8.17)
# ---------------------------------------------------------------------


def _viewer_id_of(request_path):
    return timeshift_buffer_plugin._viewer_id_from_query(timeshift_buffer_plugin._parse_request_url(request_path)[1])


def test_viewer_id_from_query_reads_the_query_param():
    path = f"/{_UUID}/seg_00042.ts?token=abc&viewer_id=0123456789abcdef"
    assert _viewer_id_of(path) == "0123456789abcdef"


@pytest.mark.parametrize(
    "query",
    ["", "?token=abc", "?token=abc&viewer_id=", "?viewer_id=" + "a" * 129],
)
def test_viewer_id_from_query_is_none_without_a_usable_id(query):
    assert _viewer_id_of(f"/{_UUID}/seg_00042.ts{query}") is None


def test_viewer_id_from_query_takes_the_first_of_repeated_params_and_decodes_it():
    path = f"/{_UUID}/live.m3u8?viewer_id=a%20b&viewer_id=other"
    assert _viewer_id_of(path) == "a b"
    assert _viewer_id_of("?viewer_id=" + "a" * 128) == "a" * 128


def _state_store(monkeypatch, initial):
    """An in-memory stand-in for the buffer state in Redis, behind _update_buffer_state()'s own get and CAS."""
    store = {uuid: copy.deepcopy(state) for uuid, state in initial.items()}
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_get_buffer_state", lambda uuid: copy.deepcopy(store[uuid]) if uuid in store else None
    )
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_cas_buffer_state",
        lambda uuid, expected, updated: store.update({uuid: copy.deepcopy(updated)}) or True,
    )
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_set_buffer_state", lambda uuid, s: store.update({uuid: copy.deepcopy(s)})
    )
    return store


def _touch_as_request(path):
    handler = _fake_handler(path, server=types.SimpleNamespace(plugin_logger=_FakeLogger()))
    timeshift_buffer_plugin._BufferRequestHandler._touch_heartbeat(handler, _UUID)


def test_a_read_that_names_its_viewer_refreshes_that_viewers_own_stamp(monkeypatch):
    store = _state_store(
        monkeypatch,
        {_UUID: {"channel_uuid": _UUID, "viewers": ["A", "B"], "viewer_heartbeats": {"A": 1.0, "B": 1.0}}},
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 50.0)
    _touch_as_request(f"/{_UUID}/seg_00042.ts?token=t&viewer_id=A")
    assert store[_UUID]["last_heartbeat"] == 50.0
    assert store[_UUID]["viewer_heartbeats"] == {"A": 50.0, "B": 1.0}


def test_a_read_that_names_no_viewer_refreshes_only_the_buffer_wide_stamp(monkeypatch):
    store = _state_store(
        monkeypatch, {_UUID: {"channel_uuid": _UUID, "viewers": ["A"], "viewer_heartbeats": {"A": 1.0}}}
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 50.0)
    _touch_as_request(f"/{_UUID}/seg_00042.ts?token=t")
    assert store[_UUID]["last_heartbeat"] == 50.0
    assert store[_UUID]["viewer_heartbeats"] == {"A": 1.0}


def test_a_read_from_a_viewer_that_just_stopped_does_not_add_it_back(monkeypatch):
    """An in-flight segment read after the viewer's own stop_buffer goes through the same stop mark as a late
    heartbeat (0.8.16): otherwise the stop would not be the last one and the buffer would outlive its viewers."""
    store = _state_store(
        monkeypatch,
        {_UUID: {"channel_uuid": _UUID, "viewers": ["B"], "viewer_heartbeats": {"B": 1.0}, "stopped_viewers": {}}},
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 50.0)
    timeshift_buffer_plugin._record_stopped_viewer(store[_UUID], "A", 45.0)
    _touch_as_request(f"/{_UUID}/seg_00042.ts?token=t&viewer_id=A")
    assert store[_UUID]["viewers"] == ["B"]


def test_a_viewer_whose_heartbeats_fail_but_whose_reads_work_survives_another_viewers_stop(monkeypatch, tmp_path):
    """The 2026-10-23 bug sweep's finding: viewer A's heartbeat calls fail for longer than the idle timeout while its
    segment reads keep working. The reaper dropped A from the list (only its heartbeat moved its stamp), and B's
    stop_buffer then found the list empty and ended the buffer under A. A's reads now name A, so its stamp moves."""
    store = _state_store(
        monkeypatch,
        {
            _UUID: {
                "channel_uuid": _UUID,
                "viewers": ["A", "B"],
                "viewer_heartbeats": {"A": 1000.0, "B": 1000.0},
                "last_heartbeat": 1000.0,
            }
        },
    )
    shared = [1000.0]
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: shared[0])
    clock = _FakeMonotonic()
    tracker = timeshift_buffer_plugin._IdleTracker(clock=clock)
    for _tick in range(5):  # one reaper tick every 15 s for 75 s, idle timeout 30 s
        stale = timeshift_buffer_plugin._stale_viewers(store[_UUID], _UUID, 30, tracker)
        # the reaper's own write-back (_reaper_loop()), so a viewer judged stale really leaves the list
        timeshift_buffer_plugin._update_buffer_state(
            _UUID, lambda f, g=stale: f if timeshift_buffer_plugin._drop_stale_viewers(f, g) else None
        )
        clock.now += 15.0
        shared[0] += 15.0
        _touch_as_request(f"/{_UUID}/seg_00042.ts?token=t&viewer_id=A")  # A reads; its heartbeat calls fail
        timeshift_buffer_plugin._update_buffer_state(
            _UUID, lambda s: timeshift_buffer_plugin._apply_heartbeat(s, shared[0], "B")
        )
    teardown_calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardown_calls.append(s))

    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "B"}, {}, tmp_path)

    assert teardown_calls == []
    assert result["remaining_viewers"] == 1
    assert store[_UUID]["viewers"] == ["A"]


def test_a_read_carrying_a_replaced_buffers_token_writes_nothing():
    """The token is checked with one read and the write re-reads: a replacement landing in between must not get the
    old buffer's viewer registered (the check heartbeat and get_live_manifest make inside their atomic update)."""
    state = {"channel_uuid": _UUID, "access_token": "new", "viewers": ["B"], "viewer_heartbeats": {"B": 1.0}}
    assert timeshift_buffer_plugin._apply_read_heartbeat(state, 50.0, "A", "old") is None
    assert timeshift_buffer_plugin._apply_read_heartbeat(state, 50.0, "B", "new")["viewer_heartbeats"] == {"B": 50.0}


def test_a_read_lists_only_a_viewer_an_action_registered():
    state = {}
    timeshift_buffer_plugin._attach_viewer(state, 10.0, "v1", None)
    timeshift_buffer_plugin._apply_heartbeat(state, 11.0, "v2")  # the heartbeat and get_live_manifest actions
    assert state["known_viewers"] == ["v1", "v2"]
    timeshift_buffer_plugin._drop_stale_viewers(state, {"v2": 11.0})  # the reaper's prune
    assert state["viewers"] == ["v1"]

    timeshift_buffer_plugin._apply_read_heartbeat(state, 50.0, "intruder", None)
    assert state["viewers"] == ["v1"] and "intruder" not in state["viewer_heartbeats"]
    assert state["last_heartbeat"] == 50.0  # still a read: the buffer-wide stamp moves
    timeshift_buffer_plugin._apply_read_heartbeat(state, 60.0, "v2", None)
    assert state["viewers"] == ["v1", "v2"]  # pruned but still reading (0.8.17)


def test_a_read_does_not_list_a_stopped_viewer_again_even_after_its_mark_has_run_out():
    """The id travels beside the token in the same URL, so whoever has one has the other."""
    state = {}
    timeshift_buffer_plugin._attach_viewer(state, 10.0, "v1", None)
    timeshift_buffer_plugin._attach_viewer(state, 10.0, "v2", None)
    timeshift_buffer_plugin._detach_viewer(state, "v1", 20.0)
    timeshift_buffer_plugin._apply_read_heartbeat(state, 21.0, "v1", None)
    assert state["viewers"] == ["v2"] and state["last_heartbeat"] == 10.0  # a straggler keeps nothing alive
    later = 20.0 + timeshift_buffer_plugin._STOPPED_VIEWER_TTL_SECONDS
    timeshift_buffer_plugin._apply_read_heartbeat(state, later, "v1", None)
    assert state["viewers"] == ["v2"]
    timeshift_buffer_plugin._attach_viewer(state, later, "v1", None)  # an explicit start is that viewer coming back
    assert state["viewers"] == ["v2", "v1"]


def test_a_listed_viewer_of_a_buffer_started_by_an_older_version_is_known():
    state = {"viewers": ["v1"], "viewer_heartbeats": {"v1": 1.0}}
    timeshift_buffer_plugin._apply_read_heartbeat(state, 50.0, "v1", None)
    assert state["viewer_heartbeats"] == {"v1": 50.0} and state["known_viewers"] == ["v1"]


def test_a_token_holders_reads_do_not_outlive_the_last_real_viewers_stop(monkeypatch, tmp_path):
    """The 2026-12-17 security sweep's finding: one HEAD naming any viewer_id registered it, and the real viewer's stop
    then left the buffer, with its provider connection, running for as long as the token's holder kept asking."""
    store = _state_store(monkeypatch, {})
    state = {"channel_uuid": _UUID, "access_token": "t"}
    timeshift_buffer_plugin._attach_viewer(state, 40.0, "real", None)
    store[_UUID] = state
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 50.0)
    teardown_calls = []
    monkeypatch.setattr(timeshift_buffer_plugin, "_teardown_buffer", lambda s, logger, **kw: teardown_calls.append(s))

    _touch_as_request(f"/{_UUID}/live.m3u8?token=t&viewer_id=anything")
    result, _logger = _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "real"}, {}, tmp_path)

    assert result == {"status": "ok", "message": "Buffer stopped"}
    assert len(teardown_calls) == 1


def test_a_read_through_the_file_server_checks_its_token_inside_the_update(monkeypatch):
    store = _state_store(
        monkeypatch,
        {_UUID: {"channel_uuid": _UUID, "access_token": "new", "viewers": ["B"], "viewer_heartbeats": {"B": 1.0}}},
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 50.0)
    _touch_as_request(f"/{_UUID}/seg_00042.ts?token=old&viewer_id=A")
    assert store[_UUID]["viewers"] == ["B"]
    assert "last_heartbeat" not in store[_UUID]


# ---------------------------------------------------------------------
# A video stream that is declared and never sent: the one restart without the audio map
# ---------------------------------------------------------------------

_UNSENT_VIDEO_LOG = (
    "[mpegts @ 0x1] Could not find codec parameters for stream 0 (Video: h264 ([27][0][0][0] / 0x001B), none): "
    "unspecified size\nConsider increasing the value for the 'analyzeduration' (0) and 'probesize' (5000000) options\n"
)


def _mapped_state(**overrides):
    return {"audio_map": "0:a:u?", "started_at": 100.0, **overrides}


def test_a_start_with_no_playlist_is_restarted_once_it_is_overdue_and_the_video_warning_is_logged():
    should = timeshift_buffer_plugin._should_restart_without_audio_map
    # two seconds of segment plus the ten of grace
    assert should(_mapped_state(), 112.0, 2, _UNSENT_VIDEO_LOG) is True
    assert should(_mapped_state(), 111.9, 2, _UNSENT_VIDEO_LOG) is False
    # a longer segment closes later, so the playlist is overdue later
    assert should(_mapped_state(), 115.9, 6, _UNSENT_VIDEO_LOG) is False
    assert should(_mapped_state(), 116.0, 6, _UNSENT_VIDEO_LOG) is True


# What the segment muxer adds after the warning when it refuses that stream, and ffmpeg exits (measured with 6.1).
_NO_PICTURE_SIZE_EXIT_LOG = (
    _UNSENT_VIDEO_LOG
    + "[segment @ 0x2] dimensions not set\n"
    + "[out#0/segment @ 0x3] Could not write header (incorrect codec parameters ?): Invalid argument\n"
)


def test_a_start_that_exited_on_the_segment_muxers_refusal_is_restarted_at_once():
    """The segment muxer (0.8.19) does not wait on a video stream with no picture size, it refuses it and ffmpeg exits:
    nothing more is coming, so there is no time to wait out."""
    should = timeshift_buffer_plugin._should_restart_without_audio_map
    assert should(_mapped_state(), 101.0, 2, _NO_PICTURE_SIZE_EXIT_LOG, alive=False) is True
    # exited for another reason (a refused connection, a provider limit): its own failure, reported as such
    assert should(_mapped_state(), 101.0, 2, _UNSENT_VIDEO_LOG, alive=False) is False
    assert should(_mapped_state(), 101.0, 2, "[segment @ 0x2] dimensions not set\n", alive=False) is False
    assert should(
        _mapped_state(restarted_without_audio_map=True), 101.0, 2, _NO_PICTURE_SIZE_EXIT_LOG, alive=False
    ) is (False)
    assert should(_mapped_state(audio_map=None), 101.0, 2, _NO_PICTURE_SIZE_EXIT_LOG, alive=False) is False


def test_the_restart_comes_early_enough_for_the_new_ffmpeg_to_finish_inside_the_addons_wait():
    """The restarted ffmpeg needs about 6 s plus a segment for its first playlist, and the addon waits 30 s: with long
    segments `segment_seconds + 10` came too late, and such a channel never played (found by the branch's review)."""
    due = timeshift_buffer_plugin._unsent_video_restart_due_seconds
    assert [due(s) for s in (1, 2, 6, 7, 8, 10, 14, 18, 20)] == [11, 12, 16, 17, 16, 14, 10, 6, 6]
    for segment_seconds in range(1, 19):
        assert due(segment_seconds) + 6 + segment_seconds <= 30


def test_no_restart_without_the_warning_or_once_already_restarted_or_on_the_fallback_argv():
    should = timeshift_buffer_plugin._should_restart_without_audio_map
    # a slow source with no such warning: restarting would not help it
    assert should(_mapped_state(), 200.0, 2, "[http @ 0x1] Opening 'http://...' for reading\n") is False
    # an audio stream with no parameters is not the case this handles
    audio_only_warning = "Could not find codec parameters for stream 1 (Audio: mp2, 0 channels): unspecified frame size"
    assert should(_mapped_state(), 200.0, 2, audio_only_warning) is False
    assert should(_mapped_state(restarted_without_audio_map=True), 200.0, 2, _UNSENT_VIDEO_LOG) is False
    assert should(_mapped_state(audio_map=None), 200.0, 2, _UNSENT_VIDEO_LOG) is False
    assert should({"audio_map": "0:a:u?"}, 200.0, 2, _UNSENT_VIDEO_LOG) is False
    assert should(_mapped_state(started_at=True), 200.0, 2, _UNSENT_VIDEO_LOG) is False


def test_start_ffmpeg_records_its_audio_map_and_what_a_restart_needs_to_connect_the_same_way(tmp_path, monkeypatch):
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: _FakeProc())
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_input_headers", lambda uuid, params, logger: None)

    state = timeshift_buffer_plugin._start_ffmpeg(
        _UUID,
        {"username": "alice", "client_ip": "192.0.2.7", "viewer_id": "v1", "channel_uuid": _UUID},
        {"storage_path": str(tmp_path)},
        _FakeLogger(),
    )

    assert state["audio_map"] == "0:a:u?"
    # only the two attribution inputs, never the -headers string (it carries a bearer token)
    assert state["input_params"] == {"username": "alice", "client_ip": "192.0.2.7"}


def test_start_ffmpeg_without_the_audio_map_neither_probes_nor_maps(tmp_path, monkeypatch):
    seen = {}

    def fake_popen(cmd, **kw):
        seen["cmd"] = cmd
        return _FakeProc()

    def no_probe(spelling):
        raise AssertionError("a restart without the audio map must not run the probe")

    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", fake_popen)
    monkeypatch.setattr(timeshift_buffer_plugin, "_usable_audio_map_cache", timeshift_buffer_plugin._AUDIO_MAP_UNSET)
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_maps_audio_with", no_probe)
    monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_input_headers", lambda uuid, params, logger: None)

    state = timeshift_buffer_plugin._start_ffmpeg(
        _UUID, {"username": "alice"}, {"storage_path": str(tmp_path)}, _FakeLogger(), use_audio_map=False
    )

    assert "-map" not in seen["cmd"] and "-sn" in seen["cmd"]
    assert state["audio_map"] is None
    assert state["input_params"] == {"username": "alice"}  # kept for a restart without the audio map


class _RestartRig:
    """A buffer stuck on a video stream that is never sent, around _restart_without_audio_map(): state in an in-memory
    store, the old ffmpeg alive until stopped, the new one spawned by a fake Popen."""

    OLD_PID = 1111
    NEW_PID = 4242

    def __init__(self, monkeypatch, tmp_path, start_locks, **state_overrides):
        self.tmp_path = tmp_path
        self.locks = start_locks
        self.channel_dir = tmp_path / _UUID
        self.channel_dir.mkdir()
        (self.channel_dir / "ffmpeg.log").write_text(_UNSENT_VIDEO_LOG)
        self.state = {
            "channel_uuid": _UUID,
            "pid": self.OLD_PID,
            "pid_start_ticks": 7,
            "started_at": 100.0,
            "last_heartbeat": 111.0,
            "storage_path": str(tmp_path),
            "http_port": 9192,
            "playlist_path": str(self.channel_dir / "live.m3u8"),
            "playlist_route": f"/{_UUID}/live.m3u8",
            "log_path": str(self.channel_dir / "ffmpeg.log"),
            "audio_map": "0:a:u?",
            "input_params": {"username": "alice", "client_ip": "192.0.2.7"},
            "viewers": ["v1"],
            "viewer_heartbeats": {"v1": 111.0},
            "access_token": "tok",
            **state_overrides,
        }
        self.store = _state_store(monkeypatch, {_UUID: self.state})
        self.alive = {self.OLD_PID}
        self.stopped = []
        self.spawned = []
        self.header_params = []
        self.on_spawn = None
        self.on_stop = None
        self.signals = []
        monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 112.0)
        monkeypatch.setattr(timeshift_buffer_plugin, "_proc_start_ticks", lambda pid: 9)
        monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: pid in self.alive)
        monkeypatch.setattr(timeshift_buffer_plugin, "_stop_ffmpeg", self._stop)
        monkeypatch.setattr(timeshift_buffer_plugin, "_ffmpeg_input_headers", self._headers)
        monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", self._popen)
        self.removed = []
        monkeypatch.setattr(timeshift_buffer_plugin, "_delete_buffer_state", lambda uuid: self.store.pop(uuid, None))
        monkeypatch.setattr(
            timeshift_buffer_plugin, "_remove_channel_files", lambda state, logger: self.removed.append(state["pid"])
        )

    def _stop(self, state, logger, first_signal=signal.SIGTERM):
        self.stopped.append(state["pid"])
        self.signals.append(first_signal)
        self.alive.discard(state["pid"])
        if self.on_stop:
            self.on_stop()

    def _headers(self, uuid, params, logger):
        self.header_params.append(dict(params))
        return None

    def _popen(self, cmd, **kw):
        self.spawned.append(cmd)
        self.alive.add(self.NEW_PID)
        if self.on_spawn:
            self.on_spawn()
        return _FakeProc()

    def restart(self, settings=None):
        logger = _FakeLogger()
        result = timeshift_buffer_plugin._restart_without_audio_map(
            _UUID, copy.deepcopy(self.state), settings or {"storage_path": str(self.tmp_path)}, logger
        )
        return result, logger


def test_a_stuck_buffer_is_restarted_without_the_audio_map_keeping_its_viewers_and_token(
    monkeypatch, tmp_path, start_locks
):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)

    restarted, logger = rig.restart()

    assert restarted is True
    assert rig.stopped == [rig.OLD_PID]
    [cmd] = rig.spawned
    assert "-map" not in cmd and "-sn" in cmd
    # connected as the original start did: same account, same viewer address
    assert rig.header_params == [{"username": "alice", "client_ip": "192.0.2.7"}]
    state = rig.store[_UUID]
    assert (state["pid"], state["pid_start_ticks"], state["started_at"]) == (rig.NEW_PID, 9, 112.0)
    # killed outright: on SIGTERM its muxer would flush a playlist of the old instance under the same token
    assert rig.signals == [signal.SIGKILL]
    assert state["restarted_from"] == {"pid": rig.OLD_PID, "started_at": 100.0}
    assert "restarting_since" not in state
    assert state["audio_map"] is None
    assert state["restarted_without_audio_map"] is True
    # kept: a later restart after a stream switch connects the same way (_restart_after_stream_switch())
    assert state["input_params"] == {"username": "alice", "client_ip": "192.0.2.7"}
    # the waiting client's token and registration still hold
    assert state["access_token"] == "tok"
    assert state["viewers"] == ["v1"]
    assert state["viewer_heartbeats"] == {"v1": 111.0}
    assert start_locks.held == set()
    assert any(level == "warning" and "restarting it once" in msg for level, msg in logger.calls)


def test_no_restart_while_another_start_holds_the_channel_lock(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    start_locks.held.add(_UUID)

    assert rig.restart()[0] is False
    assert rig.stopped == [] and rig.spawned == []


@pytest.mark.parametrize(
    "change",
    [
        pytest.param(lambda s: s.update(pid=2222, started_at=105.0), id="replaced-by-another-instance"),
        pytest.param(lambda s: s.update(stopping=True), id="being-stopped"),
        pytest.param(lambda s: s.update(restarted_without_audio_map=True), id="already-restarted"),
    ],
)
def test_no_restart_when_the_buffer_changed_before_the_lock_was_taken(monkeypatch, tmp_path, start_locks, change):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    change(rig.store[_UUID])

    assert rig.restart()[0] is False
    assert rig.stopped == [] and rig.spawned == []


def test_no_restart_once_the_playlist_has_appeared(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    (rig.channel_dir / "live.m3u8").write_text("#EXTM3U\n")

    assert rig.restart()[0] is False
    assert rig.stopped == [] and rig.spawned == []


def test_no_restart_into_a_storage_path_the_buffer_does_not_run_on(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)

    assert rig.restart({"storage_path": str(tmp_path / "elsewhere")})[0] is False
    assert rig.stopped == [] and rig.spawned == []


def test_a_restart_whose_buffer_is_stopped_meanwhile_stops_its_new_ffmpeg(monkeypatch, tmp_path, start_locks):
    """A stop_buffer does not take the start lock: one that marks the buffer stopping while the new ffmpeg spawns
    must not have that ffmpeg adopted into the state it is tearing down, or left running with nothing tracking it."""
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    rig.on_spawn = lambda: rig.store[_UUID].update(stopping=True)

    restarted, _logger = rig.restart()

    assert restarted is False
    assert rig.stopped == [rig.OLD_PID, rig.NEW_PID]
    assert rig.store[_UUID]["pid"] == rig.OLD_PID


def test_get_live_manifest_restarts_a_stuck_start_once_and_reports_not_ready(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    params = {"channel_uuid": _UUID, "viewer_id": "v1", "access_token": "tok"}
    # _run() installs its own always-free locks; these keep the rig's
    locks = {"acquire_lock": start_locks.acquire, "release_lock": start_locks.release, "renew_lock": start_locks.renew}

    first, _logger = _run(monkeypatch, "get_live_manifest", params, {}, tmp_path, **locks)
    assert first["status"] == "error" and "fatal" not in first
    assert "restarted the buffer without the audio map" in first["message"]
    assert len(rig.spawned) == 1

    # still no playlist on the next poll: no second restart
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 140.0)
    second, _logger = _run(monkeypatch, "get_live_manifest", params, {}, tmp_path, **locks)
    assert second == {
        "status": "error",
        "message": "live playlist not found -- the buffer may not have produced any segments yet",
    }
    assert len(rig.spawned) == 1


def test_get_live_manifest_restarts_a_start_the_segment_muxer_refused_instead_of_failing_it(
    monkeypatch, tmp_path, start_locks
):
    """A mapped start whose ffmpeg exited on "dimensions not set" (a video stream never sent, or a join between two
    keyframes further apart than the probe) is restarted on the fallback (the hls muxer, ffmpeg's own pick), not torn
    down as failed: the poll hears "not ready" and the buffer goes on as 0.8.18's fallback did."""
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    # the probe's decoder errors come first, far past the head the alive case reads; the warning and the refusal last
    (rig.channel_dir / "ffmpeg.log").write_text(
        "[h264 @ 0x4] non-existing PPS 0 referenced\n" * 5000 + _NO_PICTURE_SIZE_EXIT_LOG
    )
    rig.alive.clear()
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 107.0)  # long before the alive case is due
    params = {"channel_uuid": _UUID, "viewer_id": "v1", "access_token": "tok"}
    locks = {"acquire_lock": start_locks.acquire, "release_lock": start_locks.release, "renew_lock": start_locks.renew}

    result, _logger = _run(monkeypatch, "get_live_manifest", params, {}, tmp_path, **locks)

    assert result["status"] == "error" and "fatal" not in result
    assert "restarted the buffer without the audio map" in result["message"]
    [cmd] = rig.spawned
    assert "-map" not in cmd and cmd[cmd.index("-f") + 1] == "hls"
    state = rig.store[_UUID]
    assert state["pid"] == rig.NEW_PID and state["restarted_without_audio_map"] is True
    assert rig.removed == []


def _refused_switch_rig(monkeypatch, tmp_path, start_locks, log):
    """A buffer after a stream-switch restart (playlist and segments on disk, `restarted_from` set) whose adopted ffmpeg
    has exited, with `log` its ffmpeg.log."""
    rig = _RestartRig(
        monkeypatch,
        tmp_path,
        start_locks,
        restarted_from={"pid": 999, "started_at": 90.0},
        visible_segments=1800,
        segment_keep_extra=1800,
    )
    (rig.channel_dir / "live.m3u8").write_text(
        "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:0\n#EXTINF:2.0,\nseg_00000.ts\n#EXTINF:2.0,\nseg_00001.ts\n"
    )
    for name in ("seg_00000.ts", "seg_00001.ts"):
        (rig.channel_dir / name).write_bytes(b"\x47" * 188)
    (rig.channel_dir / "ffmpeg.log").write_text(log)
    rig.alive.clear()
    return rig


def test_a_switch_whose_new_ffmpeg_was_refused_after_its_adoption_is_restarted_on_the_fallback(
    monkeypatch, tmp_path, start_locks
):
    """The restart's new ffmpeg joins a stream whose keyframes are further apart than its probe: the segment muxer
    refuses the video after the 1.5 s overlap, so the old ffmpeg is already gone and the new one adopted (found by the
    branch's review). The poll restarts it once on the hls fallback, carrying the playlist on, and does not tell the
    viewer the buffer ended."""
    rig = _refused_switch_rig(monkeypatch, tmp_path, start_locks, _NO_PICTURE_SIZE_EXIT_LOG)
    params = {"channel_uuid": _UUID, "viewer_id": "v1", "access_token": "tok"}
    locks = {"acquire_lock": start_locks.acquire, "release_lock": start_locks.release, "renew_lock": start_locks.renew}

    result, logger = _run(monkeypatch, "get_live_manifest", params, {}, tmp_path, **locks)

    assert result["status"] == "ok" and result["ended"] is False
    assert [seg["filename"] for seg in result["segments"]] == ["seg_00000.ts", "seg_00001.ts"]
    [cmd] = rig.spawned
    assert "-map" not in cmd and cmd[cmd.index("-f") + 1] == "hls"
    assert cmd[cmd.index("-start_number") + 1] == "2"
    assert json.loads((rig.channel_dir / "earlier.json").read_text())[0] == [0, "seg_00000.ts", 2000]
    state = rig.store[_UUID]
    assert state["pid"] == rig.NEW_PID and state["restarted_without_audio_map"] is True
    assert any("followed channel" in msg for _level, msg in logger.calls)


@pytest.mark.parametrize(
    "log,change",
    [
        pytest.param("[http @ 0x1] Connection reset by peer\n", {}, id="exited-for-another-reason"),
        pytest.param(_NO_PICTURE_SIZE_EXIT_LOG, {"restarted_without_audio_map": True}, id="already-restarted-once"),
        pytest.param(_NO_PICTURE_SIZE_EXIT_LOG, {"audio_map": None}, id="already-on-the-fallback"),
    ],
)
def test_an_ended_buffer_is_otherwise_left_ended(monkeypatch, tmp_path, start_locks, log, change):
    rig = _refused_switch_rig(monkeypatch, tmp_path, start_locks, log)
    rig.store[_UUID].update(change)
    params = {"channel_uuid": _UUID, "viewer_id": "v1", "access_token": "tok"}
    locks = {"acquire_lock": start_locks.acquire, "release_lock": start_locks.release, "renew_lock": start_locks.renew}

    result, _logger = _run(monkeypatch, "get_live_manifest", params, {}, tmp_path, **locks)

    assert result["status"] == "ok" and result["ended"] is True
    assert rig.spawned == []


def test_get_live_manifest_still_fails_a_start_that_exited_for_another_reason(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    (rig.channel_dir / "ffmpeg.log").write_text("[http @ 0x1] HTTP error 403 Forbidden\n")
    rig.alive.clear()
    params = {"channel_uuid": _UUID, "viewer_id": "v1", "access_token": "tok"}
    locks = {"acquire_lock": start_locks.acquire, "release_lock": start_locks.release, "renew_lock": start_locks.renew}

    result, _logger = _run(monkeypatch, "get_live_manifest", params, {}, tmp_path, **locks)

    assert result["fatal"] is True
    assert rig.spawned == []
    assert _UUID not in rig.store


def test_get_live_manifest_does_not_restart_a_start_that_is_merely_slow(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 111.0)
    locks = {"acquire_lock": start_locks.acquire, "release_lock": start_locks.release, "renew_lock": start_locks.renew}

    result, _logger = _run(
        monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "access_token": "tok"}, {}, tmp_path, **locks
    )

    assert "live playlist not found" in result["message"]
    assert rig.spawned == [] and rig.stopped == []


def test_the_buffer_is_marked_restarting_before_its_ffmpeg_is_killed(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    seen = []
    rig.on_stop = lambda: seen.append(rig.store[_UUID].get("restarting_since"))

    assert rig.restart()[0] is True
    assert seen[0] == 112.0


def _poll(monkeypatch, tmp_path, start_locks, token="tok"):
    locks = {"acquire_lock": start_locks.acquire, "release_lock": start_locks.release, "renew_lock": start_locks.renew}
    result, _logger = _run(
        monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "viewer_id": "v2", "access_token": token}, {},
        tmp_path, **locks,
    )  # fmt: skip
    return result


def test_another_viewers_poll_during_a_restart_hears_not_ready_and_leaves_the_buffer(
    monkeypatch, tmp_path, start_locks
):
    """Between the kill and the adoption Redis names a dead ffmpeg; a second viewer's poll in that window tore the
    buffer down as failed, and both viewers got a fatal answer (found by the branch's review)."""
    rig = _RestartRig(monkeypatch, tmp_path, start_locks, restarting_since=111.0)
    rig.alive.clear()

    result = _poll(monkeypatch, tmp_path, start_locks)

    assert result == {"status": "error", "message": "the buffer is being restarted -- retry in a moment"}
    assert rig.store[_UUID]["pid"] == rig.OLD_PID and not rig.store[_UUID].get("stopping")
    assert rig.removed == []


def test_a_restart_marker_that_has_run_out_no_longer_protects_a_dead_buffer(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks, restarting_since=112.0 - 31)
    rig.alive.clear()

    result = _poll(monkeypatch, tmp_path, start_locks)

    assert result["fatal"] is True
    assert _UUID not in rig.store


def test_a_poll_that_read_the_old_instance_hears_not_ready_once_the_restart_has_adopted_its_ffmpeg(
    monkeypatch, tmp_path, start_locks
):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    assert rig.restart()[0] is True
    adopted = copy.deepcopy(rig.store[_UUID])
    reads = iter([copy.deepcopy(rig.state)])  # the poll's first read: the instance before the restart
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_get_buffer_state",
        lambda uuid: next(reads, None) or copy.deepcopy(rig.store.get(uuid)),
    )
    rig.alive.discard(rig.OLD_PID)

    result = _poll(monkeypatch, tmp_path, start_locks)

    assert result == {"status": "error", "message": "the buffer is being restarted -- retry in a moment"}
    assert rig.store[_UUID]["pid"] == adopted["pid"] and not rig.store[_UUID].get("stopping")


@pytest.mark.parametrize(
    "fail",
    [
        pytest.param(lambda rig, locks: setattr(rig, "on_stop", lambda: locks.held.discard(_UUID)), id="lock-lost"),
        pytest.param(
            lambda rig, locks: setattr(rig, "_popen", lambda cmd, **kw: (_ for _ in ()).throw(OSError("no fork"))),
            id="spawn-fails",
        ),
    ],
)
def test_a_restart_that_fails_after_the_kill_clears_its_marker(monkeypatch, tmp_path, start_locks, fail):
    """The old ffmpeg is gone and nothing replaced it: the marker is cleared so the next poll reports the failure at
    once instead of "not ready" until the marker runs out."""
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    fail(rig, start_locks)
    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", lambda cmd, **kw: rig._popen(cmd, **kw))

    restarted, _logger = rig.restart()

    assert restarted is False
    assert rig.stopped == [rig.OLD_PID]
    state = rig.store[_UUID]
    assert state["pid"] == rig.OLD_PID and "restarting_since" not in state


def _fail_the_adopt_write(monkeypatch, rig, written=False, resent=False):
    """Redis drops the connection on the write that adopts the new ffmpeg (`written`: after storing it, the reply lost;
    `resent`: the client then sends it again and is refused, the state no longer being the expected one), and answers
    again from the next one on."""
    store_state = timeshift_buffer_plugin._cas_buffer_state

    def cas(uuid, expected, updated):
        if updated["pid"] != rig.NEW_PID:
            return store_state(uuid, expected, updated)
        if written:
            store_state(uuid, expected, updated)
        if resent:
            return False
        raise ConnectionError("redis blinked")

    monkeypatch.setattr(timeshift_buffer_plugin, "_cas_buffer_state", cas)


def test_a_restart_whose_adopt_write_fails_stops_its_new_ffmpeg(monkeypatch, tmp_path, start_locks):
    """The new ffmpeg ran on with the state still naming the old one: nothing tracked it, so it held a provider
    connection and kept writing segments nobody swept (2026-12-12 sweep). None is left running, and the state names a
    dead one without a marker, which the next poll sees at once."""
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    _fail_the_adopt_write(monkeypatch, rig)

    with pytest.raises(ConnectionError, match="redis blinked"):
        rig.restart()

    assert rig.stopped == [rig.OLD_PID, rig.NEW_PID]
    assert rig.alive == set()
    state = rig.store[_UUID]
    assert state["pid"] == rig.OLD_PID and "restarting_since" not in state
    assert start_locks.held == set()


@pytest.mark.parametrize("resent", [False, True], ids=["raises", "resent-by-the-client-and-refused"])
@pytest.mark.parametrize("rig_name", ["_RestartRig", "_SwitchRig"])
def test_a_restart_whose_adopt_write_was_stored_unconfirmed_keeps_its_new_ffmpeg(
    monkeypatch, tmp_path, start_locks, rig_name, resent
):
    """The state names the new ffmpeg and the viewers are on it: stopping it would end a working buffer (found by the
    branch's review)."""
    rig = globals()[rig_name](monkeypatch, tmp_path, start_locks)
    _fail_the_adopt_write(monkeypatch, rig, written=True, resent=resent)

    restarted, logger = rig.restart()

    assert restarted is True
    assert rig.alive == {rig.NEW_PID}
    state = rig.store[_UUID]
    assert state["pid"] == rig.NEW_PID and state["viewers"] == ["v1"] and "restarting_since" not in state
    assert any(level == "warning" and "keeping it" in msg for level, msg in logger.calls)


def test_a_stop_that_follows_an_unconfirmed_adopt_write_still_gets_its_new_ffmpeg_stopped(
    monkeypatch, tmp_path, start_locks
):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    _fail_the_adopt_write(monkeypatch, rig, written=True)
    adopt_write = timeshift_buffer_plugin._cas_buffer_state

    def cas(uuid, expected, updated):
        try:
            return adopt_write(uuid, expected, updated)
        except ConnectionError:
            rig.store[uuid]["stopping"] = True
            raise

    monkeypatch.setattr(timeshift_buffer_plugin, "_cas_buffer_state", cas)

    with pytest.raises(ConnectionError, match="redis blinked"):
        rig.restart()

    assert rig.alive == set()


def test_a_restart_that_loses_redis_for_good_at_the_adopt_write_still_stops_its_new_ffmpeg(
    monkeypatch, tmp_path, start_locks
):
    """The marker cannot be cleared either; it runs out by itself (_restart_in_progress())."""
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)

    def redis_goes_away():
        def down(*args):
            raise ConnectionError("redis is unreachable")

        monkeypatch.setattr(timeshift_buffer_plugin, "_get_buffer_state", down)

    rig.on_spawn = redis_goes_away

    with pytest.raises(ConnectionError):
        rig.restart()

    assert rig.stopped == [rig.OLD_PID, rig.NEW_PID]
    assert rig.alive == set()


def test_no_restart_on_a_port_the_buffer_does_not_run_on(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)

    assert rig.restart({"storage_path": str(tmp_path), "http_port": 9300})[0] is False
    assert rig.stopped == [] and rig.spawned == []


def test_a_restart_whose_state_is_deleted_meanwhile_stops_its_new_ffmpeg(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    rig.on_spawn = lambda: rig.store.pop(_UUID)

    assert rig.restart()[0] is False
    assert rig.stopped == [rig.OLD_PID, rig.NEW_PID]
    assert _UUID not in rig.store


def test_a_stop_decided_before_a_restart_landed_follows_it_to_the_new_ffmpeg(monkeypatch, tmp_path, start_locks):
    """stop_all and a stop with no viewer_id end the channel's buffer whichever instance runs it: one that read the
    state before the restart adopted its ffmpeg was declined as "replaced", and the new ffmpeg ran on."""
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    assert rig.restart()[0] is True

    assert timeshift_buffer_plugin._teardown_following_a_restart(copy.deepcopy(rig.state), _FakeLogger()) is True
    assert rig.stopped == [rig.OLD_PID, rig.NEW_PID]
    assert _UUID not in rig.store


def test_a_stop_decided_on_an_older_instance_does_not_follow_into_an_unrelated_one(monkeypatch, tmp_path, start_locks):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    rig.store[_UUID].update(pid=2222, started_at=105.0)  # another start's buffer, not a restart of this one

    assert timeshift_buffer_plugin._teardown_following_a_restart(copy.deepcopy(rig.state), _FakeLogger()) is False
    assert rig.store[_UUID]["pid"] == 2222 and not rig.store[_UUID].get("stopping")


# --- The restart after a stream switch (_restart_after_stream_switch(), docs/TIMESHIFT.md "A stream switch that changes
# the video format (0.8.18)").

_SETTLE = 8.0


@pytest.mark.parametrize(
    "state,upstream,switch_time,now,expected",
    [
        pytest.param({"started_at": 100.0}, "7", None, 200.0, "record", id="first-sighting-no-switch-yet"),
        pytest.param({"started_at": 100.0}, "7", 90.0, 200.0, "record", id="first-sighting-switch-long-before-start"),
        # the proxy switched after the buffer started: ffmpeg may have probed the stream before the switch
        pytest.param({"started_at": 100.0}, "7", 150.0, 200.0, "restart", id="first-sighting-switched-since-start"),
        pytest.param({"started_at": 100.0}, "7", 195.0, 200.0, "wait", id="first-sighting-switch-too-recent"),
        pytest.param({"upstream_stream_id": "7"}, "7", 150.0, 200.0, None, id="same-stream"),
        pytest.param({"upstream_stream_id": "7"}, "8", 150.0, 200.0, "restart", id="switched-and-settled"),
        pytest.param({"upstream_stream_id": "7"}, "8", 200.0 - _SETTLE + 0.5, 200.0, "wait", id="switch-not-settled"),
        pytest.param({"upstream_stream_id": "7"}, "8", None, 200.0, "restart", id="no-switch-time"),
        pytest.param({"upstream_stream_id": "7"}, None, 150.0, 200.0, None, id="proxy-has-no-id"),
        pytest.param({"upstream_stream_id": "7", "stopping": True}, "8", 150.0, 200.0, None, id="stopping"),
        pytest.param({"upstream_stream_id": "7", "restarting_since": 195.0}, "8", 150.0, 200.0, None, id="mid-restart"),
        # a mark a failed restart left behind (a Redis error between mark and adoption) must not hold the buffer
        pytest.param(
            {"upstream_stream_id": "7", "restarting_since": 1.0}, "8", 150.0, 200.0, "restart", id="stale-mark"
        ),
        pytest.param({"started_at": 100.0}, "7", 95.0, 200.0, "restart", id="first-sighting-switch-just-before-start"),
        pytest.param({"upstream_stream_id": "7", "switch_frozen": "8"}, "8", 199.0, 200.0, "wait", id="frozen-waiting"),
        pytest.param({"upstream_stream_id": "7", "switch_frozen": "8"}, "7", 199.0, 200.0, "thaw", id="switched-back"),
        pytest.param({"upstream_stream_id": "7", "switch_frozen": "8"}, None, None, 200.0, "thaw", id="proxy-gone"),
    ],
)
def test_stream_switch_step(state, upstream, switch_time, now, expected):
    assert timeshift_buffer_plugin._stream_switch_step(state, upstream, switch_time, now, _SETTLE) == expected


def test_upstream_stream_reads_the_live_proxys_hash(monkeypatch):
    seen = []

    class FakeRedis:
        def __init__(self, values):
            self.values = values

        def hmget(self, key, *fields):
            seen.append((key, fields))
            if isinstance(self.values, Exception):
                raise self.values
            return self.values

    def answer(values):
        monkeypatch.setattr(timeshift_buffer_plugin, "_redis", lambda: FakeRedis(values))
        return timeshift_buffer_plugin._upstream_stream(_UUID)

    assert answer([b"8", b"1000.5"]) == ("8", 1000.5)
    assert seen == [(f"live:channel:{_UUID}:metadata", ("stream_id", "stream_switch_time"))]
    assert answer(["8", None]) == ("8", None)
    assert answer([b"8", b"not a time"]) == ("8", None)
    assert answer([None, None]) == (None, None)
    assert answer([b"", b""]) == (None, None)
    # unknown, not "no stream": that would resume a held buffer
    assert answer(ConnectionError("redis down")) == (timeshift_buffer_plugin._UPSTREAM_UNKNOWN, None)


def test_switch_settle_seconds_is_the_proxys_offset_plus_a_margin(monkeypatch):
    # Outside Dispatcharr (the tests) its config cannot be imported: the default offset of 6 s (0.35.0) applies.
    monkeypatch.setitem(sys.modules, "apps", None)
    assert (
        timeshift_buffer_plugin._switch_settle_seconds() == 6.0 + timeshift_buffer_plugin._SWITCH_SETTLE_MARGIN_SECONDS
    )


def _write_numbered_playlist(channel_dir, listed):
    lines = ["#EXTM3U", f"#EXT-X-MEDIA-SEQUENCE:{listed[0] if listed else 0}"]
    for n in listed:
        lines += ["#EXTINF:2.0,", f"seg_{n:05d}.ts"]
    (channel_dir / "live.m3u8").write_text("\n".join(lines) + "\n")


def _listed_numbers(channel_dir, limit=None):
    return [seq for seq, _name, _ms in timeshift_buffer_plugin._listed_segments(channel_dir, limit)[1]]


def test_carry_playlist_over_keeps_the_listed_segments_and_numbers_on_past_every_file(tmp_path):
    """The old ffmpeg, frozen, holds seg_00013.ts open and unlisted: the new one starts past it, so a resumed old one
    (the new one refused) never finds its open file truncated under it."""
    _write_numbered_playlist(tmp_path, [10, 11, 12])
    for n in range(8, 14):
        (tmp_path / f"seg_{n:05d}.ts").write_bytes(b"\x47" * 188)

    assert timeshift_buffer_plugin._carry_playlist_over(tmp_path, 1800) == 14
    assert json.loads((tmp_path / "earlier.json").read_text()) == [
        [10, "seg_00010.ts", 2000],
        [11, "seg_00011.ts", 2000],
        [12, "seg_00012.ts", 2000],
    ]
    assert not list(tmp_path.glob("*.tmp"))


def test_carry_playlist_over_numbers_past_the_last_listed_when_no_file_is_beyond_it(tmp_path):
    _write_numbered_playlist(tmp_path, [10, 11, 12])

    assert timeshift_buffer_plugin._carry_playlist_over(tmp_path, 1800) == 13


def test_carry_playlist_over_leaves_earlier_json_alone_when_the_playlist_cannot_be_read(tmp_path):
    (tmp_path / "earlier.json").write_text('[[3, "seg_00003.ts", 2000]]')
    (tmp_path / "seg_00009.ts").write_bytes(b"")

    assert timeshift_buffer_plugin._carry_playlist_over(tmp_path, 1800) == 10
    assert json.loads((tmp_path / "earlier.json").read_text()) == [[3, "seg_00003.ts", 2000]]


def test_listed_segments_put_the_carried_over_ones_first_across_a_skipped_number(tmp_path):
    """After a stream-switch restart: the old ffmpeg's segments (from earlier.json) and then the new one's, with the
    number the restart skipped (_carry_playlist_over()) missing, each entry under its own sequence."""
    _write_numbered_playlist(tmp_path, [10, 11, 12])
    timeshift_buffer_plugin._carry_playlist_over(tmp_path, 1800)
    # before the new ffmpeg's first playlist, live.m3u8 is still the old one's: nothing is listed twice
    assert _listed_numbers(tmp_path) == [10, 11, 12]

    _write_numbered_playlist(tmp_path, [14, 15])

    assert timeshift_buffer_plugin._listed_segments(tmp_path, 1800) == (
        10,
        [(10, "seg_00010.ts", 2000), (11, "seg_00011.ts", 2000), (12, "seg_00012.ts", 2000),
         (14, "seg_00014.ts", 2000), (15, "seg_00015.ts", 2000)],
    )  # fmt: skip
    # the window stays the size the buffer lists: the carried-over ones go first, one per new segment
    assert _listed_numbers(tmp_path, 4) == [11, 12, 14, 15]
    _write_numbered_playlist(tmp_path, [14, 15, 16, 17])
    assert _listed_numbers(tmp_path, 4) == [14, 15, 16, 17]


def test_listed_segments_number_by_file_name_not_by_the_segment_muxers_first_media_sequence(tmp_path):
    """ffmpeg's segment muxer, started at -segment_start_number 3, lists seg_00003.ts under #EXT-X-MEDIA-SEQUENCE:0
    until that entry leaves the list (measured with ffmpeg 6.1)."""
    (tmp_path / "live.m3u8").write_text(
        "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:0\n#EXTINF:2.0,\nseg_00003.ts\n#EXTINF:2.0,\nseg_00004.ts\n"
    )

    assert timeshift_buffer_plugin._listed_segments(tmp_path, None) == (
        3,
        [(3, "seg_00003.ts", 2000), (4, "seg_00004.ts", 2000)],
    )


def test_listed_segments_ignore_earlier_json_without_a_limit(tmp_path):
    """A state from before 0.8.19 has no `visible_segments`; an earlier.json left by a restart it kept out of
    (keep_old()) must not be listed in front of its hls muxer's playlist for good."""
    _write_numbered_playlist(tmp_path, [14, 15])
    (tmp_path / "earlier.json").write_text('[[11, "seg_00011.ts", 2000]]')

    assert _listed_numbers(tmp_path, None) == [14, 15]
    assert _listed_numbers(tmp_path, 1800) == [11, 14, 15]


def test_numbered_by_filename_leaves_a_list_of_other_names_as_listed():
    entries = [(7, "seg_00007.ts", 2000), (8, "other.ts", 2000)]

    assert timeshift_buffer_plugin._numbered_by_filename(entries) == entries


@pytest.mark.parametrize(
    "name",
    [
        pytest.param("seg_" + "9" * 5000 + ".ts", id="5000-digits"),
        pytest.param("seg_" + "1" * 19 + ".ts", id="19-digits"),
        pytest.param("seg_\u0661\u0662.ts", id="non-ascii-digits"),
    ],
)
def test_a_segment_name_ffmpeg_never_writes_is_not_numbered(name):
    """int() of 4,300+ digits raises ValueError, and \\d matched non-ASCII digits: such a name in a damaged playlist
    raised out of the manifest and the sweep (the fuzz sweep's FUZ-5). It is not one of this plugin's names."""
    entries = [(7, "seg_00007.ts", 2000), (8, name, 2000)]

    assert timeshift_buffer_plugin._numbered_by_filename(entries) == entries
    assert timeshift_buffer_plugin._stray_segment_names([name], 27, 3) == []


def test_a_second_restart_carries_both_earlier_runs_over(tmp_path):
    _write_numbered_playlist(tmp_path, [0, 1, 2])
    assert timeshift_buffer_plugin._carry_playlist_over(tmp_path, 6) == 3
    _write_numbered_playlist(tmp_path, [3, 4])
    (tmp_path / "seg_00005.ts").write_bytes(b"")  # held open by the second ffmpeg when it was frozen

    assert timeshift_buffer_plugin._carry_playlist_over(tmp_path, 6) == 6
    _write_numbered_playlist(tmp_path, [6, 7])

    assert _listed_numbers(tmp_path, 6) == [1, 2, 3, 4, 6, 7]


@pytest.mark.parametrize(
    "text,expected",
    [
        pytest.param('[[1, "seg_00001.ts", 2000], [2, "seg_00002.ts", 1960]]',
                     [(1, "seg_00001.ts", 2000), (2, "seg_00002.ts", 1960)], id="well-formed"),
        pytest.param("not json", [], id="not-json"),
        pytest.param('{"1": "seg_00001.ts"}', [], id="not-a-list"),
        pytest.param('[[1, "../ffmpeg.log", 2000], [2, "seg_00002.ts", 2000]]', [(2, "seg_00002.ts", 2000)],
                     id="not-a-segment-name"),
        pytest.param('[[2, "seg_00002.ts", 2000], [1, "seg_00001.ts", 2000]]', [(2, "seg_00002.ts", 2000)],
                     id="out-of-order"),
        pytest.param('[[true, "seg_00001.ts", 2000], [2, "seg_00002.ts", "2000"], [3, "seg_00003.ts"]]', [],
                     id="wrong-types"),
        pytest.param('[[1, "seg_00001.ts", 2000, "x"], [2, "seg_00002.ts", 2000]]', [(2, "seg_00002.ts", 2000)],
                     id="too-many-fields"),
        pytest.param('[[1, "seg_00001.ts", 2000], [1, "seg_00001.ts", 2000]]', [(1, "seg_00001.ts", 2000)],
                     id="repeated-sequence"),
    ],
)  # fmt: skip
def test_parse_earlier_segments(text, expected):
    assert timeshift_buffer_plugin._parse_earlier_segments(text) == expected


def test_parse_earlier_segments_deep_nesting_costs_only_the_file():
    """json.loads() of 100,000 nested brackets raises RecursionError, not ValueError (the fuzz sweep's FUZ-5)."""
    assert timeshift_buffer_plugin._parse_earlier_segments("[" * 100_000) == []


def test_merge_listed_segments_drops_a_carried_over_entry_live_m3u8_already_lists():
    """Before the new ffmpeg writes its own playlist, live.m3u8 is still the old one's and earlier.json repeats its
    entries: one with live's first sequence is the same segment, listed once."""
    live = [(5, "seg_00005.ts", 2000), (6, "seg_00006.ts", 2000)]
    earlier = [(4, "seg_00004.ts", 2000), (5, "seg_00005.ts", 2000)]

    assert timeshift_buffer_plugin._merge_listed_segments(earlier, live, None) == [(4, "seg_00004.ts", 2000), *live]


@pytest.mark.parametrize(
    "state,expected",
    [
        ({"visible_segments": 1800}, 1800),
        ({}, None),
        ({"visible_segments": 0}, None),
        ({"visible_segments": True}, None),
    ],
)
def test_listed_limit(state, expected):
    assert timeshift_buffer_plugin._listed_limit(state) == expected


def test_dead_only_for_a_restart():
    old = {"pid": 1111, "started_at": 100.0}
    marked = {**old, "restarting_since": 110.0}
    adopted = {"pid": 4242, "started_at": 112.0, "restarted_from": {"pid": 1111, "started_at": 100.0}}
    other = {"pid": 2222, "started_at": 105.0}

    assert timeshift_buffer_plugin._dead_only_for_a_restart(old, marked, 112.0) is True
    assert timeshift_buffer_plugin._dead_only_for_a_restart(old, adopted, 112.0) is True
    assert timeshift_buffer_plugin._dead_only_for_a_restart(old, old, 112.0) is False  # really dead
    assert timeshift_buffer_plugin._dead_only_for_a_restart(old, other, 112.0) is False
    assert timeshift_buffer_plugin._dead_only_for_a_restart(old, marked, 110.0 + 31) is False  # the marker ran out


@pytest.mark.parametrize(
    "names,first_listed,keep_extra,expected",
    [
        pytest.param(
            ["seg_00009.ts", "seg_00010.ts", "seg_00011.ts", "seg_00024.ts", "seg_00027.ts", "live.m3u8"],
            27, 3, ["seg_00009.ts", "seg_00010.ts", "seg_00011.ts"], id="past-the-margin",
        ),
        pytest.param(["seg_00024.ts", "seg_00026.ts"], 27, 3, [], id="inside-the-margin"),
        pytest.param(["seg_00001.ts", "ffmpeg.log", "seg_1.ts.tmp", "other_00001.ts"], 27, 3, ["seg_00001.ts"],
                     id="only-segment-files"),
    ],
)  # fmt: skip
def test_stray_segment_names(names, first_listed, keep_extra, expected):
    assert sorted(timeshift_buffer_plugin._stray_segment_names(names, first_listed, keep_extra)) == expected


def _buffer_dir(tmp_path, listed, on_disk):
    channel_dir = tmp_path / _UUID
    channel_dir.mkdir()
    _write_numbered_playlist(channel_dir, listed)
    for n in on_disk:
        (channel_dir / f"seg_{n:05d}.ts").write_bytes(b"\x47" * 188)
    return channel_dir


def test_the_reaper_sweeps_the_segments_past_the_margin(tmp_path):
    """The segment muxer deletes no file itself (0.8.19): the reaper's sweep does, for every buffer."""
    channel_dir = _buffer_dir(tmp_path, [27, 28, 29], [9, 10, 11, 24, 25, 26, 27, 28, 29])
    state = {"channel_uuid": _UUID, "storage_path": str(tmp_path), "segment_keep_extra": 3}

    timeshift_buffer_plugin._sweep_stray_segments(state, _FakeLogger())

    assert sorted(p.name for p in channel_dir.glob("seg_*.ts")) == [f"seg_{n:05d}.ts" for n in range(24, 30)]


def test_the_reaper_sweep_counts_the_margin_from_the_first_carried_over_segment(tmp_path):
    """After a stream switch the playlist starts with the segments carried over from before it (earlier.json), which
    the new ffmpeg's live.m3u8 does not list: they and the margin before them stay."""
    channel_dir = _buffer_dir(tmp_path, [27, 28, 29], [9, 10, 11, 20, 21, 22, 23, 24, 25, 27, 28, 29])
    (channel_dir / "earlier.json").write_text(json.dumps([[n, f"seg_{n:05d}.ts", 2000] for n in (23, 24, 25)]))
    state = {"channel_uuid": _UUID, "storage_path": str(tmp_path), "segment_keep_extra": 3, "visible_segments": 6}

    timeshift_buffer_plugin._sweep_stray_segments(state, _FakeLogger())

    assert sorted(int(p.name[4:9]) for p in channel_dir.glob("seg_*.ts")) == [20, 21, 22, 23, 24, 25, 27, 28, 29]


@pytest.mark.parametrize(
    "state_change",
    [
        pytest.param({"segment_keep_extra": None}, id="state-from-before-0.8.18"),
        pytest.param({"segment_keep_extra": True}, id="not-a-number"),
    ],
)
def test_the_reaper_sweep_leaves_other_buffers_alone(tmp_path, state_change):
    channel_dir = _buffer_dir(tmp_path, [27, 28, 29], [9, 27, 28, 29])
    state = {"channel_uuid": _UUID, "storage_path": str(tmp_path), "segment_keep_extra": 3}

    timeshift_buffer_plugin._sweep_stray_segments({**state, **state_change}, _FakeLogger())

    assert (channel_dir / "seg_00009.ts").exists()


def _start_number_of(cmd):
    """The number a spawned ffmpeg numbers its first segment with, on either muxer."""
    flag = "-segment_start_number" if "-segment_start_number" in cmd else "-start_number"
    return cmd[cmd.index(flag) + 1]


class _SwitchRig(_RestartRig):
    """A playing buffer (playlist, segments and owner file on disk) whose channel Dispatcharr has switched to another
    stream. `events` records, in order, signals sent through os.killpg, stops and spawns."""

    def __init__(self, monkeypatch, tmp_path, start_locks, **state_overrides):
        super().__init__(monkeypatch, tmp_path, start_locks, **{"upstream_stream_id": "7", **state_overrides})
        (self.channel_dir / "ffmpeg.log").write_text("")
        (self.channel_dir / "live.m3u8").write_text(
            "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:0\n#EXTINF:2.0,\nseg_00000.ts\n#EXTINF:2.0,\nseg_00001.ts\n"
        )
        for name in ("seg_00000.ts", "seg_00001.ts"):
            (self.channel_dir / name).write_bytes(b"\x47" * 188)
        # the old ffmpeg's owner file: a start that is not a continuation would reap the ffmpeg it names
        (self.channel_dir / "ffmpeg.owner.json").write_text(
            json.dumps({"pid": self.OLD_PID, "pid_start_ticks": 7, "started_at": 100.0})
        )
        self.upstream = "8"
        self.switch_time = 50.0
        self.events = []
        self.refuse_spawns = 0
        monkeypatch.setattr(timeshift_buffer_plugin, "_upstream_stream", lambda uuid: (self.upstream, self.switch_time))
        monkeypatch.setattr(timeshift_buffer_plugin, "_wall_clock", lambda: 112.0)
        monkeypatch.setattr(timeshift_buffer_plugin, "_proc_start_ticks", lambda pid: 7 if pid == self.OLD_PID else 9)
        monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", self._killpg)
        monkeypatch.setattr(timeshift_buffer_plugin, "_OVERLAP_SECONDS", 0.05)
        monkeypatch.setattr(timeshift_buffer_plugin, "_account_stream_limit", lambda username: (0, {}))

    def _killpg(self, pid, sig):
        if pid not in self.alive:
            raise ProcessLookupError(pid)
        self.events.append((sig.name, pid))

    def _stop(self, state, logger, first_signal=signal.SIGTERM):
        self.events.append(("stop", state["pid"]))
        super()._stop(state, logger, first_signal)

    def _popen(self, cmd, **kw):
        self.events.append(("spawn", _start_number_of(cmd)))
        self.spawned.append(cmd)
        if self.refuse_spawns:
            self.refuse_spawns -= 1  # connected and was refused: gone again within the overlap
            self.alive.discard(self.NEW_PID)
        else:
            self.alive.add(self.NEW_PID)
        return _FakeProc()

    def restart(self, settings=None):
        logger = _FakeLogger()
        result = timeshift_buffer_plugin._restart_after_stream_switch(
            _UUID, copy.deepcopy(self.state), self.upstream, settings or {"storage_path": str(self.tmp_path)}, logger
        )
        return result, logger


def test_a_stream_switch_restart_whose_adopt_write_fails_leaves_no_ffmpeg_running(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    _fail_the_adopt_write(monkeypatch, rig)

    with pytest.raises(ConnectionError, match="redis blinked"):
        rig.restart()

    assert rig.alive == set()
    assert ("stop", rig.NEW_PID) in rig.events
    state = rig.store[_UUID]
    assert state["pid"] == rig.OLD_PID and "restarting_since" not in state and "switch_frozen" not in state


def test_a_stream_switch_restarts_ffmpeg_on_the_same_playlist_keeping_viewers_and_token(
    monkeypatch, tmp_path, start_locks
):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)

    restarted, logger = rig.restart()

    assert restarted is True
    # the old ffmpeg is frozen, not killed, until the new one has connected: the proxy's channel never has no client
    assert rig.events == [
        ("SIGSTOP", rig.OLD_PID),
        ("spawn", "2"),  # numbered on from the old playlist's seg_00000.ts and seg_00001.ts
        ("stop", rig.OLD_PID),
    ]
    assert rig.signals == [signal.SIGKILL]
    [cmd] = rig.spawned
    assert "-map" in cmd  # every audio track, as the buffer started
    # the directory is kept, and the old playlist's segments carried over: the client reads on across the join
    assert sorted(p.name for p in rig.channel_dir.iterdir() if p.suffix in (".ts", ".m3u8")) == [
        "live.m3u8",
        "seg_00000.ts",
        "seg_00001.ts",
    ]
    assert json.loads((rig.channel_dir / "earlier.json").read_text()) == [
        [0, "seg_00000.ts", 2000],
        [1, "seg_00001.ts", 2000],
    ]
    # the owner file is handed to the new ffmpeg, though the frozen old one it named was still alive
    assert json.loads((rig.channel_dir / "ffmpeg.owner.json").read_text())["pid"] == rig.NEW_PID
    assert rig.header_params == [{"username": "alice", "client_ip": "192.0.2.7"}]
    state = rig.store[_UUID]
    assert (state["pid"], state["started_at"]) == (rig.NEW_PID, 112.0)
    assert state["upstream_stream_id"] == "8"
    assert state["restarted_from"] == {"pid": rig.OLD_PID, "started_at": 100.0}
    assert "restarting_since" not in state and "restarted_without_audio_map" not in state
    assert state["access_token"] == "tok" and state["viewers"] == ["v1"]
    assert state["input_params"] == {"username": "alice", "client_ip": "192.0.2.7"}
    assert any("switched from stream 7 to 8" in msg for _level, msg in logger.calls)
    assert start_locks.log == [("acquire", _UUID), ("release", _UUID)]


def test_a_new_ffmpeg_refused_beside_the_old_one_leaves_the_old_one_running(monkeypatch, tmp_path, start_locks):
    """A user stream limit that still counts the frozen old connection refuses the new one, which exits. Killing the old
    one to try again emptied the channel, and the proxy started it again on its first stream (checked live): the old
    ffmpeg is resumed instead, and the switch is recorded so it is not tried again."""
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    rig.refuse_spawns = 1

    restarted, logger = rig.restart()

    assert restarted is False
    assert [e[0] for e in rig.events] == ["SIGSTOP", "spawn", "SIGCONT"]
    assert rig.OLD_PID in rig.alive and len(rig.spawned) == 1
    state = rig.store[_UUID]
    assert state["pid"] == rig.OLD_PID and "restarting_since" not in state
    assert state["upstream_stream_id"] == "8"  # handled: the next poll does not try again
    assert any("keeping the old one" in msg for _level, msg in logger.calls)
    assert json.loads((rig.channel_dir / "ffmpeg.owner.json").read_text())["pid"] == rig.OLD_PID


def test_a_failed_spawn_after_a_switch_resumes_the_old_ffmpeg(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)

    def fail(cmd, **kw):
        raise OSError("no fork")

    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", fail)

    assert rig.restart()[0] is False
    assert rig.events == [("SIGSTOP", rig.OLD_PID), ("SIGCONT", rig.OLD_PID)]
    state = rig.store[_UUID]
    assert state["pid"] == rig.OLD_PID and "restarting_since" not in state
    assert state["upstream_stream_id"] == "7"


def test_a_lost_start_lock_before_the_spawn_resumes_the_old_ffmpeg(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    monkeypatch.setattr(timeshift_buffer_plugin, "_renew_start_buffer_lock", lambda uuid, token: False)

    assert rig.restart()[0] is False
    assert rig.events == [("SIGSTOP", rig.OLD_PID), ("SIGCONT", rig.OLD_PID)]
    assert rig.spawned == [] and "restarting_since" not in rig.store[_UUID]


def test_a_buffer_restarted_without_the_audio_map_stays_on_ffmpegs_own_pick_after_a_switch(
    monkeypatch, tmp_path, start_locks
):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks, audio_map=None, restarted_without_audio_map=True)

    assert rig.restart()[0] is True
    [cmd] = rig.spawned
    assert "-map" not in cmd and "-sn" in cmd
    assert rig.store[_UUID]["restarted_without_audio_map"] is True


def test_a_switch_before_the_first_sighting_is_followed(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    rig.store[_UUID].pop("upstream_stream_id")

    restarted, logger = rig.restart()

    assert restarted is True
    assert rig.store[_UUID]["upstream_stream_id"] == "8"
    assert any("the one it started on" in msg for _level, msg in logger.calls)


@pytest.mark.parametrize(
    "change",
    [
        pytest.param(lambda rig: rig.store[_UUID].update(upstream_stream_id="8"), id="already-followed"),
        pytest.param(lambda rig: (rig.channel_dir / "live.m3u8").unlink(), id="no-playlist-yet"),
        pytest.param(lambda rig: rig.alive.clear(), id="ffmpeg-dead"),
        pytest.param(lambda rig: rig.store[_UUID].update(stopping=True), id="stopping"),
        pytest.param(lambda rig: rig.store[_UUID].update(pid=2222, started_at=105.0), id="another-instance"),
        pytest.param(lambda rig: rig.locks.held.add(_UUID), id="start-lock-held"),
    ],
)
def test_no_restart_after_a_switch_when(monkeypatch, tmp_path, start_locks, change):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    change(rig)

    assert rig.restart()[0] is False
    assert rig.events == [] and rig.spawned == []


def test_a_restart_whose_buffer_is_stopped_meanwhile_stops_both_ffmpegs(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    real_popen = rig._popen

    def spawn_then_stop(cmd, **kw):
        proc = real_popen(cmd, **kw)
        rig.store[_UUID]["stopping"] = True
        return proc

    monkeypatch.setattr(timeshift_buffer_plugin.subprocess, "Popen", spawn_then_stop)

    assert rig.restart()[0] is False
    assert rig.OLD_PID not in rig.alive and rig.NEW_PID not in rig.alive


@pytest.mark.parametrize(
    "stream_limit,settings,expected",
    [
        pytest.param(0, {}, False, id="no-limit"),
        pytest.param(None, None, False, id="unknown-account"),
        pytest.param(1, {}, True, id="limit-counts-every-connection-by-default"),
        pytest.param(2, {"ignore_same_channel_connections": False}, True, id="limit-counts-every-connection"),
        pytest.param(1, {"ignore_same_channel_connections": True}, False, id="same-channel-reconnect-ignored"),
        pytest.param(True, {}, False, id="not-a-number"),
        pytest.param(1, None, True, id="limit-with-unreadable-settings-counts-as-blocking"),
    ],
)
def test_stream_limit_blocks_reconnect(stream_limit, settings, expected):
    assert timeshift_buffer_plugin._stream_limit_blocks_reconnect(stream_limit, settings) is expected


def test_no_restart_after_a_switch_for_an_account_whose_stream_limit_counts_the_reconnect(
    monkeypatch, tmp_path, start_locks
):
    """With a limit of 1, the restart's new connection made Dispatcharr end the old one, the channel stopped and the
    buffer ended (checked live); the buffer goes on as it was, and the switch counts as handled."""
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    looked_up = []
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_account_stream_limit", lambda username: looked_up.append(username) or (1, {})
    )

    restarted, logger = rig.restart()

    assert restarted is False
    assert looked_up == ["alice"]
    assert rig.events == [] and rig.spawned == []
    assert rig.store[_UUID]["upstream_stream_id"] == "8" and rig.store[_UUID]["pid"] == rig.OLD_PID
    assert any("has a stream limit" in msg for _level, msg in logger.calls)


def test_a_switch_that_goes_back_before_it_settles_resumes_the_held_ffmpeg(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    monkeypatch.setattr(timeshift_buffer_plugin, "_switch_settle_seconds", lambda: _SETTLE)
    rig.upstream, rig.switch_time = "8", 111.0
    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)
    assert rig.store[_UUID]["switch_frozen"] == "8"

    rig.upstream = "7"  # back on the stream the buffer recorded
    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)

    assert rig.events == [("SIGSTOP", rig.OLD_PID), ("SIGCONT", rig.OLD_PID)]
    assert "switch_frozen" not in rig.store[_UUID] and rig.spawned == []


@pytest.mark.parametrize(
    "value, expected",
    [(21, 21), (22, 22), (None, None), ("22", None), (True, None), (0, None), (22.0, None), (1000, None)],
)
def test_resolve_kodi_version(value, expected):
    params = {} if value is None else {"kodi_version": value}
    assert timeshift_buffer_plugin._resolve_kodi_version(params) == expected


def test_record_viewer_kodi_version_keeps_other_viewers_entries():
    # "pruned" is not listed: the reaper dropped it, and its next poll re-adds it without a version.
    state = {"viewers": ["a", "b"], "viewer_kodi_versions": {"a": 21, "pruned": 21, "b": 22}}

    timeshift_buffer_plugin._record_viewer_kodi_version(state, "b", None)  # restarted with an addon that sends none
    assert state["viewer_kodi_versions"] == {"a": 21, "pruned": 21}

    timeshift_buffer_plugin._record_viewer_kodi_version(state, "c", 22)  # not listed: nothing recorded for it
    assert state["viewer_kodi_versions"] == {"a": 21, "pruned": 21}

    timeshift_buffer_plugin._record_viewer_kodi_version(state, None, 21)  # no viewer_id: nothing to record
    assert state["viewer_kodi_versions"] == {"a": 21, "pruned": 21}

    timeshift_buffer_plugin._forget_viewer_kodi_version(state, "a")
    timeshift_buffer_plugin._forget_viewer_kodi_version(state, "pruned")
    assert "viewer_kodi_versions" not in state


def test_a_pruned_kodi_21_viewer_re_added_after_another_start_keeps_its_version(monkeypatch, tmp_path):
    """The 2026-11-14 sweep: another device's start dropped the pruned viewer's entry, its next poll re-added it
    without one, and from then on a stream switch held the picture for a Kodi 21 viewer."""
    store = _shared_state(
        monkeypatch,
        {
            "channel_uuid": _UUID,
            "pid": 12345,
            "http_port": 9192,
            "playlist_route": f"/{_UUID}/live.m3u8",
            "access_token": "tok123",
            "viewers": [],  # v1 pruned by the reaper
            "viewer_heartbeats": {},
            "viewer_kodi_versions": {"v1": 21},
        },
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, *_a: True)
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1000.0)

    _run(monkeypatch, "start_buffer", {"channel_uuid": _UUID, "viewer_id": "v2", "kodi_version": 21}, {}, tmp_path)
    _run(monkeypatch, "heartbeat", {"channel_uuid": _UUID, "viewer_id": "v1", "access_token": "tok123"}, {}, tmp_path)

    assert sorted(store["s"]["viewers"]) == ["v1", "v2"]
    assert store["s"]["viewer_kodi_versions"] == {"v1": 21, "v2": 21}
    assert timeshift_buffer_plugin._stream_switch_needs_hold(store["s"]) is False


def test_run_stop_buffer_forgets_the_viewers_kodi_version(monkeypatch, tmp_path):
    store = _shared_state(
        monkeypatch,
        {
            "channel_uuid": _UUID,
            "viewers": ["v1", "v2"],
            "viewer_heartbeats": {"v1": 1, "v2": 1},
            "viewer_kodi_versions": {"v1": 21, "v2": 22},
        },
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_shared_now", lambda: 1000.0)

    _run(monkeypatch, "stop_buffer", {"channel_uuid": _UUID, "viewer_id": "v1"}, {}, tmp_path)

    assert store["s"]["viewers"] == ["v2"]
    assert store["s"]["viewer_kodi_versions"] == {"v2": 22}


@pytest.mark.parametrize(
    "viewers, versions, expected",
    [
        (["a"], {"a": 21}, False),
        (["a", "b"], {"a": 21, "b": 21}, False),
        (["a"], {"a": 22}, True),
        (["a"], {"a": 23}, True),
        (["a", "b"], {"a": 21, "b": 22}, True),
        (["a", "b"], {"a": 21}, True),  # b's addon did not say
        (["a"], None, True),
        ([], {"a": 21}, True),  # no viewer_id at all: not known
    ],
)
def test_stream_switch_needs_hold(viewers, versions, expected):
    state = {"viewers": viewers}
    if versions is not None:
        state["viewer_kodi_versions"] = versions
    assert timeshift_buffer_plugin._stream_switch_needs_hold(state) is expected


def test_a_buffer_watched_only_from_kodi_21_plays_on_until_the_restart(monkeypatch, tmp_path, start_locks):
    """Kodi 21 cannot follow a change of format (checked live), so holding its picture for the settle gains nothing:
    the old ffmpeg runs on, and only the restart's own overlap freezes it."""
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks, viewer_kodi_versions={"v1": 21})
    now = [112.0]
    monkeypatch.setattr(timeshift_buffer_plugin, "_wall_clock", lambda: now[0])
    monkeypatch.setattr(timeshift_buffer_plugin, "_switch_settle_seconds", lambda: _SETTLE)
    rig.upstream, rig.switch_time = "8", 111.0

    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)
    assert rig.events == [] and "switch_frozen" not in rig.store[_UUID]

    now[0] = 111.0 + _SETTLE
    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)
    assert rig.events == [
        ("SIGSTOP", rig.OLD_PID),
        ("spawn", "2"),
        ("stop", rig.OLD_PID),
    ]
    assert rig.store[_UUID]["upstream_stream_id"] == "8"


def test_a_kodi_22_viewer_beside_a_kodi_21_one_still_gets_the_hold(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(
        monkeypatch, tmp_path, start_locks, viewers=["v1", "v2"], viewer_kodi_versions={"v1": 21, "v2": 22}
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_switch_settle_seconds", lambda: _SETTLE)
    rig.upstream, rig.switch_time = "8", 111.0

    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)

    assert rig.events == [("SIGSTOP", rig.OLD_PID)] and rig.store[_UUID]["switch_frozen"] == "8"


def test_a_buffer_whose_account_limit_rules_out_the_restart_is_not_held(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    monkeypatch.setattr(timeshift_buffer_plugin, "_account_stream_limit", lambda username: (1, {}))
    monkeypatch.setattr(timeshift_buffer_plugin, "_switch_settle_seconds", lambda: _SETTLE)
    rig.upstream, rig.switch_time = "8", 111.0

    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)

    assert rig.events == [] and "switch_frozen" not in rig.store[_UUID]
    assert rig.store[_UUID]["upstream_stream_id"] == "8"  # handled: not tried again


def test_stop_ffmpeg_resumes_a_held_ffmpeg_so_it_acts_on_sigterm(monkeypatch):
    calls = []
    monkeypatch.setattr(timeshift_buffer_plugin.os, "killpg", lambda pid, sig: calls.append(sig))
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_stopped", lambda pid: True)
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_process_alive", lambda pid, ticks=None: False)

    timeshift_buffer_plugin._stop_ffmpeg({"pid": 4242}, _FakeLogger())

    assert calls == [signal.SIGTERM, signal.SIGCONT]


def test_is_stopped_reads_a_real_process_state():
    proc = subprocess.Popen(["sleep", "30"])
    try:
        assert timeshift_buffer_plugin._is_stopped(proc.pid) is False
        os.kill(proc.pid, signal.SIGSTOP)
        deadline = time.monotonic() + 5
        while not timeshift_buffer_plugin._is_stopped(proc.pid) and time.monotonic() < deadline:
            time.sleep(0.01)
        assert timeshift_buffer_plugin._is_stopped(proc.pid) is True
        os.kill(proc.pid, signal.SIGCONT)
    finally:
        proc.kill()
        proc.wait()
    assert timeshift_buffer_plugin._is_stopped(proc.pid) is False  # gone


def test_a_redis_error_on_the_lock_after_the_hold_resumes_the_old_ffmpeg(monkeypatch, tmp_path, start_locks):
    """still_held() ran outside the try: its exception left the mark set and the ffmpeg frozen, and every later poll
    took the mark for a restart in progress (found by the branch's second review)."""
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)

    def renew(uuid, token):
        raise ConnectionError("redis down")

    monkeypatch.setattr(timeshift_buffer_plugin, "_renew_start_buffer_lock", renew)

    assert rig.restart()[0] is False
    assert rig.events == [("SIGSTOP", rig.OLD_PID), ("SIGCONT", rig.OLD_PID)]
    assert "restarting_since" not in rig.store[_UUID] and rig.spawned == []


def test_a_settings_change_during_a_hold_resumes_and_records_the_switch(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks, switch_frozen="8")
    monkeypatch.setattr(timeshift_buffer_plugin, "_is_stopped", lambda pid: pid == rig.OLD_PID)

    restarted, logger = rig.restart({"storage_path": str(tmp_path / "elsewhere")})

    assert restarted is False and rig.spawned == []
    assert rig.events == [("SIGCONT", rig.OLD_PID)]
    state = rig.store[_UUID]
    assert state["upstream_stream_id"] == "8" and "switch_frozen" not in state
    assert any("storage path or port changed" in msg for _level, msg in logger.calls)


def test_a_buffer_that_cannot_follow_the_switch_is_never_held(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    monkeypatch.setattr(timeshift_buffer_plugin, "_switch_settle_seconds", lambda: _SETTLE)
    rig.upstream, rig.switch_time = "8", 111.0
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", lambda state, logger: dict(_SWITCH_MANIFEST))
    locks = {"acquire_lock": start_locks.acquire, "release_lock": start_locks.release, "renew_lock": start_locks.renew}

    _run(
        monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "viewer_id": "v1", "access_token": "tok"},
        {"http_port": 9300}, tmp_path, **locks,
    )  # fmt: skip

    assert rig.events == [] and "switch_frozen" not in rig.store[_UUID]
    assert rig.store[_UUID]["upstream_stream_id"] == "8"


def test_no_thaw_during_a_restarts_overlap(monkeypatch, tmp_path, start_locks):
    """A poll holding an older copy of the state (still held, the switch gone back) must not resume the old ffmpeg
    while another poll's restart runs the new one beside it: both would write the same playlist."""
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks, switch_frozen="8", restarting_since=111.0)
    stale_copy = {**copy.deepcopy(rig.state), "restarting_since": None}
    stale_copy.pop("restarting_since")

    timeshift_buffer_plugin._thaw_after_stream_switch(_UUID, stale_copy)

    assert rig.events == [] and rig.store[_UUID]["switch_frozen"] == "8"


def test_a_redis_error_reading_the_proxy_leaves_a_held_buffer_held(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks, switch_frozen="8")
    monkeypatch.setattr(
        timeshift_buffer_plugin, "_upstream_stream", lambda uuid: (timeshift_buffer_plugin._UPSTREAM_UNKNOWN, None)
    )

    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)

    assert rig.events == [] and rig.store[_UUID]["switch_frozen"] == "8"


def test_the_settled_poll_restarts_in_the_background_once_per_channel(monkeypatch, tmp_path, start_locks):
    """The poll answers at once: run inside it, the restart could outlast the addon's 5 s limit on that poll."""
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    _InlineThread.started.clear()

    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)
    assert _InlineThread.started == ["timeshift_buffer_switch_restart"] and len(rig.spawned) == 1

    # one already running in this worker: a poll landing meanwhile starts no second one
    rig.store[_UUID]["upstream_stream_id"] = "7"
    timeshift_buffer_plugin._stream_switch_restarts.add(_UUID)
    try:
        _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)
    finally:
        timeshift_buffer_plugin._stream_switch_restarts.discard(_UUID)
    assert _InlineThread.started == ["timeshift_buffer_switch_restart"] and len(rig.spawned) == 1


@pytest.mark.parametrize("raises", [False, True], ids=["restarted", "restart-raised"])
def test_the_background_restart_closes_its_database_connections(monkeypatch, raises):
    """The restart reads the database on the way to _start_ffmpeg() (the stream limit, the redirect check, a User
    lookup), and a thread nobody else cleans up after keeps Django's per-thread connection open: one idle Postgres
    connection per stream switch on 0.34's workers (2026-11-28 bug sweep)."""
    order = []

    def restart(channel_uuid, state, upstream_stream_id, settings_dict, logger):
        order.append("restart")
        if raises:
            raise RuntimeError("restart failed")

    monkeypatch.setattr(timeshift_buffer_plugin.threading, "Thread", _InlineThread)
    monkeypatch.setattr(timeshift_buffer_plugin, "_restart_after_stream_switch", restart)
    monkeypatch.setattr(timeshift_buffer_plugin, "_close_thread_db_connections", lambda: order.append("close"))

    timeshift_buffer_plugin._start_stream_switch_restart(_UUID, {}, "8", {}, _FakeLogger())

    assert order == ["restart", "close"]
    assert _UUID not in timeshift_buffer_plugin._stream_switch_restarts


class _InlineThread:
    """Runs a thread's target inside start(), so a poll's background restart has happened when the poll returns."""

    started = []

    def __init__(self, target, name=None, daemon=None):
        self.target, self.name = target, name

    def start(self):
        _InlineThread.started.append(self.name)
        self.target()


def _switch_poll(monkeypatch, tmp_path, start_locks, manifest):
    monkeypatch.setattr(timeshift_buffer_plugin.threading, "Thread", _InlineThread)
    monkeypatch.setattr(timeshift_buffer_plugin, "_get_live_manifest", lambda state, logger: dict(manifest))
    locks = {"acquire_lock": start_locks.acquire, "release_lock": start_locks.release, "renew_lock": start_locks.renew}
    result, _logger = _run(
        monkeypatch, "get_live_manifest", {"channel_uuid": _UUID, "viewer_id": "v1", "access_token": "tok"}, {},
        tmp_path, **locks,
    )  # fmt: skip
    return result


_SWITCH_MANIFEST = {"media_sequence": 0, "segments": [{"sequence": 0}], "total_bytes": 188, "total_duration_ms": 2000}


def test_get_live_manifest_records_the_stream_then_restarts_once_the_switch_has_settled(
    monkeypatch, tmp_path, start_locks
):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)
    rig.store[_UUID].pop("upstream_stream_id")
    rig.upstream, rig.switch_time = "7", None
    now = [112.0]
    monkeypatch.setattr(timeshift_buffer_plugin, "_wall_clock", lambda: now[0])
    monkeypatch.setattr(timeshift_buffer_plugin, "_switch_settle_seconds", lambda: _SETTLE)

    first = _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)
    assert first["status"] == "ok"
    assert rig.store[_UUID]["upstream_stream_id"] == "7" and rig.spawned == []

    rig.upstream, rig.switch_time = "8", 115.0
    now[0] = 116.0  # 1 s after the switch: the proxy would still hand a new client the old stream's last seconds
    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)
    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)
    assert rig.spawned == []
    # held meanwhile, once: left running it wrote the new stream's packets labelled as the old format
    assert rig.events == [("SIGSTOP", rig.OLD_PID)] and rig.store[_UUID]["switch_frozen"] == "8"

    now[0] = 115.0 + _SETTLE
    switched = _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)
    assert switched["status"] == "ok" and not switched.get("ended")
    assert len(rig.spawned) == 1 and rig.store[_UUID]["upstream_stream_id"] == "8"
    assert "switch_frozen" not in rig.store[_UUID]

    _switch_poll(monkeypatch, tmp_path, start_locks, _SWITCH_MANIFEST)
    assert len(rig.spawned) == 1  # followed once


def test_get_live_manifest_does_not_restart_a_buffer_whose_ffmpeg_has_ended(monkeypatch, tmp_path, start_locks):
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks)

    result = _switch_poll(monkeypatch, tmp_path, start_locks, {**_SWITCH_MANIFEST, "ended": True})

    assert result["ended"] is True
    assert rig.spawned == []


def test_a_poll_between_a_restarts_kill_and_adoption_is_not_told_the_buffer_ended(monkeypatch, tmp_path, start_locks):
    """The poll found the old ffmpeg dead with its playlist on disk, which reads as "ended"; a client told that stops
    waiting at the live tail, though the restart's new ffmpeg is about to append to the same playlist."""
    rig = _SwitchRig(monkeypatch, tmp_path, start_locks, restarting_since=111.0)
    rig.upstream = "7"

    result = _switch_poll(monkeypatch, tmp_path, start_locks, {**_SWITCH_MANIFEST, "ended": True})

    assert result["status"] == "ok" and result["ended"] is False
    assert rig.spawned == []


@_needs_ffmpeg_and_ffprobe
def test_the_segment_muxer_deletes_nothing_and_the_sweep_keeps_the_list_and_its_margin(tmp_path):
    """The real ffmpeg with the plugin's argv and a list that overflows: every segment file stays (the hls muxer
    deleted its own), and the reaper's sweep removes those past the margin."""
    source = tmp_path / "a.ts"
    _generate_or_skip(
        ["-f", "lavfi", "-i", "testsrc=duration=30:size=160x120:rate=25", "-c:v", "libx264", "-g", "25",
         "-f", "mpegts", str(source)],
        "an H.264 stream (needs libx264)",
    )  # fmt: skip
    out = tmp_path / _UUID

    run = _run_buffer_ffmpeg(source, out, visible=3)  # 3 listed, 3 more kept: 2 s segments, 15 a run

    assert run.returncode == 0, run.stderr.decode(errors="replace")
    on_disk = sorted(int(p.name[4:9]) for p in out.glob("seg_*.ts"))
    listed = _listed_numbers(out)
    assert on_disk == list(range(listed[-1] + 1)) and len(listed) == 3
    state = {"channel_uuid": _UUID, "storage_path": str(tmp_path), "segment_keep_extra": 3, "visible_segments": 3}
    timeshift_buffer_plugin._sweep_stray_segments(state, _FakeLogger())

    assert sorted(int(p.name[4:9]) for p in out.glob("seg_*.ts")) == list(range(listed[0] - 3, listed[-1] + 1))


@pytest.mark.parametrize("mapped", [True, False], ids=["segment-muxer", "hls-fallback"])
@_needs_ffmpeg_and_ffprobe
def test_a_restarted_ffmpeg_numbers_on_from_the_old_playlist_in_the_new_format(tmp_path, mapped):
    """The real ffmpeg with the plugin's argv: a buffer written from an H.264 source, then a stream-switch restart's
    (_carry_playlist_over(), then the argv with its start number) on an MPEG-2 source (a format every ffmpeg can
    encode, standing in for the HEVC of the live check) into the same directory. One list, the old segments first and
    the new ones numbered on from them, the new segments in the new format and the old ones in theirs."""
    first, second = tmp_path / "a.ts", tmp_path / "b.ts"
    _generate_or_skip(
        ["-f", "lavfi", "-i", "testsrc=duration=6:size=160x120:rate=25", "-c:v", "libx264", "-g", "25",
         "-f", "mpegts", str(first)],
        "an H.264 stream (needs libx264)",
    )  # fmt: skip
    _generate_or_skip(
        ["-f", "lavfi", "-i", "testsrc=duration=6:size=320x240:rate=25", "-c:v", "mpeg2video", "-g", "25",
         "-f", "mpegts", str(second)],
        "an MPEG-2 stream",
    )  # fmt: skip
    out = tmp_path / "chan"
    kw = {} if mapped else {"audio_map": None}

    assert _run_buffer_ffmpeg(first, out, **kw).returncode == 0
    before = timeshift_buffer_plugin._listed_segments(out, 10)[1]
    start_number = timeshift_buffer_plugin._carry_playlist_over(out, 10)
    run = _run_buffer_ffmpeg(second, out, start_number=start_number, **kw)
    assert run.returncode == 0, run.stderr.decode(errors="replace")
    media_sequence, after = timeshift_buffer_plugin._listed_segments(out, 10)

    assert start_number == before[-1][0] + 1  # a clean exit leaves no unlisted file behind
    assert media_sequence == before[0][0] == 0
    assert after[: len(before)] == before and len(after) > len(before)
    assert [seq for seq, _name, _ms in after] == list(range(len(after)))
    assert all(name == f"seg_{seq:05d}.ts" for seq, name, _ms in after)
    first_new = after[len(before)][1]

    def codec(name):
        probe = subprocess.run(
            ["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=codec_name", "-of",
             "default=nw=1:nk=1", str(out / name)],
            capture_output=True, check=True,
        )  # fmt: skip
        return probe.stdout.decode().split()[0]  # listed under the program too

    assert codec(before[-1][1]) == "h264"
    assert codec(first_new) == "mpeg2video" and codec(after[-1][1]) == "mpeg2video"


# ---------------------------------------------------------------------
# 0.8.20: the manifest's segment list is built once per change and reused, with its JSON
# (docs/CLOSED_ITEMS.md, "`timeshift_buffer`: an unchanged manifest is rebuilt and re-serialized on every poll").
# ---------------------------------------------------------------------


def test_manifest_segments_keeps_playlist_order_and_adds_up_the_totals():
    segments, total_bytes, total_ms = timeshift_buffer_plugin._manifest_segments(
        [(7, "a.ts", 100, 2000), (8, "b.ts", 50, 2500), (9, "c.ts", 25, 1000)]
    )
    assert list(segments) == [
        {"filename": "a.ts", "sequence": 7, "byte_size": 100, "duration_ms": 2000},
        {"filename": "b.ts", "sequence": 8, "byte_size": 50, "duration_ms": 2500},
        {"filename": "c.ts", "sequence": 9, "byte_size": 25, "duration_ms": 1000},
    ]
    assert (total_bytes, total_ms) == (175, 5500)
    assert isinstance(segments, timeshift_buffer_plugin._SegmentList) and segments.encoded is None


def test_manifest_segments_of_nothing_is_empty():
    segments, total_bytes, total_ms = timeshift_buffer_plugin._manifest_segments([])
    assert (list(segments), total_bytes, total_ms) == ([], 0, 0)


def test_dropping_or_resizing_the_newest_segment_matches_a_rebuild_and_leaves_the_old_list_alone():
    ordered = [(1, "a.ts", 100, 2000), (2, "b.ts", 50, 2000), (3, "c.ts", 25, 2000)]
    segments, total_bytes, total_ms = timeshift_buffer_plugin._manifest_segments(ordered)
    before = copy.deepcopy(list(segments))

    dropped = timeshift_buffer_plugin._without_newest_segment(segments, total_bytes, total_ms)
    rebuilt = timeshift_buffer_plugin._manifest_segments(ordered[:-1])
    assert (list(dropped[0]), dropped[1], dropped[2]) == (list(rebuilt[0]), rebuilt[1], rebuilt[2])

    resized, resized_total = timeshift_buffer_plugin._with_newest_segment_resized(segments, total_bytes, 80)
    rebuilt = timeshift_buffer_plugin._manifest_segments(ordered[:-1] + [(3, "c.ts", 80, 2000)])
    assert (list(resized), resized_total) == (list(rebuilt[0]), rebuilt[1])
    assert isinstance(resized, timeshift_buffer_plugin._SegmentList) and resized.encoded is None

    assert list(segments) == before  # another request may still be answering with it


def test_dropping_the_newest_segment_of_an_empty_list_changes_nothing():
    empty = timeshift_buffer_plugin._SegmentList()
    assert timeshift_buffer_plugin._without_newest_segment(empty, 0, 0) == (empty, 0, 0)


def test_encoded_manifest_answer_decodes_to_the_answer_and_keeps_the_segments_json():
    segments, total_bytes, total_ms = timeshift_buffer_plugin._manifest_segments([(1, "a.ts", 10, 2000)])
    answer = {
        "status": "ok",
        "message": "1 segment(s)",
        "http_port": 9301,
        "media_sequence": 1,
        "segments": segments,
        "total_bytes": total_bytes,
        "total_duration_ms": total_ms,
        "ended": False,
    }
    body = timeshift_buffer_plugin._encode_manifest_answer(answer)[0]
    assert json.loads(body) == json.loads(json.dumps(answer))
    assert segments.encoded == json.dumps(list(segments), separators=(",", ":")).encode("utf-8")
    assert b", " not in body and b'": ' not in body  # compact
    # The kept JSON is what the next answer with the same list carries.
    segments.encoded = b'[{"kept":true}]'
    assert json.loads(timeshift_buffer_plugin._encode_manifest_answer({**answer, "ended": True})[0])["segments"] == [
        {"kept": True}
    ]


def test_encoded_manifest_answer_falls_back_to_plain_json_without_a_segment_list():
    for answer in ({"status": "error", "message": "x"}, {"segments": [1, 2]}, {}):
        assert timeshift_buffer_plugin._encode_manifest_answer(answer)[0] == json.dumps(
            answer, separators=(",", ":")
        ).encode("utf-8")


def test_encoded_manifest_answer_of_only_a_segment_list():
    segments, _, _ = timeshift_buffer_plugin._manifest_segments([(1, "a.ts", 10, 2000)])
    body = timeshift_buffer_plugin._encode_manifest_answer({"segments": segments})[0]
    assert json.loads(body) == {"segments": json.loads(json.dumps(list(segments)))}


def _etag_answer(segments=None, **fields):
    if segments is None:
        segments, total_bytes, total_ms = timeshift_buffer_plugin._manifest_segments(
            [(1, "a.ts", 10, 2000), (2, "b.ts", 20, 2000)]
        )
    else:
        total_bytes, total_ms = 30, 4000
    answer = {
        "status": "ok",
        "message": "2 segment(s)",
        "http_port": 9301,
        "media_sequence": 1,
        "segments": segments,
        "total_bytes": total_bytes,
        "total_duration_ms": total_ms,
        "ended": False,
    }
    answer.update(fields)
    return answer


def test_a_manifest_answers_etag_is_quoted_and_the_same_for_the_same_body():
    body, etag = timeshift_buffer_plugin._encode_manifest_answer(_etag_answer())
    assert re.fullmatch(r'"[0-9a-f]{32}"', etag)
    # Another list with the same entries (a rebuild after a cache eviction, another worker) gives the same tag: it
    # depends on the bytes, not on which list object answered.
    assert timeshift_buffer_plugin._encode_manifest_answer(_etag_answer()) == (body, etag)
    # A poll answered from the kept JSON and digest gives the same tag as the poll that made them.
    answer = _etag_answer()
    first = timeshift_buffer_plugin._encode_manifest_answer(answer)
    assert answer["segments"].digest is not None
    assert timeshift_buffer_plugin._encode_manifest_answer(answer) == first == (body, etag)


@pytest.mark.parametrize(
    "change",
    [
        {"ended": True},  # the ffmpeg exited: nothing else in the answer moves
        {"message": "2 segment(s) (ffmpeg has exited)"},
        {"http_port": 9302},
        {"manifest_route_name": "manifest.json"},
        {"total_bytes": 31},
        {"media_sequence": 2},
    ],
)
def test_a_manifest_answers_etag_changes_with_any_field_outside_the_segment_list(change):
    _, etag = timeshift_buffer_plugin._encode_manifest_answer(_etag_answer())
    _, changed = timeshift_buffer_plugin._encode_manifest_answer(_etag_answer(**change))
    assert changed != etag


@pytest.mark.parametrize(
    "entries",
    [
        [(1, "a.ts", 10, 2000), (2, "b.ts", 21, 2000)],  # the newest segment's size settled
        [(1, "a.ts", 10, 2000), (2, "b.ts", 20, 2000), (3, "c.ts", 5, 2000)],  # a new segment
        [(2, "b.ts", 20, 2000)],  # the oldest rolled off
        [(1, "a.ts", 10, 2000), (2, "b.ts", 20, 1999)],
    ],
)
def test_a_manifest_answers_etag_changes_with_the_segment_list(entries):
    _, etag = timeshift_buffer_plugin._encode_manifest_answer(_etag_answer())
    segments, _, _ = timeshift_buffer_plugin._manifest_segments(entries)
    _, changed = timeshift_buffer_plugin._encode_manifest_answer(_etag_answer(segments))
    assert changed != etag


def test_a_manifest_answer_without_a_segment_list_has_no_etag():
    for answer in (
        {"status": "error", "message": "no segments currently available -- the buffer may be too new"},
        {"status": "error", "fatal": True, "message": "ffmpeg exited"},
        {"segments": [1, 2]},
    ):
        body, etag = timeshift_buffer_plugin._encode_manifest_answer(answer)
        assert etag is None
        assert body == json.dumps(answer, separators=(",", ":")).encode("utf-8")


@pytest.mark.parametrize(
    "header, matches",
    [
        ('"abc"', True),
        ('W/"abc"', True),  # weak comparison, as If-None-Match uses
        ('"x", "abc"', True),
        ('"x",W/"abc" , "y"', True),
        ("*", True),
        (" * ", True),
        ('"abcd"', False),
        ("abc", False),  # unquoted is not the tag
        ('"ABC"', False),
        ("", False),
        (None, False),
    ],
)
def test_if_none_match_matches_by_weak_comparison(header, matches):
    assert timeshift_buffer_plugin._if_none_match_matches(header, '"abc"') is matches


def test_if_none_match_never_matches_an_answer_without_an_etag():
    assert timeshift_buffer_plugin._if_none_match_matches("*", None) is False
    assert timeshift_buffer_plugin._if_none_match_matches('"abc"', None) is False


def test_an_unchanged_playlist_returns_the_same_segment_list_until_the_newest_segment_grows(tmp_path):
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0"), ("s1.ts", b"b" * 20, "2.0")])
    state = _make_state(tmp_path)
    first = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    second = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert second["segments"] is first["segments"]

    # The newest segment's size settles later (the race its re-stat exists for): a new list, the totals with it.
    (channel_dir / "s1.ts").write_bytes(b"b" * 25)
    third = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert third["segments"] is not first["segments"]
    assert [s["byte_size"] for s in third["segments"]] == [10, 25] and third["total_bytes"] == 35
    assert [s["byte_size"] for s in first["segments"]] == [10, 20]
    assert timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())["segments"] is third["segments"]


def test_a_changed_playlist_builds_a_new_segment_list(tmp_path):
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0")])
    state = _make_state(tmp_path)
    first = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    _write_playlist(channel_dir, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0"), ("s1.ts", b"b" * 5, "3.0")])
    second = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert second["segments"] is not first["segments"]
    assert [(s["filename"], s["byte_size"]) for s in second["segments"]] == [("s0.ts", 10), ("s1.ts", 5)]
    assert (second["total_bytes"], second["total_duration_ms"]) == (15, 5000)


def test_a_newest_segment_gone_on_the_fast_path_is_left_out_without_storing_the_shorter_list(tmp_path):
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0"), ("s1.ts", b"b" * 20, "2.0")])
    state = _make_state(tmp_path)
    first = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    (channel_dir / "s1.ts").unlink()
    second = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    assert [s["filename"] for s in second["segments"]] == ["s0.ts"] and second["total_bytes"] == 10
    assert timeshift_buffer_plugin._manifest_cache[_UUID]["segments"] is first["segments"]


# _SETTING_SPECS / _setting(): one default and range per setting (docs/OPEN_ITEMS.md, "Structural refactors in
# `timeshift_buffer`").
# ---------------------------------------------------------------------


def test_the_settings_table_holds_the_defaults_and_ranges_the_plugin_has_always_used():
    # Written out here, not read back from the table: every other settings test takes its expectations from it, so a
    # changed default or range would pass them all.
    p = timeshift_buffer_plugin
    assert p._SETTING_SPECS == {
        "storage_path": ("str", "/data/timeshift", None, None),
        "buffer_minutes": ("int", 60, 1, 24 * 60),
        "segment_seconds": ("int", 2, 1, 20),
        "idle_timeout_seconds": ("int", 30, 1, p._BUFFER_STATE_TTL // 2),
        "max_concurrent_buffers": ("int", 4, 1, 64),
        "internal_base_url": ("str", "http://127.0.0.1:9191", None, None),
        "http_port": ("int", 9192, 1, 65535),
    }


@pytest.mark.parametrize("key", sorted(timeshift_buffer_plugin._SETTING_SPECS))
def test_each_setting_resolves_to_its_default_when_unset_or_unusable(key):
    kind, default, _minimum, _maximum = timeshift_buffer_plugin._SETTING_SPECS[key]
    assert timeshift_buffer_plugin._setting({}, key) == default
    for unusable in (None, "", "   "):
        assert timeshift_buffer_plugin._setting({key: unusable}, key) == default


@pytest.mark.parametrize(
    "key", sorted(k for k, spec in timeshift_buffer_plugin._SETTING_SPECS.items() if spec[0] == "int")
)
def test_each_number_setting_is_clamped_to_its_range(key):
    _kind, default, minimum, maximum = timeshift_buffer_plugin._SETTING_SPECS[key]
    assert timeshift_buffer_plugin._setting({key: minimum - 1}, key) == minimum
    assert timeshift_buffer_plugin._setting({key: maximum + 1}, key) == maximum
    assert timeshift_buffer_plugin._setting({key: str(maximum)}, key) == maximum
    assert timeshift_buffer_plugin._setting({key: "not a number"}, key) == default


@pytest.mark.parametrize(
    "key", sorted(k for k, spec in timeshift_buffer_plugin._SETTING_SPECS.items() if spec[0] == "str")
)
def test_each_text_setting_is_stripped(key):
    assert timeshift_buffer_plugin._setting({key: "  /x  "}, key) == "/x"


def test_the_plugins_settings_form_shows_the_same_defaults_as_the_settings_table():
    shown = {f["id"]: f.get("default") for f in timeshift_buffer_plugin.Plugin.fields}
    for key, (_kind, default, _minimum, _maximum) in timeshift_buffer_plugin._SETTING_SPECS.items():
        assert shown[key] == default, key


def test_an_unknown_setting_name_is_a_programming_error():
    with pytest.raises(KeyError):
        timeshift_buffer_plugin._setting({}, "no_such_setting")


# ---------------------------------------------------------------------
# _start_lock(): the start lock's acquire and release in one place (docs/OPEN_ITEMS.md, "Structural refactors in
# `timeshift_buffer`").
# ---------------------------------------------------------------------


@pytest.fixture()
def lock_events(monkeypatch):
    events = []
    held = {"free": True}

    def acquire(channel_uuid):
        events.append(("acquire", channel_uuid))
        return "tok-" + channel_uuid if held["free"] else None

    monkeypatch.setattr(timeshift_buffer_plugin, "_acquire_start_buffer_lock", acquire)
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_release_start_buffer_lock",
        lambda channel_uuid, token: events.append(("release", channel_uuid, token)),
    )
    monkeypatch.setattr(timeshift_buffer_plugin, "_remove_tree", lambda path, logger: events.append(("remove", path)))
    return events, held


def test_start_lock_gives_its_token_and_releases_it_after_the_block(lock_events):
    events, _ = lock_events
    with timeshift_buffer_plugin._start_lock("c1") as token:
        assert token == "tok-c1"
        events.append(("body",))
    assert events == [("acquire", "c1"), ("body",), ("release", "c1", "tok-c1")]


def test_start_lock_releases_when_the_block_raises(lock_events):
    events, _ = lock_events
    with pytest.raises(RuntimeError), timeshift_buffer_plugin._start_lock("c1"):
        raise RuntimeError("boom")
    assert events[-1] == ("release", "c1", "tok-c1")


def test_start_lock_held_by_another_gives_none_and_releases_nothing(lock_events):
    events, held = lock_events
    held["free"] = False
    with timeshift_buffer_plugin._start_lock("c1") as token:
        assert token is None
    assert events == [("acquire", "c1")]


def test_the_start_lock_is_released_before_the_deferred_removals_run(lock_events):
    # The order every caller relies on: a removal under the lock could outlast its TTL (_deferred_removals()).
    events, _ = lock_events
    with timeshift_buffer_plugin._deferred_removals(_FakeLogger()), timeshift_buffer_plugin._start_lock("c1"):
        timeshift_buffer_plugin._pending_removals.paths.append("/tmp/x.removing-0")
    assert events == [("acquire", "c1"), ("release", "c1", "tok-c1"), ("remove", "/tmp/x.removing-0")]


# ---------------------------------------------------------------------
# The "not stopping and the same instance" guard (_still_running_instance()), written out in five closures and two
# direct checks until 0.8.20: each former site, driven through its own function, against the same table of states.
# ---------------------------------------------------------------------

_GUARDED = {"channel_uuid": _UUID, "pid": 1111, "pid_start_ticks": 7, "started_at": 100.0, "storage_path": "/x"}

# (what is changed in the state read, whether the guard lets it through)
_GUARD_ROWS = [
    ({}, True),
    ({"stopping": True}, False),
    ({"stopping": "yes"}, False),
    ({"stopping": False}, True),
    ({"stopping": 0}, True),
    ({"stopping": None}, True),
    ({"pid": 2222}, False),
    ({"started_at": 200.0}, False),
    ({"pid": None, "started_at": None}, False),
    ({"stopping": True, "pid": 2222}, False),
]


class _PastTheGuard(Exception):
    pass


def _mutation_of(monkeypatch, call):
    """The mutation `call()` hands _update_buffer_state() first, declined so that the caller goes no further."""
    captured = []
    monkeypatch.setattr(
        timeshift_buffer_plugin,
        "_update_buffer_state",
        lambda uuid, fn, initial=None: captured.append(fn) or ("declined", None),
    )
    call()
    assert len(captured) == 1
    return captured[0]


def _guarded_closures(monkeypatch):
    plugin = timeshift_buffer_plugin
    monkeypatch.setattr(plugin, "_shared_now", lambda: 112.0)
    monkeypatch.setattr(plugin, "_is_stopped", lambda pid: False)
    monkeypatch.setattr(plugin, "_stream_switch_needs_hold", lambda state: True)
    monkeypatch.setattr(plugin, "_why_not_follow_stream_switch", lambda state, settings: None)
    logger = _FakeLogger()
    return {
        "mark": _mutation_of(
            monkeypatch,
            lambda: plugin._restart_ffmpeg_locked(
                _UUID,
                "lock",
                dict(_GUARDED),
                {},
                logger,
                use_audio_map=False,
                continue_playlist=False,
                on_adopt=lambda fresh: None,
                what="test",
                announce=lambda: None,
            ),
        ),
        "record": _mutation_of(monkeypatch, lambda: plugin._record_upstream_stream_id(_UUID, dict(_GUARDED), "8")),
        "freeze": _mutation_of(
            monkeypatch, lambda: plugin._freeze_for_stream_switch(_UUID, dict(_GUARDED), "8", {}, logger)
        ),
        "handled": _mutation_of(
            monkeypatch, lambda: plugin._record_stream_switch_handled(_UUID, dict(_GUARDED), "8", logger, "why")
        ),
    }


@pytest.mark.parametrize(("change", "passes"), _GUARD_ROWS)
def test_each_guarded_closure_writes_only_into_the_running_instance(monkeypatch, change, passes):
    for name, mutate in _guarded_closures(monkeypatch).items():
        assert (mutate(copy.deepcopy({**_GUARDED, **change})) is not None) is passes, name


def test_the_guarded_closures_keep_their_own_extra_conditions(monkeypatch):
    closures = _guarded_closures(monkeypatch)
    assert closures["record"]({**_GUARDED, "upstream_stream_id": "7"}) is None
    assert closures["handled"]({**_GUARDED, "upstream_stream_id": "7"})["upstream_stream_id"] == "8"
    assert closures["freeze"]({**_GUARDED, "restarting_since": 111.0}) is None
    assert closures["mark"]({**_GUARDED, "restarting_since": 111.0})["restarting_since"] == 112.0


@pytest.mark.parametrize(("change", "passes"), _GUARD_ROWS)
def test_the_adoption_takes_only_the_running_instance(monkeypatch, tmp_path, start_locks, change, passes):
    rig = _RestartRig(monkeypatch, tmp_path, start_locks)
    rig.on_spawn = lambda: rig.store[_UUID].update(change)

    restarted, _logger = rig.restart()

    assert restarted is passes
    assert (rig.store[_UUID]["pid"] == rig.NEW_PID) is passes


@pytest.mark.parametrize(("change", "passes"), [*_GUARD_ROWS, (None, False)])
def test_both_locked_restarts_go_on_only_for_the_running_instance(monkeypatch, change, passes):
    plugin = timeshift_buffer_plugin
    read = None if change is None else {**_GUARDED, "audio_map": "0:a:u?", **change}
    monkeypatch.setattr(plugin, "_get_buffer_state", lambda uuid: copy.deepcopy(read))

    def past_the_guard(*_args):
        raise _PastTheGuard

    monkeypatch.setattr(plugin, "_setting", past_the_guard)
    monkeypatch.setattr(plugin, "_why_not_follow_stream_switch", past_the_guard)
    for restart in (
        lambda: plugin._restart_without_audio_map_locked(_UUID, "lock", dict(_GUARDED), {}, _FakeLogger()),
        lambda: plugin._restart_after_stream_switch_locked(_UUID, "lock", dict(_GUARDED), "8", {}, _FakeLogger()),
    ):
        if passes:
            with pytest.raises(_PastTheGuard):
                restart()
        else:
            assert restart() is False


def test_expected_text_is_the_text_read_else_the_serialisation():
    read = timeshift_buffer_plugin._BufferState({"a": 1})
    read.raw = b'{"a":  1}'
    assert timeshift_buffer_plugin._expected_text(read) == b'{"a":  1}'
    assert timeshift_buffer_plugin._expected_text({"a": 1}) == json.dumps({"a": 1})
    assert timeshift_buffer_plugin._expected_text(timeshift_buffer_plugin._BufferState({"a": 1})) == '{"a": 1}'


def test_eval_unless_refused_falls_back_only_where_scripts_cannot_run():
    class ResponseError(Exception):
        pass

    class NoPermissionError(ResponseError):
        pass

    class _Client:
        def __init__(self, outcome):
            self.outcome, self.calls = outcome, []

        def eval(self, *args):
            self.calls.append(args)
            if isinstance(self.outcome, Exception):
                raise self.outcome
            return self.outcome

    refused = timeshift_buffer_plugin._SCRIPT_REFUSED
    run = timeshift_buffer_plugin._eval_unless_refused

    client = _Client(0)
    assert run(client, "script", 1, "key", "tok") == 0
    assert client.calls == [("script", 1, "key", "tok")]
    assert run(object(), "script", 1, "key") is refused
    assert run(_Client(ResponseError("NOSCRIPT")), "script") is refused
    assert run(_Client(NoPermissionError("NOPERM")), "script") is refused
    with pytest.raises(ConnectionError):
        run(_Client(ConnectionError("down")), "script")


# ---------------------------------------------------------------------
# 0.8.21: the playlist read and the stat()s happen outside _manifest_cache_lock (docs/CLOSED_ITEMS.md,
# "`timeshift_buffer` reads the playlist and stats segments while holding the one manifest lock").
# ---------------------------------------------------------------------


@contextlib.contextmanager
def _manifest_cache_lock_or_fail():
    """_manifest_cache_lock for a test's stand-in for another request, taken from inside the code under test: a bounded
    wait, so code that holds the lock across its file reads fails the test instead of deadlocking it."""
    lock = timeshift_buffer_plugin._manifest_cache_lock
    assert lock.acquire(timeout=2), "_manifest_cache_lock is held across the manifest's file reads"
    try:
        yield
    finally:
        lock.release()


def test_two_polls_of_one_channel_during_a_slow_cold_rebuild_read_its_files_once(tmp_path, monkeypatch):
    # A cold sweep that outlasts the addon's 3 s route timeout makes it poll again; the second poll must wait for the
    # first and answer from what it stored, not sweep beside it (found by the 0.8.21 branch's review).
    _write_playlist(tmp_path / _UUID, media_sequence=0, segments=[(f"s{i}.ts", b"a" * 10, "2.0") for i in range(3)])
    entered, release = threading.Event(), threading.Event()
    stats = []
    real_stat = Path.stat

    def counting_stat(self, *args, **kwargs):
        if self.suffix == ".ts":
            stats.append(self.name)
            if not entered.is_set():
                entered.set()
                release.wait(10)
        return real_stat(self, *args, **kwargs)

    monkeypatch.setattr(Path, "stat", counting_stat)
    results = []

    def poll():
        results.append(timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path), _FakeLogger()))

    first = threading.Thread(target=poll)
    first.start()
    try:
        assert entered.wait(5)
        second = threading.Thread(target=poll)
        second.start()
        second.join(0.5)  # without the channel's lock it sweeps all three segments meanwhile
    finally:
        release.set()
        first.join(10)
        second.join(10)
    assert len(results) == 2 and results[0]["segments"] == results[1]["segments"]
    # The cold sweep's three, then the second poll's fast path re-stats only the newest.
    assert stats == ["s0.ts", "s1.ts", "s2.ts", "s2.ts"]


def test_a_cold_rebuild_blocked_on_storage_does_not_hold_up_another_channels_manifest(tmp_path, monkeypatch):
    for uuid in (_UUID, _OTHER_UUID):
        _write_playlist(tmp_path / uuid, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0")])
    entered, release = threading.Event(), threading.Event()
    real_stat = Path.stat

    def slow_stat(self, *args, **kwargs):
        if self.suffix == ".ts" and self.parent.name == _UUID:
            entered.set()
            release.wait(10)
        return real_stat(self, *args, **kwargs)

    monkeypatch.setattr(Path, "stat", slow_stat)
    results = {}

    def manifest(uuid):
        results[uuid] = timeshift_buffer_plugin._get_live_manifest(
            _make_state(tmp_path, channel_uuid=uuid), _FakeLogger()
        )

    slow = threading.Thread(target=manifest, args=(_UUID,))
    slow.start()
    try:
        assert entered.wait(5)
        other = threading.Thread(target=manifest, args=(_OTHER_UUID,))
        other.start()
        other.join(3)
        # Held by the lock, the other channel's answer waited for the slow sweep: it fails without the fix.
        assert not other.is_alive() and [s["filename"] for s in results[_OTHER_UUID]["segments"]] == ["s0.ts"]
    finally:
        release.set()
        slow.join(10)
    assert [s["byte_size"] for s in results[_UUID]["segments"]] == [10]
    assert set(timeshift_buffer_plugin._manifest_cache) == {_UUID, _OTHER_UUID}


@pytest.mark.parametrize("meanwhile", ["dropped", "replaced"])
def test_a_rebuild_is_not_stored_over_an_entry_that_moved_on_while_it_read(tmp_path, monkeypatch, meanwhile):
    # A stop drops the entry (_delete_buffer_state()), or another request stores a newer one, while this rebuild reads
    # the playlist outside the lock: storing the older read over it would bring back a dropped buffer's entry or
    # replace a newer one.
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0")])
    state = _make_state(tmp_path)
    timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    _write_playlist(channel_dir, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0"), ("s1.ts", b"b" * 5, "2.0")])
    newer = {"marker": "newer"}
    real_listed = timeshift_buffer_plugin._listed_segments

    def listed_while_the_entry_moves_on(*args):
        with _manifest_cache_lock_or_fail():
            if meanwhile == "dropped":
                timeshift_buffer_plugin._manifest_cache.pop(_UUID)
            else:
                timeshift_buffer_plugin._manifest_cache[_UUID] = newer
        return real_listed(*args)

    monkeypatch.setattr(timeshift_buffer_plugin, "_listed_segments", listed_while_the_entry_moves_on)
    manifest = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())

    assert [s["filename"] for s in manifest["segments"]] == ["s0.ts", "s1.ts"]  # the answer itself is current
    assert timeshift_buffer_plugin._manifest_cache.get(_UUID) is (None if meanwhile == "dropped" else newer)


def test_a_rebuild_for_a_new_buffer_instance_replaces_the_old_instances_entry(tmp_path):
    # The entry read at the start belongs to the old instance (another access token): the rebuild must still replace
    # it, or every poll of the new instance would rebuild from scratch.
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0")])
    timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path, access_token="old"), _FakeLogger())
    _write_playlist(channel_dir, media_sequence=0, segments=[("s0.ts", b"c" * 7, "2.0")])

    timeshift_buffer_plugin._get_live_manifest(_make_state(tmp_path, access_token="new"), _FakeLogger())

    entry = timeshift_buffer_plugin._manifest_cache[_UUID]
    assert entry["instance_token"] == "new" and [s["byte_size"] for s in entry["segments"]] == [7]


def test_a_newest_segment_resize_is_not_stored_over_a_list_another_request_stored_meanwhile(tmp_path, monkeypatch):
    # Two polls re-stat the newest segment at once, outside the lock: the one that stores second must not replace the
    # list the first stored with the one it built from the older entry.
    channel_dir = tmp_path / _UUID
    _write_playlist(channel_dir, media_sequence=0, segments=[("s0.ts", b"a" * 10, "2.0"), ("s1.ts", b"b" * 20, "2.0")])
    state = _make_state(tmp_path)
    first = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())
    (channel_dir / "s1.ts").write_bytes(b"b" * 25)
    stored_meanwhile = timeshift_buffer_plugin._SegmentList(first["segments"])
    real_stat = Path.stat

    def stat_while_another_poll_stores(self, *args, **kwargs):
        if self.name == "s1.ts":
            with _manifest_cache_lock_or_fail():
                timeshift_buffer_plugin._manifest_cache[_UUID]["segments"] = stored_meanwhile
        return real_stat(self, *args, **kwargs)

    monkeypatch.setattr(Path, "stat", stat_while_another_poll_stores)
    second = timeshift_buffer_plugin._get_live_manifest(state, _FakeLogger())

    assert [s["byte_size"] for s in second["segments"]] == [10, 25]  # this poll's own answer is current
    assert timeshift_buffer_plugin._manifest_cache[_UUID]["segments"] is stored_meanwhile
    assert [s["byte_size"] for s in first["segments"]] == [10, 20]


# ---------------------------------------------------------------------------
# _attach_viewer / _detach_viewer (start_buffer's reattach and stop_buffer's removal, pulled out 2026-11-30)
# ---------------------------------------------------------------------------


def test_attach_viewer_adds_the_viewer_with_its_stamp_and_kodi_version():
    state = {"viewers": ["a"], "viewer_heartbeats": {"a": 5.0}, "last_heartbeat": 5.0, "access_token": "tok"}
    timeshift_buffer_plugin._attach_viewer(state, 100.0, "b", 21)
    assert state["viewers"] == ["a", "b"]
    assert state["viewer_heartbeats"] == {"a": 5.0, "b": 100.0}
    assert state["last_heartbeat"] == 100.0
    assert state["viewer_kodi_versions"] == {"b": 21}
    assert state["access_token"] == "tok"


def test_attach_viewer_brings_back_a_viewer_that_stopped_moments_ago():
    # The trap the extraction had to keep: _apply_heartbeat() ignores a recently stopped viewer, so the stop mark has
    # to go first or an explicit restart within two minutes would never be counted.
    state = {"viewers": [], "access_token": "tok"}
    timeshift_buffer_plugin._detach_viewer(state, "v", 100.0)
    timeshift_buffer_plugin._attach_viewer(state, 101.0, "v", 22)
    assert state["viewers"] == ["v"]
    assert state["viewer_heartbeats"]["v"] == 101.0
    assert "stopped_viewers" not in state
    assert state["viewer_kodi_versions"] == {"v": 22}


def test_attach_viewer_does_not_list_a_viewer_twice_and_keeps_another_viewers_stop_mark():
    state = {"viewers": ["v"], "viewer_heartbeats": {"v": 1.0}, "stopped_viewers": {"w": 90.0}, "access_token": "t"}
    timeshift_buffer_plugin._attach_viewer(state, 100.0, "v", None)
    assert state["viewers"] == ["v"]
    assert state["viewer_heartbeats"] == {"v": 100.0}
    assert state["stopped_viewers"] == {"w": 90.0}
    assert "viewer_kodi_versions" not in state


def test_attach_viewer_without_an_id_stamps_only_the_buffer():
    state = {"viewers": ["a"], "viewer_heartbeats": {"a": 5.0}, "access_token": "tok"}
    timeshift_buffer_plugin._attach_viewer(state, 100.0, None, 21)
    assert state == {"viewers": ["a"], "viewer_heartbeats": {"a": 5.0}, "access_token": "tok", "last_heartbeat": 100.0}


def test_attach_viewer_gives_a_tokenless_state_a_token():
    state = {}
    timeshift_buffer_plugin._attach_viewer(state, 100.0, "v", None)
    assert isinstance(state["access_token"], str) and len(state["access_token"]) >= 32


def test_detach_viewer_removes_only_that_viewer_and_marks_it_stopped():
    state = {
        "viewers": ["a", "b"],
        "viewer_heartbeats": {"a": 1.0, "b": 2.0},
        "viewer_kodi_versions": {"a": 21, "b": 22},
        "last_heartbeat": 2.0,
    }
    timeshift_buffer_plugin._detach_viewer(state, "a", 100.0)
    assert state["viewers"] == ["b"]
    assert state["viewer_heartbeats"] == {"b": 2.0}
    assert state["viewer_kodi_versions"] == {"b": 22}
    assert state["stopped_viewers"] == {"a": 100.0}
    assert state["last_heartbeat"] == 2.0


def test_detach_viewer_marks_an_unlisted_viewer_stopped_so_a_late_heartbeat_cannot_add_it():
    state = {"viewers": ["b"], "viewer_heartbeats": {"b": 2.0}}
    timeshift_buffer_plugin._detach_viewer(state, "a", 100.0)
    assert state["viewers"] == ["b"]
    assert state["stopped_viewers"] == {"a": 100.0}
    timeshift_buffer_plugin._apply_heartbeat(state, 101.0, "a")
    assert state["viewers"] == ["b"]
