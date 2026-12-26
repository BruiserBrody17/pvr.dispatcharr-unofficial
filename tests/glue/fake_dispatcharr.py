#!/usr/bin/env python3
# Fake Dispatcharr + timeshift_buffer plugin + recording endpoints, for the stream-path glue harness.
# Content is self-describing: every 8-byte record is struct('>II', tag, index) so the harness can
# verify every byte it reads.  Runtime knobs via GET /__ctl?k=v ; counters via GET /__stats.
# idle_reap_ms: the plugin's idle reaper (LIVE_IDLE below); a reaped buffer counts "tsbuf reaped".
# live_fatal=1: the buffer's ffmpeg has died but its state is still there, so the manifest (action or route) answers
# fatal. live_gone=1: the state is gone or names another buffer's token (reaped, or replaced by another start): the
# action answers fatal, and the file server, manifest route included, answers 403 as the real _authorize() does.
#
# usage: fake_dispatcharr.py <port> [<port file>]
# Port 0 takes one from the OS and keeps it; the port in use is written to <port file> once the server listens. Every
# caller here does that: a port picked by the caller can be taken by another scenario's fake before this one binds it.
import base64
import contextlib
import datetime
import hashlib
import select
import functools
import json
import os
import re
import sys
import time
import threading
import collections
import struct
import socket
import ssl
import subprocess
import tempfile
import urllib.parse
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler

PORT = int(sys.argv[1])
counts = collections.Counter()
lock = threading.Lock()
CTL = collections.defaultdict(str)
# The refused X-API-Key times api_key_throttled() counts, oldest first.
API_KEY_FAILS = collections.deque()
CTL.update({"seg_ms": "300", "window": "12", "ip_seg_ms": "300"})
T0 = {"live": None, "ip": time.time(), "first_start": None}
LIVE_FROZEN_AT = {"n": None}
IP_FROZEN_AT = {"n": None}
PROXY = {
    "n": 0,
    "started": set(),
    "open": 0,
}  # Dispatcharr's /proxy/ts/stream/<uuid>: requests so far, channels started
TOKEN = {"v": "tok1"}
# rotate_refresh=1: SimpleJWT with ROTATE_REFRESH_TOKENS and BLACKLIST_AFTER_ROTATION, so each refresh hands out a new
# refresh token and answers 401 to any other (Dispatcharr 0.33.0 ships rotation off; this is the case if it turns on).
REFRESH = {"n": 0}
LAST_STOP = {"params": None}  # the params of the last stop_buffer, for /__laststop
LAST_START = {"params": None}  # the params of the last start_buffer, for /__laststart
# The plugin's idle reaper (idle_reap_ms): the buffer is ended once nothing showed interest in it for that long, where
# interest is a file-server request or a heartbeat/get_live_manifest action at the moment it is handled. Checked lazily,
# on the next such event, which ends the same way for the client as a reaper thread ticking in between.
LIVE_IDLE = {"last": None, "reaped": False}
LAST_SEGMENT_VIEWER = {"v": None}  # the viewer_id query param of the last segment request, for /__lastsegviewer
LAST_ROUTE_VIEWER = {"v": None}  # the same for the last manifest-route GET, /__lastrouteviewer
LAST_KEEPALIVE_VIEWER = {"v": None}  # the same for the last live.m3u8 request (the keep-alive), /__lastkeepaliveviewer
LAST_HEARTBEAT = {"params": None}  # the params of the last heartbeat, for /__lastheartbeat
WS_PUSHED = []  # realtime messages pushed through /__ctl?ws_push= (every connected client gets all of them)
REC_SIZE = 3 * 1024 * 1024 + 5
# Two completed and two in-progress recordings, each with its own byte pattern, so a driver that holds several
# streams open at once can tell if one stream was ever served another's bytes.
REC_TAGS = {5: 0xC0FFEE00, 6: 0xDEADBE00}
IP_TAGS = {7: 0x1B000000, 8: 0x2C000000}


def _knobs_this_file_reads():
    """The knob names this file reads (CTL["x"], CTL.get("x"), ctl_int("x"), a /__ctl action k == "x", the
    f_<alias> fault knobs) and a pattern for the "name_%d" families. /__ctl refuses any other name with a 400, so a
    misspelt or retired knob fails its scenario instead of running it fault-free (a misspelt epg_redirect passed:
    2026-12-19 test-robustness sweep, ROB-3)."""
    with open(__file__, encoding="utf-8") as f:
        text = f.read()
    names = set(re.findall(r'CTL\[\s*"([a-z0-9_]+)"\s*\]', text))
    names |= set(re.findall(r'CTL\.get\(\s*"([a-z0-9_]+)"', text))
    names |= set(re.findall(r'ctl_int\(\s*"([a-z0-9_]+)"', text))
    names |= set(re.findall(r'\bk == "([a-z0-9_]+)"', text))
    for _, _, alias in FAULT_ROUTES:
        names |= {"f_" + alias, "f_" + alias + "_n"}
    # A knob read through "name_%d" % n (one per recording id) is a family: name_ followed by digits.
    families = set(re.findall(r'(?:CTL\[|ctl_int\(|CTL\.get\()\s*"([a-z0-9_]+)%d"', text))
    return names, re.compile(
        "(?:" + "|".join(re.escape(f) for f in sorted(families)) + r")\d+\Z" if families else r"\Z."
    )


def is_known_knob(name):
    return name in KNOWN_KNOBS or bool(KNOWN_KNOB_FAMILIES.match(name))


def ctl_int(k, d=0):
    try:
        return int(CTL[k]) if CTL[k] != "" else d
    except ValueError:
        return d


def seg_size(seq):  # multiple of 8
    return 8 * (1500 + (seq * 37) % 700)


@functools.lru_cache(maxsize=4096)
def seg_bytes(tag, seq, size):
    n = size // 8
    return b"".join(struct.pack(">II", tag | (seq & 0xFFFF), k) for k in range(n))


def rec_bytes(start, end, tag=0xC0FFEE00):  # [start, end) of a completed recording
    out = bytearray()
    first = start // 8
    last = (end + 7) // 8
    for k in range(first, last):
        out += struct.pack(">II", tag, k)
    off = start - first * 8
    return bytes(out[off : off + (end - start)])


def _reap_if_idle(now):
    """The reaper's rule, applied lazily: no sign of interest for idle_reap_ms ends the buffer. Hold `lock`."""
    reap_ms = ctl_int("idle_reap_ms")
    if reap_ms and LIVE_IDLE["last"] is not None and (now - LIVE_IDLE["last"]) * 1000 > reap_ms:
        if not LIVE_IDLE["reaped"]:
            counts["tsbuf reaped"] += 1
        LIVE_IDLE["reaped"] = True


def touch_live():
    """One sign of interest in the live buffer; False once the reaper has ended it."""
    now = time.time()
    with lock:
        _reap_if_idle(now)
        LIVE_IDLE["last"] = now
        return not LIVE_IDLE["reaped"]


def live_gone():
    """Whether the buffer's state is gone (reaped) or no longer holds the viewer's token (replaced, live_gone=1). The
    real file server checks the token against that state before anything else, so it then answers 403 to every
    request, the manifest route included (timeshift_buffer's test_the_manifest_route_needs_the_buffers_token); only
    the get_live_manifest action can still say why. Not a sign of interest."""
    if CTL["live_gone"] == "1":
        return True
    with lock:
        _reap_if_idle(time.time())
        return LIVE_IDLE["reaped"]


def live_manifest_answer():
    """The timeshift_buffer plugin's answer to one manifest poll, whether it came as the get_live_manifest action or
    as a GET of the file server's manifest route: ("ok", result) or ("error", result). Counts as interest in the
    buffer (touch_live())."""
    if CTL["live_fatal"] == "1" or CTL["live_gone"] == "1" or not touch_live():
        return "error", {"status": "error", "fatal": True, "message": "dead"}
    # A channel whose provider is slow to deliver its first segment: the plugin answers "not there yet", without
    # `fatal`, for this many ms after the buffer started.
    if T0["live"] is not None and (time.time() - T0["live"]) * 1000 < ctl_int("manifest_not_ready_ms", 0):
        return "error", {
            "status": "error",
            "message": "live playlist not found -- the buffer may not have produced any segments",
        }
    n = live_count()
    w = ctl_int("window", 12)
    segs = []
    for s in range(max(0, n - w), n):
        sz = seg_size(s)
        if CTL["bad_size_from"] != "" and s >= ctl_int("bad_size_from"):
            sz += 8
        segs.append(
            {
                "filename": "seg_%05d.ts" % (s % 1000),
                "sequence": s,
                "byte_size": sz,
                "duration_ms": ctl_int("seg_ms", 300),
            }
        )
    if CTL["live_empty"] == "1":
        segs = []
    result = {
        "status": "ok",
        "http_port": ctl_int("fs_port", 0) or PORT,
        "segment_route_prefix": "/tsbuf/u/",
        "segments": segs,
        "ended": CTL["live_ended"] == "1",
    }
    # manifest_route=1: a timeshift_buffer 0.8.19 or later, which names its file server's manifest route (the default
    # is an older plugin, so every other scenario keeps polling the action).
    if CTL["manifest_route"] == "1":
        result["manifest_route_name"] = CTL["manifest_route_name"] or "manifest.json"
    return "ok", result


def live_count():
    if T0["live"] is None:
        return 0
    if LIVE_FROZEN_AT["n"] is not None:
        return LIVE_FROZEN_AT["n"]
    return 4 + int((time.time() - T0["live"]) * 1000 / ctl_int("seg_ms", 300))


