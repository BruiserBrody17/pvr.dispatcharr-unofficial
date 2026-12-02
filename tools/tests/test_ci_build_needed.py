"""tools/ci_build_needed.py: which pushes the compile-and-package CI jobs run for."""

import importlib.util
import json
import re
import subprocess
import urllib.error
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("ci_build_needed", REPO_ROOT / "tools" / "ci_build_needed.py")
gate = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gate)


# Read by both the platform builds and the glue harness, or by every compile-and-package job.
_SHARED = [
    "src/XmlTvParser.cpp",  # in the addon, the glue harness and the Catch2 suite
    ".github/workflows/build.yml",
    "tools/normalize_zip.py",
    "tools/check_release_zip.py",
    "tools/ci_build_needed.py",
    "tools/zip_plugins.py",
    "tools/ci_apt_install.sh",
    # the 2026-11-14 sweep's finding: neither exists yet, and a push adding one skipped the builds
    ".gitattributes",  # line endings in the Windows build's checkout
    ".gitmodules",
]


@pytest.mark.parametrize(
    "path",
    [
        *_SHARED,
        "CMakeLists.txt",
        "pvr.dispatcharr-unofficial/addon.xml.in",
        "pvr.dispatcharr-unofficial/resources/settings.xml",
        "FindCURL.cmake",  # the root is on CMAKE_MODULE_PATH
        "tools/make_curl_link_stub.py",  # build-unix links against its stand-in libcurl
        # the 2026-11-21 sweep's finding: Kodi's addon build harness reads <addon source>/depends
        "depends/common/curl/curl.txt",
    ],
)
def test_a_path_the_addon_build_reads_triggers_it(path):
    assert gate.needs(gate.ADDON_RELEVANT, ["docs/BUILDING.md", path])


@pytest.mark.parametrize(
    "path",
    [
        "docs/OPEN_ITEMS.md",
        "README.md",
        "CHANGELOG.md",
        "CLAUDE.md",
        "packaging/coreelec/pvr.dispatcharr-unofficial/package.mk",
        "tools/scrub_zip_paths.py",
        "tools/tests/test_scrub_zip_paths.py",
        "tools/kodi_smoke_test.py",
        "srcs/readme.txt",  # a directory that only starts like one the build reads
        "CMakeLists.txt.bak",
        "docs/notes.cmake",  # only the root is on CMAKE_MODULE_PATH
        "packaging/coreelec/.gitattributes",
        "docs/depends/notes.txt",  # only the root depends/ is read
        # the 2026-11-22 sweep's finding: 30 of 123 building commits on Piers built the addon for one of these alone
        "tests/test_staleness.cpp",
        "tests/CMakeLists.txt",
        "tests/glue/ci.sh",
        "dispatcharr-plugin/timeshift_buffer/plugin.py",
    ],
)
def test_a_path_the_addon_build_does_not_read_does_not(path):
    assert not gate.needs(gate.ADDON_RELEVANT, [path])


@pytest.mark.parametrize(
    "path",
    [
        *_SHARED,
        "tests/glue/ci.sh",
        "tests/glue/pvr_driver.cpp",
        "tests/glue/fake_dispatcharr.py",
        "tests/CMakeLists.txt",
    ],
)
def test_a_path_the_glue_harness_reads_triggers_it(path):
    assert gate.needs(gate.GLUE_RELEVANT, ["docs/BUILDING.md", path])


@pytest.mark.parametrize(
    "path",
    [
        "tests/test_staleness.cpp",  # the Catch2 suite: the `unit` group runs it
        "dispatcharr-plugin/timeshift_buffer/plugin.py",  # the fake stands in for the plugin
        "pvr.dispatcharr-unofficial/resources/settings.xml",
        "CMakeLists.txt",
        "FindCURL.cmake",
        "depends/common/curl/curl.txt",
        "docs/OPEN_ITEMS.md",
        "tests/globe/x.cpp",
    ],
)
def test_a_path_the_glue_harness_does_not_read_does_not(path):
    assert not gate.needs(gate.GLUE_RELEVANT, [path])


def test_an_empty_diff_builds_nothing():
    for _, relevant in gate.JOB_GROUPS:
        assert not gate.needs(relevant, [])


