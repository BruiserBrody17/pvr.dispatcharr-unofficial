"""tools/gen_unicode_tables.py: only no argument or --write rewrites the committed tables."""

import importlib.util
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("gen_unicode_tables", REPO_ROOT / "tools" / "gen_unicode_tables.py")
gen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gen)


@pytest.fixture
def output(tmp_path, monkeypatch):
    path = tmp_path / "UnicodeTables.inc"
    path.write_text("sentinel\n")
    monkeypatch.setattr(gen, "OUTPUT", path)
    # No libc needed: the generated text is irrelevant here, only whether the file is written.
    monkeypatch.setattr(gen, "load_libc", lambda: None)
    monkeypatch.setattr(gen, "render", lambda libc: "generated\n")
    return path


# The 2026-11-29 documentation sweep's finding: a reviewer's `--help` probe rewrote src/UnicodeTables.inc, because any
# argument but --check fell through to the rewrite.
@pytest.mark.parametrize("argv", [["--help"], ["-h"], ["--chek"], ["check"], ["--check", "--write"]])
def test_help_and_unknown_arguments_leave_the_output_untouched(output, argv):
    with pytest.raises(SystemExit) as exc:
        gen.main(argv)
    assert exc.value.code == (0 if argv[0] in ("--help", "-h") else 2)
    assert output.read_text() == "sentinel\n"


def test_help_prints_the_usage_lines(output, capsys):
    with pytest.raises(SystemExit):
        gen.main(["--help"])
    assert "--check    # exit 1 if the committed file is stale" in capsys.readouterr().out


def test_check_reports_stale_without_writing(output):
    assert gen.main(["--check"]) == 1
    assert output.read_text() == "sentinel\n"


@pytest.mark.parametrize("argv", [[], ["--write"]])
def test_no_argument_or_write_rewrites(output, argv):
    assert gen.main(argv) == 0
    assert output.read_text() == "generated\n"
