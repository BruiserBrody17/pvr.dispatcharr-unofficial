"""Decides whether CI's compile-and-package jobs and C++ unit-test jobs have anything to do: `addon` for build-unix and
build-windows, `glue` for glue-harness, `plugins` for package-dispatcharr-plugins, `unit` for the four Catch2 jobs
(unit-tests, unit-tests-32bit, unit-tests-sanitized, unit-tests-tsan).

A push that touches only docs, packaging, the changelog or tools that no build step runs cannot change what those jobs
produce or test, and the Windows leg is the slowest. Lint and unit-tests-python still run on every push: the
cross-file checks under tools/tests (version sync, doc citations, pins) catch a "docs only" commit that was not.

A push to a branch whose head commit already passed a run of a pull request into that branch, from this repository,
says false for every group: a port is fast-forwarded onto its branch after its pull request's run, and the push run
would test the same commit again. It asks
the forge's API (CI_API_URL, CI_REPOSITORY and CI_TOKEN from the environment); any doubt there (no token, an HTTP
error, a reply it cannot read) leaves the answer to the path lists.

Prints `addon=<bool>`, `glue=<bool>`, `plugins=<bool>` and `unit=<bool>` (the form $GITHUB_OUTPUT wants). When in
doubt it says true: a tag, a manual run, a base commit it cannot see (a force-push, a new branch) or a failing
`git diff` all build.

usage: ci_build_needed.py <event> <ref> <base-sha> <head-sha>
"""

import json
import os
import re
import subprocess
import sys
import urllib.error
import urllib.request

# What every gated job reads: the workflow itself, the tools its steps call (this one, the zip tools and
# the apt install), and what decides the checkout's own bytes (.gitattributes: line endings on the Windows build;
# .gitmodules).
_ALWAYS = (
    r"\.github/workflows/|\.gitattributes$|\.gitmodules$"
    r"|tools/(normalize_zip|check_release_zip|ci_build_needed|zip_plugins)\.py$|tools/ci_apt_install\.sh$"
)

# What the two platform builds read: the addon's source and metadata, the top-level CMakeLists.txt and any CMake module
# beside it (CMakeLists.txt puts the root on CMAKE_MODULE_PATH, so a root FindCURL.cmake would replace CMake's own) and
# the root depends/ folder (Kodi's addon build harness reads <addon source>/depends for an addon's own dependencies;
# none exists yet), and the stand-in libcurl the Linux build links against (tools/make_curl_link_stub.py). Not tests/ or
# dispatcharr-plugin/: neither is part of the addon's build.
ADDON_RELEVANT = re.compile(
    r"^(src/|depends/|pvr\.dispatcharr-unofficial/|CMakeLists\.txt$|[^/]+\.cmake$|tools/make_curl_link_stub\.py$|"
    + _ALWAYS
    + ")"
)

# What glue-harness reads: the addon's source, the harness, and the Catch2 suite's CMakeLists.txt, which the job
# configures to fetch the header-only dependencies (and which names every test file, so it fails on a missing one).
GLUE_RELEVANT = re.compile(r"^(src/|tests/glue/|tests/CMakeLists\.txt$|" + _ALWAYS + ")")

# What package-dispatcharr-plugins reads: the plugin directories it zips, and the same workflow, tools and attributes.
PLUGINS_RELEVANT = re.compile(r"^(dispatcharr-plugin/|" + _ALWAYS + ")")

# What the four Catch2 jobs read: tests/CMakeLists.txt is a standalone project that compiles tests/*.cpp and the pure
# modules of src/ and fetches its header-only dependencies itself; no test opens a file elsewhere in the repository.
# Plus the shard runner three of the jobs run the binary through. Less the files the suite never compiles or includes,
# directly or through another header: the two Kodi-facing classes, the addon's entry point and the glue harness (14 of
# the 74 commits since 2026-10-20 that ran the four jobs changed only those; test_ci_build_needed.py computes what the
# suite reads from tests/CMakeLists.txt and the includes, and fails if one of these becomes part of it).
UNIT_UNREAD = r"src/(DispatcharrClient|PVRDispatcharr)\.(cpp|h)$|src/addon\.cpp$|tests/glue/"
UNIT_RELEVANT = re.compile(r"^(?!" + UNIT_UNREAD + r")(src/|tests/|tools/run_catch2_shards\.py$|" + _ALWAYS + ")")

JOB_GROUPS = (
    ("addon", ADDON_RELEVANT),
    ("glue", GLUE_RELEVANT),
    ("plugins", PLUGINS_RELEVANT),
    ("unit", UNIT_RELEVANT),
)


def needs(relevant, changed_files):
    return any(relevant.match(path) for path in changed_files)