def _jobs(workflow):
    """{job name: its text} from build.yml (a job starts at a two-space-indented `name:` line under `jobs:`)."""
    body = workflow[workflow.index("\njobs:\n") :]
    starts = [(m.start(), m.group(1)) for m in re.finditer(r"^  ([a-z0-9-]+):\n", body, re.M)]
    return {
        name: body[start : (starts[i + 1][0] if i + 1 < len(starts) else len(body))]
        for i, (start, name) in enumerate(starts)
    }


def test_every_tool_a_gated_job_runs_is_on_that_jobs_trigger_list():
    # A tool a build step calls changes what the job produces, so a push changing only that tool must run the job.
    jobs = _jobs((REPO_ROOT / ".github" / "workflows" / "build.yml").read_text(encoding="utf-8"))
    groups = dict(gate.JOB_GROUPS)
    gated = 0
    for name, text in jobs.items():
        flag = re.search(r"^    if: needs\.changes\.outputs\.([a-z]+) != 'false'", text, re.M)
        if not flag:
            continue
        gated += 1
        for tool in set(re.findall(r"tools/[A-Za-z0-9_]+\.(?:py|sh)", text)):
            assert gate.needs(groups[flag.group(1)], [tool]), (name, tool)
    assert gated == 8


def _fake_git(output=None, error=None):
    """A git whose diff lists the names of `output` (one per line, written NUL-separated as `-z` makes git print
    them)."""

    def run(args):
        assert args[:5] == ["-c", "core.quotepath=off", "diff", "-z", "--name-only"]
        if error:
            raise error
        return output.replace("\n", "\0")

    return run


def test_a_docs_only_push_skips_the_build():
    for _, relevant in gate.JOB_GROUPS:
        assert not gate.decide(
            "push", "refs/heads/Omega", "a" * 40, "b" * 40, relevant, _fake_git("docs/BUILDING.md\nCHANGELOG.md\n")
        )


def test_a_push_touching_source_builds():
    run = _fake_git("docs/x.md\nsrc/PVRDispatcharr.cpp\n")
    assert gate.decide("push", "refs/heads/Omega", "a" * 40, "b" * 40, gate.ADDON_RELEVANT, run)
    assert gate.decide("push", "refs/heads/Omega", "a" * 40, "b" * 40, gate.GLUE_RELEVANT, run)


@pytest.mark.parametrize("branch", ["Omega", "Piers"])
def test_the_gate_does_not_depend_on_which_kodi_branch_is_pushed(branch):
    # One branch per Kodi release (CLAUDE.md), each running this same workflow.
    ref = f"refs/heads/{branch}"
    assert not gate.decide("push", ref, "a" * 40, "b" * 40, gate.ADDON_RELEVANT, _fake_git("docs/x.md\n"))
    assert gate.decide("push", ref, "a" * 40, "b" * 40, gate.ADDON_RELEVANT, _fake_git("src/PVRDispatcharr.cpp\n"))


def test_a_pull_request_is_judged_the_same_way():
    addon = gate.ADDON_RELEVANT
    assert not gate.decide("pull_request", "refs/merge/3", "a" * 40, "b" * 40, addon, _fake_git("README.md\n"))
    assert gate.decide("pull_request", "refs/merge/3", "a" * 40, "b" * 40, addon, _fake_git("src/XmlTvParser.cpp\n"))


@pytest.mark.parametrize(
    "event,ref,base,head",
    [
        ("push", "refs/tags/0.12.0", "a" * 40, "b" * 40),  # a release builds everything
        ("push", "refs/tags/0.14.0-Piers", "a" * 40, "b" * 40),  # so does a release tag carrying its branch
        ("workflow_dispatch", "refs/heads/Omega", "", ""),
        ("push", "refs/heads/Omega", "0" * 40, "b" * 40),  # a new branch has no base
        ("push", "refs/heads/Omega", "", "b" * 40),
    ],
)
def test_anything_unclear_builds(event, ref, base, head):
    for _, relevant in gate.JOB_GROUPS:
        assert gate.decide(event, ref, base, head, relevant, _fake_git("docs/x.md\n"))


