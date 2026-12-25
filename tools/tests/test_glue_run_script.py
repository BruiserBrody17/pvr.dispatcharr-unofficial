"""tests/glue/run.sh and the fake server it starts: a scenario only ever talks to its own fake.

run.sh used to pick a free port, let it go and hand it to the fake. Another scenario's fake could take the port in
between, answer run.sh's readiness check in the dead fake's place, and then go away in the middle of the scenario (CI,
2026-12-25: 1 of 174 failed). The fake now takes its port from the OS and names it."""

import json
import os
import shutil
import ssl
import subprocess
import sys
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
GLUE = REPO_ROOT / "tests" / "glue"
FAKE = GLUE / "fake_dispatcharr.py"

# The harness binary's stand-in: prints the port it was given and what the server there says its counters are.
STUB_HARNESS = """#!/bin/bash
echo "port=$1"
echo "stats=$(curl -s "http://127.0.0.1:$1/__stats")"
echo "RESULT fails=0"
"""

# python3 as run.sh sees it: a one-liner (-c), which is how run.sh asked for a free port, gets the decoy's port, as if
# the decoy had taken it since. Anything else is the real interpreter.
PYTHON_SHIM = """#!/bin/bash
if [ "$1" = -c ]; then echo "{port}"; exit 0; fi
exec "{python}" "$@"
"""


class _Decoy(BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.end_headers()
        self.wfile.write(b'{"decoy": 1}')

    def log_message(self, *args):
        pass


@pytest.fixture
def decoy_port():
    server = ThreadingHTTPServer(("127.0.0.1", 0), _Decoy)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    yield server.server_address[1]
    server.shutdown()
    server.server_close()


def _get(port, path):
    with urllib.request.urlopen(f"http://127.0.0.1:{port}{path}", timeout=10) as answer:
        return json.load(answer)


def _wait_for_port(process, port_file):
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        if port_file.exists():
            return int(port_file.read_text())
        assert process.poll() is None, "the fake ended before it named its port"
        time.sleep(0.02)
    raise AssertionError("the fake never named its port")


@pytest.mark.skipif(shutil.which("curl") is None, reason="run.sh needs curl")
def test_a_server_on_the_port_run_sh_would_have_picked_is_never_used(tmp_path, decoy_port):
    glue = tmp_path / "tests" / "glue"
    glue.mkdir(parents=True)
    for name in ("run.sh", "fake_dispatcharr.py"):
        shutil.copy(GLUE / name, glue / name)
    harness = tmp_path / "build-glue" / "asan" / "stream_harness"
    harness.parent.mkdir(parents=True)
    harness.write_text(STUB_HARNESS)
    harness.chmod(0o755)
    shims = tmp_path / "shims"
    shims.mkdir()
    (shims / "python3").write_text(PYTHON_SHIM.format(port=decoy_port, python=sys.executable))
    (shims / "python3").chmod(0o755)
    scratch = tmp_path / "scratch"
    scratch.mkdir()
    env = dict(os.environ, PATH=f"{shims}:{os.environ['PATH']}", TMPDIR=str(scratch))
    env.pop("EXPECT_STATS", None)
    env.pop("CTL", None)
    out = subprocess.run(
        ["bash", str(glue / "run.sh"), "live"],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        env=env,
        timeout=60,
    ).stdout
    assert "decoy" not in out, out
    assert f"port={decoy_port}\n" not in out, out
    assert '"ftp_trap_connects"' in out, out  # the real fake's own counters
    assert out.rstrip().endswith("rc=0"), out
    assert list(scratch.iterdir()) == [], "run.sh left a temporary folder"


def test_fakes_started_together_each_keep_their_own_port(tmp_path):
    files = [tmp_path / f"port{i}" for i in range(8)]
    fakes = [subprocess.Popen([sys.executable, str(FAKE), "0", str(f)]) for f in files]
    try:
        ports = [_wait_for_port(p, f) for p, f in zip(fakes, files, strict=True)]
        assert len(set(ports)) == len(ports)
        # Each answers on the port it named, with its own state: a knob set on the first shows on no other.
        _get(ports[0], "/__ctl?server_zone=Asia/Tokyo")
        zones = ["Asia/Tokyo" in json.dumps(_get(port, "/__db")) for port in ports]
        assert zones == [True] + [False] * (len(ports) - 1)
        assert all(p.poll() is None for p in fakes)
    finally:
        for p in fakes:
            p.kill()
            p.wait()


@pytest.mark.skipif(shutil.which("openssl") is None, reason="the fake's HTTPS listener needs openssl")
def test_the_https_listener_reports_the_port_it_took(tmp_path):
    port_file = tmp_path / "port"
    fake = subprocess.Popen([sys.executable, str(FAKE), "0", str(port_file)])
    try:
        port = _wait_for_port(fake, port_file)
        assert _get(port, "/__stats")["tls_port"] == 0
        _get(port, "/__ctl?tls_port=0")
        tls_port = _get(port, "/__stats")["tls_port"]
        assert tls_port not in (0, port)
        unverified = ssl._create_unverified_context()  # self-signed, made by the fake
        with urllib.request.urlopen(f"https://127.0.0.1:{tls_port}/__stats", timeout=10, context=unverified) as answer:
            assert answer.status == 200
    finally:
        fake.kill()
        fake.wait()
