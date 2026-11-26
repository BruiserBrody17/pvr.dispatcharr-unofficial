"""tools/zip_plugins.py: what a plugin zip holds, and that CI, the by-hand rebuild and the gate all use it.

Dispatcharr only loads plugin.py and plugin.json; the tests need this repo's layout and pytest and are over half of
timeshift_buffer's zip by size, so a zip leaves out the plugin's tests/ (and any __pycache__/). The four places that
used to say this each their own way (the workflow's `zip` line, a shell check after it, docs/BUILDING.md's recipe and
the gate's own walk) now share the tool, checked here.
"""

import importlib.util
import os
import subprocess
import sys
import time
import zipfile
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOL = REPO_ROOT / "tools" / "zip_plugins.py"
_spec = importlib.util.spec_from_file_location("zip_plugins", TOOL)
zip_plugins = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(zip_plugins)


def _tree(tmp_path, plugin):
    root = tmp_path / "dispatcharr-plugin"
    folder = root / plugin
    (folder / "tests" / "__pycache__").mkdir(parents=True)
    (folder / "__pycache__").mkdir()
    (folder / "assets" / "tests").mkdir(parents=True)  # a tests/ below the top is the plugin's own, and kept
    for name in ("plugin.py", "plugin.json", "README.md"):
        (folder / name).write_text(name)
    (folder / "assets" / "tests" / "data.txt").write_text("kept")
    (folder / "tests" / "test_plugin.py").write_text("x")
    (folder / "tests" / "__pycache__" / "t.pyc").write_bytes(b"x")
    (folder / "__pycache__" / "plugin.pyc").write_bytes(b"x")
    return root


def _run(*args, env=None):
    return subprocess.run(
        [sys.executable, str(TOOL), *map(str, args)],
        capture_output=True,
        text=True,
        env={**os.environ, **(env or {})},
    )


@pytest.mark.parametrize("plugin", ["timeshift_buffer", "recording_edl"])
def test_the_zip_holds_the_plugin_folder_without_its_tests_or_caches(tmp_path, plugin):
    root = _tree(tmp_path, plugin)
    assert _run(1_790_000_000, root, tmp_path / "dist", plugin).returncode == 0
    with zipfile.ZipFile(tmp_path / "dist" / f"{plugin}.zip") as z:
        names = z.namelist()
        assert z.read(f"{plugin}/plugin.py") == b"plugin.py"
    # Dispatcharr identifies a plugin by the folder name inside the zip.
    assert names == [
        f"{plugin}/",
        f"{plugin}/README.md",
        f"{plugin}/plugin.json",
        f"{plugin}/plugin.py",
        f"{plugin}/assets/",
        f"{plugin}/assets/tests/",
        f"{plugin}/assets/tests/data.txt",
    ]


def test_every_entry_carries_the_commit_time_in_utc_and_no_extra_field_whatever_the_build_machines_zone(tmp_path):
    """Info-ZIP's `zip` stored a DOS time in LOCAL time next to a UT extra field in UTC, so a zip built on a machine
    that is not on UTC published its timezone offset (found by the eleventh hardening sweep). Built here under a
    non-UTC zone, with files whose own times differ from the commit's."""
    root = _tree(tmp_path, "timeshift_buffer")
    for path in root.rglob("*"):
        os.utime(path, (1_600_000_000, 1_600_000_000))
    commit_time = 1_790_000_001  # odd: the DOS field has two-second resolution
    assert _run(commit_time, root, tmp_path / "dist", "timeshift_buffer", env={"TZ": "XXX-3"}).returncode == 0
    with zipfile.ZipFile(tmp_path / "dist" / "timeshift_buffer.zip") as z:
        stamps = {info.date_time for info in z.infolist()}
        assert all(info.extra == b"" for info in z.infolist())
    expected = time.gmtime(commit_time)[:6]
    assert stamps == {expected[:5] + (expected[5] - expected[5] % 2,)}


def test_modes_do_not_depend_on_the_checkout(tmp_path):
    root = _tree(tmp_path, "recording_edl")
    os.chmod(root / "recording_edl" / "plugin.json", 0o600)
    os.chmod(root / "recording_edl" / "README.md", 0o750)
    assert _run(1_790_000_000, root, tmp_path / "dist", "recording_edl").returncode == 0
    with zipfile.ZipFile(tmp_path / "dist" / "recording_edl.zip") as z:
        modes = {info.filename: info.external_attr >> 16 for info in z.infolist()}
    assert modes["recording_edl/"] == 0o40755
    assert modes["recording_edl/plugin.json"] == 0o100644
    assert modes["recording_edl/README.md"] == 0o100755
    assert modes["recording_edl/plugin.py"] == 0o100644


def test_the_real_plugins_zip_clean_through_both_checks(tmp_path):
    dist = tmp_path / "dist"
    assert _run(1_790_000_000, REPO_ROOT / "dispatcharr-plugin", dist, *zip_plugins.PLUGINS).returncode == 0
    zips = sorted(str(p) for p in dist.glob("*.zip"))
    assert len(zips) == 2
    for tool in ("normalize_zip.py", "check_release_zip.py"):
        args = ["--check", *zips] if tool == "normalize_zip.py" else zips
        result = subprocess.run([sys.executable, str(REPO_ROOT / "tools" / tool), *args], capture_output=True)
        assert result.returncode == 0, (tool, result.stdout, result.stderr)


def test_the_gate_holds_a_zip_against_the_same_definition(tmp_path):
    _gate_spec = importlib.util.spec_from_file_location(
        "check_release_zip", REPO_ROOT / "tools" / "check_release_zip.py"
    )
    gate = importlib.util.module_from_spec(_gate_spec)
    _gate_spec.loader.exec_module(gate)
    root = _tree(tmp_path, "timeshift_buffer")
    assert _run(1_790_000_000, root, tmp_path / "dist", "timeshift_buffer").returncode == 0
    with zipfile.ZipFile(tmp_path / "dist" / "timeshift_buffer.zip") as z:
        files = {info.filename: z.read(info) for info in z.infolist() if not info.is_dir()}
    assert gate._plugin_source_files(str(root), "timeshift_buffer") == files


@pytest.mark.parametrize(
    "args",
    [
        ["not-a-time", "dispatcharr-plugin", "dist", "timeshift_buffer"],
        ["1790000000", "dispatcharr-plugin", "dist", "timeshift_bufer"],  # a typo builds nothing
        ["1790000000", "dispatcharr-plugin", "dist"],
    ],
)
def test_a_bad_command_line_builds_nothing(tmp_path, args):
    (tmp_path / "dispatcharr-plugin").symlink_to(REPO_ROOT / "dispatcharr-plugin")
    result = subprocess.run([sys.executable, str(TOOL), *args], cwd=tmp_path, capture_output=True)
    assert result.returncode == 2
    assert not (tmp_path / "dist").exists()


def test_ci_and_the_by_hand_rebuild_both_run_the_tool():
    workflow = (REPO_ROOT / ".github" / "workflows" / "build.yml").read_text(encoding="utf-8")
    building_md = (REPO_ROOT / "docs" / "BUILDING.md").read_text(encoding="utf-8")
    assert "python3 tools/zip_plugins.py" in workflow
    assert "python3 tools/zip_plugins.py" in building_md
    # no second definition left beside it
    assert "zip -X -r" not in workflow
    assert '-x "$plugin/tests/*"' not in building_md