@pytest.mark.parametrize("error", [subprocess.CalledProcessError(128, "git"), FileNotFoundError("git")])
def test_a_git_failure_builds(error):
    for _, relevant in gate.JOB_GROUPS:
        assert gate.decide("push", "refs/heads/Omega", "a" * 40, "b" * 40, relevant, _fake_git(error=error))


def test_a_forced_push_over_an_unknown_base_builds_through_the_real_git(tmp_path):
    subprocess.run(["git", "init", "-q", str(tmp_path)], check=True)
    result = subprocess.run(
        ["python3", str(REPO_ROOT / "tools" / "ci_build_needed.py"), "push", "refs/heads/Omega", "a" * 40, "b" * 40],
        cwd=tmp_path,
        capture_output=True,
        text=True,
    )
    assert result.stdout.split() == ["addon=true", "glue=true", "plugins=true", "unit=true"]


def _git(cwd, *args):
    return subprocess.run(["git", *args], cwd=cwd, check=True, capture_output=True, text=True).stdout.strip()


@pytest.mark.parametrize("target", ["docs/Staleness.h", "tools/old_ci_build_needed.py"])
def test_a_file_renamed_out_of_a_build_path_builds_through_the_real_git(tmp_path, target):
    # Rename detection would list only the new path, which no build step reads.
    _git(tmp_path, "init", "-q")
    _git(tmp_path, "config", "user.email", "t@example.invalid")
    _git(tmp_path, "config", "user.name", "t")
    (tmp_path / "src").mkdir()
    (tmp_path / "src" / "Staleness.h").write_text("#pragma once\n" + "// a line\n" * 40)
    _git(tmp_path, "add", ".")
    _git(tmp_path, "commit", "-q", "-m", "base")
    base = _git(tmp_path, "rev-parse", "HEAD")
    (tmp_path / target).parent.mkdir(exist_ok=True)
    _git(tmp_path, "mv", "src/Staleness.h", target)
    _git(tmp_path, "commit", "-q", "-m", "move")
    head = _git(tmp_path, "rev-parse", "HEAD")
    result = subprocess.run(
        ["python3", str(REPO_ROOT / "tools" / "ci_build_needed.py"), "push", "refs/heads/Piers", base, head],
        cwd=tmp_path,
        capture_output=True,
        text=True,
    )
    assert {"addon=true", "glue=true"} <= set(result.stdout.split())


@pytest.mark.parametrize(
    "name",
    [
        "src/Ünïcode.cpp",
        'src/a"quote.h',
        "src/back\\slash.h",
        "src/tab\there.h",
        "dispatcharr-plugin/recording_edl/é.py",
    ],
)
def test_a_name_git_would_quote_still_builds_through_the_real_git(tmp_path, name):
    # The 2026-11-10 sweep's finding: git C-quoted such a name with a leading `"`, which no start-anchored pattern
    # matched, so a push changing only that file skipped the build.
    base, head = _commit_one_file(tmp_path, name)
    assert _git(tmp_path, "diff", "--name-only", base, head).startswith('"')  # the case this pins
    assert gate.changed_files("push", "refs/heads/Piers", base, head, lambda args: _git_raw(tmp_path, args)) == [name]
    if name.startswith("dispatcharr-plugin/"):
        assert _run_script(tmp_path, base, head) == ["addon=false", "glue=false", "plugins=true", "unit=false"]
    else:
        assert _run_script(tmp_path, base, head) == ["addon=true", "glue=true", "plugins=false", "unit=true"]


def test_a_name_that_is_not_utf8_builds_rather_than_crashing(tmp_path):
    # Quoted (`"src/\377.cpp"`) before the fix; now that git hands over raw names, a strict UTF-8 decode would raise
    # on it instead, and the step's pipefail would fail the run.
    base, head = _commit_one_file(tmp_path, "src/\udcff.cpp")  # surrogateescape: the file name is the byte 0xff
    assert _run_script(tmp_path, base, head) == ["addon=true", "glue=true", "plugins=false", "unit=true"]


