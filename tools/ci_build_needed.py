"""Decides whether CI's compile-and-package jobs and C++ unit-test jobs have anything to do: `addon` for build-unix and
build-windows, `glue` for glue-harness, `plugins` for package-dispatcharr-plugins, `unit` for the four Catch2 jobs
(unit-tests, unit-tests-32bit, unit-tests-sanitized, unit-tests-tsan).

A push that touches only docs, packaging, the changelog or tools that no build step runs cannot change what those jobs
produce or test, and the Windows leg is the slowest. Lint and unit-tests-python still run on every push: the
cross-file checks under tools/tests (version sync, doc citations, pins) catch a "docs only" commit that was not.

Prints `addon=<bool>`, `glue=<bool>`, `plugins=<bool>` and `unit=<bool>` (the form $GITHUB_OUTPUT wants). When in
doubt it says true: a tag, a manual run, a base commit it cannot see (a force-push, a new branch) or a failing
`git diff` all build.

usage: ci_build_needed.py <event> <ref> <base-sha> <head-sha>
"""

import re
import subprocess
import sys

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
# none exists yet). Not tests/ or dispatcharr-plugin/: neither is part of the addon's build.
ADDON_RELEVANT = re.compile(
    r"^(src/|depends/|pvr\.dispatcharr-unofficial/|CMakeLists\.txt$|[^/]+\.cmake$|" + _ALWAYS + ")"
)

# What glue-harness reads: the addon's source, the harness, and the Catch2 suite's CMakeLists.txt, which the job
# configures to fetch the header-only dependencies (and which names every test file, so it fails on a missing one).
GLUE_RELEVANT = re.compile(r"^(src/|tests/glue/|tests/CMakeLists\.txt$|" + _ALWAYS + ")")

# What package-dispatcharr-plugins reads: the plugin directories it zips, and the same workflow, tools and attributes.
PLUGINS_RELEVANT = re.compile(r"^(dispatcharr-plugin/|" + _ALWAYS + ")")

# What the four Catch2 jobs read: tests/CMakeLists.txt is a standalone project that compiles tests/*.cpp and the pure
# modules of src/ and fetches its header-only dependencies itself; no test opens a file elsewhere in the repository.
# All of tests/, glue included, to keep the list simple: a glue-only push rarely comes alone.
UNIT_RELEVANT = re.compile(r"^(src/|tests/|" + _ALWAYS + ")")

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


def decide(event, ref, base, head, relevant, run_git=None):
    """True when the jobs the pattern `relevant` stands for should run."""
    files = changed_files(event, ref, base, head, run_git)
    return True if files is None else needs(relevant, files)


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
    for name, relevant in JOB_GROUPS:
        print("%s=%s" % (name, "true" if files is None or needs(relevant, files) else "false"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