def scheduled_rec(rid, title, start, rule_id=None):
    """A scheduled recording on channel 1, an hour long from `start`, optionally a recurring rule's occurrence."""
    props = {"status": "scheduled", "program": {"title": title}}
    if rule_id is not None:
        props["rule"] = {"type": "recurring", "id": rule_id}
    end = start + datetime.timedelta(hours=1)
    return {
        "id": rid,
        "channel": 1,
        "start_time": start.strftime("%Y-%m-%dT%H:%M:%SZ"),
        "end_time": end.strftime("%Y-%m-%dT%H:%M:%SZ"),
        "custom_properties": props,
    }


def epg_source(value):
    """Dispatcharr's parse_optional_epg_source_id(): a positive int, or None."""
    try:
        parsed = int(value)
    except (TypeError, ValueError):
        return None
    return parsed if parsed > 0 else None


def ip_count():
    if IP_FROZEN_AT["n"] is not None:
        return IP_FROZEN_AT["n"]
    return int((time.time() - T0["ip"]) * 1000 / ctl_int("ip_seg_ms", 300))


# ---------------- Per-endpoint answer faults (the PVR data surface)
# f_<alias>=<mode>[,<mode>...] changes the answer of one endpoint, whatever its handler would have sent; f_<alias>_n=N
# limits it to the next N requests. The aliases are FAULT_ROUTES' third column. Modes:
#   s<code>html   that status with a reverse proxy's HTML error page          200html  a 200 carrying an HTML page
#   login302      a redirect to /login/, which answers 200 with an HTML page   empty200 a 200 with no body
#   emptytv       (the guide) a well-formed <tv/> with nothing in it          channelsonly  no programmes
#   trunc         the body cut in half (a complete HTTP answer)     drop     half the body, then the socket closed
#   slow<ms>      the answer held that long                         hang     never answered (40 s, then closed)
#   empty  []     null  null     object  {}     string  "x"     number  7
#   paged         {"count", "next": null, "results": [...]}     paged_next  the same with a next page
#   nullitems     every list item replaced by null              nullfields  every item's fields null
#   strids        every "id" a string                           noids       every "id" removed
#   dupids        every list item twice                         negids      every "id" negated
#   big<N>        the list repeated N times with distinct ids   hugeids     every "id" plus 2^40
#   strnums       every number a string
#   status<code>  the handler's own body with another status   refuse<code>  that status and an HTML page, with
#   the handler not run, so a write is not applied (every other mode applies the write, then spoils the answer)
FAULT_ROUTES = (
    ("GET", r"/api/channels/channels/$", "channels"),
    ("GET", r"/api/channels/groups/$", "groups"),
    ("GET", r"/output/epg$", "epg"),
    ("GET", r"/api/channels/recordings/$", "recs"),
    ("POST", r"/api/channels/recordings/$", "rec_create"),
    ("GET", r"/api/channels/recordings/\d+/$", "rec_get"),
    ("PATCH", r"/api/channels/recordings/\d+/$", "rec_patch"),
    ("DELETE", r"/api/channels/recordings/\d+/$", "rec_delete"),
    ("POST", r"/api/channels/recordings/\d+/stop/$", "rec_stop"),
    ("POST", r"/api/channels/recordings/\d+/update-metadata/$", "rec_rename"),
    ("GET", r"/api/channels/series-rules/$", "series"),
    ("POST", r"/api/channels/series-rules/evaluate/$", "series_eval"),
    ("POST", r"/api/channels/series-rules/$", "series_create"),
    ("DELETE", r"/api/channels/series-rules/", "series_delete"),
    ("GET", r"/api/channels/recurring-rules/$", "recurring"),
    ("POST", r"/api/channels/recurring-rules/$", "recurring_create"),
    ("GET", r"/api/channels/recurring-rules/\d+/$", "recurring_get"),
    ("PATCH", r"/api/channels/recurring-rules/\d+/$", "recurring_patch"),
    ("DELETE", r"/api/channels/recurring-rules/\d+/$", "recurring_delete"),
    ("GET", r"/api/core/settings/$", "settings"),
    ("PATCH", r"/api/core/settings/\d+/$", "settings_patch"),
    ("GET", r"/api/core/version/$", "version"),
    ("GET", r"/api/core/timezones/$", "timezones"),
    ("GET", r"/api/accounts/users/me/$", "me"),
    ("GET", r"/api/epg/epgdata/\d+/$", "epgdata"),
    ("GET", r"/api/epg/programs/search/$", "search"),
    ("POST", r"/api/catchup/sessions/$", "catchup"),
    ("GET", r"/api/accounts/api-keys/$", "apikeys"),
)
FAULT_ROUTES = tuple((m, re.compile(rx), a) for m, rx, a in FAULT_ROUTES)
KNOWN_KNOBS, KNOWN_KNOB_FAMILIES = _knobs_this_file_reads()
HTML_PAGE = (
    b"<!DOCTYPE html>\n<html><head><title>502 Bad Gateway</title></head><body><center><h1>502 Bad Gateway</h1>"
    b"</center><hr><center>nginx</center>" + b"<!-- padding -->" * 40 + b"</body></html>\n"
)


def fault_for(method, p):
    """The fault modes set for this request, or []."""
    for m, rx, alias in FAULT_ROUTES:
        if m == method and rx.match(p):
            modes = CTL["f_" + alias]
            if not modes or modes == "off":  # /__ctl cannot set an empty value; "off" lifts a fault
                return []
            with lock:
                if CTL["f_" + alias + "_n"] != "":
                    left = ctl_int("f_" + alias + "_n")
                    if left <= 0:
                        return []
                    CTL["f_" + alias + "_n"] = str(left - 1)
                counts["fault " + alias] += 1
            return modes.split(",")
    return []


def _walk_ids(obj, fn):
    if isinstance(obj, dict):
        for k in list(obj):
            if k == "id":
                r = fn(obj[k])
                if r is _walk_ids:
                    del obj[k]
                else:
                    obj[k] = r
            else:
                _walk_ids(obj[k], fn)
    elif isinstance(obj, list):
        for x in obj:
            _walk_ids(x, fn)


def _the_list(doc):
    """The list inside an answer and a function that puts a replacement back."""
    if isinstance(doc, list):
        return doc, lambda new: new
    if isinstance(doc, dict):
        for key in ("results", "rules", "timezones"):
            if isinstance(doc.get(key), list):
                return doc[key], lambda new, key=key: dict(doc, **{key: new})
    return None, None


