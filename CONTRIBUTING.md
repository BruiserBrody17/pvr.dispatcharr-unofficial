# Contributing to pvr.dispatcharr-unofficial

Thanks for looking at this. A few things worth knowing before you open
a PR -- this project is pre-1.0, single-maintainer, and has only a
narrow automated test suite, all of which shape how contributions get
handled here.

## Before you start

- **The automated test suite is narrow, on both sides.**
  - **C++** (`tests/`, Catch2, CI's `unit-tests` jobs): the pure helpers pulled out of
    `DispatcharrClient`/`PVRDispatcharr` (the parsers, the time and zone arithmetic, the staleness, backoff and retry
    decisions, the response classifiers, ...) and `WebSocketClient` against a local server. `tests/CMakeLists.txt` lists
    every module. The addon's actual PVR API surface and HTTP handling aren't covered by Catch2.
  - **Python** (pytest, CI's `unit-tests-python`): `dispatcharr-plugin/{recording_edl,timeshift_buffer}/tests/` cover
    each plugin's pure/filesystem logic and its `Plugin.run()` dispatch, with the Redis/Django calls `monkeypatch`ed (the
    real Redis client and Django ORM calls stay untested). `tools/tests/` covers the release gate, the zip tools, the
    doc-citation checker, the smoke harness's pure helpers, the CI path filter, and cross-file consistency checks (version
    sync, settings ids, dependency pins, the time zone table).
  - **Glue** (`tests/glue/`, CI's `glue-harness`): the real `DispatcharrClient`/`PVRDispatcharr` code against a fake
    Dispatcharr outside Kodi. CI runs its standard scenarios; the TSan variant and the longer fault runs are by hand (see
    its README), worth doing after touching the stream, auth or shared-curl paths.
  - **Everything else is manual**: smoke-testing against a real Dispatcharr instance and a real (or emulated) Kodi
    install. If your change touches behavior beyond what's covered, you'll need a Dispatcharr instance you control, plus
    Kodi on at least one platform. If you can't test a change end-to-end, say so plainly in the PR rather than asserting
    it works. New pure logic gets its test in the same change.
- **The addon can't be built standalone.** It builds through Kodi's own
  binary-addon build harness. Full, previously-verified build steps for
  Windows/macOS/Linux/CoreELEC are in [docs/BUILDING.md](docs/BUILDING.md)
  -- start there rather than guessing at commands. The C++ unit test
  suite is a separate, plain CMake project (`tests/CMakeLists.txt`) that
  doesn't need any of that -- see its own comment.
- **CI only covers part of this.** `.github/workflows/build.yml`
  compiles the addon on Windows/Linux (a PR from a fork skips the Windows build; it runs once the change lands),
  packages the two plugins as zips, and runs the unit test suites (`unit-tests`, plus its 32-bit,
  AddressSanitizer/UBSan and ThreadSanitizer variants, for C++; `unit-tests-python` for the plugins) and the glue harness (`glue-harness`: the real client
  code against a fake Dispatcharr) -- it doesn't build or test the
  CoreELEC package, macOS or Android (built by hand instead, see
  [docs/BUILDING.md](docs/BUILDING.md)), and runs nothing against a real
  Dispatcharr or Kodi. Green CI means "it compiles, lints, and
  doesn't regress the tested pieces," not "it works."

## Where things live

- `src/` -- the addon's C++ source.
- `pvr.dispatcharr-unofficial/` -- addon metadata Kodi actually loads
  (`addon.xml.in`, `resources/settings.xml`, the language file).
- `dispatcharr-plugin/timeshift_buffer/`, `dispatcharr-plugin/recording_edl/`
  -- the two server-side Python plugins, independent of the addon and
  of each other. Each has its own README.
- `kodi-repository/` -- the Kodi repository addon users install the addon and its updates from.
- `tests/` -- the C++ unit tests (Catch2) and, in `tests/glue/`, the harness that drives the real client code against
  a fake Dispatcharr.
- `tools/` -- the project's own Python tooling (the release gate, the zip tools, the doc-reference checker), with its
  tests in `tools/tests/`.
- `docs/` -- engineering history for this project: root causes, things
  confirmed live against a real Dispatcharr instance, approaches tried
  and reverted. Written for people working on the code, not end users
  -- if you're looking for how to *use* the addon, see
  [README.md](README.md) instead.
- `docs/OPEN_ITEMS.md` -- the running punch-list of known gaps and
  in-progress investigations. Worth checking before starting something
  substantial, in case it's already tracked; `docs/CLOSED_ITEMS.md` holds
  what was fixed or ruled out, and why.

## Writing your change

- **Format before you push.** `clang-format -i src/*.cpp src/*.h tests/*.cpp tests/glue/*.cpp`
  for C++, `ruff format dispatcharr-plugin/ tools/ tests/glue/` for Python. `ruff check
  dispatcharr-plugin/ tools/ tests/glue/` catches some real bugs too (unused variables,
  etc.), not just style -- run it. If you touch a shell script, run `shellcheck` on it. CI's lint job checks the C++ of
  `src/`, `tests/` and `tests/glue/`, the Python folders (the two plugins, `tools/` and the Python of the `tests/glue/`
  harness) and every tracked `*.sh`, with the versions pinned in `tools/requirements-lint.txt`
  (`pip install -r tools/requirements-lint.txt` gets you the same ones), and runs the doc-reference check below.
- **Renaming or removing a function, setting or CI step? Grep `docs/` and `CHANGELOG.md` for it.** The docs cite exact
  names; `python3 tools/check_doc_refs.py` (part of CI's lint job) fails on a reference that no longer resolves, and
  nothing catches a description that has merely gone stale.
- **If you touch anything under `src/` other than `PVRDispatcharr`,
  `DispatcharrClient` and `addon.cpp` (the parts that need Kodi's SDK or a
  real server), or add new Kodi-independent C++ pure-logic code, run the C++
  unit test suite**
  before pushing (needs libcurl's dev headers, e.g. `libcurl4-openssl-dev`
  on Debian/Ubuntu, for `UrlEncode`'s own test):
  `cmake -S tests -B build-tests && cmake --build build-tests && ctest
  --test-dir build-tests --output-on-failure`. Add test cases for new
  behavior rather than just confirming existing ones still pass.
- **If you touch anything under `dispatcharr-plugin/` or `tools/`, `settings.xml` or `strings.po`, or a version
  location (`addon.xml.in`, `package.mk`, a plugin's `plugin.json`/`plugin.py`), run the pytest suite**
  before pushing: `pip install -r dispatcharr-plugin/requirements-dev.txt
  && pytest` (picks up both `dispatcharr-plugin/` and `tools/`, see
  `pyproject.toml`'s own `testpaths`); `tools/tests/`'s cross-file checks fail on settings ids or versions out of sync.
  Add test cases for new behavior rather than just confirming existing ones still pass.
- **Comments explain WHY, not WHAT.** Document non-obvious constraints,
  something you confirmed live, or a workaround for a specific bug --
  not a restatement of what the next line obviously does.
- **If you confirmed something against a real Dispatcharr instance,
  say so specifically** -- a real endpoint response, a real device
  test, the actual result. Dispatcharr's own API has changed shape
  across releases, so "I checked the real behavior" is much more
  useful here than "this should work per the docs."
- **Never include a real hostname, IP address, account username, or
  similar identifying detail** in code, comments, docs, commit
  messages, or the PR description itself -- including your own, and
  including anything from your own test instance's logs or output you
  might paste in as evidence. If you're documenting a real channel or
  programme name from your own setup, genericize it the way this
  project's own docs already do elsewhere (e.g. "Channel A"). This
  isn't a formality: getting this wrong after the fact means a git
  history rewrite, not just an edit.
- **Your own time zone is your call.** Nothing here asks you to hide it
  (a zone name, a UTC offset, a local time beside UTC in a log you
  paste). If you would rather keep it private, keep it out of what you
  write, and know that every git commit also records its author's and
  committer's UTC offset, whatever the commit says. `export TZ=UTC0` in
  the shell you commit from records `+0000` instead, including for an
  amend, rebase or cherry-pick, which re-stamp the committer date. Your
  PR branch's commits stay visible on the PR itself; the squash commit
  that lands is the maintainer's.
- **Explain what you changed and why in the PR description**, including
  how you tested it (or that you couldn't, and why). The PR template asks for both. This project's own
  commit history favors a real explanation over a one-line summary --
  a short PR that just says "fixes bug" with no context is much harder
  to review with only a narrow test suite backing it up.
- Don't worry about crafting a clean commit history on your own
  branch -- accepted PRs get squash-merged into one commit, so your
  branch's intermediate commits don't end up in the release branch's history
  either way. Open the PR against the branch for your Kodi version: `Omega` for Kodi 21, `Piers` for Kodi 22
  (see the `Piers` branch's `docs/BRANCHES.md`); the maintainer ports a fix to the other when it applies to both.

## Versioning

The addon, each of the two plugins and the Kodi repository addon version independently (see
[CHANGELOG.md](CHANGELOG.md) for the pattern). You don't need to bump a
version yourself as part of a PR -- the maintainer handles that at
merge/release time. If you do want to include one, see `CLAUDE.md`'s
versioning bullets for the exact mechanics (there are a few
easy-to-miss spots per piece).

## What happens after you open a PR

Every external PR gets an actual manual review before merging -- never
auto-merged just because CI is green. With only narrow unit test
suites on both sides, passing CI proves the change compiles, formats
cleanly, and doesn't regress the unit-tested pieces -- not that a
change to the untested majority of this codebase (the addon's actual
PVR/HTTP logic, either plugin's Redis/Django-touching code) is correct,
so a real read-through matters more here than on a project with full
test coverage. This is a
single-maintainer project,
so review may take a while; that's not a signal your PR was rejected.

An accepted change is applied as a single squash commit that credits you as
co-author. Your PR will then be closed with a link to that commit rather than
shown as "merged", and your original commits won't appear in the history; that
is how every change lands here, not a judgement on yours.

## Code of conduct

Everyone taking part here is expected to follow [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) (the Contributor Covenant).
It says how to report a problem privately.

## Reporting a security issue

Don't open a public issue for a security report -- see
[SECURITY.md](SECURITY.md) for how to report privately instead.

## License

Contributions are made under this project's license,
GPL-2.0-or-later.
