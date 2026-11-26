"""tools/kodi_screenshot.py talks JSON-RPC through the smoke test's client, not a copy of its own.

Its own jsonrpc_call() lacked the client's handling of a read timeout, a reset connection and a truncated body (each
confirmed live on the smoke test's side), so a Kodi that died mid-call ended the script in a traceback.
"""

import importlib.util
import socket
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]


@pytest.fixture
def screenshot(monkeypatch):
    monkeypatch.syspath_prepend(str(TOOLS))  # where the script's own folder puts it when it runs
    spec = importlib.util.spec_from_file_location("kodi_screenshot", TOOLS / "kodi_screenshot.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_it_uses_the_smoke_tests_client(screenshot):
    smoke = sys.modules["kodi_smoke_test"]
    assert screenshot.JsonRpcClient is smoke.JsonRpcClient
    assert screenshot.JsonRpcError is smoke.JsonRpcError
    assert not hasattr(screenshot, "jsonrpc_call")


def test_an_unreachable_kodi_is_an_error_line_not_a_traceback(screenshot, monkeypatch, capsys):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]  # closed again before the call: nothing listens there
    monkeypatch.setattr(
        sys, "argv", ["kodi_screenshot.py", "--host", "127.0.0.1", "--port", str(port), "--ssh-user", "u"]
    )
    assert screenshot.main() == 1
    assert "error: Kodi's JSON-RPC call failed: Settings.GetSettingValue: connection failed" in capsys.readouterr().err
