"""Cross-file checks of the addon's metadata against the files it points at.

Both found by the 2026-10-05 twelfth hardening sweep: addon.xml.in declared `resources/icon.png`, which
was never committed (so every release zip shipped an add-on whose declared icon is missing), and the root
CMakeLists.txt's DISPATCHARR_HEADERS list had drifted five headers behind src/. The 2026-11-21 sweep added the same
guard for tests/CMakeLists.txt, which names every Catch2 source explicitly: a test file left out of it is never compiled
and every unit-tests job stays green.
"""

import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
ADDON_DIR = REPO_ROOT / "pvr.dispatcharr-unofficial"


def test_every_asset_path_addon_xml_declares_exists():
    # The CMake placeholders (@ADDON_DEPENDS@, @PLATFORM@) are not XML; they are filled in at build time.
    text = re.sub(r"@[A-Z_]+@", "", (ADDON_DIR / "addon.xml.in").read_text(encoding="utf-8"))
    root = ET.fromstring(text)
    for assets in root.iter("assets"):
        for child in assets:
            path = (child.text or "").strip()
            assert path, f"<{child.tag}> in <assets> has no path"
            assert (ADDON_DIR / path).is_file(), f"addon.xml.in declares {child.tag} {path}, which is not in the repo"


def test_every_source_header_is_listed_in_the_root_cmakelists():
    cmake = (REPO_ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    listed = set(re.findall(r"src/([A-Za-z0-9_]+\.h)\b", cmake))
    on_disk = {p.name for p in (REPO_ROOT / "src").glob("*.h")}
    assert on_disk - listed == set(), f"headers in src/ missing from DISPATCHARR_HEADERS: {sorted(on_disk - listed)}"
    assert listed - on_disk == set(), f"DISPATCHARR_HEADERS lists headers that do not exist: {sorted(listed - on_disk)}"


def _cmake_listed_test_sources(cmake_text):
    # Comments are stripped first, so a test file only mentioned in a comment does not count as built.
    code = "\n".join(line.split("#", 1)[0] for line in cmake_text.splitlines())
    return set(re.findall(r"(?<![\w/.])(test_[A-Za-z0-9_]+\.cpp)\b", code))


def _check_test_sources_listed(tests_dir):
    listed = _cmake_listed_test_sources((tests_dir / "CMakeLists.txt").read_text(encoding="utf-8"))
    on_disk = {p.name for p in tests_dir.glob("test_*.cpp")}
    assert (
        on_disk - listed == set()
    ), f"test files never compiled (not in tests/CMakeLists.txt): {sorted(on_disk - listed)}"
    assert (
        listed - on_disk == set()
    ), f"tests/CMakeLists.txt names test files that do not exist: {sorted(listed - on_disk)}"


def test_every_catch2_test_file_is_listed_in_the_tests_cmakelists():
    _check_test_sources_listed(REPO_ROOT / "tests")


def test_the_test_list_check_catches_an_unlisted_or_commented_out_file(tmp_path):
    (tmp_path / "test_a.cpp").write_text("")
    (tmp_path / "test_b.cpp").write_text("")
    (tmp_path / "CMakeLists.txt").write_text("add_executable(t\n  test_a.cpp\n  # test_b.cpp is flaky\n)\n")
    try:
        _check_test_sources_listed(tmp_path)
    except AssertionError as e:
        assert "test_b.cpp" in str(e)
    else:
        raise AssertionError("a test file missing from tests/CMakeLists.txt was not reported")
    (tmp_path / "CMakeLists.txt").write_text("add_executable(t\n  test_a.cpp\n  test_b.cpp\n)\n")
    _check_test_sources_listed(tmp_path)


def test_the_asset_check_would_catch_a_missing_icon(tmp_path, monkeypatch):
    # Guards the check itself: an <assets> entry pointing at nothing must fail it.
    (tmp_path / "addon.xml.in").write_text(
        "<addon><extension><assets><icon>resources/icon.png</icon></assets></extension></addon>"
    )
    monkeypatch.setattr(sys.modules[__name__], "ADDON_DIR", tmp_path)
    try:
        test_every_asset_path_addon_xml_declares_exists()
    except AssertionError:
        return
    raise AssertionError("a declared icon that does not exist was not reported")