def _commit_one_file(repo, name):
    """(base, head) of a temporary repository where head adds `name`, with core.quotepath on (git's default, and what
    a CI runner's global config may set: the tool must not depend on it)."""
    _git(repo, "init", "-q")
    _git(repo, "config", "user.email", "t@example.invalid")
    _git(repo, "config", "user.name", "t")
    _git(repo, "config", "core.quotepath", "on")
    (repo / "docs").mkdir()
    (repo / "docs" / "x.md").write_text("x\n")
    _git(repo, "add", ".")
    _git(repo, "commit", "-q", "-m", "base")
    base = _git(repo, "rev-parse", "HEAD")
    (repo / name).parent.mkdir(parents=True, exist_ok=True)
    (repo / name).write_text("x\n")
    _git(repo, "add", ".")
    _git(repo, "commit", "-q", "-m", "add")
    return base, _git(repo, "rev-parse", "HEAD")


def _run_script(repo, base, head):
    script = str(REPO_ROOT / "tools" / "ci_build_needed.py")
    result = subprocess.run(
        ["python3", script, "push", "refs/heads/Piers", base, head], cwd=repo, capture_output=True, text=True
    )
    return result.stdout.split()


def _git_raw(cwd, args):
    output = subprocess.run(["git", *args], cwd=cwd, check=True, capture_output=True).stdout
    return output.decode("utf-8", errors="surrogateescape")


def test_the_decide_step_runs_with_pipefail_and_the_jobs_build_on_an_empty_answer():
    # A crash of the script piped through tee must fail the step, not leave empty outputs that skip every build job.
    workflow = (REPO_ROOT / ".github" / "workflows" / "build.yml").read_text(encoding="utf-8")
    step = workflow[workflow.index("id: decide") :]
    step = step[: step.index("\n\n")]
    assert re.search(r"^\s+shell: bash$", step, re.M)
    assert re.findall(r"outputs\.[a-z]+ == 'true'", workflow) == []
    assert workflow.count("needs.changes.outputs.addon != 'false'") == 2
    assert workflow.count("needs.changes.outputs.glue != 'false'") == 1
    # package-dispatcharr-plugins, and unit-tests-python's ffmpeg install and REQUIRE_FFMPEG
    assert workflow.count("needs.changes.outputs.plugins != 'false'") == 3
    assert workflow.count("needs.changes.outputs.unit != 'false'") == 4


@pytest.mark.parametrize(
    "path",
    [
        "dispatcharr-plugin/timeshift_buffer/plugin.py",
        "dispatcharr-plugin/recording_edl/plugin.json",
        ".github/workflows/build.yml",
        "tools/normalize_zip.py",
        "tools/check_release_zip.py",
        "tools/ci_build_needed.py",
        "tools/zip_plugins.py",
        ".gitattributes",  # decides the bytes of the files the zips carry
    ],
)
def test_a_path_the_plugin_packaging_reads_triggers_it(path):
    assert gate.needs(gate.PLUGINS_RELEVANT, ["docs/BUILDING.md", path])


@pytest.mark.parametrize(
    "path",
    [
        "src/DispatcharrClient.cpp",
        "tests/glue/ci.sh",  # the plugin zips are made from dispatcharr-plugin/ alone
        "CMakeLists.txt",
        "FindCURL.cmake",
        "pvr.dispatcharr-unofficial/addon.xml.in",
        "docs/TIMESHIFT.md",
        "packaging/coreelec/pvr.dispatcharr-unofficial/package.mk",
        "tools/scrub_zip_paths.py",
        "dispatcharr-plugins/x.py",  # only starts like the real directory
    ],
)
def test_a_path_the_plugin_packaging_does_not_read_does_not(path):
    assert not gate.needs(gate.PLUGINS_RELEVANT, [path])


@pytest.mark.parametrize(
    "path",
    [
        *_SHARED,
        "src/TimeUtil.h",
        "tests/test_time_util.cpp",
        "tests/CMakeLists.txt",  # the suite's own project, and its dependency pins
        "tools/run_catch2_shards.py",  # runs the binary in three of the four jobs
        "src/DispatcharrClientX.h",  # only starts like an unread file
        "src/PVRDispatcharr.cpp.orig",
    ],
)
def test_a_path_the_cpp_unit_jobs_read_triggers_them(path):
    assert gate.needs(gate.UNIT_RELEVANT, ["docs/BUILDING.md", path])


