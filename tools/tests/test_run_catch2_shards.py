"""tools/run_catch2_shards.py: the CI unit-test jobs' sharded run of the Catch2 binary."""

import importlib.util
import io
import re
import sys
import time
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("run_catch2_shards", REPO_ROOT / "tools" / "run_catch2_shards.py")
shards = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(shards)

WORKFLOW = REPO_ROOT / ".github" / "workflows" / "build.yml"

# Stands in for the Catch2 binary: echoes its arguments, then fails or hangs on the shard indexes it is told to.
_FAKE = """#!{python}
import sys, time
args = sys.argv[1:]
index = int(args[args.index("--shard-index") + 1])
print("args:", " ".join(args))
if index in {fail}:
    print("tests/test_x.cpp:12: FAILED: REQUIRE( 1 == 2 )")
    print("test cases: 3 | 2 passed | 1 failed")
    sys.exit(42)
if index in {hang}:
    time.sleep(30)
print("All tests passed (5 assertions in 3 test cases)")
"""


def _fake(tmp_path, fail=(), hang=()):
    path = tmp_path / "fake_tests"
    path.write_text(_FAKE.format(python=sys.executable, fail=set(fail) or "()", hang=set(hang) or "()"))
    path.chmod(0o755)
    return str(path)


def _run(binary, count=4, seed=99, timeout=20):
    out = io.StringIO()
    rc = shards.run(binary, count, seed, timeout, out=out)
    return rc, out.getvalue()


def test_every_shard_runs_once_with_the_same_seed(tmp_path):
    rc, text = _run(_fake(tmp_path))
    assert rc == 0
    assert "4 shards of" in text and "--rng-seed 99" in text
    assert [f"shard {i}: All tests passed (5 assertions in 3 test cases)" for i in range(4)] == [
        ln for ln in text.splitlines() if ln.startswith("shard ")
    ]


def test_the_command_fixes_the_seed_for_each_shard():
    # Unseeded, Catch2 v3 shuffles each shard on its own and the shards overlap and miss test cases.
    assert shards.shard_command("t", 8, 3, 7) == ["t", "--shard-count", "8", "--shard-index", "3", "--rng-seed", "7"]


def test_a_failing_shard_fails_the_run_and_prints_its_whole_output(tmp_path):
    rc, text = _run(_fake(tmp_path, fail=[2]))
    assert rc == 1
    assert "::group::shard 2 failed (exit 42)" in text
    assert "FAILED: REQUIRE( 1 == 2 )" in text
    assert "args: --shard-count 4 --shard-index 2 --rng-seed 99" in text
    assert "1 of 4 shards failed" in text and "--rng-seed 99" in text.splitlines()[-1]
    assert "shard 0: All tests passed" in text  # the others still report


def test_hung_shards_are_killed_at_one_deadline_and_fail_the_run(tmp_path):
    started = time.monotonic()
    rc, text = _run(_fake(tmp_path, hang=[1, 2, 3]), timeout=0.5)
    assert rc == 1
    assert all(f"shard {i} failed (killed after 0.5 s)" in text for i in (1, 2, 3))
    # One deadline for all three: in turn they would take at least 1.5 s (with 2 s and a 10 s bound, as this test had,
    # killing them one after another still passed).
    assert time.monotonic() - started < 1.5


def test_a_binary_that_cannot_start_fails_loudly(tmp_path):
    with pytest.raises(OSError):
        _run(str(tmp_path / "missing"))


@pytest.mark.parametrize(
    ("output", "expected"),
    [
        ("x\nAll tests passed (5 assertions in 3 test cases)\n\n", "All tests passed (5 assertions in 3 test cases)"),
        ("x\ntest cases: 3 | 2 passed | 1 failed\nassertions: 9\n", "test cases: 3 | 2 passed | 1 failed"),
        ("something else\n", "something else"),
        ("", "(no output)"),
    ],
)
def test_the_summary_line(output, expected):
    assert shards.summary_line(output) == expected


def test_main_picks_a_seed_when_none_is_given(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(shards.random, "randint", lambda a, b: 1234)
    assert shards.main([_fake(tmp_path), "--shards", "2"]) == 0
    assert "--rng-seed 1234" in capsys.readouterr().out
    with pytest.raises(SystemExit):
        shards.main([_fake(tmp_path), "--shards", "0"])


def test_the_ctest_jobs_use_it_and_tsan_keeps_its_own_loop():
    text = WORKFLOW.read_text(encoding="utf-8")
    assert "ctest" not in re.sub(r"#.*", "", text), "a unit job still runs ctest"
    for build_dir in ("build-tests", "build-tests-32", "build-tests-sanitized"):
        assert f"python3 tools/run_catch2_shards.py {build_dir}/pvr_dispatcharr_tests" in text
    # TSan already runs one process per attempt, inside the loop that retries a refused memory layout.
    assert "run_catch2_shards.py build-tests-tsan" not in text