def fault_body(mode, body):
    """A JSON body rewritten by one shape mode; None when the mode is not a shape mode."""
    fixed = {"empty": b"[]", "null": b"null", "object": b"{}", "string": b'"x"', "number": b"7"}
    if mode in fixed:
        return fixed[mode]
    try:
        doc = json.loads(body)
    except ValueError:
        return None
    lst, put = _the_list(doc)
    if mode == "paged" and lst is not None:
        return json.dumps({"count": len(lst), "next": None, "previous": None, "results": lst}).encode()
    if mode == "paged_next" and lst is not None:
        half = lst[: max(1, len(lst) // 2)]
        return json.dumps(
            {"count": len(lst), "next": "http://127.0.0.1:%d/next?page=2" % PORT, "previous": None, "results": half}
        ).encode()
    if mode == "nullitems" and lst is not None:
        return json.dumps(put([None] * len(lst))).encode()
    if mode == "nullfields":
        if lst is not None:
            return json.dumps(put([{k: None for k in x} if isinstance(x, dict) else x for x in lst])).encode()
        if isinstance(doc, dict):
            return json.dumps({k: None for k in doc}).encode()
    if mode == "dupids" and lst is not None:
        return json.dumps(put([x for x in lst for _ in (0, 1)])).encode()
    if mode.startswith("big") and lst is not None:
        out = []
        for rep in range(int(mode[3:])):
            for x in lst:
                x = json.loads(json.dumps(x))
                if rep and isinstance(x, dict):
                    if isinstance(x.get("id"), int):
                        x["id"] += rep * 1000
                    for k in ("uuid", "name", "tvg_id"):
                        if isinstance(x.get(k), str):
                            x[k] += "-%d" % rep
                    if isinstance(x.get("channel_number"), (int, float)):
                        x["channel_number"] += rep * 10
                out.append(x)
        return json.dumps(put(out)).encode()
    idfn = {
        "strids": lambda v: str(v),
        "noids": lambda v: _walk_ids,
        "negids": lambda v: -v if isinstance(v, int) else v,
        "hugeids": lambda v: v + (1 << 40) if isinstance(v, int) else v,
    }.get(mode)
    if mode == "strnums":  # every number a string, as a serializer change or a proxy rewriting the JSON would send

        def conv(o):
            if isinstance(o, bool) or o is None or isinstance(o, str):
                return o
            if isinstance(o, (int, float)):
                return str(o)
            if isinstance(o, list):
                return [conv(x) for x in o]
            return {k: conv(v) for k, v in o.items()}

        return json.dumps(conv(doc)).encode()
    if idfn:
        _walk_ids(doc, idfn)
        return json.dumps(doc).encode()
    return None


# ---------------- PVR model (for the PVRDispatcharr harness)
DB = {
    "recs": {},
    "next_id": 100,
    "series": [],
    "recurring": {},
    "next_rule": 1,
    "settings": {
        1: {
            "id": 1,
            "key": "dvr_settings",
            "value": {"pre_offset_minutes": 1, "post_offset_minutes": 2, "comskip": {"x": 1}},
        },
        2: {"id": 2, "key": "system_settings", "value": {"time_zone": "UTC", "catchup_enabled": True}},
    },
}
DBL = threading.Lock()
NCH = 6
RADIO_ID = 7  # a seventh channel, flagged radio, in group 2 with the TV channels 1, 3 and 5


def iso(t):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(t))


def channels():
    out = []
    for i in range(1, NCH + 1):
        out.append(
            {
                "id": i,
                "uuid": "uuid%d" % i,
                "name": "Channel %d" % i,
                "channel_number": i if i != 6 else 5.1,
                "channel_group_id": 1 + (i % 2),
                "tvg_id": "t%d" % i,
                "logo_id": None if i % 3 else i,
                "is_catchup": i % 2 == 0,
                "catchup_days": 3,
                "epg_data_id": i,
            }
        )
    out.append(
        {
            "id": RADIO_ID,
            "uuid": "uuid%d" % RADIO_ID,
            "name": "Radio %d" % RADIO_ID,
            "channel_number": RADIO_ID,
            "channel_group_id": 2,
            "tvg_id": "t%d" % RADIO_ID,
            "logo_id": None,
            "is_catchup": False,
            "catchup_days": 0,
            "epg_data_id": RADIO_ID,
            "is_radio": False,
            "effective_is_radio": True,
        }
    )
    return out


def xmltv():
    # guide_now: the guide as of this time instead of the present, so two fetches a half hour apart are the same.
    now = (ctl_int("guide_now") or int(time.time())) // 1800 * 1800
    parts = ['<?xml version="1.0" encoding="UTF-8"?><tv>']
    for c in channels():
        num = c["channel_number"]
        key = str(int(num)) if float(num).is_integer() else str(num)
        parts.append('<channel id="%s"><display-name>%s</display-name></channel>' % (key, c["name"]))
    for c in channels():
        num = c["channel_number"]
        key = str(int(num)) if float(num).is_integer() else str(num)
        for k in range(-12, 48):
            st = now + k * 1800

            def f(t):
                return time.strftime("%Y%m%d%H%M%S +0000", time.gmtime(t))

            # The icon and credits go by the title's last digit, which the pvr driver checks each guide tag against:
            # 0 an icon, 1 credits, 2 an icon the addon must refuse (not http(s)), 3 and 4 neither.
            extras = {
                0: '<icon src="https://example.invalid/art/%s-0.png"/>' % key,
                1: "<credits><director>Dee Director</director><writer>Wes Writer</writer><adapter>Al Adapter</adapter>"
                "<actor>Ann Actor</actor><presenter>Pat Presenter</presenter></credits>",
                2: '<icon src="smb://example.invalid/art/%s-2.png"/>' % key,
                # tls_port: an icon on this server's own HTTPS address.
                3: '<icon src="https://127.0.0.1:%s/art/%s-3.png"/>' % (CTL["tls_port"], key)
                if CTL["tls_port"]
                else "",
            }.get(k % 5, "")
            # guide_edit: one later programme of the channel with this guide key has another description.
            desc = "edited" if k == 5 and CTL["guide_edit"] == key else "d"
            parts.append(
                '<programme start="%s" stop="%s" channel="%s"><title>Show %s-%d</title><desc>%s</desc>%s'
                '<episode-num system="xmltv_ns">0.%d.</episode-num><category>News</category></programme>'
                % (f(st), f(st + 1800), key, key, k % 5, desc, extras, k % 7)
            )
    parts.append("</tv>")
    return "".join(parts).encode()


LAST_EPG_QUERY = {"q": {}}  # the query of the latest /output/epg request, for the harness to assert

# comskip's result per recording, as comskip_process_recording writes it: no commercials found, markers (an ordinary
# break), and markers that cover the whole hour (what comskip made of a 35-second recording live).
EDL_RECORDINGS = {
    905: {"status": "completed", "skipped": True},
    906: {"status": "completed", "mode": "mark", "edl": "a.edl", "commercials": 1},
    907: {"status": "completed", "mode": "mark", "edl": "b.edl", "commercials": 1},
}
# What the plugin's get_edl returns for each, whatever the metadata says -- so a call the addon should not have made
# shows up as an entry, and the per-recording call counter.
EDL_ENTRIES = {
    905: [{"start": 0, "end": 3610000, "type": 3}],
    906: [{"start": 300000, "end": 480000, "type": 3}],
    907: [{"start": 0, "end": 3610000, "type": 3}],
}


# A listener that only counts connections, the target of the epg_redirect=ftp knob (`ftp_trap_connects` in /__stats).
FTP_TRAP = {"port": 0, "connects": 0}


def _ftp_trap():
    trap = socket.socket()
    trap.bind(("127.0.0.1", 0))
    trap.listen(8)
    FTP_TRAP["port"] = trap.getsockname()[1]
    while True:
        conn, _ = trap.accept()
        FTP_TRAP["connects"] += 1
        conn.close()


threading.Thread(target=_ftp_trap, daemon=True).start()


def pvr_route(h, method, p, q, body):
    if CTL["pvr_api_500"] == "1":
        return h.J(500, {"detail": "boom"})
    # streamer=1 (with user_level=0): what 0.34.1 refuses a Streamer account whatever credential it sends -- the channel
    # and group lists and core settings (IsStandardUser) and the DVR lists (no DVR access below user_level 1).
    # streamer_settings=1 lets core settings answer all the same: an authenticated 200 while the channel list is still
    # refused, which must not turn "access denied" back into "connected".
    if CTL["streamer"] == "1" and p in (
        "/api/channels/channels/",
        "/api/channels/groups/",
        *(() if CTL["streamer_settings"] == "1" else ("/api/core/settings/",)),
        "/api/channels/recordings/",
        "/api/channels/recurring-rules/",
        "/api/channels/series-rules/",
    ):
        return h.J(403, {"detail": "You do not have permission to perform this action."})
    if p == "/api/core/version/":
        return h.J(200, {"version": "0.31.0"})
    if p == "/api/accounts/users/me/":
        if ctl_int("me_status"):
            return h.J(ctl_int("me_status"), {"detail": "boom"})
        # user_level 1 with no custom_properties.dvr_access is Dispatcharr's view-only default.
        me = {
            "id": 1,
            "username": "u",
            "user_level": ctl_int("user_level", 10),
            "custom_properties": {"catchup_enabled": True},
        }
        # A proxy or fork that strips the level: the addon must still report CONNECTED.
        if ctl_int("me_no_level"):
            del me["user_level"]
        if ctl_int("deep_answers"):
            me.setdefault("custom_properties", {})["deep"] = "__DEEP__"
            return h.J_deep(200, me)
        return h.J(200, me)
    if p == "/api/core/timezones/":
        return h.J(200, {"timezones": ["UTC", "Europe/London", "Asia/Tokyo"]})
    # deep_answers=N: the settings list and the current user each carry a value N arrays deep, inside the
    # system_settings and dvr_settings rows and the user's custom_properties.
    if p == "/api/core/settings/" and ctl_int("deep_answers") and not ctl_int("settings_status"):
        with DBL:
            rows = json.loads(json.dumps(list(DB["settings"].values())))
        for row in rows:
            if row.get("key") in ("system_settings", "dvr_settings") and isinstance(row.get("value"), dict):
                row["value"]["deep"] = "__DEEP__"
        return h.J_deep(200, rows)
    if p == "/api/core/settings/":
        # settings_status: the list refused (503 ...), so no answer is kept for reuse and the next read is a real
        # request; 0 answers again.
        if ctl_int("settings_status"):
            return h.J(ctl_int("settings_status"), {"detail": "settings failed"})
        with DBL:
            return h.J(200, list(DB["settings"].values()))
    if p.startswith("/api/core/settings/") and method == "PATCH":
        sid = int(p.split("/")[4])
        with DBL:
            DB["settings"][sid]["value"] = body.get("value", {})
            return h.J(200, DB["settings"][sid])
    if p == "/api/channels/channels/":
        if CTL["channels_slow_ms"]:
            time.sleep(ctl_int("channels_slow_ms") / 1000.0)
        return h.J(200, channels())
    if p == "/api/channels/groups/":
        if CTL["groups_status"]:
            return h.J(ctl_int("groups_status"), {"detail": "groups failed"})
        return h.J(200, [{"id": 1, "name": "G1"}, {"id": 2, "name": "G2"}, {"id": 3, "name": "Empty"}])
    if p == "/output/epg":
        LAST_EPG_QUERY["q"] = {k: v[0] for k, v in q.items()}
        if CTL["epg_redirect"] == "loop":  # a proxy that redirects the guide to itself, forever
            with lock:
                counts["epg redirect loop"] += 1
            return h.send(302, b"", extra={"Location": "/output/epg"})
        if CTL["epg_redirect"] == "ftp":  # a redirect to another scheme; the trap counts any connection it gets
            with lock:
                counts["epg redirect ftp"] += 1
            return h.send(302, b"", extra={"Location": "ftp://127.0.0.1:%d/epg.xml" % FTP_TRAP["port"]})
        if CTL["epg_slow_ms"]:
            time.sleep(ctl_int("epg_slow_ms") / 1000.0)
        return h.send(200, xmltv(), "application/xml")
    if p == "/api/epg/programs/search/":
        # The guide programme a timer is for: one starting at the query's start_after plus a second, with an id and
        # a title the driver looks for in the recording that gets created. program_search=off answers like a
        # Dispatcharr without the endpoint.
        if CTL["program_search"] == "off":
            return h.J(404, {"detail": "nf"})
        start = datetime.datetime.strptime(q["start_after"][0], "%Y-%m-%dT%H:%M:%SZ") + datetime.timedelta(seconds=1)
        end = start + datetime.timedelta(minutes=9)
        fmt = "%Y-%m-%dT%H:%M:%SZ"
        return h.J(
            200,
            {
                "count": 1,
                "next": None,
                "previous": None,
                "results": [
                    {
                        "id": 4242,
                        "title": "Guide programme",
                        "sub_title": None,
                        "description": "From the programme search",
                        "tvg_id": "t%s" % q.get("channel_id", ["0"])[0],
                        "start_time": start.strftime(fmt),
                        "end_time": end.strftime(fmt),
                    }
                ],
            },
        )
    if p.startswith("/api/epg/epgdata/"):
        eid = int(p.split("/")[4])
        return h.J(200, {"id": eid, "tvg_id": "t%d" % eid, "epg_source": 1})
    if p == "/api/channels/recordings/":
        if method == "POST":
            with DBL:
                rid = DB["next_id"]
                DB["next_id"] += 1
                rec = {
                    "id": rid,
                    "channel": body.get("channel"),
                    "start_time": body.get("start_time"),
                    "end_time": body.get("end_time"),
                    "custom_properties": dict(body.get("custom_properties") or {}, status="scheduled"),
                }
                if body.get("title"):
                    rec["custom_properties"]["program"] = {"title": body.get("title")}
                DB["recs"][rid] = rec
                return h.J(201, rec)
        with DBL:
            lst = list(DB["recs"].values())
        lst.append(
            {
                "id": 5,
                "channel": 1,
                "start_time": "2026-10-01T10:00:00Z",
                "end_time": "2026-10-01T11:00:00Z",
                "custom_properties": {"status": "completed", "program": {"title": "Done show"}},
            }
        )
        # Completed hour-long recordings that differ only in what comskip left, for the recording_edl route below.
        for rid, comskip in EDL_RECORDINGS.items():
            lst.append(
                {
                    "id": rid,
                    "channel": 1,
                    "start_time": "2026-10-02T10:00:00Z",
                    "end_time": "2026-10-02T11:00:00Z",
                    "custom_properties": {
                        "status": "completed",
                        "program": {"title": "EDL show %d" % rid},
                        "comskip": comskip,
                    },
                }
            )
        # Dispatcharr's artwork enrichment: a recording whose programme had a poster (and numbers), and one where the
        # logo id is only the channel's own logo -- the server writes poster_logo_id for both, poster_url for the first.
        lst.append(
            {
                "id": 908,
                "channel": 1,
                "start_time": CTL["rec908_start"] or "2026-10-03T10:00:00Z",
                "end_time": "2026-10-03T11:00:00Z",
                "custom_properties": {
                    "status": "completed",
                    "program": {"title": CTL["rec908_title"] or "Enriched show", "season": 4, "episode": 44},
                    "poster_url": "https://images.example.test/p/908.jpg",
                    "poster_logo_id": 31,
                    "season": 4,
                    "episode": 44,
                },
            }
        )
        lst.append(
            {
                "id": 909,
                "channel": 1,
                "start_time": "2026-10-03T12:00:00Z",
                "end_time": "2026-10-03T13:00:00Z",
                "custom_properties": {
                    "status": "completed",
                    "program": {"title": "Plain show", "season": None, "episode": None},
                    "poster_logo_id": 1,
                },
            }
        )
        # A recording nothing titled (no guide data when it was made): its channel's name stands in for "Recording 910".
        lst.append(
            {
                "id": 910,
                "channel": 1,
                "start_time": "2026-10-03T14:00:00Z",
                "end_time": "2026-10-03T15:00:00Z",
                "custom_properties": {"status": "completed"},
            }
        )
        lst.append(
            {
                "id": 7,
                "channel": 2,
                "start_time": iso(time.time() - 600),
                "end_time": iso(time.time() + 3600),
                "custom_properties": {
                    "status": CTL["ip_state"] or "recording",
                    "_hls_dir": "/x",
                    "program": {"title": "Live rec"},
                },
            }
        )
        return h.J(200, lst)
    if p.startswith("/api/channels/recordings/"):
        parts = [x for x in p.split("/") if x]
        rid = int(parts[3])
        with DBL:
            rec = DB["recs"].get(rid)
            if rec is None:
                return h.J(404, {"detail": "nf"})
            if method == "DELETE":
                del DB["recs"][rid]
                return h.send(204, b"")
            if method == "PATCH":
                rec.update({k: v for k, v in body.items() if k in ("start_time", "end_time", "channel")})
                return h.J(200, rec)
            if len(parts) > 4 and parts[4] == "stop":
                rec["custom_properties"]["status"] = "stopped"
                return h.J(200, rec)
            if len(parts) > 4 and parts[4] == "update-metadata" and method == "POST":
                # What the real endpoint stores for a title: program.title, and user_edited, which stops enrichment.
                prog = rec["custom_properties"].setdefault("program", {})
                prog["title"] = body.get("title")
                prog["user_edited"] = True
                return h.J(200, rec)
            if len(parts) > 4:
                return h.J(200, rec)
            return h.J(200, rec)
    if p.startswith("/api/channels/series-rules/"):
        with DBL:
            if method == "GET":
                return h.J(200, {"rules": DB["series"]})
            if method == "POST" and p.endswith("evaluate/"):
                # eval_busy=N: the next N find another evaluation running, which Dispatcharr answers with a 200 at once
                # (evaluate_series_rules_impl(), read at v0.33.0).
                busy = ctl_int("eval_busy")
                if busy > 0:
                    CTL["eval_busy"] = str(busy - 1)
                    skipped = {"status": "skipped", "reason": "concurrent evaluation in progress"}
                    return h.J(200, {"success": True, "scheduled": 0, "details": [skipped]})
                return h.J(200, {"success": True, "scheduled": 0, "details": []})
            if method == "POST":
                # Dispatcharr's SeriesRulesAPIView.post(), read at v0.33.0: upsert by (tvg_id, title, epg_source_id); a
                # pinned request with no exact match upgrades the unpinned rule of that title and tvg_id in place.
                tvg = str(body.get("tvg_id") or "").strip()
                title = body.get("title") or ""
                src = epg_source(body.get("epg_source_id"))
                record = dict(body, tvg_id=tvg, title=title)
                record.pop("epg_source_id", None)
                if src is not None:
                    record["epg_source_id"] = src

                def same_key(r, want_src):
                    return (
                        str(r.get("tvg_id") or "") == tvg
                        and str(r.get("title") or "") == title
                        and epg_source(r.get("epg_source_id")) == want_src
                    )

                existing = next((r for r in DB["series"] if same_key(r, src)), None)
                if existing is None and src is not None:
                    existing = next((r for r in DB["series"] if same_key(r, None)), None)
                if existing is not None:
                    existing.clear()
                    existing.update(record)
                else:
                    DB["series"].append(record)
                return h.J(200, {"rules": DB["series"]})
            if method == "DELETE":
                # SeriesRulesAPIView.delete()'s _matches(), read at v0.33.0: tvg_id always compared (blank when not
                # sent), title only when sent, and a source in the request matches that source's rule AND an unpinned
                # one (docs/CLOSED_ITEMS.md, "Deleting a pinned series rule also deletes an unpinned one beside it").
                tvg = str(q.get("tvg_id", [""])[0] or "").strip()
                title = q.get("title", [None])[0]
                src = epg_source(q.get("epg_source_id", [None])[0])

                def matches(r):
                    if str(r.get("tvg_id") or "") != tvg:
                        return False
                    if title is not None and str(r.get("title") or "") != title:
                        return False
                    rule_src = epg_source(r.get("epg_source_id"))
                    return src is None or rule_src is None or rule_src == src

                DB["series"] = [r for r in DB["series"] if not matches(r)]
                return h.J(200, {"rules": DB["series"]})
    if p.startswith("/api/channels/recurring-rules/"):
        parts = [x for x in p.split("/") if x]
        with DBL:
            if len(parts) == 3:
                if method == "POST":
                    rid = DB["next_rule"]
                    DB["next_rule"] += 1
                    r = dict(body, id=rid)
                    DB["recurring"][rid] = r
                    return h.J(201, r)
                return h.J(200, list(DB["recurring"].values()))
            rid = int(parts[3])
            r = DB["recurring"].get(rid)
            if r is None:
                return h.J(404, {"detail": "nf"})
            if method == "DELETE":
                del DB["recurring"][rid]
                return h.send(204, b"")
            if method == "PATCH":
                r.update(body)
                return h.J(200, r)
            return h.J(200, r)
    if p.startswith("/api/channels/logos/"):
        return h.send(200, b"PNG", "image/png")
    if p == "/api/catchup/sessions/" and method == "POST":
        # Dispatcharr's CatchupSessionCreateView: 201 with a relative playback_url.
        return h.J(
            201,
            {
                "session_id": "s1",
                "playback_url": "/proxy/catchup/s1/index.m3u8",
                "channel_uuid": body.get("channel_uuid"),
                "expires_at": iso(time.time() + 3600),
            },
        )
    return None


class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def send(self, code, body=b"", ctype="application/json", extra=None, head=False):
        drop = False
        for mode in getattr(self, "fault", None) or []:
            m = re.match(r"s(\d+)html$", mode)
            if m or mode == "200html":
                code, body, ctype = int(m.group(1)) if m else 200, HTML_PAGE, "text/html"
            elif mode == "login302":
                code, body, ctype = 302, b"", "text/html"
                extra = dict(extra or {}, Location="/login/?next=" + urllib.parse.quote(self.path))
            elif mode == "empty200":
                code, body = 200, b""
            elif mode == "emptytv":  # a well-formed guide with nothing in it, as while the server rebuilds its own
                code, body = 200, b'<?xml version="1.0" encoding="UTF-8"?><tv></tv>'
            elif mode == "channelsonly":  # the guide's channels with every programme gone
                body = re.sub(rb"<programme .*?</programme>", b"", body, flags=re.S)
            elif mode.startswith("status"):
                code = int(mode[6:])
            elif mode == "trunc":
                body = body[: len(body) // 2]
            elif mode == "drop":
                drop = True
            elif mode.startswith("slow") or mode == "hang":
                pass  # held in handle_any(), before the handler takes any lock
            else:
                changed = fault_body(mode, body)
                if changed is not None:
                    body = changed
        self.fault = None
        if drop:
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body[: len(body) // 2])
            self.wfile.flush()
            self.close_connection = True
            with contextlib.suppress(OSError):
                self.connection.shutdown(socket.SHUT_RDWR)
            return True
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if not head:
            self.wfile.write(body)
        return True

    def J(self, code, obj):
        return self.send(code, json.dumps(obj).encode())

    def api_key_throttled(self):
        """Dispatcharr's failed-API-key limit (0.34.1, apps/accounts/authentication.py, scope api_key_auth at 10 a
        minute per client IP): with api_key_limit=1, once ten refused keys are on record within 60 s, every request that
        carries an X-API-Key answers 429, a valid key included, and records nothing; a request without one is not
        counted. key_throttle_left=N answers 429 to the next N requests that carry one, whatever their key."""
        if self.headers.get("X-API-Key") is None:
            return False
        with lock:
            if ctl_int("key_throttle_left") > 0:
                CTL["key_throttle_left"] = str(ctl_int("key_throttle_left") - 1)
                counts["api key 429"] += 1
                return True
            if CTL["api_key_limit"] != "1":
                return False
            now = time.time()
            while API_KEY_FAILS and API_KEY_FAILS[0] <= now - 60:
                API_KEY_FAILS.popleft()
            if len(API_KEY_FAILS) >= 10:
                counts["api key 429"] += 1
                return True
            return False

    def J_deep(self, code, obj):
        """J(), with each "__DEEP__" string replaced by arrays deep_answers levels deep: json.dumps() cannot write a
        document that deep (RecursionError), and the addon must not copy one recursively."""
        n = ctl_int("deep_answers")
        text = json.dumps(obj).replace('"__DEEP__"', "[" * n + "0" + "]" * n)
        return self.send(code, text.encode())

    def plugin_error(self, result):
        """A plugin action's own {"status": "error"} result. plugin_v034_errors=1 sends it the way Dispatcharr 0.34.0
        does (apps/plugins/tasks.py's PluginActionResultError): HTTP 500, "success": false, the result alongside."""
        if CTL["plugin_v034_errors"] == "1":
            with lock:
                counts["plugin error as 0.34"] += 1
            return self.J(500, {"success": False, "error": result.get("message", ""), "result": result})
        return self.J(200, {"success": True, "result": result})

    def ranged(self, data, head=False, ignore_range=False, total_override=None):
        rng = self.headers.get("Range")
        total = len(data) if total_override is None else total_override
        if rng and not ignore_range and rng.startswith("bytes="):
            a, _, b = rng[6:].partition("-")
            a = int(a)
            b = int(b) if b else len(data) - 1
            b = min(b, len(data) - 1)
            if a >= len(data):
                return self.send(416, b"", "video/mp2t", {"Content-Range": "bytes */%d" % total}, head)
            return self.send(
                206, data[a : b + 1], "video/mp2t", {"Content-Range": "bytes %d-%d/%d" % (a, b, total)}, head
            )
        return self.send(200, data, "video/mp2t", None, head)

    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(n) if n else b""

    def websocket(self):
        """Dispatcharr's realtime socket: a connection_established message, then whatever /__ctl?ws_push= queues, as
        text frames, until the client goes away (or ~2 minutes pass). Control frames from the client are not read."""
        # ws_mode: s<code> an HTML error page for the upgrade (a proxy with no WebSocket pass-through), badaccept a 101
        # whose Sec-WebSocket-Accept is wrong, close a 101 and then the socket closed, garbage a 101 and 4 KiB that is
        # no frame, bigframe a text frame that claims 2^40 bytes, binary/ping_flood/empty_text frames of that kind.
        mode = CTL["ws_mode"]
        if re.match(r"s\d+$", mode):
            return self.send(int(mode[1:]), HTML_PAGE, "text/html")
        accept = base64.b64encode(
            hashlib.sha1((self.headers["Sec-WebSocket-Key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()
        ).decode()
        if mode == "badaccept":
            accept = base64.b64encode(b"x" * 20).decode()
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        self.close_connection = True

        def frame(text):
            data = text.encode()
            n = len(data)
            head = bytes([0x81, n]) if n < 126 else bytes([0x81, 126]) + struct.pack(">H", n)
            return head + data

        try:
            if mode == "close":
                return True
            if mode in ("garbage", "bigframe", "binary", "ping_flood", "empty_text"):
                if mode == "garbage":
                    self.wfile.write(b"\xff" * 4096)
                elif mode == "bigframe":
                    self.wfile.write(bytes([0x81, 127]) + struct.pack(">Q", 1 << 40) + b"{" * 65536)
                elif mode == "binary":
                    self.wfile.write(bytes([0x82, 4]) + b"\x00\x01\x02\x03")
                elif mode == "empty_text":
                    self.wfile.write(bytes([0x81, 0]) * 2000)
                self.wfile.flush()
                end = time.time() + 30
                while time.time() < end:
                    if mode == "ping_flood":
                        self.wfile.write(bytes([0x89, 0]) * 200)
                        self.wfile.flush()
                    readable, _, _ = select.select([self.connection], [], [], 0.05)
                    if readable and not self.connection.recv(4096, socket.MSG_PEEK):
                        break
                return True
            self.wfile.write(frame(json.dumps({"type": "connection_established", "data": {"success": True}})))
            self.wfile.flush()
            deadline = time.time() + 120
            sent = 0
            while time.time() < deadline:
                with lock:
                    pending, sent = WS_PUSHED[sent:], len(WS_PUSHED)
                for text in pending:
                    self.wfile.write(frame(text))
                self.wfile.flush()
                readable, _, _ = select.select([self.connection], [], [], 0.1)
                if readable and not self.connection.recv(4096, socket.MSG_PEEK):
                    break
        except OSError:
            pass
        return True

    def handle_any(self, method):
        b = self.body()
        u = urllib.parse.urlsplit(self.path)
        p = u.path
        q = urllib.parse.parse_qs(u.query)
        key = method + " " + p
        if p.startswith("/tsbuf/"):
            key = method + (
                " /tsbuf/playlist"
                if p.endswith("/live.m3u8")
                else " /tsbuf/manifest"
                if p.endswith("/manifest.json")
                else " /tsbuf/seg"
            )
        if "/hls/seg_" in p:
            key = method + " /hls/seg"
        if p.startswith("/proxy/ts/stream/"):
            key = method + " /proxy/ts/stream"
        with lock:
            counts[key] += 1
        self.fault = fault_for(method, p)
        for mode in self.fault:
            if mode.startswith("slow"):
                time.sleep(int(mode[4:]) / 1000.0)
            elif mode.startswith("refuse"):  # that status with an HTML page, the handler never run (nothing applied)
                self.fault = None
                return self.send(int(mode[6:]), HTML_PAGE, "text/html")
            elif mode == "hang":  # accepted, never answered
                time.sleep(40)
                self.close_connection = True
                with contextlib.suppress(OSError):
                    self.connection.shutdown(socket.SHUT_RDWR)
                return None
        if p == "/login/":
            return self.send(200, HTML_PAGE, "text/html")
        if p == "/ws/" and self.headers.get("Upgrade", "").lower() == "websocket":
            return self.websocket()
        if p.startswith("/proxy/ts/stream/"):
            return self.proxy_stream(method, p)
        if p == "/__stats":
            now = {
                "proxy_open_now": PROXY["open"],
                "ftp_trap_connects": FTP_TRAP["connects"],
                "tls_port": ctl_int("tls_port"),
            }
            return self.J(200, dict(counts, **now))
        if p == "/__epgquery":
            return self.J(200, LAST_EPG_QUERY["q"])
        if p == "/__laststop":
            return self.J(200, LAST_STOP["params"])
        if p == "/__laststart":
            return self.J(200, LAST_START["params"])
        if p == "/__lastsegviewer":
            return self.J(200, {"viewer_id": LAST_SEGMENT_VIEWER["v"]})
        if p == "/__lastrouteviewer":
            return self.J(200, {"viewer_id": LAST_ROUTE_VIEWER["v"]})
        if p == "/__lastkeepaliveviewer":
            return self.J(200, {"viewer_id": LAST_KEEPALIVE_VIEWER["v"]})
        if p == "/__lastheartbeat":
            return self.J(200, LAST_HEARTBEAT["params"])
        if p == "/__ctl":
            unknown = sorted(k for k in q if not is_known_knob(k))
            if unknown:
                return self.J(400, {"error": "unknown knob(s): " + ", ".join(unknown)})
            for k, v in q.items():
                CTL[k] = v[0]
                if k == "live_freeze":
                    LIVE_FROZEN_AT["n"] = live_count() if v[0] == "1" else None
                    if v[0] != "1" and T0["live"] is not None:
                        pass
                if k == "ip_freeze":
                    IP_FROZEN_AT["n"] = ip_count() if v[0] == "1" else None
                if k == "proxy_reset":
                    PROXY["n"] = 0
                    PROXY["started"].clear()
                if k == "ip_reset":
                    T0["ip"] = time.time() - float(v[0] if v[0] not in ("", "1") else 0)
                    IP_FROZEN_AT["n"] = None
                if k == "token":
                    TOKEN["v"] = v[0]
                if k == "ws_push":
                    with lock:
                        WS_PUSHED.append(v[0])
                if k == "recurring_rename":
                    # A rename made from another client: "<old>:<new>" replaces <old> in every recurring rule's name.
                    old_name, _, new_name = v[0].partition(":")
                    with DBL:
                        for r in DB["recurring"].values():
                            r["name"] = r.get("name", "").replace(old_name, new_name)
                if k == "seed_huge_ids":
                    # Ids no ClientIndex can carry (dispatcharr::IsEncodableTimerId()): a one-off recording 0x20000005,
                    # which used to decode as recurring rule 5, and a recurring rule 0x20000006 whose occurrence (903)
                    # has an ordinary id, beside an ordinary rule 5 and an ordinary recording 902.
                    start = datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(days=2)
                    rule = {
                        "channel": 1,
                        "enabled": True,
                        "days_of_week": [0, 1, 2, 3, 4, 5, 6],
                        "start_time": "10:00:00",
                        "end_time": "11:00:00",
                        "start_date": start.date().isoformat(),
                        "end_date": (start.date() + datetime.timedelta(days=30)).isoformat(),
                    }
                    with DBL:
                        DB["recurring"][5] = dict(rule, id=5, name="ZZZ ordinary rule")
                        DB["recurring"][0x20000006] = dict(rule, id=0x20000006, name="ZZZ huge rule")
                        DB["recs"][0x20000005] = scheduled_rec(0x20000005, "ZZZ huge recording", start)
                        DB["recs"][903] = scheduled_rec(903, "ZZZ huge rule occurrence", start, 0x20000006)
                        DB["recs"][902] = scheduled_rec(902, "ZZZ ordinary recording", start)
                if k == "seed_pinned_pair":
                    # The pair confirmed live 2026-11-12: a rule pinned to a source and an unpinned one with the same
                    # title and tvg_id (the guide button's rule, then the same series recorded from Kodi).
                    with DBL:
                        for src in (5, None):
                            rule = {"tvg_id": "pair.tvg", "mode": "all", "title": "Pair Show", "title_mode": "exact"}
                            if src is not None:
                                rule["epg_source_id"] = src
                            DB["series"].append(rule)
                if k == "seed_sibling_rules":
                    # Four channel-less rules sharing one title: two tvg_ids, and one tvg_id pinned to two sources.
                    with DBL:
                        for tvg, src in (("sib.one", None), ("sib.two", None), ("sib.three", 5), ("sib.three", 7)):
                            rule = {"tvg_id": tvg, "mode": "all", "title": "Sibling Show", "title_mode": "exact"}
                            if src is not None:
                                rule["epg_source_id"] = src
                            DB["series"].append(rule)
                if k == "seed_colliding_rules":
                    # Two channel-less rules "Show <a>" and "Show <b>" whose ClientIndex collides; the driver finds the
                    # numbers, since the pair depends on its std::hash.
                    with DBL:
                        for n in v[0].split(","):
                            DB["series"].append(
                                {"tvg_id": "", "mode": "all", "title": "Show " + n, "title_mode": "exact"}
                            )
                if k == "seed_empty_title_rule":
                    # A description-only, channel-less series rule, as Dispatcharr's web interface can make one.
                    with DBL:
                        DB["series"].append(
                            {
                                "tvg_id": "",
                                "mode": "all",
                                "title": "",
                                "title_mode": "exact",
                                "description": "zzz description filter",
                                "description_mode": "contains",
                            }
                        )
                if k == "seed_due_rule":
                    # A recurring rule the addon owns with five days left of its window: due for renewal.
                    today = datetime.datetime.now(datetime.timezone.utc).date()
                    with DBL:
                        DB["recurring"][950] = {
                            "id": 950,
                            "name": "ZZZ due rule [Kodi]",
                            "channel": 1,
                            "enabled": True,
                            "days_of_week": [0, 1, 2, 3, 4, 5, 6],
                            "start_time": "03:00:00",
                            "end_time": "03:30:00",
                            "start_date": (today - datetime.timedelta(days=25)).isoformat(),
                            "end_date": (today + datetime.timedelta(days=5)).isoformat(),
                        }
                if k == "tls_port":
                    # 0 takes a port from the OS; /__stats reports the one in use.
                    CTL[k] = str(listen_tls(int(v[0])))
                if k == "server_zone":
                    with DBL:
                        DB["settings"][2]["value"]["time_zone"] = v[0]
                if k == "seed_offset_check":
                    # A recurring rule at 19:30 local and the occurrence the server materialized for it tomorrow at
                    # 11:30 UTC: UTC+8, while the table says UTC+9 for the server's zone. The dates follow the clock
                    # (the check only reads occurrences that have not started), and the zone has no daylight saving so
                    # the answer does not depend on the time of year the scenario runs.
                    today = datetime.datetime.now(datetime.timezone.utc).date()
                    tomorrow = today + datetime.timedelta(days=1)
                    with DBL:
                        DB["settings"][2]["value"]["time_zone"] = "Asia/Tokyo"
                        DB["recurring"][900] = {
                            "id": 900,
                            "name": "ZZZ offset rule [Kodi]",
                            "channel": 1,
                            "enabled": True,
                            "days_of_week": [0, 1, 2, 3, 4, 5, 6],
                            "start_time": "19:30:00",
                            "end_time": "20:30:00",
                            "start_date": today.isoformat(),
                            "end_date": (today + datetime.timedelta(days=30)).isoformat(),
                        }
                        DB["recs"][901] = {
                            "id": 901,
                            "channel": 1,
                            "start_time": tomorrow.isoformat() + "T11:30:00Z",
                            "end_time": tomorrow.isoformat() + "T12:30:00Z",
                            "custom_properties": {
                                "status": "scheduled",
                                "rule": {"type": "recurring", "id": 900},
                                "program": {"title": "ZZZ offset rule"},
                            },
                        }
            return self.J(200, {"ok": True})
        if p == "/__db":
            with DBL:
                return self.J(
                    200,
                    {
                        "recs": DB["recs"],
                        "series": DB["series"],
                        "recurring": DB["recurring"],
                        "settings": DB["settings"],
                    },
                )
        if p == "/__reset":
            with lock:
                counts.clear()
            return self.J(200, {})
        # all_down: the whole server out of reach, the file server's paths included (api_down spares them).
        if CTL["all_down"] == "1" or (CTL["api_down"] == "1" and not p.startswith("/tsbuf/")):
            self.close_connection = True
            with contextlib.suppress(OSError):
                self.connection.shutdown(socket.SHUT_RDWR)
            return
        # proxy_page=<code>: a reverse proxy whose upstream Dispatcharr is down: every path answers that status with the
        # proxy's HTML error page (200 for a captive portal or a login page served to everything).
        if ctl_int("proxy_page"):
            return self.send(ctl_int("proxy_page"), HTML_PAGE, "text/html")
        if ctl_int("api_delay_ms") and not p.startswith("/tsbuf/"):
            time.sleep(ctl_int("api_delay_ms") / 1000.0)
        if CTL["api_hang"] == "1" and not p.startswith("/tsbuf/"):
            time.sleep(40)
            return self.J(503, {})
        if p == "/api/accounts/token/":
            if CTL["login_status"]:  # a rejected login (401), a throttled one (429), a proxy error (502) ...
                return self.J(ctl_int("login_status"), {"detail": "No active account found with the given credentials"})
            if CTL["rotate_refresh"] == "1":
                with lock:
                    REFRESH["n"] += 1
                    return self.J(200, {"access": "A", "refresh": "R%d" % REFRESH["n"]})
            # login_access=T: the access token a login issues (A by default), so a scenario can tell a fresh login's.
            return self.J(200, {"access": CTL["login_access"] or "A", "refresh": "R"})
        if p == "/api/accounts/token/refresh/":
            if CTL["refresh_status"]:  # a refresh that fails transiently (503) or is rejected (401)
                return self.J(ctl_int("refresh_status"), {"detail": "refresh failed"})
            if CTL["rotate_refresh"] == "1":
                sent = json.loads(b or b"{}").get("refresh")
                with lock:
                    if sent != "R%d" % REFRESH["n"]:
                        counts["refresh rejected"] += 1
                        return self.J(401, {"detail": "Token is blacklisted", "code": "token_not_valid"})
                    REFRESH["n"] += 1
                    return self.J(200, {"access": "AR", "refresh": "R%d" % REFRESH["n"]})
            return self.J(200, {"access": "AR"})
        # refuse_token=T: every API path rejects the access token T alone, as Dispatcharr does once the token's user is
        # deleted; a token from a later login (login_access) is taken.
        if CTL["refuse_token"] and self.headers.get("Authorization") == "Bearer " + CTL["refuse_token"]:
            with lock:
                counts["401 " + key] += 1
            return self.J(401, {"detail": "Given token not valid for any token type", "code": "token_not_valid"})
        # bearer_401=<path>: that one API path rejects every access token, as after a revocation server-side.
        if CTL["bearer_401"] and p == CTL["bearer_401"] and self.headers.get("Authorization"):
            with lock:
                counts["401 " + key] += 1
            return self.J(401, {"detail": "Given token not valid for any token type", "code": "token_not_valid"})
        if p == "/api/accounts/api-keys/":
            # api_keys_answer=K: the account reports K, a key the server refuses all the same (a deactivated account).
            return self.J(200, {"key": CTL["api_keys_answer"] or CTL["require_key"] or "K1"})
        if p == "/api/plugins/plugins/recording_edl/run/":
            req = json.loads(b or b"{}")
            rid = int((req.get("params") or {}).get("recording_id", 0))
            with lock:
                counts["edl %d" % rid] += 1
            # edl_delay_ms: the action answers only after that long, as when Dispatcharr 0.34's task pool is busy
            # (about 40 s measured); clearing it ends the wait early.
            end = time.time() + ctl_int("edl_delay_ms", 0) / 1000.0
            while time.time() < end and ctl_int("edl_delay_ms", 0):
                time.sleep(0.05)
            return self.J(
                200, {"success": True, "result": {"status": "ok", "message": "", "entries": EDL_ENTRIES.get(rid, [])}}
            )
        if p == "/api/plugins/plugins/timeshift_buffer/run/":
            req = json.loads(b or b"{}")
            act = req.get("action")
            params = req.get("params", {})
            with lock:
                counts["action " + str(act)] += 1
            if act == "start_buffer":
                LAST_START["params"] = params
                with lock:
                    LIVE_IDLE.update(last=None, reaped=False)
                # The plugin's start lock held by another start of the channel, or its buffer still stopping: it answers
                # `retryable` for this many ms after the first start_buffer.
                if ctl_int("start_retryable_ms"):
                    with lock:
                        if T0["first_start"] is None:
                            T0["first_start"] = time.time()
                    if (time.time() - T0["first_start"]) * 1000 < ctl_int("start_retryable_ms"):
                        return self.plugin_error(
                            {
                                "status": "error",
                                "retryable": True,
                                "message": "another start of this channel is running",
                            }
                        )
                if CTL["start_fail"] == "1":
                    return self.plugin_error({"status": "error", "message": "limit"})
                if T0["live"] is None:
                    T0["live"] = time.time()
                started = {
                    "status": "ok",
                    # The plugin's one http_port setting, as the manifest reports it (fs_port=<n> moves both).
                    "http_port": ctl_int("fs_port", 0) or PORT,
                    "playlist_route": "/tsbuf/u/live.m3u8",
                    "access_token": TOKEN["v"],
                }
                # timeshift_buffer 0.8.19 names the manifest route in start_buffer's answer too, so the cold start's
                # polls can go there.
                if CTL["manifest_route"] == "1":
                    started["segment_route_prefix"] = "/tsbuf/u/"
                    started["manifest_route_name"] = CTL["manifest_route_name"] or "manifest.json"
                return self.J(200, {"success": True, "result": started})
            if act == "stop_buffer":
                with lock:
                    LAST_STOP["params"] = params
                return self.J(200, {"success": True, "result": {"status": "ok"}})
            if act == "heartbeat":
                with lock:
                    LAST_HEARTBEAT["params"] = params
                touch_live()
                if ctl_int("heartbeat_delay_ms"):  # holds the read that sent it, with its state lock released
                    time.sleep(ctl_int("heartbeat_delay_ms") / 1000.0)
                return self.J(200, {"success": True, "result": {"status": "ok"}})
            if act == "get_live_manifest":
                if CTL["manifest_hang"] == "1":  # answers start_buffer, then goes silent
                    time.sleep(40)
                    return self.J(503, {})
                if ctl_int("manifest_delay_ms"):  # holds this action only, so a Close's stop_buffer can overtake it
                    time.sleep(ctl_int("manifest_delay_ms") / 1000.0)
                kind, result = live_manifest_answer()
                if kind == "error":
                    return self.plugin_error(result)
                if CTL["manifest_500"] == "1":
                    return self.J(500, {"detail": "x"})
                if ctl_int("manifest_status"):  # any other status, e.g. a proxy's 429
                    return self.J(ctl_int("manifest_status"), {"detail": "x"})
                return self.J(200, {"success": True, "result": result})
            return self.J(200, {"success": True, "result": {"status": "ok"}})
        if p.startswith("/tsbuf/"):
            if q.get("token", [""])[0] != TOKEN["v"] or live_gone():
                return self.send(403, b"bad token", head=method == "HEAD")
            if p.endswith("/manifest.json"):  # the manifest route (timeshift_buffer 0.8.19)
                with lock:
                    LAST_ROUTE_VIEWER["v"] = q.get("viewer_id", [None])[0]
                if method != "GET" or CTL["manifest_route"] != "1":
                    return self.send(404, b"nf", head=method == "HEAD")  # an older plugin's file server
                if ctl_int("route_status"):  # route_status=<n>: the route answers that, e.g. a 503 while Redis is down
                    return self.send(ctl_int("route_status"), b"x")
                body = json.dumps(live_manifest_answer()[1]).encode()
                if CTL["route_etag"] != "1":
                    return self.send(200, body)
                # route_etag=1: a timeshift_buffer 0.8.21, whose route tags its answer and answers an If-None-Match
                # naming the current tag with a 304 and no body (plugin.py's _encode_manifest_answer()).
                etag = '"%s"' % hashlib.md5(body).hexdigest()
                inm = self.headers.get("If-None-Match")
                with lock:
                    counts["tsbuf manifest asked with an etag"] += inm is not None
                    if inm == etag:
                        counts["tsbuf manifest 304"] += 1
                    else:
                        counts["tsbuf manifest body bytes"] += len(body)
                if inm == etag:
                    self.send_response(304)
                    self.send_header("ETag", etag)
                    self.end_headers()
                    return True
                return self.send(200, body, extra={"ETag": etag})
            LAST_SEGMENT_VIEWER["v"] = q.get("viewer_id", [None])[0]
            if p.endswith("/live.m3u8"):  # only ever asked for by the keep-alive's HEAD
                LAST_KEEPALIVE_VIEWER["v"] = q.get("viewer_id", [None])[0]
                touch_live()
                return self.send(200, b"#EXTM3U\n", "application/vnd.apple.mpegurl", head=method == "HEAD")
            st = ctl_int("seg_status", 0)
            if st:
                return self.send(st, b"x")
            if CTL["seg_drop"] == "1":
                self.close_connection = True
                self.connection.shutdown(socket.SHUT_RDWR)
                return
            if CTL["seg_slow_ms"]:
                time.sleep(ctl_int("seg_slow_ms") / 1000.0)
            name = p.rsplit("/", 1)[1]
            idx = int(name[4:9])
            n = live_count()
            w = ctl_int("window", 12)
            # filenames recycle mod 1000; find the newest seq with that name still on disk (2x window kept)
            cands = [s for s in range(max(0, n - 2 * w), n) if s % 1000 == idx]
            if not cands:
                with lock:
                    counts["tsbuf recycled 404"] += 1
                return self.send(404, b"nf")
            s = cands[-1]
            touch_live()
            return self.ranged(seg_bytes(0x5E000000, s, seg_size(s)), method == "HEAD", CTL["seg_norange"] == "1")
        if (
            p != "/api/channels/recordings/"
            and p.startswith("/api/channels/recordings/")
            and p.split("/")[4:5] not in [[str(i)] for i in (*REC_TAGS, *IP_TAGS)]
        ):
            r = pvr_route(self, method, p, q, json.loads(b) if b else {})
            if r is None:
                self.J(404, {"detail": "nf"})
            return
        if p.startswith("/api/channels/recordings/") and p != "/api/channels/recordings/":
            parts = [x for x in p.split("/") if x]
            rid = int(parts[3]) if len(parts) > 3 and parts[3].isdigit() else -1
            rest = parts[4:]
            if rest and self.api_key_throttled():
                return self.J(429, {"detail": "Too many API key attempts. Try again later."})
            if CTL["require_key"] and rest and self.headers.get("X-API-Key") is None:
                # As 0.34.1's file and hls views answer a request with no credentials (AllowAny, then
                # _playable_recording()): 403, not the 401 a bad key gets. keyless_delay_ms holds that answer back.
                time.sleep(ctl_int("keyless_delay_ms", 0) / 1000.0)
                with lock:
                    counts["403 " + key] += 1
                return self.J(403, {"error": "Forbidden"})
            if CTL["require_key"] and rest and self.headers.get("X-API-Key") != CTL["require_key"]:
                with lock:
                    counts["401 " + key] += 1
                    counts["refused key"] += 1
                    API_KEY_FAILS.append(time.time())
                return self.send(401, b'{"detail":"bad key"}')
            if rid in REC_TAGS:  # completed recording
                tag = REC_TAGS[rid]
                if rest == ["file"]:
                    return self.serve_rec_file(method, tag)
                return self.J(
                    200,
                    {
                        "id": rid,
                        "start_time": "2026-10-01T10:00:00Z",
                        "end_time": "2026-10-01T11:00:00Z",
                        "custom_properties": {"status": "completed"},
                    },
                )
            if rid in IP_TAGS:  # in-progress recording
                tag = IP_TAGS[rid]
                state = CTL["ip_state"] or "recording"
                if rest == []:
                    if state == "deleted":
                        return self.J(404, {"detail": "nf"})
                    now = time.time()
                    st = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(now - 600))
                    en = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(now + 3600))
                    return self.J(
                        200,
                        {
                            "id": rid,
                            "channel": 1,
                            "start_time": st,
                            "end_time": en,
                            # ip_hls_key=1: the key Dispatcharr leaves set until a successful remux has removed the HLS
                            # directory, so an ended recording can still carry it
                            "custom_properties": dict(
                                {"status": state}, **({"_hls_dir": "/x"} if CTL["ip_hls_key"] == "1" else {})
                            ),
                        },
                    )
                if rest == ["file"]:
                    # ip_file=1: the recording also has a finished file (what a 302 from its playlist points at)
                    if CTL["ip_file"] == "1":
                        return self.serve_rec_file(method, tag)
                    return self.J(404, {"detail": "nf"})
                if rest == ["hls", "index.m3u8"]:
                    if ctl_int("ip_manifest_delay_ms_%d" % rid):
                        # a slow first playlist for one recording, so that its open takes a while
                        time.sleep(ctl_int("ip_manifest_delay_ms_%d" % rid) / 1000.0)
                    if state == "deleted" or CTL["ip_nodir"] == "1":
                        return self.J(404, {"detail": "nf"})
                    if CTL["ip_dir_gone"] == "1":
                        return self.send(302, b"", "text/html", {"Location": "/api/channels/recordings/%d/file/" % rid})
                    n = ip_count()
                    host = CTL["ip_host"] or ("127.0.0.1:%d" % PORT)
                    lines = ["#EXTM3U", "#EXT-X-VERSION:3", "#EXT-X-TARGETDURATION:1", "#EXT-X-MEDIA-SEQUENCE:0"]
                    for s in range(n):
                        lines.append("#EXTINF:%.3f," % (ctl_int("ip_seg_ms", 300) / 1000.0))
                        if CTL["ip_relative"] == "1":
                            lines.append("seg_%05d.ts" % s)
                        else:
                            lines.append("http://%s/api/channels/recordings/%d/hls/seg_%05d.ts" % (host, rid, s))
                    if CTL["ip_endlist"] == "1":
                        lines.append("#EXT-X-ENDLIST")
                    return self.send(200, ("\n".join(lines) + "\n").encode(), "application/vnd.apple.mpegurl")
                if len(rest) == 2 and rest[0] == "hls" and rest[1].startswith("seg_"):
                    if state == "deleted" or CTL["ip_dir_gone"] == "1":
                        return self.send(404, b"nf")
                    s = int(rest[1][4:9])
                    if s >= ip_count():
                        return self.send(404, b"nf")
                    if method == "HEAD":
                        # ip_head_delay_ms: every segment HEAD answers only after that long (a huge value for a server
                        # that stopped answering after the lookup and the playlist); clearing it releases those waiting
                        end = time.time() + ctl_int("ip_head_delay_ms", 0) / 1000.0
                        while time.time() < end and ctl_int("ip_head_delay_ms", 0):
                            time.sleep(0.05)
                        hs = ctl_int("ip_head_status", 0)
                        if hs and (CTL["ip_head_seq"] == "" or ctl_int("ip_head_seq") == s):
                            return self.send(hs, b"", head=True)
                    else:
                        gs = ctl_int("ip_seg_status", 0)
                        if gs:
                            return self.send(gs, b"x")
                    # Dispatcharr's hls() ignores Range: always the whole file
                    if method == "HEAD":
                        self.send_response(200)
                        self.send_header("Content-Type", "video/mp2t")
                        self.send_header("Content-Length", str(seg_size(s)))
                        self.end_headers()
                        return True
                    return self.send(200, seg_bytes(tag, s, seg_size(s)), "video/mp2t", None, method == "HEAD")
            return self.J(404, {"detail": "nf"})
        try:
            jb = json.loads(b) if b else {}
        except ValueError:
            jb = {}
        if pvr_route(self, method, p, q, jb) is None:
            return self.J(404, {"detail": "nf"})

    def serve_rec_file(self, method, tag):
        """A completed recording's /file/: Range honoured unless rec_norange=1; rec_status=N answers N, rec_shrunk=1
        serves 4 KiB less, rec_slow_ms paces a Range-less body."""
        st = ctl_int("rec_status", 0)
        if st:
            return self.send(st, b"x")
        size = REC_SIZE if CTL["rec_shrunk"] != "1" else REC_SIZE - 4096
        rng = self.headers.get("Range")
        data_len = size
        ign = CTL["rec_norange"] == "1"
        if rng and not ign and rng.startswith("bytes="):
            a, _, bb = rng[6:].partition("-")
            a = int(a)
            bb = int(bb) if bb else data_len - 1
            bb = min(bb, data_len - 1)
            if a >= data_len:
                return self.send(416, b"", "video/mp2t", {"Content-Range": "bytes */%d" % data_len}, method == "HEAD")
            return self.send(
                206,
                rec_bytes(a, bb + 1, tag),
                "video/mp2t",
                {"Content-Range": "bytes %d-%d/%d" % (a, bb, data_len)},
                method == "HEAD",
            )
        if ign and ctl_int("rec_slow_ms") and method != "HEAD":
            # a body that takes a while to arrive, as a multi-gigabyte file over a real link does
            body = rec_bytes(0, data_len, tag)
            self.send_response(200)
            self.send_header("Content-Type", "video/mp2t")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try:
                for off in range(0, len(body), 65536):
                    self.wfile.write(body[off : off + 65536])
                    self.wfile.flush()
                    time.sleep(ctl_int("rec_slow_ms") / 1000.0)
            except OSError:
                pass  # the client ended the transfer
            return True
        return self.send(200, rec_bytes(0, data_len, tag), "video/mp2t", None, method == "HEAD")

    def proxy_stream(self, method, p):
        """Dispatcharr's MPEG-TS proxy for a plain stream URL (what Off and Local modes hand to Kodi). HEAD answers 200
        with the container's type and starts nothing, as 0.34.1 does (0.33 and older answered 405); other methods than
        GET and HEAD are 405. Knobs: proxy_init_ms (a channel's first request waits that long for its first bytes, the
        provider connecting), proxy_503_first=N (the first N requests are refused with 503 + Retry-After: 1, a channel
        still coming up), proxy_status=N (every request answers N). proxy_reset=1 forgets the started channels. A served
        request streams until the client closes it; /__stats reports proxy_open_now, the clients attached right now."""
        uuid = p.rsplit("/", 1)[1]
        if method == "HEAD":
            # stream_ts() in 0.34.1 answers before it registers a client or opens upstream; measured live 2026-12-01.
            return self.send(200, b"", "video/mp2t", None, head=True)
        if method != "GET":
            return self.send(
                405, b'{"detail":"Method not allowed."}', "application/json", {"Allow": "GET, HEAD, OPTIONS"}
            )
        with lock:
            PROXY["n"] += 1
            n = PROXY["n"]
            cold = uuid not in PROXY["started"]
            PROXY["started"].add(uuid)
        st = ctl_int("proxy_status")
        if st:
            return self.send(st, b'{"detail":"refused"}', "application/json", {"Retry-After": "1"})
        if n <= ctl_int("proxy_503_first"):
            return self.send(503, b'{"detail":"channel not ready"}', "application/json", {"Retry-After": "1"})
        if cold and ctl_int("proxy_init_ms"):
            time.sleep(ctl_int("proxy_init_ms") / 1000.0)
        self.send_response(200)
        self.send_header("Content-Type", "video/mp2t")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        with lock:
            PROXY["open"] += 1
        try:
            # A live channel: data until the client leaves (40 s at most, so a stuck client cannot hang a run).
            for _ in range(200):
                chunk = bytes(188 * 7)
                self.wfile.write(b"%x\r\n" % len(chunk) + chunk + b"\r\n")
                self.wfile.flush()
                time.sleep(0.2)
            self.wfile.write(b"0\r\n\r\n")
        except OSError:
            pass  # the client ended the transfer, as Kodi's probe does once it has the headers
        finally:
            with lock:
                PROXY["open"] -= 1
        return True

    def do_GET(self):
        self.handle_any("GET")

    def do_HEAD(self):
        self.handle_any("HEAD")

    def do_POST(self):
        self.handle_any("POST")

    def do_PATCH(self):
        self.handle_any("PATCH")

    def do_DELETE(self):
        self.handle_any("DELETE")


class Srv(ThreadingHTTPServer):
    request_queue_size = 512
    daemon_threads = True


def listen_tls(port):
    """The same server over HTTPS on a second port (0: one from the OS), with a self-signed certificate for 127.0.0.1
    made on the spot. Returns the port."""
    with tempfile.TemporaryDirectory() as d:
        cert, key = d + "/cert.pem", d + "/key.pem"
        subprocess.run(
            ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=127.0.0.1"]
            + ["-addext", "subjectAltName=IP:127.0.0.1", "-keyout", key, "-out", cert],
            check=True,
            capture_output=True,
        )
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(cert, key)
    tls = Srv(("127.0.0.1", port), H)
    # The handshake is left to the connection's own thread: in accept() a client that never sends one blocks the rest.
    tls.socket = ctx.wrap_socket(tls.socket, server_side=True, do_handshake_on_connect=False)
    threading.Thread(target=tls.serve_forever, daemon=True).start()
    return tls.server_address[1]


srv = Srv(("127.0.0.1", PORT), H)
PORT = srv.server_address[1]
if len(sys.argv) > 2:
    # Written aside and renamed, so a reader never sees half a number.
    with open(sys.argv[2] + ".tmp", "w") as port_file:
        port_file.write("%d\n" % PORT)
    os.replace(sys.argv[2] + ".tmp", sys.argv[2])
srv.serve_forever()