@pytest.mark.parametrize(
    "path",
    [
        "docs/OPEN_ITEMS.md",
        "CLAUDE.md",
        "CHANGELOG.md",
        # what the cross-file checks under tools/tests read; unit-tests-python runs them on every push
        "pvr.dispatcharr-unofficial/addon.xml.in",
        "pvr.dispatcharr-unofficial/resources/settings.xml",
        "tools/tests/test_version_sync.py",
        "tools/check_doc_refs.py",
        "dispatcharr-plugin/timeshift_buffer/plugin.py",
        "packaging/coreelec/pvr.dispatcharr-unofficial/package.mk",
        "CMakeLists.txt",  # the addon's project; the suite is tests/CMakeLists.txt alone
        "FindCURL.cmake",
        "testsuite/x.cpp",  # only starts like tests/
        "tools/tests/test_run_catch2_shards.py",  # unit-tests-python runs it
        "tools/run_catch2_shards.py.bak",
        "docs/src/x.md",
        # src/ and tests/ files the suite never compiles or includes (the test below checks they stay that way)
        "src/DispatcharrClient.cpp",
        "src/DispatcharrClient.h",
        "src/PVRDispatcharr.cpp",
        "src/PVRDispatcharr.h",
        "src/addon.cpp",
        "tests/glue/ci.sh",
        "tests/glue/stream_driver.cpp",
    ],
)
def test_a_path_the_cpp_unit_jobs_do_not_read_does_not(path):
    assert not gate.needs(gate.UNIT_RELEVANT, [path])


def test_the_job_groups_are_decided_separately():
    def decided(files):
        run = _fake_git(files)
        return [gate.decide("push", "refs/heads/Omega", "a" * 40, "b" * 40, r, run) for _, r in gate.JOB_GROUPS]

    assert decided("src/XmlTvParser.cpp\n") == [True, True, False, True]
    assert decided("dispatcharr-plugin/timeshift_buffer/plugin.py\n") == [False, False, True, False]
    assert decided("tests/glue/stream_driver.cpp\n") == [False, True, False, False]
    assert decided("src/PVRDispatcharr.cpp\n") == [True, True, False, False]
    assert decided("pvr.dispatcharr-unofficial/resources/settings.xml\n") == [True, False, False, False]
    assert decided("tests/test_time_util.cpp\n") == [False, False, False, True]


def test_group_needed_builds_everything_when_unclear_and_nothing_for_no_files():
    # main() and decide() both answer through group_needed(), so the "unclear builds everything" rule has one home.
    for _, relevant in gate.JOB_GROUPS:
        assert gate.group_needed(relevant, None)
        assert not gate.group_needed(relevant, [])
    assert gate.group_needed(gate.ADDON_RELEVANT, ["docs/x.md", "src/PVRDispatcharr.cpp"])


@pytest.mark.parametrize(
    "args,expected",
    [
        (["push", "refs/tags/0.12.0", "a" * 40, "b" * 40], "addon=true\nglue=true\nplugins=true\nunit=true"),
        (["push", "refs/heads/Omega", "0" * 40, "b" * 40], "addon=true\nglue=true\nplugins=true\nunit=true"),
    ],
)
def test_main_prints_every_output_and_builds_everything_when_unclear(args, expected, capsys):
    assert gate.main(["ci_build_needed.py", *args]) == 0
    assert capsys.readouterr().out.strip() == expected


# A branch push of a commit a pull-request run already passed (a port fast-forwarded after its pull request's run).

_SHA = "c" * 40


def _pr(base_ref="Omega", head_repo_id=1, base_repo_id=1):
    # The shape both forges give a run's pull_requests (checked against the primary forge's runs API on 2026-11-29).
    return {
        "id": 7,
        "number": 7,
        "head": {"ref": "a-branch", "sha": _SHA, "repo": {"id": head_repo_id, "name": "r"}},
        "base": {"ref": base_ref, "sha": "b" * 40, "repo": {"id": base_repo_id, "name": "r"}},
    }


def _run(**overrides):
    run = {
        "head_sha": _SHA,
        "event": "pull_request",
        "status": "completed",
        "conclusion": "success",
        "pull_requests": [_pr()],
    }
    run.update(overrides)
    return run


def test_a_passed_pull_request_run_of_the_commit_counts():
    assert gate.passed_pull_request_run([_run()], _SHA, "Omega")


