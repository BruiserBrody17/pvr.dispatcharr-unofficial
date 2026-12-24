# Building pvr.dispatcharr-unofficial

Kodi binary addons aren't built standalone in the usual CMake sense --
they're built through Kodi's own addon build harness so the resulting
`.so`/`.dll`/`.dylib` links against exactly the right Kodi ABI. This repo's
`CMakeLists.txt` supplies the addon side of that (`find_package(Kodi
REQUIRED)` + `build_addon(...)`); the harness lives in Kodi's own source
tree at `tools/depends/target/binary-addons`.

The build needs network access (to clone Kodi, fetch nlohmann/json and
pugixml via CMake's `FetchContent`, and pull system libcurl). The GitHub
Actions workflow in `.github/workflows/build.yml` automates the Windows/Linux
steps below on every tag and on every push that changes something the build
reads (`tools/ci_build_needed.py`) -- macOS is
deliberately not part of that automation; see its own note in the
"Linux / macOS (x86_64)" section below for why, and how to build/release
it by hand instead.

## Which CI jobs run

The compile-and-package jobs and the four C++ unit-test jobs run only when something they read changed
(`tools/ci_build_needed.py`, tested; one answer each for `build-unix`/`build-windows`, `glue-harness`,
`package-dispatcharr-plugins` and the C++ unit jobs; a tag, a manual run or anything unclear builds everything). `lint`
and `unit-tests-python` run on every push, since the latter's cross-file checks catch a docs-only commit that was not.
A branch push of a commit whose pull-request run passed (a fast-forwarded port) skips the gated jobs (`lint` and
`unit-tests-python` still run), and a newer push to a pull request cancels its older run.

## Which Kodi, which branch

**`Omega` builds against Kodi 21 and `Piers` against Kodi 22**; the branch model, versions and tags are in
[BRANCHES.md](BRANCHES.md). The sections below were written and verified live against Kodi 21 (`Omega`); on `Piers` they
have been run against the Kodi commit `KODI_COMMIT` pins (`22.0rc1-Piers`) by CI on Linux and Windows and by hand on
macOS, both Android ABIs and CoreELEC (2026-10-15/16), and the hand-built zips were run on a device on 2026-10-16
(`docs/MANUAL_TESTING.md`). The Windows generator / dependency layout for Kodi 22 is the one
`.github/workflows/build.yml` uses. What differs, from Kodi's own documentation at that commit and from those builds
(each is spelled out in its section below):

- **Android:** NDK `28.2.13676358` (Kodi 21: `21.4.7075529`), `platforms;android-37.0` (`android-34`) and
  `build-tools;37.0.0` (`33.0.1`), and Kodi's default NDK API level is 24, so the per-ABI directories are
  `...-android-24-debug`, not `-21-debug`. Kodi 22's dependency build no longer builds libcurl, which the addon needs, so
  it is built by hand, and it is built with brotli. See "Android" below.
- **CoreELEC:** the `coreelec-22` branch (tag `22.0-Piers_rc1`) instead of `coreelec-21`, device `Amlogic-no` and a real
  64-bit userland (`ARCH=aarch64`), so the zip is `...-coreelec-aarch64.zip`. See "CoreELEC" below.
- **The built `addon.xml`** declares `kodi.binary.global.main` 2.0.3 and the PVR instance API 9.2.0 (it is generated from
  the Kodi tree; `addon.xml.in` hard-codes neither). Confirmed on the macOS, both Android and the CoreELEC builds.

## Linux / macOS (x86_64)

1. Clone a Kodi source tree matching your target Kodi major version, using the
   same branch name as this addon's branch you build (`Omega` for Kodi 21.x,
   `Piers` for Kodi 22):
   ```bash
   git clone --branch Omega --depth 1 https://github.com/xbmc/xbmc.git kodi-source   # Kodi 21
   git clone --branch Piers --depth 1 https://github.com/xbmc/xbmc.git kodi-source   # Kodi 22
   ```
   (CI does not track the branch: `KODI_COMMIT` in `.github/workflows/build.yml` names the exact Kodi
   commit every job builds, so a release build never picks up whatever Kodi pushed that day. To
   reproduce a CI build exactly, check that commit out instead.)
2. Clone this addon's branch for the same Kodi release next to it (any path):
   ```bash
   git clone --branch Piers https://github.com/BruiserBrody17/pvr.dispatcharr-unofficial.git addons/pvr.dispatcharr-unofficial   # or Omega
   ```
3. Register the addon with the harness. `pvr.dispatcharr-unofficial` isn't in Kodi's
   official addon manifests, so `ADDON_SRC_PREFIX` alone won't find it --
   the harness needs an explicit definition file pointing at the local
   checkout via a `file://` URL:
   ```bash
   mkdir -p addon-defs/pvr.dispatcharr-unofficial
   echo "pvr.dispatcharr-unofficial file://$(pwd)/addons/pvr.dispatcharr-unofficial" \
     > addon-defs/pvr.dispatcharr-unofficial/pvr.dispatcharr-unofficial.txt
   ```
4. Run the addon build harness. `PREFIX` is required even for a native
   (non-cross-compiling) build -- point it at any writable install
   destination:
   ```bash
   cd kodi-source
   make -j$(nproc) -C tools/depends/target/binary-addons \
     ADDONS="pvr.dispatcharr-unofficial" \
     ADDONS_DEFINITION_DIR="$(pwd)/../addon-defs" \
     PREFIX="$(pwd)/../install" \
     EXTRA_CMAKE_ARGS="-DPACKAGE_ZIP=ON" \
     PACKAGE=1
   ```
   On macOS, this same `make` invocation works from a shell with Xcode
   command line tools installed; see the next section for Windows, which
   doesn't have `make` and needs a couple of extra dependency steps.

   **Building again in a tree that has built this addon before (an update,
   or a run that failed partway)? Clear the stale build state first: see
   "Rebuilding after an update" below step 5.** Otherwise `make` prints
   `make: Nothing to be done for 'all'` and leaves the old binary in place.
5. `-DPACKAGE_DIR` looks like it should redirect where CPack writes the
   zip, but doesn't actually take effect for this harness (confirmed:
   verified against a real run, CPack still wrote it deep inside the
   addon's own ExternalProject build tree regardless of that flag) --
   `PACKAGE_ZIP=ON` alone is what makes CPack build it at all, so find it
   afterward instead of trusting `PACKAGE_DIR`:
   ```bash
   find tools/depends/target/binary-addons -name 'addon-pvr.dispatcharr-unofficial-*.zip'
   ```
   That zip (named e.g. `addon-pvr.dispatcharr-unofficial-0.1.0-osx-arm64.zip`) is
   what you install via Kodi's
   "install from zip file" option; a released one also reaches users through the project's Kodi repository
   (see the "Distribution: the Kodi repository" section below).

**Linux: a build linked against Debian's or Ubuntu's libcurl loads only where libcurl defines `CURL_OPENSSL_4`.** Debian
builds libcurl with versioned symbols, so the library records a need for that version, and a libcurl without it
(LibreELEC 13's, which defines only its base version, as CoreELEC 22's does) makes Kodi refuse the addon: `version
'CURL_OPENSSL_4' not found` (GitHub issue #4). That is fine for a build you run on the machine that built it. The
release zip is linked against an unversioned stand-in instead, which is what `build-unix` does: build it, then put it
on CMake's library search path for step 4 (`find_library` reads `CMAKE_LIBRARY_PATH` from the environment before
pkg-config's hints, and the harness passes the environment through):
```bash
python3 addons/pvr.dispatcharr-unofficial/tools/make_curl_link_stub.py "$(cc -print-file-name=libcurl.so)" "$(pwd)/curl-stub"
export CMAKE_LIBRARY_PATH="$(pwd)/curl-stub"
```
The headers are still the real libcurl's; only the link changes, and the stand-in is never shipped. `readelf -V` on the
built `.so` should list no `libcurl.so.4` under "Version needs", and the release gate (`tools/check_release_zip.py`)
fails a `-linux.zip` that has one. The library still needs glibc 2.38 and GCC 13's `libstdc++` (`GLIBC_2.38`,
`GLIBCXX_3.4.31`) when built on Ubuntu 24.04.

### Rebuilding after an update

