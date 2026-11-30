"""tests/glue/ci.sh's verdict, against a stub run.sh: a scenario that left no result fails the run."""

import os
import shutil
import subprocess
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
CI_SH = REPO_ROOT / "tests" / "glue" / "ci.sh"

# Answers like run.sh: a pass unless the scenario (run.sh's first argument) is listed in $STUB/fail, and a kill of the
# scenario's own shell (every ancestor below ci.sh itself) when it is listed in $STUB/kill, which is how a scenario
# whose shell dies before its mv looks to ci.sh.
STUB_RUN_SH = r"""#!/bin/bash
if grep -qx -- "$1" "$STUB/kill" 2>/dev/null; then
  main=$(cat "$STUB/main.pid")
  pid=$PPID
  while [ -n "$pid" ] && [ "$pid" != "$main" ] && [ "$pid" != 1 ]; do
    next=$(ps -o ppid= -p "$pid" | tr -d ' ')
    kill -9 "$pid" 2>/dev/null
    pid=$next
  done
  exit 0
fi
if grep -qx -- "$1" "$STUB/fail" 2>/dev/null; then echo "RESULT fails=1"; else echo "RESULT fails=0"; fi
echo "rc=0"
"""


def _scenario_count():
    return sum(1 for line in CI_SH.read_text().splitlines() if line.startswith(("run ", "run_long ")))


def _run(tmp_path, kill=(), fail=(), env_extra=None):
    glue = tmp_path / "glue"
    glue.mkdir()
    shutil.copy(CI_SH, glue / "ci.sh")
    (glue / "run.sh").write_text(STUB_RUN_SH)
    (glue / "run.sh").chmod(0o755)
    stub = tmp_path / "stub"
    stub.mkdir()
    (stub / "kill").write_text("".join(f"{s}\n" for s in kill))
    (stub / "fail").write_text("".join(f"{s}\n" for s in fail))
    env = dict(os.environ, STUB=str(stub), JOBS="16")
    env.update(env_extra or {})
    proc = subprocess.Popen(
        ["bash", str(glue / "ci.sh")], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env
    )
    # Written before any scenario can need it: the stub only reads it for a killed scenario, and ci.sh spends its
    # first moments recording the list.
    (stub / "main.pid").write_text(str(proc.pid))
    out, _ = proc.communicate(timeout=120)
    return proc.returncode, out


def _result_lines(out):
    return [line for line in out.splitlines() if line.startswith(("ok    ", "FAIL  "))]


@pytest.mark.skipif(shutil.which("ps") is None, reason="needs ps")
def test_every_scenario_passing_passes(tmp_path):
    rc, out = _run(tmp_path)
    assert rc == 0, out
    assert out.rstrip().endswith("all glue scenarios passed")
    assert len(_result_lines(out)) == _scenario_count()


def test_a_failed_scenario_fails_and_is_named(tmp_path):
    rc, out = _run(tmp_path, fail=["live_tail_close"])
    assert rc == 1, out
    assert "FAIL  live (close at the tail)" in out
    assert f"1 of {_scenario_count()} glue scenario(s) failed" in out


# The 2026-11-28 sweep's finding: one shell killed gave exit 0 with 47 of 120 results printed.
@pytest.mark.skipif(shutil.which("ps") is None, reason="needs ps")
def test_a_scenario_that_left_no_result_fails_and_later_results_still_print(tmp_path):
    rc, out = _run(tmp_path, kill=["live_reopen"], fail=["connection_blip"])
    assert rc == 1, out
    lines = _result_lines(out)
    assert len(lines) == _scenario_count(), out
    assert "FAIL  live (reopen x5)" in lines
    assert "(left no result" in out
    # The last scenario's FAIL, listed long after the gap, is shown.
    assert "FAIL  PVR: connection, five-second blip" in lines
    assert f"2 of {_scenario_count()} glue scenario(s) failed" in out


# ... and a missing TMPDIR with every scenario failing gave exit 0.
def test_no_results_directory_fails(tmp_path):
    rc, out = _run(tmp_path, env_extra={"TMPDIR": str(tmp_path / "missing")})
    assert rc == 1, out
    assert "cannot create a results directory" in out