def changed_files(event, ref, base, head, run_git=None):
    """The files the push changed, or None when that cannot be told (every job then runs)."""
    if event not in ("push", "pull_request") or ref.startswith("refs/tags/"):
        return None
    if not base or not head or set(base) == {"0"}:
        return None
    run_git = run_git or _git
    try:
        # --no-renames: with rename detection a file moved out of a build path is listed only under its new name, so
        # `git mv src/Foo.cpp docs/` would skip the very jobs that fail without it. core.quotepath=off and -z: git
        # otherwise C-quotes a name holding a non-ASCII byte, a quote, a backslash or a control character
        # (`"src/\303\274.cpp"`), and the leading quote kept the start-anchored patterns from matching it.
        output = run_git(["-c", "core.quotepath=off", "diff", "-z", "--name-only", "--no-renames", base, head])
    except (subprocess.CalledProcessError, OSError):
        return None
    return [name for name in output.split("\0") if name]


def group_needed(relevant, files):
    """True when the jobs the pattern `relevant` stands for should run; `files` None (unclear) builds everything."""
    return True if files is None else needs(relevant, files)


def decide(event, ref, base, head, relevant, run_git=None):
    """True when the jobs the pattern `relevant` stands for should run."""
    return group_needed(relevant, changed_files(event, ref, base, head, run_git))


def _same_repository_pull_request_into(pull_requests, branch):
    """True when one of a run's `pull_requests` targets `branch` from a branch of the same repository.

    A fork's pull request skips build-windows by design and still concludes success, and one based on another feature
    branch diffed only the top of the stack, so neither stands in for the push run. Both forges list
    `pull_requests[].base.ref` and `.head.repo.id`/`.base.repo.id` (GitHub leaves the list empty for a fork's pull
    request); a run without them does not count."""
    if not isinstance(pull_requests, list):
        return False
    for pr in pull_requests:
        if not isinstance(pr, dict):
            continue
        base, head = pr.get("base"), pr.get("head")
        if not (isinstance(base, dict) and isinstance(head, dict)) or base.get("ref") != branch:
            continue
        base_repo, head_repo = base.get("repo"), head.get("repo")
        if isinstance(base_repo, dict) and isinstance(head_repo, dict):
            base_id, head_id = base_repo.get("id"), head_repo.get("id")
            if base_id is not None and base_id == head_id:
                return True
    return False


def passed_pull_request_run(runs, sha, branch):
    """True when one of `runs` (the runs API's `workflow_runs`) is a finished, successful run of `sha` for a pull
    request into `branch` from this repository.

    Only such a run counts: it diffed the same base the fast-forward push does (the push can only fast-forward when
    its branch has not moved past the pull request's base) and ran every job, so its decisions were the same."""
    return any(
        isinstance(run, dict)
        and run.get("head_sha") == sha
        and run.get("event") == "pull_request"
        and run.get("status") == "completed"
        and run.get("conclusion") == "success"
        and _same_repository_pull_request_into(run.get("pull_requests"), branch)
        for run in runs
    )


def fetch_runs(api_url, repository, sha, token, opener=None):
    """The runs the API lists for commit `sha`, or None when it cannot be told."""
    if not (api_url and repository and token) or not re.fullmatch(r"[0-9a-f]{40}", sha):
        return None
    request = urllib.request.Request(
        "%s/repos/%s/actions/runs?head_sha=%s" % (api_url.rstrip("/"), repository, sha),
        headers={"Authorization": "token " + token, "Accept": "application/json"},
    )
    try:
        with (opener or urllib.request.urlopen)(request, timeout=15) as response:
            runs = json.load(response).get("workflow_runs")
    except urllib.error.HTTPError as error:
        # The status only: the reply of a refused token is no business of the log.
        print("runs API answered %d; deciding by paths" % error.code, file=sys.stderr)
        return None
    except (OSError, ValueError, AttributeError) as error:
        print("runs API unreadable (%s); deciding by paths" % type(error).__name__, file=sys.stderr)
        return None
    return runs if isinstance(runs, list) else None


def already_tested(event, ref, head, environ, fetch=None):
    """True when this is a branch push whose head commit already passed a pull-request run."""
    if event != "push" or not ref.startswith("refs/heads/"):
        return False
    runs = (fetch or fetch_runs)(environ.get("CI_API_URL"), environ.get("CI_REPOSITORY"), head, environ.get("CI_TOKEN"))
    return runs is not None and passed_pull_request_run(runs, head, ref[len("refs/heads/") :])


def _git(args):
    # A name need not be UTF-8; surrogateescape keeps its bytes rather than raising, since only the ASCII prefix is
    # matched.
    output = subprocess.run(["git", *args], check=True, capture_output=True).stdout
    return output.decode("utf-8", errors="surrogateescape")


def main(argv):
    if len(argv) != 5:
        print(__doc__, file=sys.stderr)
        return 2
    event, ref, base, head = argv[1:]
    files = changed_files(event, ref, base, head)
    if files is not None and already_tested(event, ref, head, os.environ):
        print("%s already passed a pull-request run; skipping" % head, file=sys.stderr)
        files = []
    for name, relevant in JOB_GROUPS:
        print("%s=%s" % (name, "true" if group_needed(relevant, files) else "false"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