def test_a_run_counts_when_any_of_its_pull_requests_targets_the_branch():
    assert gate.passed_pull_request_run([_run(pull_requests=[_pr(base_ref="Piers"), _pr()])], _SHA, "Omega")


@pytest.mark.parametrize(
    "run",
    [
        _run(head_sha="d" * 40),
        _run(event="push"),  # a push run diffed another base
        _run(event="workflow_dispatch"),
        _run(status="running", conclusion=""),
        _run(conclusion="failure"),
        _run(conclusion="cancelled"),
        _run(conclusion="skipped"),
        "not a run",
        # The 2026-11-28 sweep's finding: any pull request's run counted. One into another branch (a stacked pull
        # request diffed only the top of the stack) or from a fork (build-windows skipped) does not stand in for the
        # push run, and neither does a run that does not say which pull request it was.
        _run(pull_requests=[_pr(base_ref="Piers")]),
        _run(pull_requests=[_pr(base_ref="refs/heads/Omega")]),
        _run(pull_requests=[_pr(head_repo_id=2)]),
        _run(pull_requests=[_pr(head_repo_id=None, base_repo_id=None)]),
        _run(pull_requests=[]),  # GitHub's answer for a fork's pull request
        _run(pull_requests=None),
        _run(pull_requests=[{"base": {"ref": "Omega"}}]),
        _run(pull_requests=["not a pull request"]),
        {k: v for k, v in _run().items() if k != "pull_requests"},
    ],
)
def test_any_other_run_does_not(run):
    assert not gate.passed_pull_request_run([run], _SHA, "Omega")


def test_no_runs_do_not():
    assert not gate.passed_pull_request_run([], _SHA, "Omega")


def test_a_push_to_another_branch_is_not_already_tested():
    assert not gate.already_tested("push", "refs/heads/Piers", _SHA, _env(), lambda *args: [_run()])


def _env(**overrides):
    env = {"CI_API_URL": "https://forge.example.invalid/api/v1", "CI_REPOSITORY": "o/r", "CI_TOKEN": "t"}
    env.update(overrides)
    return env


@pytest.mark.parametrize(
    "event,ref",
    [
        ("pull_request", "refs/merge/3"),  # a pull request's own run is never skipped
        ("push", "refs/tags/0.14.0-Piers"),  # a tag builds everything as a last check
        ("workflow_dispatch", "refs/heads/Piers"),
    ],
)
def test_only_a_branch_push_asks(event, ref):
    def fetch(*args):
        raise AssertionError("asked the API")

    assert not gate.already_tested(event, ref, _SHA, _env(), fetch)


def test_a_branch_push_of_a_tested_commit_is_already_tested():
    seen = []

    def fetch(api_url, repository, sha, token):
        seen.append((api_url, repository, sha, token))
        return [_run()]

    assert gate.already_tested("push", "refs/heads/Omega", _SHA, _env(), fetch)
    assert seen == [("https://forge.example.invalid/api/v1", "o/r", _SHA, "t")]


def test_an_unanswered_api_is_not_already_tested():
    assert not gate.already_tested("push", "refs/heads/Omega", _SHA, _env(), lambda *args: None)


class _Response:
    def __init__(self, body):
        self.body = body

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False

    def read(self, *args):
        return self.body


def test_fetch_asks_for_the_commit_with_the_token_in_a_header():
    requests = []

    def opener(request, timeout):
        requests.append(request)
        return _Response(json.dumps({"workflow_runs": [_run()]}).encode())

    assert gate.fetch_runs("https://forge.example.invalid/api/v1/", "o/r", _SHA, "secret", opener) == [_run()]
    (request,) = requests
    assert request.full_url == "https://forge.example.invalid/api/v1/repos/o/r/actions/runs?head_sha=" + _SHA
    assert request.get_header("Authorization") == "token secret"
    assert "secret" not in request.full_url