If the build tree has built this addon before, `make` finishes at once with
`make: Nothing to be done for 'all'` and the old zip stays as it was. The harness keeps two kinds of
state that tell it the work is done, and with `ADDONS_DEFINITION_DIR` pointing at a `file://` path (a
live local checkout, not a version-pinned tarball URL the way CoreELEC's `package.mk` works) nothing
tells it the addon's source changed: the URL is the same every time, and a version bump does not
change that. Remove both, from the `kodi-source` checkout, and run the same `make` again:

```bash
rm -f tools/depends/target/binary-addons/.installed-native
rm -rf tools/depends/target/binary-addons/native/pvr.dispatcharr-unofficial-prefix
```

- Removing only one of the two still no-ops (confirmed live, 2026-09-09, rebuilding a persistent Linux
  build tree that was still at `0.9.0`): `.installed-native` is the outer marker, and the addon's own
  `ExternalProject` stamp files in `*-prefix/` are what the inner CMake target checks one layer below it.
- The same applies after a build that failed partway: the harness touches `.installed-native` even
  after a failed configure, so the next run skips reconfiguring.
- Update the addon checkout (`git pull` in the directory the definition file points at) before
  rebuilding; the harness builds whatever is there.
- Confirm the result with the `find` above: the new zip's name carries the new version. If it is still
  the old one, the state was not fully cleared.
- On Windows, which has no `.installed-native`, deleting the addon's own `<build-dir>/pvr.dispatcharr-unofficial-prefix/`
  directory is the equivalent (it forced a real reconfigure when the addon was renamed there).

**macOS is deliberately NOT part of CI, as of 2026-09-28 -- the same
"GitHub Actions job ... rejected" reasoning as the CoreELEC section below,
just a different underlying constraint.** A runner only picks up a queued job once it's actually online, and macOS hardware is not available as always-on infrastructure (a Windows runner was confirmed practical the same day, see
`.github/workflows/build.yml`'s own `build-windows` job and its comments).
Registering a persistent runner on an intermittently-online
device means either jobs queue indefinitely whenever it's offline, or the
machine stays running as a CI daemon full-time, which is not worth it. Build macOS manually per the steps above instead, whenever the hardware is available, and if
it's for a real tagged release, every release carries a macOS zip: build it from the tag's source,
then normalize and gate it with every other asset as "Release assets" below describes (the exact zip
filename depends on the Mac's own architecture -- `find tools/depends/target/binary-addons -name
'addon-pvr.dispatcharr-unofficial-*.zip'` from within the `kodi-source` checkout, per step 5 above, to
confirm the real name; a release expects `-osx-arm64`).

**Confirmed live on a real Linux install (0.4.0):** the steps
above work as documented -- gcc 14/cmake 3.31 from the distro's own repos
built it cleanly, no compatibility issues, once `libcurl-devel` was
installed (the one dependency not present by default). Kodi itself
wasn't packaged for that distribution release yet at the time (too new for the distribution's third-party repository); the official Kodi Flatpak (`flatpak install flathub
tv.kodi.Kodi`) worked as a real, officially-supported alternative --
confirmed the natively-built `.so` above loads and runs correctly inside
that Flatpak's sandboxed runtime with no ABI issues.

**A real, non-obvious gotcha if launching Kodi non-interactively (e.g.
over SSH) rather than from the desktop's own app launcher: Kodi's own
process crashed on startup** (`std::vector<...>::front() [CpuData]:
Assertion '!this->empty()' failed`, inside Kodi's own CPU-monitoring
code, before this addon was even instantiated) **when launched without
the logged-in session's actual display environment.** `ssh user@host
'flatpak run tv.kodi.Kodi'` doesn't inherit `WAYLAND_DISPLAY`/`DISPLAY`/
`DBUS_SESSION_BUS_ADDRESS` from the real graphical session at all --
confirmed fixed by pulling those from an already-running process that
*is* part of that session (e.g. `tr '\0' '\n' < /proc/<gnome-shell
pid>/environ`) and exporting them (along with `XDG_RUNTIME_DIR`) before
the `flatpak run` call. Once launched with the correct display
environment, Kodi ran completely stably -- this was an environmental
launch-context issue, not a bug in Kodi or this addon.

## Windows (x86_64)

Windows has no `make` and no system libcurl, so this doesn't go through
`tools/depends/target/binary-addons` -- instead it invokes the same
underlying `cmake/addons` project that Makefile wraps, directly, with the
Visual Studio generator. `.github/workflows/build.yml` automates all of
this; the steps below are what that workflow actually runs; every step here
was verified against a real build, not just written from Kodi's docs.

The `-G "Visual Studio ..."` generator string below must match whichever
Visual Studio version is actually installed -- CMake doesn't fall back to
whatever's present, it fails outright ("could not find any instance of
Visual Studio") if you name a version that isn't there. This has already
bitten CI once: GitHub's `windows-latest` runner moved to shipping only VS
2026 (`"Visual Studio 18 2026"`) with no VS2022 left on the image at all,
confirmed by running `vswhere -all -format json` in the workflow. A local
machine may well still have VS2022 (`"Visual Studio 17 2022"`) instead --
check what you actually have (Visual Studio Installer, or `vswhere -all`)
rather than assuming either one.

**Enable git's long-path support before cloning anything, or a deeply
nested dependency clone can fail outright.** `git config --global
core.longpaths true` (or `--system`, for CI). Confirmed live: CI's
`build-windows` job failed with a real `Filename too long` error cloning
`nlohmann-json` (a `FetchContent` dependency) -- some of that repo's own
historical test-report filenames are long enough that the *addon's own
build-directory path* nested above them (which embeds this addon's id)
pushed the combined path past Windows' 260-char `MAX_PATH`, and it got
12 characters worse twice over from the `pvr.dispatcharr` ->
`pvr.dispatcharr-unofficial` rename: once in the addon id itself
(appearing multiple times in the nested `<id>-prefix`/`<id>-build`
directory names CMake's `ExternalProject` generates), and again in the
GitHub repo name forming the root of CI's own checkout path
(`D:\a\<repo>\<repo>\...`). The exact same commit's CI run had passed
minutes earlier, before the repo got renamed -- the shorter
pre-rename checkout path was still just under the limit. A local build
can hit this too depending on how deep the workspace path already is;
this project's own `kodi-win-work` example workspace was only 7
characters under the limit for this exact file even before accounting
for the rename, so treat this as something to fix once globally on any
Windows build machine, not just a CI-specific patch.
Since 2026-11-28 nlohmann-json comes from its release archive, which
leaves out those test files, so that clone no longer exists; the
setting stays, as cheap insurance for the clones that remain (Kodi,
pugixml) and for an older tag built by hand.

1. Clone Kodi and this addon exactly as in steps 1-2 above (`Omega` for Kodi 21,
   `Piers` for Kodi 22, this repo checked out under `addons/pvr.dispatcharr-unofficial`),
   and register the addon exactly as in step 3.
2. Fetch curl and its own dependencies. Windows has no system libcurl, and
   the prebuilt curl Kodi's own dependency mirror serves needs OpenSSL and
   zlib to link against (confirmed by actually running this build -- curl's
   own `CURLConfig.cmake` pulls both in transitively). Point
   `ADDON_DEPENDS_PATH` at the *same* depends directory the main addon build
   will look in by default (`<BUILD_DIR>/depends`), so one `find_package`
   picks up both Kodi's own generated config and these. Use `https://`, not
   `http://` (fixed 2026-09-27, a 57th-pass audit, fixing a real, confirmed
   supply-chain-hardening gap found via a project-wide review, confirmed
   live against `mirrors.kodi.tv`): the plain-HTTP URL these were
   originally copied from (matching upstream Kodi's own docs at the time)
   redirects to an HTTPS mirror anyway, so the only effect of using
   `http://` is an unauthenticated first hop a network-position attacker
   could redirect elsewhere -- confirmed live that `https://` against the
   same host and path works identically (a 302 to an HTTPS mirror), so
   this costs nothing to fix. Also pass `-DCMAKE_TLS_VERIFY=ON` (added
   the very next, 58th, pass -- explicit from the 59th pass onward, not a
   fix, corrected 2026-09-27, a 59th-pass audit, fixing a real, confirmed
   factual error in the 58th-pass version of this same wording, found via
   a project-wide review, confirmed by directly reproducing the claim
   against both CMake 3.28 and a real, pip-installed CMake 4.4.3, plus
   CMake's own bundled documentation): the 58th-pass wording claimed
   CMake's own `ExternalProject_Add(URL ...)` -- what Kodi's own
   `add_internal()` (`cmake/addons/depends/windows/CMakeLists.txt`) uses
   for these three downloads -- "does NOT verify the peer's TLS
   certificate by default", reproduced only against a local CMake 3.28
   install. CMake's own `CMAKE_TLS_VERIFY.rst` documents that this
   default flipped to *on* in CMake 3.31 (confirmed by reproducing both
   sides: an unset default silently accepted a self-signed cert on 3.28,
   but correctly rejected the same cert with nothing set at all on
   4.4.3) -- and the `Visual Studio 18 2026` generator this same command
   already uses was only added in CMake 4.2 (confirmed against CMake's
   own `4.2.rst` release notes), so any environment able to run this
   exact command at all already has TLS verification on by default, with
   nothing further needed. This flag is kept anyway as an explicit pin,
   not a fix: it protects against the one real escape hatch that still
   exists on a verifying-by-default CMake -- the `CMAKE_TLS_VERIFY=0`
   environment variable, which a corporate network doing its own TLS
   interception might otherwise set to work around certificate errors
   (confirmed reproducible: an explicit `-D` at this same configure step
   overrides that environment variable either way, so if a corporate CA
   genuinely needs trusting here, `-DCMAKE_TLS_CAINFO=<path to that CA
   bundle>` is the correct escape hatch, not disabling verification) --
   rather than closing a real, currently-existing gap in this specific
   command:
   ```powershell
   $depends = "$pwd\build\build\depends"
   $prebuilt = "kodi-source\cmake\addons\depends\windows\prebuilt"
   $downloads = "$pwd\prebuilt-downloads"
   New-Item -ItemType Directory -Force -Path $downloads | Out-Null
   $archives = @(
     @{ id = "curl";    file = "curl-7.67.0-x64-v141-20200105.7z";    sha256 = "58106b42cbb3d6d951671e71e00703dd644b5b729cfd418b2ba08e4a02780145" },
     @{ id = "openssl"; file = "openssl-1.1.1q-x64-v142-20221017.7z"; sha256 = "d744eb075f7628156979cd8cb9545fb7c6cc567efe901a1de1ab9b103b85d4e7" },
     @{ id = "zlib";    file = "zlib-1.2.11-x64-v141-20200105.7z";    sha256 = "c596b93016d62f6bc85b38b2f18746c8382cf89b1a99c1c56f0d2bf51ecf54f1" }
   )
   foreach ($a in $archives) {
     $local = "$downloads\$($a.file)"
     $url = "https://mirrors.kodi.tv/build-deps/win32/$($a.file)"
     # mirrors.kodi.tv redirects to a random mirror, and not every mirror's certificate chains to a root Windows
     # trusts out of the box: retry, each attempt gets a new pick (the SHA256 check below still guards the file)
     for ($try = 1; ; $try++) {
       try { Invoke-WebRequest -Uri $url -OutFile $local; break }
       catch { if ($try -ge 5) { throw }; Start-Sleep -Seconds 3 }
     }
     $actual = (Get-FileHash -Algorithm SHA256 -Path $local).Hash.ToLowerInvariant()
     if ($actual -ne $a.sha256) { throw "SHA256 mismatch for $($a.file): expected $($a.sha256), got $actual" }
     $registered = $local.Replace('\', '/')   # forward slashes: a backslash is an invalid escape in Kodi's generated CMake script
     "$($a.id) $registered" | Out-File -Encoding ascii "$prebuilt\$($a.id).txt"
   }
   cmake -S kodi-source\cmake\addons\depends\windows -B deps-build -G "Visual Studio 18 2026" -A x64 "-DADDON_DEPENDS_PATH=$depends" -DCMAKE_TLS_VERIFY=ON
   cmake --build deps-build --config Release
   ```
   Each archive is downloaded and checked against a pinned SHA256 *before*
   Kodi's own `add_internal()` sees it, and the registration `.txt` then
   names the verified local file rather than the mirror URL (added
   2026-10-02, closing the "no integrity check" gap noted above: TLS
   verification does not cover a compromise of the legitimate mirror itself).
   `add_internal()` has no hash argument to hook into and patching Kodi's own
   source is out of scope, but it hands `URL` to `ExternalProject_Add`, which
   accepts a local path -- so the file that was verified is the file that is
   installed, with no second download for a compromised mirror to answer
   differently. The local path must contain no spaces (the registration file is
   split on them) and must use forward slashes (it is pasted into a generated
   CMake script as a quoted string, where `\g` and the like are invalid escapes --
   the first CI run of this step failed exactly that way). To move to a newer archive, change its name and hash
   together; `.github/workflows/build.yml` carries the same step.
   Then delete the three `.txt` files you just created. The main build's own
   generic dependency scan (`add_addon_depends`) also globs this same
   `prebuilt/` directory, and having both declare a same-named CMake target
   is a hard configure error -- the files have done their job once the real
   `.lib`/`.dll` files are sitting in `$depends`.
3. Configure and build the addon itself. Quote every `-D` argument as one
   token (`"-DFOO=bar"`, not `-DFOO=bar` split across a line continuation) --
   PowerShell's backtick line continuation can otherwise truncate a value at
   the first `.` it contains, which silently turns `pvr.dispatcharr-unofficial` into
   just `pvr`:
   ```powershell
   cmake -S kodi-source\cmake\addons -B build -G "Visual Studio 18 2026" -A x64 `
     "-DADDONS_TO_BUILD=pvr.dispatcharr-unofficial" `
     "-DADDONS_DEFINITION_DIR=$pwd\addon-defs" `
     "-DCMAKE_INSTALL_PREFIX=$pwd\install" `
     "-DPACKAGE_ZIP=ON" `
     "-DPACKAGE_DIR=$pwd\dist" `
     "-DBUILD_DIR=$pwd\build\build"
   $env:CL = "/MP"   # optional: compile on every core (CI does; same objects, about two minutes faster)
   cmake --build build --config Release --target package-pvr.dispatcharr-unofficial
   ```
   Don't pass a custom `-DCMAKE_PREFIX_PATH` here even if you're tempted to
   point it at a separate curl install location: `cmake/addons/CMakeLists.txt`
   builds that variable's final value via an *unquoted* `${CMAKE_PREFIX_PATH}`
   expansion, which silently drops every entry but the first when it's a
   multi-item list. Installing curl straight into the default depends path
   in step 2, and leaving `CMAKE_PREFIX_PATH` alone here, sidesteps that bug
   entirely.
4. `-DPACKAGE_DIR` doesn't actually redirect CPack's output here either (same
   as the Linux/macOS harness above) -- confirmed via a real run's CPack log,
   it instead drops the zip in the OS temp dir (`$env:TEMP`, e.g.
   `addon-pvr.dispatcharr-unofficial-0.1.0-windows-x86_64.zip` under
   `C:\Users\<runner>\AppData\Local\Temp`). Find it there rather than in
   `dist`:
   ```powershell
   Get-ChildItem -Path $env:TEMP -Filter 'addon-pvr.dispatcharr-unofficial-*.zip' -File
   ```
   (No `-Recurse`: CPack leaves a second copy of the same zip in its `_CPack_Packages` staging tree.)
   On a machine that keeps its temp directory between builds (a CI runner), delete the zips an
   earlier build left before building: the name carries the version and a name sort puts `0.11.0` before
   `0.12.0`, so "the first match" can be an old release's zip. CI clears them first (including CPack's
   `_CPack_Packages` staging copy) and fails when more than one is found directly in the temp directory.
   That zip bundles `libcurl.dll` and `zlib.dll` alongside
   `pvr.dispatcharr-unofficial.dll` (see `CMakeLists.txt`'s `DISPATCHARR_ADDITIONAL_BINARY`),
   since a standalone Windows install can't assume those are already present
   the way Kodi's own bundled curl, or Linux's system libcurl, would be.
5. CPack writes each zip entry's time both as the build machine's local clock
   and as UTC (an extended field), so the pair gives away the build machine's
   timezone to anyone who downloads the zip (confirmed 2026-10-03 by reading both fields; a build machine on UTC hides
   it). `build.yml`'s "Normalize zip timestamps" step rewrites the zip with
   every entry stamped with the commit time in UTC and no extended fields,
   same bytes otherwise, through `tools/normalize_zip.py` (a PowerShell rewrite of its own until 2026-11-26, the
   only leg without `--check`). Every hand-built zip (macOS, CoreELEC, Android) takes the same tool, which needs
   only Python 3: `python3 tools/normalize_zip.py "$(git log -1 --format=%ct)" <zip>`,
   then `python3 tools/normalize_zip.py --check <zip>` (both CI legs run both; the Linux leg's zip shipped
   unnormalized until the pre-release sweep of 0.12.0 found it). The gate also requires every entry of a
   zip to carry one timestamp, so a zip that skipped this step fails there
   (since 2026-10-19; before, a zip with local-clock times and no extra field passed).

## CoreELEC on an ODROID N2+ (Amlogic S922X)

This is the part that most often causes "it built but Kodi won't load it"
problems, because CoreELEC ships its own cross-compiled Kodi build with a
specific compiler/libc/Kodi-commit combination -- a binary built against a
generic Linux aarch64 toolchain will very likely **not** be ABI-compatible,
even though it's technically the same architecture.

A GitHub Actions job for this was considered and rejected: CoreELEC's own
build harness (a LibreELEC fork) is designed around persistent, self-hosted
build infrastructure -- confirmed by reading LibreELEC's own addon-build
automation (`LibreELEC/actions` on GitHub), which runs on
`[self-hosted, nightly]` runners with a 12-hour timeout and host-mounted
`/sources`, `/target`, `/build-root` directories that persist across runs,
specifically so the cross toolchain and every dependency aren't rebuilt
from scratch every time. GitHub's hosted runners are ephemeral, capped at
6 hours, and give ~14GB free disk -- a real mismatch for a from-scratch
build, not just a "might be slow" one. Building locally is the practical
path.

### Building it as a CoreELEC package (recommended)

CoreELEC is a LibreELEC-derived buildroot distro; third-party binary Kodi
addons are added as a package under
`packages/mediacenter/kodi-binary-addons/<addon-name>/package.mk` in a
CoreELEC source checkout, following the same pattern as addons they
already ship. Unlike Kodi's own `tools/depends/target/binary-addons`
harness (used above), this doesn't support pointing at a live git branch --
every in-tree example (confirmed by reading CoreELEC/CoreELEC's real
`pvr.hts` and `pvr.iptvsimple` package.mk files) points `PKG_URL` at a
tagged release tarball with a pinned `PKG_SHA256`. A package definition for
this addon following that same pattern is checked in at
[`packaging/coreelec/pvr.dispatcharr-unofficial/package.mk`](../packaging/coreelec/pvr.dispatcharr-unofficial/package.mk).

**This whole path -- package.mk, checksum, branch, device, arch -- has now
been confirmed by an actual successful cross-compile** (`0.3.0`, against a real Ubuntu build machine): `ALL ADDONS BUILT SUCCESSFULLY`, producing
a genuine `pvr.dispatcharr-unofficial-0.3.0.1.zip` whose `.so` is a real stripped
ELF binary, and every specific claim below (branch, device, arch, output
path) reflects what that run actually did, not documentation guesswork.
Several real problems surfaced and were fixed along the way -- they're
called out inline so a future rebuild doesn't have to rediscover them.

1. Tag the release and push the tag ("Release assets" below, step 1). The tag is `<version>-<Branch>`
   (`0.14.0-Piers`, no `v` prefix) and `package.mk`'s `PKG_VERSION` is that tag name verbatim, since CoreELEC's own
   package.mk files put the tag name in the archive URL. Do not create the GitHub release yet: nothing is published
   before the gate passes on all eight zips ("Release assets", steps 4-5).
   **The GitHub repo must be public.** CoreELEC's build harness fetches
   `PKG_URL` with a plain anonymous `curl`/`wget` -- no auth, no token --
   so a private repo's archive URL 404s (GitHub's standard "hide
   existence" response to an unauthenticated request against a private
   repo). Confirmed live: this addon's own repo was still private from an
   earlier session, the cross-compile's very last step
   (`pvr.dispatcharr-unofficial:target`, after the entire toolchain had already
   built successfully) failed on exactly this 404, and switching the repo
   to public (`gh repo edit <repo> --visibility public
   --accept-visibility-change-consequences`) immediately fixed it -- no
   package.mk or build-harness change needed.
2. Compute the tarball's checksum and fill it into
   `packaging/coreelec/pvr.dispatcharr-unofficial/package.mk`'s `PKG_SHA256`:
   ```bash
   curl -L https://github.com/BruiserBrody17/pvr.dispatcharr-unofficial/archive/<PKG_VERSION>.tar.gz | sha256sum
   ```
   Do this *after* the repo is public, against the real tarball -- doing
   it while the repo is still private silently hashes GitHub's 404 error
   page instead (confirmed live: this is exactly what happened building
   `0.3.0`, and the build failed with an explicit
   `Incorrect checksum calculated on downloaded file` once the repo was
   made public and the real tarball could finally be fetched, until the
   checksum was recomputed against the real content).
   **When the tag has not been pushed yet, so the archive URL above does not exist, stage the source yourself
   instead of letting the build fetch it** (done for `0.13.0`). The build skips any source it finds already
   staged with a matching checksum, so nothing has to be fetched:
   ```bash
   S=CoreELEC/sources/pvr.dispatcharr-unofficial
   git archive --format=tar --prefix=pvr.dispatcharr-unofficial-<v>/ <tag> | gzip -n > $S/pvr.dispatcharr-unofficial-<v>.tar.gz
   sha256sum $S/pvr.dispatcharr-unofficial-<v>.tar.gz | cut -d' ' -f1 > $S/pvr.dispatcharr-unofficial-<v>.tar.gz.sha256
   echo "https://github.com/BruiserBrody17/pvr.dispatcharr-unofficial/archive/<v>.tar.gz" > $S/pvr.dispatcharr-unofficial-<v>.tar.gz.url
   ```
   (`<v>` here is the package's `PKG_VERSION` exactly as `package.mk` spells it: on `Piers` that is the tag name with
   its suffix, `0.14.0-Piers`, which is also the directory name the tarball must unpack into.)
   then copy `package.mk` into the CoreELEC tree (step 3) with `PKG_SHA256` set to that tarball's checksum. Only the tree's
   copy gets it: the repository's `package.mk` keeps the all-zeros placeholder until the tag's source archive exists,
   whose checksum (a different gzip, so a different hash) is the one anyone else's build needs. The zip's contents do not
   depend on which tarball the sources came from.
3. On a Debian/Ubuntu-based Linux build machine (not the N2+ itself --
   cross-compiling needs real CPU and disk; per CoreELEC's own build docs,
   budget 50GB free disk and expect the first build to take a while, since
   it also has to fetch/build the whole cross toolchain including GCC from
   source), clone CoreELEC at the branch matching your device's installed
   CoreELEC major version -- **use the branch matching CoreELEC's current
   *stable* release, not whatever branch happens to be default/newest**:
   `coreelec-22` tracks Kodi 22 "Piers" (on the `Piers` branch of this repository, use
   it, with the caveat in "Which Kodi, which branch" above; this paragraph is the `Omega` branch's
   account, from when `coreelec-22` was still a beta, `22.0b2`) with a materially different PVR addon API (the
   recorded-stream methods gained a `streamId` parameter for
   concurrent-stream support) -- confirmed live by actually
   cross-compiling against it, which failed with `override` mismatches on
   `GetChannelStreamProperties`/`OpenRecordedStream`/
   `CloseRecordedStream`/`ReadRecordedStream`/`SeekRecordedStream`/
   `LengthRecordedStream`, all six exactly matching the API's real,
   deliberate signature change, not a bug in this addon's code. CoreELEC's
   actual latest stable release is `21.3-Omega` (confirmed against
   CoreELEC's own GitHub releases), tracking Kodi 21/Omega -- the same
   branch this addon's Windows/Linux CI already targets
   (`KODI_BRANCH` in `.github/workflows/build.yml`) and what a real device
   almost certainly runs unless deliberately flashed onto a dev/nightly
   build. This is the branch that actually built successfully:
   ```bash
   git clone --branch coreelec-21 --depth 1 https://github.com/CoreELEC/CoreELEC.git
   mkdir -p CoreELEC/packages/mediacenter/kodi-binary-addons/pvr.dispatcharr-unofficial
   cp packaging/coreelec/pvr.dispatcharr-unofficial/package.mk \
     CoreELEC/packages/mediacenter/kodi-binary-addons/pvr.dispatcharr-unofficial/
   ```
   **On `Piers` (Kodi 22), clone the tag instead and build for the device the branch ships (confirmed 2026-10-16,
   `22.0-Piers_rc1`, which pins the same Kodi as this branch):**
   ```bash
   git clone --branch 22.0-Piers_rc1 --depth 1 https://github.com/CoreELEC/CoreELEC.git CoreELEC-22
   PROJECT=Amlogic-ce ARCH=aarch64 DEVICE=Amlogic-no ./scripts/create_addon pvr.dispatcharr-unofficial
   ```
   The device is `Amlogic-no` and the userland is true AArch64 (CoreELEC's own N2 image is
   `CoreELEC-Amlogic-no.aarch64-22.0-Piers_rc1-Odroid_N2.img.gz`); the finished library is `ELF 64-bit ... ARM aarch64`.
   The zip lands in `target/addons/Amlogic-no/22.0.12/aarch64/pvr.dispatcharr-unofficial/` as
   `pvr.dispatcharr-unofficial-0.14.0.1.zip` (the `-Piers` of `PKG_VERSION` does not reach the zip: its `addon.xml`
   says `0.14.0.1`, the library is `pvr.dispatcharr-unofficial.so.0.14.0`), and the zip was produced by `create_addon` itself. The host also needed
   `rsync` and `xsltproc`, and Gentoo's gitweb (the pinned `pax-utils` source) was down for about ten hours mid-build;
   the build resumed from where it stopped once the pinned file was served again, which the staging rule above makes
   possible for any other source that is unreachable.

   **If this file was edited on Windows and copied into a Linux
   checkout, strip CRLF line endings before building** (confirmed live,
   2026-09-07): git's `core.autocrlf` normalizes this file to CRLF in a
   Windows working tree, and a plain `cp` into Linux carries that over
   byte-for-byte. The build harness's `PKG_IS_ADDON` comparison
   (`create_addon`'s `verify_addon`/`get_addons`) then compares against
   the literal string `"yes\r"`, not `"yes"` -- it fails silently (no
   error, `&>/dev/null`-suppressed), and the addon is simply missing from
   every listing (`create_addon pvr.dispatcharr-unofficial` and even `create_addon
   --show-only binary` both just omit it, with no indication why).
   Confirmed via `bash -x` tracing into `verify_addon`, which showed
   exactly this comparison failing. Fix:
   ```bash
   sed -i 's/\r$//' CoreELEC/packages/mediacenter/kodi-binary-addons/pvr.dispatcharr-unofficial/package.mk
   ```
   **Install the host packages up front.** The build first runs CoreELEC's own `scripts/checkdeps`, which stops on any
   missing host tool. It can `apt-get install` them itself, but only interactively and through `sudo`, so an unattended
   or sudo-less build simply stops there. On Debian/Ubuntu:
   ```bash
   sudo apt-get install bash bc bzip2 curl default-jre diffutils file g++ gawk gcc git gperf gzip libc6-dev \
     libjson-perl libncurses-dev libparse-yapp-perl libxml-parser-perl lzop make patch patchutils perl python3 \
     rdfind rsync sed tar unzip wget xfonts-utils xsltproc xz-utils zip zstd
   ```
   That is the union of the Debian/Ubuntu lists in `checkdeps` on `coreelec-21` and `22.0-Piers_rc1` (the tag added
   `curl` and `rsync`), plus `git` for the clone, with `libncurses-dev` in place of the `libncurses5-dev` that
   `checkdeps` names (only a transitional package on Ubuntu 24.04; `checkdeps` itself only checks for
   `/usr/include/ncurses.h`). Everything else, the cross toolchain included, the build compiles itself (read from both
   trees' `checkdeps`, which pass with this set installed, 2026-10-25).
4. Build it. Both the device name *and* the arch value have changed across
   CoreELEC branches -- don't assume either is stable across branches, and
   don't assume the SoC being 64-bit means the build's `ARCH` is
   `aarch64`:
   On `Piers` (Kodi 22) the values are the ones in step 3's Piers block (`DEVICE=Amlogic-no`, `ARCH=aarch64`); the
   Device/Arch notes and the command below are the `Omega` (Kodi 21, `coreelec-21`) account.
   - **Device**: confirm by reading the target branch's own source tree
     for which device directory under `projects/Amlogic-ce/devices/` ships
     `Odroid_N2_boot.ini`. On `coreelec-21` it's `Amlogic-ng` (confirmed
     live -- `coreelec-22` instead uses a single combined `Amlogic-no`
     device that doesn't exist on `coreelec-21`).
   - **Arch** (`coreelec-21`): CoreELEC's own official `21.3-Omega` release for this
     device is literally named
     `CoreELEC-Amlogic-ng.arm-21.3-Omega-Odroid_N2.img.gz` (confirmed
     against CoreELEC's own GitHub releases) -- `arm`, not `aarch64`,
     despite the S922X being a 64-bit SoC: CoreELEC's `Amlogic-ng` device
     on the Omega branch runs a 32-bit (`armhf`/EABI5) userland on a
     64-bit kernel, not a true AArch64 userland. Passing `ARCH=aarch64`
     doesn't fail outright -- the build harness silently resolves the
     actual target to `arm` regardless (confirmed by the resulting build
     directory being named `...arm-21`, not `...aarch64-21`, and by the
     finished `.so` being `ELF 32-bit LSB shared object, ARM, EABI5`, not
     64-bit) -- but passing `ARCH=arm` explicitly matches reality and
     avoids the confusion:
   ```bash
   cd CoreELEC   # coreelec-21 (Omega); on Piers, the Amlogic-no/aarch64 command in step 3
   PROJECT=Amlogic-ce ARCH=arm DEVICE=Amlogic-ng ./scripts/create_addon pvr.dispatcharr-unofficial
   ```
   Two more real, confirmed-live failure modes to expect and how they were
   fixed, in case a future build hits them again (both are about *fetching
   dependency source tarballs*, not about this addon's own code):
   - **GNU mirror unreachability**: `ftpmirror.gnu.org` (and CoreELEC's
     own mirrors, `sources.coreelec.org` / `sources.libreelec.tv`) were
     unreachable from the build network, failing `make`,
     `m4`, `autoconf`, `autoconf-archive`, `automake`, `bison`,
     `libtool`, `mpc`, `mpfr`, `readline`, `gcc`, and `gmp` in turn (each
     one only discovered by retrying after the previous one was fixed).
     `ftp.gnu.org` (the canonical, non-redirector GNU host) worked
     throughout. If this happens again: fetch the exact `PKG_VERSION`
     tarball from `https://ftp.gnu.org/gnu/<pkg>/...` (or, for `gmp`,
     `https://ftp.gnu.org/gnu/gmp/...`, since `gmp` doesn't use the
     `ftpmirror.gnu.org` host in its own `package.mk` but is served by
     the same broken `sources.coreelec.org`/`sources.libreelec.tv`
     mirrors as a fallback), verify it against that package's own
     `PKG_SHA256` in `packages/.../<pkg>/package.mk`, then drop it into
     `sources/<pkg>/<pkg>-<version>.<ext>` in the CoreELEC checkout
     alongside two matching sidecar files, `<same filename>.sha256`
     (just the hex digest) and `<same filename>.url` (the original
     `PKG_URL`) -- the build script skips fetching anything it finds
     already staged there with a matching checksum.
   - **`repo.or.cz` bot wall**: `rtmpdump`'s pinned git-snapshot URL
     (`repo.or.cz/rtmpdump.git/snapshot/<commit>.tar.gz`) returned an
     Anubis bot-check HTML page instead of the real tarball, from a plain
     `curl`/`wget` with no way to pass the JS challenge nor via a
     browser-like `User-Agent` header. The Wayback Machine had a genuine
     cached copy from before the bot wall existed (fetched via
     `https://web.archive.org/web/2023/<original URL>` -- note this
     worked even though `https://archive.org/wayback/available?url=...`
     reported no snapshot for the same URL) that matched `rtmpdump`'s own
     pinned `PKG_SHA256` exactly; staged the same way as the GNU packages
     above.
   One more confirmed-live finding on this path, not a failure -- the
   build succeeds, but the resulting `addon.xml`'s `<platform>` tag comes
   out empty (`<platform></platform>`), unlike the Linux/macOS/Windows
   steps above which correctly produce `<platform>linux</platform>` etc.
   Traced to Kodi's own upstream CMake build, not anything in this
   addon's own `addon.xml.in`/`CMakeLists.txt`/`package.mk`:
   `cmake/KodiConfig.cmake.in`'s `PLATFORM_TAG` substitution is only ever
   computed by `cmake/scripts/common/PrepareEnv.cmake`, which only
   `cmake/addons/CMakeLists.txt` (Kodi's own `tools/depends/target/
   binary-addons` addon-build harness used by the Linux/macOS/Windows
   steps above) `include()`s -- Kodi's own top-level `CMakeLists.txt`
   (which builds `kodi.bin` itself and installs `KodiConfig.cmake` for
   external SDK use, the file CoreELEC's `kodi-binary-addons` packaging
   class builds addons against directly) never does, so `PLATFORM_TAG` is
   simply undefined at that point and substitutes empty. Confirmed this
   isn't cross-compile-specific: even CoreELEC's own host-native x86_64
   build of Kodi (bootstrapping its own build tools) produces the same
   blank `PLATFORM_TAG` in its installed `KodiConfig.cmake`, and
   `PrepareEnv.cmake`/`AddonHelpers.cmake` themselves are byte-identical
   to a fresh upstream checkout -- this is a structural property of how
   Kodi's own build generates its external addon-SDK config on this path,
   affecting any addon CoreELEC packages this way, not something specific
   to this repo's own config. Likely harmless in practice -- Kodi's addon
   loader keys off the `library_linux` attribute (correctly populated) to
   find the actual binary, not the `<platform>` metadata tag -- but that's
   inference from reading Kodi's own install/load logic, not yet
   confirmed against a real device.
   Per CoreELEC's own wiki, the result lands under `target/addons/`; this
   is now confirmed against a real run -- exact path is
   `target/addons/<DEVICE>/<KODI_MAJOR_VERSION>/<ARCH>/pvr.dispatcharr-unofficial/`,
   e.g. `target/addons/Amlogic-ng/21.3/arm/pvr.dispatcharr-unofficial/pvr.dispatcharr-unofficial-0.3.0.1.zip`
   for this build (the `.1` is CoreELEC's own `PKG_REV`, not part of this
   addon's own version).
5. Install the resulting zip on the N2+ via Kodi's "install from zip file"
   option, or copy it over SSH and extract into
   `/storage/.kodi/addons/pvr.dispatcharr-unofficial/` directly, then restart Kodi.
6. This build isn't automated in CI (see the "GitHub Actions job ...
   rejected" note above) -- for a real tagged release, the CoreELEC zip is
   one of the eight release assets, so CoreELEC users have something to
   download instead of having to build it themselves. Rename it to the scheme the other platforms use
   (the file name is not what Kodi installs by; the zip's own `addon.xml` is, and keeps CoreELEC's `<version>.<revision>`)
   and put it in the directory with the other seven; it is published only through "Release assets" below (normalize,
   gate all eight together, then publish), never uploaded on its own:
   ```bash
   cp target/addons/<DEVICE>/<KODI_MAJOR_VERSION>/<ARCH>/pvr.dispatcharr-unofficial/pvr.dispatcharr-unofficial-<version>.<revision>.zip \
      <release-dir>/addon-pvr.dispatcharr-unofficial-<version>-coreelec-aarch64.zip
   ```

For later releases, only steps 1-2 and the `cp`/build in steps 3-4 need
repeating -- the CoreELEC checkout itself can be reused, and with the
toolchain and every dependency already built and cached, a rebuild that
only touches this addon's own package is fast (~1 minute wall clock,
confirmed live, versus well over an hour for the first build from
scratch).

### Manual cross-compile + side-load (fallback)

If you'd rather not maintain a package.mk (e.g. testing an unreleased
commit), cross-compile using the same toolchain CoreELEC's build system
uses for the N2+ (on `Piers`, `coreelec-22`: `Amlogic-ce`/`Amlogic-no`, `aarch64`; on `Omega`, `coreelec-21`:
`Amlogic-ce`/`Amlogic-ng`, `arm` -- see the confirmed details above), matching their exact GCC version and the
Kodi commit their release is built from, then copy the
resulting `.so` and a rendered `addon.xml` into
`/storage/.kodi/addons/pvr.dispatcharr-unofficial/` over SSH and restart Kodi. This
is more fragile than the package.mk route above (nothing pins the toolchain
version for you), so prefer that unless you specifically need to test a
build that isn't tagged.

Either way, pin the Kodi source tree/version you build against to the same
major version CoreELEC's current release ships, or the addon will fail to
load with an API-version mismatch even if the library itself loads fine.

## Android (arm/arm64)

Confirmed live end to end (2026-09-15/16) against two real physical
devices on real Android builds, not an emulator: an older 32-bit ARM
device and a newer 64-bit ARM device, both against a real Dispatcharr
backend -- real channel list, real live
playback, real live-timeshift seek, on both architectures.

Unlike every other platform this addon has been built for, this addon's
own source (`src/*.cpp`) needed **zero** Android-specific changes --
only `CMakeLists.txt` needed one small addition (below). Kodi's own
upstream Android build tooling (`tools/depends`, the same "unified
depends" cross-compile system used under the hood for every non-native
target, including CoreELEC's own) has a real gap for binary addons that
CoreELEC's separate `package.mk`-based dependency wiring papers over,
and that this project's own Linux/macOS/Windows builds never hit either
(they all link a *shared* system/bundled libcurl) -- see "Android's
missing addon-dependency wiring" below before assuming a fresh Android
build will "just work" the way the other platforms do.

### 1. SDK/NDK toolchain

Kodi's own [`docs/README.Android.md`](https://github.com/xbmc/xbmc/blob/master/docs/README.Android.md)
in the Kodi source tree is the authoritative reference; summarized here
for this addon's own needs. Requires Android SDK cmdline-tools plus the NDK
revision Kodi's own README asks for at the branch you build: r21e for `Omega`
(Kodi 21), shown below, or `28.2.13676358` for `Piers` (Kodi 22):

```bash
mkdir -p ~/android-build/sdk
curl -sL -o cmdline-tools.zip \
  "https://dl.google.com/android/repository/commandlinetools-linux-11076708_latest.zip"
mkdir -p sdk/cmdline-tools
unzip -q cmdline-tools.zip -d sdk/cmdline-tools
mv sdk/cmdline-tools/cmdline-tools sdk/cmdline-tools/latest

cd sdk/cmdline-tools/latest/bin
yes | ./sdkmanager --sdk_root="$HOME/android-build/sdk" --licenses
./sdkmanager --sdk_root="$HOME/android-build/sdk" \
  platform-tools "platforms;android-34" "build-tools;33.0.1" "ndk;21.4.7075529"
# Piers (Kodi 22) instead:
./sdkmanager --sdk_root="$HOME/android-build/sdk" \
  platform-tools "platforms;android-37.0" "build-tools;37.0.0" "ndk;28.2.13676358"
```

Needs a JDK (confirmed live with OpenJDK 21) for `sdkmanager` itself --
unrelated to the addon's own C++ toolchain, which the NDK provides.

### 2. Configure and build Kodi's own dependency stack, per ABI

Each target ABI (`arm-linux-androideabi` for 32-bit ARM,
`aarch64-linux-android` for 64-bit ARM) needs its **own** configured
`tools/depends` tree -- confirmed live that running `./configure` twice
against the *same* Kodi source checkout for two different `--host`
triplets clobbers the first one's generated `Makefile.include` (there's
no per-target isolation the way `cmakebuildsys`'s own `BUILD_DIR` option
gives the full Kodi build). Use two separate checkouts (a cheap
`git worktree add --detach <path> <same-commit>` each, not a full second
clone) rather than reconfiguring one in place:

```bash
# Piers: the commit KODI_COMMIT pins in .github/workflows/build.yml instead of <kodi-omega-commit>
git worktree add --detach ~/android-build/kodi-source-arm64 <kodi-omega-commit>
git worktree add --detach ~/android-build/kodi-source-arm <kodi-omega-commit>

cd ~/android-build/kodi-source-arm64/tools/depends
./bootstrap
# Piers: ndk/28.2.13676358 (step 1)
./configure --with-tarballs="$HOME/android-build/tarballs" \
  --host=aarch64-linux-android \
  --with-sdk-path="$HOME/android-build/sdk" \
  --with-ndk-path="$HOME/android-build/sdk/ndk/21.4.7075529" \
  --prefix="$HOME/android-build/xbmc-depends-arm64"
make -j$(nproc)
```

Repeat for `~/android-build/kodi-source-arm` with
`--host=arm-linux-androideabi` and a separate `xbmc-depends-arm` prefix.
This builds curl, ffmpeg, and everything else Kodi itself needs, from
source, for that ABI -- expect a long first build (same shape as
CoreELEC's own from-scratch toolchain build). **`samba-gplv3` failing
with "Embedded Heimdal build requires flex but it was not found" is a
real, but harmless, failure for this addon specifically** -- it's
Kodi's own SMB/CIFS network-browsing support, entirely unrelated to a
Dispatcharr HTTP-only PVR client; confirmed the base dependency stack
(the part `tools/depends/target/binary-addons` actually needs) had
already logged `Dependencies built successfully.` before `make`
went on to attempt -- and fail on -- this unrelated optional package.
Install `flex` first if you'd rather avoid the failure entirely.

### 3. Android's missing addon-dependency wiring

`tools/depends/xbmc-addons.include` has dedicated `linux-system-libs`/
`linux-system-x11-libs`/etc. targets that symlink the host's own system
libraries into the addon build's own isolated dependency directory
(`tools/depends/target/binary-addons/<host-triplet>/build/depends/`,
confirmed by reading that file) -- but **no Android equivalent exists**.
Building this addon's own binary directly via
`tools/depends/target/binary-addons` (below) therefore fails
`find_package(CURL REQUIRED)` outright ("Could NOT find CURL") even
though curl was just built successfully in step 2 above, because
`CMAKE_FIND_ROOT_PATH_MODE_LIBRARY`/`_INCLUDE` are set to `ONLY`
(confirmed by reading the generated `Toolchain_binaddons.cmake`) and
`CMAKE_FIND_ROOT_PATH` never points at the real `xbmc-depends-arm64`/
`xbmc-depends-arm` prefix at all. Fixed by manually symlinking curl
(and, since Android's depends-built curl is static-only, its own
transitive link dependencies too) into that same isolated directory,
per ABI, before building:

```bash
DEPS_DIR=~/android-build/kodi-source-arm64/tools/depends/target/binary-addons/aarch64-linux-android-21-debug/build/depends
REAL_DEPENDS=~/android-build/xbmc-depends-arm64/aarch64-linux-android-21-debug
mkdir -p "$DEPS_DIR/include" "$DEPS_DIR/lib/pkgconfig"
ln -sf "$REAL_DEPENDS/include/curl" "$DEPS_DIR/include/curl"
for lib in libcurl.a libnghttp2.a libssl.a libcrypto.a libz.a; do
  ln -sf "$REAL_DEPENDS/lib/$lib" "$DEPS_DIR/lib/$lib"
done
```

(Repeat for the `arm`/`arm-linux-androideabi-21-debug` tree.) This still
isn't enough on its own -- `CMakeLists.txt` also needs to explicitly
list curl's own transitive static deps (OpenSSL, nghttp2, zlib) via
`find_library()`, since a bare library name in `target_link_libraries()`
becomes a plain `-lssl` passed straight to the linker (which only
searches its own default paths, not `CMAKE_FIND_ROOT_PATH`) -- confirmed
live this fails ("cannot find -lssl") even with the `.a` symlinked in
place above, since unlike zlib, Android's NDK doesn't bundle OpenSSL at
all. This addon's own `CMakeLists.txt` already has this handled (see its
`if(ANDROID)` block); a fresh third-party addon hitting the same "Could
NOT find CURL" error should start here rather than assuming its own
`CMakeLists.txt` is at fault.

**On `Piers` (Kodi 22), three things differ here (confirmed 2026-10-15/16 against `22.0rc1-Piers`, both ABIs).**

- Kodi 22's dependency build no longer builds libcurl on Android (`curl` is not in `tools/depends/target/Makefile`'s
  `DEPENDS`, and a plain `make` leaves no `libcurl.a`), and its curl wants brotli. Build the three by hand in each ABI's
  tree after step 2, in this order (`make curl` from `target/` does nothing: it has no recipe, only prerequisites):
  ```bash
  cd ~/android-build/kodi-source-arm64/tools/depends/target
  for d in brotli nghttp2 curl; do make -j4 -C $d; done
  ```
  The libraries land in the ABI's depends prefix as `libcurl.a`, `libnghttp2.a`, `libbrotlidec.a`, `libbrotlicommon.a`.
- The directory names carry API level 24, not 21: `aarch64-linux-android-24-debug` and `arm-linux-androideabi-24-debug`.
  Use them for `DEPS_DIR` and `REAL_DEPENDS` above, and symlink `libbrotlidec.a` and `libbrotlicommon.a` along with the
  five libraries listed.
- `CMakeLists.txt` lists the brotli libraries for Android when `find_library` finds them. Without that the link
  **succeeds** (a shared library may leave symbols undefined) and the library only fails to load on a device, with
  unresolved `BrotliDecoder*` symbols. After any Android build check `llvm-nm -D --undefined-only` on the `.so` for
  anything that is not libc, libc++ or the NDK's own libraries (`grep -i -E 'brotli|SSL_|nghttp|curl_'` should be empty).

### 4. Build the addon

Once steps 2-3 are done for both ABIs:

```bash
cd ~/android-build/kodi-source-arm64
make -j$(nproc) -C tools/depends/target/binary-addons \
  ADDONS="pvr.dispatcharr-unofficial" \
  ADDONS_DEFINITION_DIR="$HOME/android-build/addon-defs" \
  PREFIX="$HOME/android-build/install-arm64" \
  EXTRA_CMAKE_ARGS="-DPACKAGE_ZIP=ON" \
  PACKAGE=1
```

(`ADDONS_DEFINITION_DIR` points at a plain
`pvr.dispatcharr-unofficial.txt` containing
`pvr.dispatcharr-unofficial file:///path/to/this/repo`, same convention
as every other platform.) Repeat against the `kodi-source-arm` tree with
its own `PREFIX`. Produces
`addon-pvr.dispatcharr-unofficial-<version>-android-aarch64.zip`/
`-android-armv7.zip` under that build tree's own
`pvr.dispatcharr-unofficial-prefix/src/pvr.dispatcharr-unofficial-build/`.

**Strip the packaged `.so` before distributing it -- this build path
doesn't do it for you.** Unlike other platforms, where the build itself
already produces stripped output, this one builds against the
`-debug`-suffixed dependency trees "Android's missing addon-dependency
wiring" above requires, so the addon's own `.so` comes out with full
debug info -- including the local build machine's absolute paths -- still
attached. The zip has to be unpacked, stripped with the NDK's own tool for
that ABI (the host's `strip` does not know ARM), and packed again (the
release gate, below, then normalizes and checks it):

```bash
NDK_BIN=~/android-build/sdk/ndk/21.4.7075529/toolchains/llvm/prebuilt/linux-x86_64/bin
# aarch64: $NDK_BIN/aarch64-linux-android-strip   armv7: $NDK_BIN/arm-linux-androideabi-strip
rm -rf /tmp/android-zip && mkdir /tmp/android-zip && cd /tmp/android-zip
unzip -q <the-built>/addon-pvr.dispatcharr-unofficial-<version>-android-aarch64.zip
"$NDK_BIN/aarch64-linux-android-strip" --strip-unneeded pvr.dispatcharr-unofficial/libpvr.dispatcharr-unofficial.so
TZ=UTC zip -X -r ../addon-pvr.dispatcharr-unofficial-<version>-android-aarch64.zip pvr.dispatcharr-unofficial
```

On `Piers` the NDK is `28.2.13676358`, which has no per-ABI `strip`: use `$NDK_BIN/llvm-strip` (same flags) for both ABIs.

**Stripping is not enough: two statically linked dependencies still carry the build machine's paths.** nghttp2's
assertion messages name their source files, and OpenSSL records its configure line, compiler and install
directories (found 2026-10-07 in the first stripped zips: both libraries come from Kodi's own `-debug`
dependency tree under the builder's home directory, and they are string data, not debug information).
Rebuilding that tree under a neutral path takes hours, so after stripping, blank every string in the library that
contains the home-directory prefix (everything up to the string's last `/` becomes `/build` plus NUL padding, same size, same
program: the text is only an error message, a configure line or a directory a device does not have; the tool refuses a string
that is not plain text). The last path component stays on purpose: the linker merges string tails, and libcurl's `"1.1"`
HTTP-version literal was the end of an OpenSSL `.../engines-1.1` path, so blanking that path whole sent every request as
`GET /... HTTP/` and nginx answered 400 (found 2026-10-07 on a real phone; an earlier whole-string version of this tool
shipped in no release). Always run the addon on a device against a real server after scrubbing:

```bash
python3 tools/scrub_zip_paths.py --prefix "$HOME" <both android zips>
```

The release gate (below) is what proves it worked; confirmed live that the scrubbed library is still a valid
shared object with the addon's entry points exported. The macOS zip needed none of this (its dylib links the
system's own libraries and passed the gate as built).

Confirmed live: the `0.11.0` release (the first Android release) shipped
both ABIs' `.so` unstripped, with the build machine's local paths
embedded, and the published assets were still the unstripped builds when
re-checked on 2026-10-03 (an earlier note here claiming they had been
corrected was wrong). That is why `tools/check_release_zip.py` now fails
any release zip whose ELF library still has `.debug_*` or `.symtab`
sections, or any member that still contains a build-machine path.

### 5. Install Kodi and side-load the addon on a real device

Kodi for Android isn't preinstalled by any stock/LineageOS image --
install the official APK matching the addon zip's own ABI from
[Kodi's mirror](https://mirrors.kodi.tv/releases/android/), e.g.
`arm64-v8a/kodi-21.3-Omega-arm64-v8a.apk` (confirmed real package id
`org.xbmc.kodi`, min SDK 21, target SDK 34 via `aapt dump badging` --
comfortably compatible with both devices
tested). Over `adb`:

```bash
adb install -r kodi-21.3-Omega-arm64-v8a.apk
adb shell am start -n org.xbmc.kodi/.Splash
```

First launch needs the "All files access" permission granted (Settings
-> Apps -> Kodi -> All files access) before it stops blocking on its own
"Kodi requires access to your device media and files" prompt -- confirmed
this is genuinely required, not optional, on both devices tested. Kodi's real home directory on Android is
`/sdcard/Android/data/org.xbmc.kodi/files/.kodi/` (confirmed live,
standard `addons`/`userdata`/etc. layout, same as every other platform)
-- side-load by extracting the built zip's own
`pvr.dispatcharr-unofficial/` directory straight into `.kodi/addons/`
over `adb push` (Kodi stopped first), then
`Addons.SetAddonEnabled` over JSON-RPC once restarted, exactly like this
project's other manual-drop platforms (Linux/Windows/CoreELEC).

**Enabling `services.webserver` via a direct `guisettings.xml` edit
(this project's usual provisioning trick on every other platform) isn't
enough on Android by itself -- confirmed live.** Kodi shows a one-time
"Web server" info dialog and silently re-disables the setting if a
username/password isn't *also* configured: "You have previously enabled
the web interface without setting up a password. The web server has
been disabled until you either explicitly allow this or set up
authentication." Set `services.webserverusername`/
`services.webserverpassword` in the same edit as `services.webserver`
to avoid this -- confirmed fixed once both were set together.

Once JSON-RPC is reachable, `tools/kodi_smoke_test.py` works completely
unmodified -- same as every other platform, since it only ever speaks
Kodi's own platform-generic JSON-RPC API.

### Kodi's own first-boot EPG sync can fall behind on old/slow hardware

Confirmed live (2026-09-15/16) on an older, low-power 32-bit ARM device
against a real account: on a fresh install,
`PVR.GetBroadcasts` returned real, correctly-titled programme data for
every channel, but roughly 11% of channels were
consistently missing their own `broadcastid` field -- while a newer,
faster 64-bit ARM device, given far more elapsed idle time beforehand, showed
every channel correctly. This is **not an addon bug**: confirmed by
adding temporary diagnostic logging directly to `GetEPGForChannel()`
(logging both the computed id via `ComputeBroadcastId()` and an
immediate `tag.GetUniqueBroadcastId()` readback right before
`results.Add()`) that this addon's own id computation is correct --
plain, architecture-independent `uint32_t` arithmetic, verified to
produce real non-zero values -- for every channel Kodi actually asked
about. The affected channels were never asked about at all: this
addon's own `StartChannelEpgRefreshThread()` (see `src/PVRDispatcharr.cpp`)
calls Kodi's `TriggerEpgUpdate()` once per channel, for all channels
unconditionally (since 2026-12-24 only at the first load, after a wake and about every 12 hours, otherwise for changed ones), on a loop meant to repeat every `kChannelEpgRefreshCheckMinutes`
(10) -- but on this device, its own "background thread refreshed
channels/groups" log line appeared exactly **once** across a 28+ minute
observation window (confirmed via `kodi.log`, not inferred), meaning
Kodi's own handling of that very first round of `TriggerEpgUpdate()`
calls hadn't finished, and was in fact frozen at the same channel count
(still under 90% of the total) for over 15 consecutive minutes -- consistent with a Kodi-core-side
threading/performance limitation surfacing on old hardware, not a hang in this addon's own code (which
never blocks in that loop -- `TriggerEpgUpdate()` is a Kodi SDK call this
addon does not implement).
Reproduced on a genuinely fresh install (`adb shell pm clear
org.xbmc.kodi`, confirmed via `ls .kodi/addons/` showing the addon gone
and a fresh, ~32KB `Epg16.db`), ruling out stale state from repeated
side-load/redeploy cycles during testing as the cause. Real-world impact
looks narrow: live playback, live-timeshift seek, catch-up playback,
real timer/recurring-rule creation, and in-progress-recording
playback/seek all passed on this same device before this was
investigated -- normal use of the addon isn't blocked, only a subset of
channels' guide data (and, by extension, "Record" from a guide entry for
those specific channels) may be incomplete for a while after a very
first cold boot on old/slow hardware.
Not pursued further -- root-causing past this point would need Kodi-core
thread-dump-level debugging, disproportionate given normal functionality
is unaffected. Revisit if a real user reports this specifically.

## Release assets

**Every release ships the same eight zips, built from the tag's own commit, and none is published before the
privacy gate passes on all of them together.**

| Asset | Built by |
| --- | --- |
| `addon-pvr.dispatcharr-unofficial-<v>-windows-x86_64.zip` | CI (`build-windows`) |
| `addon-pvr.dispatcharr-unofficial-<v>-linux.zip` | CI (`build-unix`) |
| `timeshift_buffer.zip`, `recording_edl.zip` | CI (`package-dispatcharr-plugins`) |
| `addon-pvr.dispatcharr-unofficial-<v>-osx-arm64.zip` | by hand on the Mac ("Linux / macOS" above) |
| `addon-pvr.dispatcharr-unofficial-<v>-android-aarch64.zip`, `...-android-armv7.zip` | by hand ("Android" above) |
| `addon-pvr.dispatcharr-unofficial-<v>-coreelec-aarch64.zip` (on `Omega`: `-coreelec-armv7.zip`; the CoreELEC package, renamed from CoreELEC's `pvr.dispatcharr-unofficial-<v>.1.zip`; the `.1` is its own revision suffix and stays inside the zip's `addon.xml`) | by hand ("CoreELEC" above) |

The tag is `<version>-<Branch>` (`0.14.0-Piers`, `0.13.1-Omega`; [BRANCHES.md](BRANCHES.md)) and is the only place the
branch appears: the zips' names, `--expect-release` and the CHANGELOG heading use the plain version.

Cutting a release, in order:

1. Tag the commit and push the tag; wait for CI on it to pass, and download its three artifacts. CI builds and
   checks those three but never publishes or attaches anything to a release (its upload step was removed
   2026-10-09, after it overwrote gated assets with CI-built ones and because the blocklist half of the gate
   cannot run there), so pushing a tag is safe; every asset reaches a release only through step 5.
2. Build the hand-built assets from that tag's source, not from a working tree: export it (`git archive <tag>`
   into a clean directory) and point the build's addon definition at the export, so a local edit can never
   ride along. Strip the Android libraries (above). Collect all eight zips in one directory.
3. Scrub the Android zips (`tools/scrub_zip_paths.py`, "Android" above), then normalize every hand-built zip,
   which removes the build machine's timezone from its entry timestamps:
   `python3 tools/normalize_zip.py "$(git log -1 --format=%ct <tag>)" <zip>...`.
4. Run the tag's own gate once over all of them, with the private blocklist (not in this repository; the script looks
   for `--blocklist FILE`, then `$PRIVACY_BLOCKLIST`, then `~/.privacy-blocklist.txt`). The gate checks each plugin zip
   against the `dispatcharr-plugin/` beside its own `tools/`, and each addon zip's `resources/` against the
   `pvr.dispatcharr-unofficial/` there, so export all three from the tag rather than running a working tree's copy,
   whose files may have moved on:
   ```bash
   mkdir <gate-dir> && git archive <tag> tools dispatcharr-plugin pvr.dispatcharr-unofficial | tar -x -C <gate-dir>
   python3 <gate-dir>/tools/check_release_zip.py --require-blocklist --expect-release <version> <all eight zips>
   ```
   It fails on a build-machine path (`/home/`, `/root/`, `/Users/`, `/var/folders/`, `/media/`, `/run/media/`,
   `/Volumes/`, `C:\` or `C:/`, a UNC path, a CI runner's work directory) or a blocklist term anywhere in a member (as text, as UTF-8 for a non-ASCII term, and as
   UTF-16), any extra field in the zip (timezone, uid/gid; in the central directory or in a local header), entries
   with more than one timestamp (or a local header's time differing from the central directory's), a zip or entry
   comment, any byte of the file outside its entries and directory (prepended data, a gap between entries), a
   directory entry carrying data, an encrypted entry, an unsafe entry name, an entry name repeated (compared without
   case) or holding a control character, an entry compressed with anything but stored or deflated (the two Kodi
   reads), bytes in an entry's data that decompression does not return, a symlink out of the zip, an archive inside
   it, a debug or log file (also anything in a `.dSYM` bundle), a desktop's folder metadata (`.DS_Store`, `._*`,
   `__MACOSX/`, `Thumbs.db`, `desktop.ini`), an ELF library that is not stripped (`.debug_*`, `.zdebug_*`, `.symtab`),
   and a release that is missing an asset or carries an unexpected one.
   With `--expect-release` it also opens the zips: each addon zip must hold only `pvr.dispatcharr-unofficial/`, its
   `addon.xml` must carry that id and the version (CoreELEC's, the version plus its package revision), and its library
   must be the binary its name promises (a PE x86-64 DLL, a Mach-O arm64 dylib, an ELF of the right class and machine);
   the six addon zips must share one timestamp and declare one identical set of `kodi.binary.*` imports, with
   `kodi.binary.instance.pvr` at this branch's major (a zip built against another Kodi tree, or for the other Kodi
   line, fails), and each one's `resources/` must be the tag's, line endings folded (CoreELEC's packaging may add its
   `fanart.png`); each plugin zip must hold only its own folder, its `plugin.json`
   version must equal its `Plugin` class version and the tag's `plugin.json`, its files must be the tag's plugin
   folder byte for byte (less `tests/` and `__pycache__/`), and it must be no older than the addon zips. An empty
   `--blocklist` or `--expect-release` (an unset variable), a version that is not three dot-separated numbers, a
   `--blocklist` path or a set `$PRIVACY_BLOCKLIST` that does not exist, a list with no terms (with
   `--require-blocklist`) and a UTF-16 list are errors. The handful of upstream strings it has to allow (the Windows
   zip's two prebuilt DLLs carry Kodi's own dependency-build path) are listed in the script with the reason each
   is safe. On every zip, with or without `--expect-release`, a repository addon naming an `http://` URL fails
   (`tools/build_kodi_repo.py` refuses one unless given `--allow-http`, for a local test server only). CI runs the
   pattern half of the same gate on every zip it builds; only a local run has the blocklist. Fix the cause and rebuild, never edit the gate to make
   a zip pass.
5. Only then publish: `gh release create <tag> --title <tag> --notes-file <notes> <the eight zips>`. The release page and its notes are made by hand; the notes rules are below.
6. Point the Kodi repository at the new release ("Distribution: the Kodi repository" below), from the same zips. A
   pre-release is served too: the repository has no separate beta line.

A zip that is rebuilt for any reason goes through steps 3 and 4 again; the gate checks the zip that will be
uploaded, not an earlier copy.

**Release notes.** When the tag bundles a plugin version that did not move for this release, the notes inline that plugin's
own Added/Fixed bullets from `CHANGELOG.md` in the release body itself, not a pointer to the file (a separate page, off the
release page). `CHANGELOG.md` keeps each piece's entry separate; only the posted notes duplicate, and a posted note is a
frozen snapshot, so the copies cannot drift. Keep the heading hierarchy when copying: the addon is `## [x.y.z] - date`
with its categories (`### Fixed`) beneath it, each bundled plugin is a `## Bundled plugin: <name>` group with one
`### [version] - date` per version, and that version's categories are `####`. Demoting the version headings without
their categories makes "Fixed" a sibling of the version it belongs to (the 0.12.0 notes had this until 2026-10-10).
A later correction to the release, such as a replaced zip, goes in a dated "Update" paragraph under the intro, and the
same paragraph goes in `CHANGELOG.md`'s entry.

**A plugin-only fix after its addon release shipped.** Plugins have no tags of their own; their zips ride on whichever
addon tag exists, so a fix merged after the release leaves the published zip stale (a header-injection fix in
`timeshift_buffer` 0.6.2 missed 0.9.4 by hours and the vulnerable 0.6.1 shipped until it was noticed). **The standing rule (2026-10-10).** Replace the release's zip when the fix is security-relevant, or is a bug a user of the
shipped zip would actually hit. Do not replace it for cosmetic changes, docs, internal refactors or fixes for behaviour the
shipped build cannot reach; those wait for the next addon release, since replacing a gated public asset carries risk of its
own and one refresh of a bundle of small fixes beats one per fix. The replacement still needs the user's go-ahead, because
it publishes to the public release. When it applies, do not wait for the next release: rebuild just that plugin's zip from the branch of the release being refreshed (the plugins are the same files on
`Omega` and `Piers`, [BRANCHES.md](BRANCHES.md)) the way
`package-dispatcharr-plugins` does, with the same tool (`tools/zip_plugins.py`, the one definition of what a plugin
zip holds), from a `git archive` export of that branch's commit rather than the working tree, so an uncommitted edit or
a stray file beside the plugin cannot ride along:

```bash
stamp="$(git log -1 --format=%ct <commit>)"  # here, in the repository: the export is not one
mkdir <export> && git archive <commit> tools dispatcharr-plugin | tar -x -C <export>
cd <export> && python3 tools/zip_plugins.py "$stamp" dispatcharr-plugin dist "$plugin"
```

(The tool gives every entry the commit's time in UTC and no extra field, which the gate requires; a bare `zip` stores
the local and the UTC time of every entry, which publishes the build machine's timezone. An export of a commit from
before 2026-11-26 has no `tools/zip_plugins.py`: run this checkout's copy over it.) Run the export's
gate on the new zip (`python3 tools/check_release_zip.py --require-blocklist dist/${plugin}.zip`). Not with
`--expect-release` over the whole set: that would also hold the release's other plugin zip against this commit, where
that plugin may have moved on since the tag, so here the export is what keeps the zip to committed files. Then `gh
release upload <tag> <zip> --clobber` onto the existing release (no new tag, no new addon build), and add a dated
addendum to the release notes inlining the fix and correct any now-false "neither plugin changed" sentence.

## Distribution: the Kodi repository

*(Added 2026-10-19.)* Besides the zips on each release, the addon is offered through a Kodi repository, so Kodi picks
the build itself and installs new releases automatically (README.md's "Installing"). It is a static site built by
`tools/build_kodi_repo.py` and served by GitHub Pages from the GitHub repository's `gh-pages` branch, at
`https://bruiserbrody17.github.io/pvr.dispatcharr-unofficial/`:

| Path | What |
| --- | --- |
| `index.html` | the page a user opens as a Kodi file source; its one Kodi-readable link is the repository zip |
| `repository.dispatcharr-unofficial-<v>.zip` | the repository addon (source: `kodi-repository/repository.dispatcharr-unofficial/addon.xml.in`) |
| `repo/addons.xml`, `.sha256` | the repository addon's own index, so it can update itself |
| `kodi21/addons.xml`, `.sha256`, `art/` | the Kodi 21 build of each platform, from the latest `Omega` release |
| `kodi22/addons.xml`, `.sha256`, `art/` | the same for Kodi 22, from the latest `Piers` release |

The addon zips are not copied to the site. Each index entry names its zip under
`https://github.com/BruiserBrody17/pvr.dispatcharr-unofficial/releases/download/` with a `<path>` (`<tag>/<asset>`),
so Kodi downloads the release assets that passed the gate, following GitHub's redirect. There are no per-zip hashes
(Kodi's `<hashes>` would need a `.sha256` next to every zip, extra release assets in the same release, so they
would not catch a swapped zip; `docs/CLOSED_ITEMS.md`, "The Kodi repository checks nothing per zip"); the zips come
over HTTPS. The tool refuses to write an index `<path>` that is not plain names joined by `/`.

**Updating it, after a release is published** (step 5 of "Release assets" above; never before, or the index names
zips that are not there yet). Rewrite only the line that released, from the same eight gated zips (the plugin zips
are skipped):

```bash
git clone --branch gh-pages https://github.com/BruiserBrody17/pvr.dispatcharr-unofficial.git site
python3 tools/build_kodi_repo.py index --kodi 22 --tag 0.14.1-Piers --site site <the eight zips>
git -C site add -A && git -C site commit -m "Kodi 22: 0.14.1" && git -C site push
```

The tool refuses a tag that does not name the line's branch (`-Omega` for Kodi 21, `-Piers` for Kodi 22), a set
without all six of the line's addon zips, a zip whose version is not the tag's (CoreELEC's must carry its `.1` revision,
every other build must not), whose PVR API is the other Kodi's (`kodi.binary.instance.pvr` 8.x is Kodi 21, 9.x Kodi
22), whose own `<platform>` contradicts its file name, an unknown asset name or the other line's CoreELEC build, or two
builds of one platform; a failed run leaves the old index in place.

**Changing the repository addon itself:** edit `addon.xml.in` and raise its `version` (the fourth version number,
next to the addon's and the two plugins'; it moves only when this file changes), then
commit it, then `python3 tools/build_kodi_repo.py repository --site site` (entry times come from the source's last
commit, so the zip is reproducible; without `--time` it refuses while `kodi-repository/repository.dispatcharr-unofficial/`
holds anything that commit does not), run `python3 tools/check_release_zip.py --require-blocklist site/repository.dispatcharr-unofficial-*.zip`
(without `--expect-release`: it is not one of a release's eight assets), and commit to `gh-pages`. Installed copies
update themselves from `repo/addons.xml`.

What the index and the repository addon do, and why (read from Kodi's source, then confirmed live on 2026-10-19 on a
Linux Kodi 21.3 and the same machine's Kodi 22.0 RC1, the site served from that machine with the zips fetched from the
real GitHub releases):

- **Platform.** Kodi drops every index entry whose `<platform>` does not name the running platform
  (`CAddonInfoBuilder::PlatformSupportsAddon`). The zips' own tags are too vague for that (the Linux build says
  `linux`, which an ARM Linux also matches, and the CoreELEC zip's tag is empty, "every platform"; see the CoreELEC
  section above), so the index sets them from the asset name: `linux-x86_64` for the Linux build, `linux-aarch64` /
  `linux-armv7` for CoreELEC, the zip's own tag otherwise. Live, the Linux Kodi kept exactly the `linux-x86_64` entry.
  An ARM Linux that is not CoreELEC is offered the CoreELEC build (README.md says so).
  **Kodi 21's 32-bit CoreELEC is offered nothing** (GitHub issue #3, reported 2026-11-24; read from source on
  2026-11-30, not yet seen live here). Kodi adds `linux-armv7` to its list only when compiled with `__ARM_ARCH_7A__`,
  and CoreELEC 21's `arm` images (Amlogic-ng: `TARGET_CPU=cortex-a53`) compile with `-march=armv8-a+crc`
  (`config/arch.arm`), for which the CoreELEC toolchain defines `__ARM_ARCH_8A__` instead; CoreELEC's own Kodi fork at
  the commit `coreelec-21` builds has the same list. That Kodi accepts only `all` and `linux`. Tagging the entry
  `linux` would not do: every Linux Kodi 21 accepts it, and Kodi keeps the highest version of an addon across a
  repository's entries (`CAddonRepos::AddAddonIfLatest`), so the CoreELEC build's `<version>.1` would beat the x86_64
  build's `<version>` on a Linux PC and replace an installed copy. README.md and TROUBLESHOOTING.md send those users
  to the zip; `OPEN_ITEMS.md`'s "32-bit CoreELEC on Kodi 21 can't install from the repository" has the deferred fix.
  Kodi 22 adds `linux-armv8` for `__ARM_ARCH_8A__`, and `Piers`'s CoreELEC build is `aarch64` (`linux-aarch64`).
- **Kodi version.** A repository `<dir>` is used only when Kodi's `xbmc.addon` version (`ADDON_API` in Kodi's
  `version.txt`: 21.3.0 for Kodi 21.3, 21.90.901 for 22.0 RC1) lies within its `minversion`..`maxversion`
  (`CRepository::CRepository`). Live, Kodi 21.3 fetched only `kodi21/` and `repo/`, Kodi 22 only `kodi22/` and
  `repo/`.
- **Origin.** Kodi updates an addon only from the repository it was installed from; an addon installed from a zip has
  an empty origin and is checked against Kodi's official repository only (`CAddonRepos::DoAddonUpdateCheck`). Live, a
  zip-installed 0.12.0 was offered nothing although the index had 0.13.0. Installing it once from the repository
  (README.md's steps) asks to uninstall and replace the "manually installed" copy and then whether to remove its data;
  with No, the addon's `settings.xml` was byte-identical afterwards and the origin became the repository.
- **Updates.** With the origin set, changing the index from 0.12.0 to 0.13.0 and refreshing made Kodi install 0.13.0
  by itself within seconds (default "install updates automatically"), and starting Kodi 22 on the same profile
  replaced the now-incompatible Kodi 21 build with 0.14.0 from the `0.14.0-Piers` release.
- **The repository's own index is in `repo/`, not at the site root.** A user installs the zip by browsing the root as
  a file source; Kodi caches that listing (just the zip), and `CFile::Open` then answers "no such file" for anything
  else in that directory without asking the server (`g_directoryCache.FileExists` in `xbmc/filesystem/File.cpp`).
  With the index at the root, the repository failed to refresh in that session ("failed read ...addons.xml.sha256",
  no request in the server log). `tools/tests/test_build_kodi_repo.py` keeps every index out of the root.
- **The host must answer range requests.** Installing a zip straight from a web source reads it in place
  (`zip://http...`), with `Range` requests; Python's `http.server` ignores them and the install failed ("Requested
  range was not delivered by the server"; Kodi 21.3 then exited). GitHub Pages answers them (206), so a local test
  needs a range-capable server.

The site holds nothing a release does not already publish: the indexes are the zips' own `addon.xml` files plus a
path and platform, and the repository zip passes the same gate.

## What Windows TLS this addon actually uses (2026-10-02)

The Windows release zip carries `libcurl.dll` and `zlib.dll` (curl 7.67.0 with an OpenSSL 1.1.1d compiled into it), but they are not what runs. On a stock Kodi for Windows, `kodi.exe` already has its own `libcurl.dll` and `zlib.dll` (the same versions) loaded from its install directory, and Windows will not load a second DLL under a name that is already loaded, so the addon's HTTPS goes through Kodi's copy -- checked on a real Kodi 21.3 install by listing the modules of the running process. That makes this addon's TLS exactly as current as Kodi's own, an upstream dependency shared by every addon and by Kodi itself; Kodi's dependency mirror has no newer prebuilt x64 curl than 7.67.0 to move to. The bundled copies are kept only so the addon still loads on a Kodi build that does not ship its own. If this ever needs to change, the realistic route is building a current curl from a pinned source commit with Schannel and linking it statically into the addon DLL on Windows -- a build-system change that diverges from Kodi's own choice and alters certificate and revocation behaviour, so it is a deliberate project, not a version bump (`docs/CLOSED_ITEMS.md`, "Windows release bundles end-of-life OpenSSL 1.1.1d and curl 7.67.0").