@pytest.mark.parametrize(
    "api_url,repository,sha,token",
    [
        ("", "o/r", _SHA, "t"),
        ("https://forge.example.invalid/api/v1", "", _SHA, "t"),
        ("https://forge.example.invalid/api/v1", "o/r", _SHA, ""),  # a token the runner did not provide
        ("https://forge.example.invalid/api/v1", "o/r", "c" * 7, "t"),  # only a full sha is matched by the API
        ("https://forge.example.invalid/api/v1", "o/r", _SHA + "&x=1", "t"),
    ],
)
def test_fetch_does_not_ask_without_what_it_needs(api_url, repository, sha, token):
    def opener(*args, **kwargs):
        raise AssertionError("asked the API")

    assert gate.fetch_runs(api_url, repository, sha, token, opener) is None


@pytest.mark.parametrize(
    "outcome",
    [
        urllib.error.HTTPError("u", 403, "Forbidden", {}, None),
        urllib.error.URLError("no route"),
        TimeoutError(),
        b"not json",
        b'["a list"]',
        b'{"workflow_runs": "not a list"}',
    ],
)
def test_fetch_gives_none_when_the_answer_cannot_be_used(outcome, capsys):
    def opener(request, timeout):
        if isinstance(outcome, Exception):
            raise outcome
        return _Response(outcome)

    assert gate.fetch_runs("https://forge.example.invalid/api/v1", "o/r", _SHA, "secret", opener) is None
    assert "secret" not in capsys.readouterr().err


def test_main_skips_every_group_for_an_already_tested_push(monkeypatch, capsys):
    monkeypatch.setattr(gate, "changed_files", lambda *args: ["src/XmlTvParser.cpp", "dispatcharr-plugin/x.py"])
    monkeypatch.setattr(gate, "fetch_runs", lambda *args: [_run()])
    monkeypatch.setattr(gate.os, "environ", _env())
    assert gate.main(["ci_build_needed.py", "push", "refs/heads/Omega", "a" * 40, _SHA]) == 0
    assert capsys.readouterr().out.split() == ["addon=false", "glue=false", "plugins=false", "unit=false"]


def test_main_builds_by_paths_when_the_commit_was_not_tested(monkeypatch, capsys):
    monkeypatch.setattr(gate, "changed_files", lambda *args: ["src/XmlTvParser.cpp"])
    monkeypatch.setattr(gate, "fetch_runs", lambda *args: [_run(conclusion="failure")])
    monkeypatch.setattr(gate.os, "environ", _env())
    assert gate.main(["ci_build_needed.py", "push", "refs/heads/Omega", "a" * 40, _SHA]) == 0
    assert capsys.readouterr().out.split() == ["addon=true", "glue=true", "plugins=false", "unit=true"]


def test_main_does_not_ask_when_the_paths_are_unclear(monkeypatch, capsys):
    # An unknown base builds everything; a tested commit does not change that.
    monkeypatch.setattr(gate, "changed_files", lambda *args: None)
    monkeypatch.setattr(gate, "fetch_runs", lambda *args: [_run()])
    monkeypatch.setattr(gate.os, "environ", _env())
    assert gate.main(["ci_build_needed.py", "push", "refs/heads/Omega", "0" * 40, _SHA]) == 0
    assert capsys.readouterr().out.split() == ["addon=true", "glue=true", "plugins=true", "unit=true"]


def test_the_workflow_hands_the_decide_step_what_the_api_check_needs():
    workflow = (REPO_ROOT / ".github" / "workflows" / "build.yml").read_text(encoding="utf-8")
    step = workflow[workflow.index("id: decide") :]
    step = step[: step.index("\n\n")]
    for name in ("CI_API_URL", "CI_REPOSITORY", "CI_TOKEN"):
        assert re.search(r"^\s+%s: \$\{\{ github\.[a-z_]+ \}\}$" % name, step, re.M), name
    assert re.search(r"^  actions: read$", workflow, re.M)


def test_every_job_has_a_time_limit():
    # Without one a stalled download holds the job until the runner's own limit (hours): three jobs once sat about 65
    # minutes each in a stalled clone, holding one of the Linux runner's slots and every run queued behind it.
    jobs = _jobs((REPO_ROOT / ".github" / "workflows" / "build.yml").read_text(encoding="utf-8"))
    assert len(jobs) >= 11
    missing = [name for name, text in jobs.items() if not re.search(r"^    timeout-minutes: [0-9]+$", text, re.M)]
    assert not missing, missing


def test_the_python_job_requires_ffmpeg_exactly_when_it_installs_it():
    # Installed without REQUIRE_FFMPEG, a broken ffmpeg would only skip the tests that guard the muxer fixes; required
    # without being installed, every docs-only run would fail.
    job = _jobs((REPO_ROOT / ".github" / "workflows" / "build.yml").read_text(encoding="utf-8"))["unit-tests-python"]
    assert re.search(r"^    needs: changes$", job, re.M)
    install = job[job.index("- name: Install ffmpeg") :]
    install = install[: install.index("\n\n")]
    condition = "needs.changes.outputs.plugins != 'false'"
    assert re.search(r"^        if: %s$" % re.escape(condition), install, re.M)
    assert re.search(r"^          REQUIRE_FFMPEG: \$\{\{ %s && '1' \|\| '' \}\}$" % re.escape(condition), job, re.M)


def _files_the_catch2_suite_reads():
    """tests/CMakeLists.txt, the sources it names and every file they include, transitively ("..." and <...> includes
    that resolve beside the including file, in src/ or in tests/)."""
    cmake = REPO_ROOT / "tests" / "CMakeLists.txt"
    text = re.sub(r"#[^\n]*", "", cmake.read_text(encoding="utf-8"))
    named = re.findall(r"\$\{DISPATCHARR_SRC_DIR\}/([A-Za-z0-9_]+\.(?:cpp|h))", text)
    named = [REPO_ROOT / "src" / n for n in named]
    named += [REPO_ROOT / "tests" / n for n in re.findall(r"(?<![/\w])(test_[A-Za-z0-9_]+\.cpp)", text)]
    assert len(named) > 40, "found too few sources in tests/CMakeLists.txt; has its shape changed?"
    seen, todo = {cmake}, list(named)
    while todo:
        f = todo.pop()
        if f in seen:
            continue
        assert f.is_file(), f"tests/CMakeLists.txt names {f.relative_to(REPO_ROOT)}, which does not exist"
        seen.add(f)
        for inc in re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', f.read_text(encoding="utf-8"), re.M):
            for base in (f.parent, REPO_ROOT / "src", REPO_ROOT / "tests"):
                if (base / inc).is_file():
                    todo.append((base / inc).resolve())
                    break
    return {str(f.relative_to(REPO_ROOT)) for f in seen}


def test_every_file_the_catch2_suite_reads_triggers_the_unit_jobs():
    # The `unit` group leaves out the src/ and tests/ files the suite never reads. A test that starts including
    # PVRDispatcharr.h, or a new source line in tests/CMakeLists.txt, would make one of them part of the suite while a
    # push changing only it still skipped the four jobs: this fails first.
    reads = _files_the_catch2_suite_reads()
    tracked = (
        subprocess.run(["git", "-C", str(REPO_ROOT), "ls-files", "-z", "src", "tests"], capture_output=True, check=True)
        .stdout.decode("utf-8", errors="surrogateescape")
        .split("\0")
    )
    tracked = [f for f in tracked if f]
    assert "src/TimeUtil.h" in reads and "tests/test_time_util.cpp" in reads
    missed = sorted(f for f in reads if not gate.needs(gate.UNIT_RELEVANT, [f]))
    assert not missed, f"the Catch2 suite reads these, but a push changing only them skips its jobs: {missed}"
    # And the narrowing is exactly what the gate's comment says: nothing else in src/ or tests/ goes unread.
    unread = sorted(f for f in tracked if f not in reads and not f.startswith("tests/glue/"))
    assert unread == [
        "src/DispatcharrClient.cpp",
        "src/DispatcharrClient.h",
        "src/PVRDispatcharr.cpp",
        "src/PVRDispatcharr.h",
        "src/addon.cpp",
    ]


def test_glue_harness_is_listed_before_the_catch2_jobs():
    # Jobs that become ready together start in the order build.yml lists them, and glue-harness is the longest Linux
    # job: listed fifth it ended every full run at about +380 s, listed before the four Catch2 jobs at +323 s.
    names = list(_jobs((REPO_ROOT / ".github" / "workflows" / "build.yml").read_text(encoding="utf-8")))
    catch2 = ["unit-tests", "unit-tests-32bit", "unit-tests-sanitized", "unit-tests-tsan"]
    assert all(names.index("glue-harness") < names.index(job) for job in catch2), names
