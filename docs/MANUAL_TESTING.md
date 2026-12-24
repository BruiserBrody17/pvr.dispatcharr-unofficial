# Manual testing checklist

What a person has to do before a release, because neither the unit suites
(pure logic only) nor `tools/kodi_smoke_test.py` (JSON-RPC only: it can confirm
a playback position advanced, not that the picture is right) can reach it.
Each item says how to do it, what a pass looks like, and what automation
already covers so you do not repeat that. Dated results are from the lab run
of 2026-10-02 (Linux, Flatpak Kodi 21, a real Dispatcharr instance); anything
marked **lab-checked** was driven from there and needs a person only on
platforms the lab does not have.

Run `python3 tools/kodi_smoke_test.py --host <kodi> ...` first (its docstring has the
options; add `--allow-mutations` only against an instance where creating and
deleting a real timer is fine). A pass there is the precondition for everything
below, and it takes the API-level surface off this list. Turn **Enable verbose
debug logging** on in the addon's settings before any of it, and keep
`kodi.log` -- `Packet corrupt`, `large audio sync error` and the addon's own
`giving up` / `marking stream fatal` lines are what to look for.

Platforms: the lab runs of 2026-10-02 were on Linux; macOS got the smoke harness, a
timeshift session with seeks and an in-progress recording playback on the same day
(`docs/CLOSED_ITEMS.md`, "macOS build and smoke test of the hardening branch is stale").
To run Kodi on a machine whose own profile must not be touched, start it with a different
`HOME` (on macOS: `open -n --env HOME=<dir> -a Kodi.app`), enable the JSON-RPC webserver in
that profile's `guisettings.xml`, put the built addon in its `addons` folder and enable it
with `Addons.SetAddonEnabled`; that profile's log is `<dir>/Library/Logs/kodi.log`.

## 1. Things only a person can judge

- **Picture and sound while playing.** Live (timeshift off, local, and
  server-side), a finished recording, a recording still in progress, and a
  catch-up programme, each for a few minutes with a seek in the middle. Pass:
  no repeated visible block/tear, no audio drift that does not settle within a
  few seconds of a seek. A short audio-sync warning right after a seek is
  normal; a sustained one is not. `Packet corrupt` lines should not appear at
  all on `timeshift_buffer` 0.8.0 or later (the earlier plugin produced about
  one per segment).
- **The settings dialog itself.** Open it from Add-ons -> PVR clients ->
  Configure (opening it any other way leaves it unbound to the addon and tests
  the wrong thing). Enter host and credentials from nothing, change a value,
  press OK and Cancel, reopen. Pass: values stick or revert as expected, no
  restart prompt for a change that needs none (the API key is the case that used to
  restart for nothing). JSON-RPC cannot type into it.
- **The skin's own views.** Channel list with logos, the guide grid, the
  Recordings and Timers lists, the timer dialog (one-time, series, recurring),
  and the "Play recording" / scheduling-conflict dialogs. The smoke test avoids
  triggering the dialogs on purpose.

## 2. Real hardware

Not substituted for by a virtual GPU or a laptop.

- Hardware decode on the real device (VAAPI on Intel/AMD/NVIDIA Linux,
  DXVA2/D3D11VA on Windows, the platform decoder on Android, and CoreELEC on an
  ODROID N2+). Pass: live and recorded H.264/HEVC play without falling back to
  software decode noise in the log.
- Audio passthrough (AC3/DTS bitstreaming to a real receiver).
- CoreELEC specifically: install the package, confirm the addon loads at all
  (`docs/CLOSED_ITEMS.md`, "CoreELEC-built addon.xml has an empty <platform> tag").
  For that item, with a zip built from an untagged branch (below): copy it to the N2+,
  Settings -> Add-ons -> Install from zip file, then Add-ons -> My add-ons -> PVR clients.
  Pass: the addon installs without an "incompatible"/"unsupported platform" message, can be
  enabled, shows its channels, and `kodi.log` (`/storage/.kodi/temp/kodi.log`) has no
  `CAddonInfoBuilder::Generate: No platform for add-on` line. A blank tag is expected in its
  `addon.xml`. Then play a live channel for a minute so the library itself is exercised.
  Building that zip with no tag (needs the CoreELEC tree, `docs/BUILDING.md`): `git archive` the
  commit with `--prefix=pvr.dispatcharr-unofficial-<PKG_VERSION>/` into
  `sources/pvr.dispatcharr-unofficial/pvr.dispatcharr-unofficial-<PKG_VERSION>.tar.gz`, write its
  SHA256 into that file's `.sha256` sidecar and into the tree's copy of `package.mk` (never the
  repo's), delete the old `build/` and `install_pkg/` entries for the addon, and run
  `PROJECT=Amlogic-ce ARCH=aarch64 DEVICE=Amlogic-no ./scripts/create_addon pvr.dispatcharr-unofficial`
  (the `Piers` tree, `22.0-Piers_rc1`; on `Omega`'s `coreelec-21` it is `ARCH=arm DEVICE=Amlogic-ng`).
  If `target/addons/...` still holds an old zip, zip the installed `addon.xml`, `resources/` and
  the versioned `.so` yourself.
  Lab result (2026-10-02, a real N2+, CoreELEC Omega): installs, enables and creates the PVR
  client with the blank tag; the smoke harness passes (14 of 14 attempted); live 1080p H.264 through
  server-side timeshift uses the Amlogic hardware decoder (`CAMLCodec::OpenDecoder` 1920x1080 in the
  log) with no `Packet corrupt` or audio-sync errors over seeks and a pause. Still for a person on
  that hardware: audio passthrough, a long soak, and HEVC.
- **The released 0.12.0 zips on a real N2+ and a Mac (2026-10-07).** Tested as published (the zips downloaded back
  from the release, so the bytes the release page serves), not from a build tree.
  *CoreELEC, N2+ (CoreELEC 21.3 Omega):* the CoreELEC package (`pvr.dispatcharr-unofficial-0.12.0.1.zip`) installed
  over the `0.11.0` already there with its settings in place (the upgrade-in-place item in section 5, on this
  platform); Kodi listed `v0.12.0.1`, no `No platform for add-on` line, the blank `<platform>` tag as expected.
  The smoke harness passed 15 of 15 attempted (2 skipped, below) against the real instance, timers created and
  deleted included; a live channel played through server-side timeshift with the Amlogic hardware decoder
  (`CAMLCodec::OpenDecoder` 1920x1080 H.264), the addon logged seeks moving the stream position back and forward
  with a clamp at the tail, and a pause stopped frame output (about 14 frames in 6 s against about 100 per second
  playing) and resumed to full rate. No `Packet corrupt`, `large audio sync error` or `marking stream fatal` lines.
  *macOS, Apple silicon, Kodi 21.3, in a throwaway profile (`HOME` pointed elsewhere, deleted afterwards):* the
  macOS zip's two symlinks survived normalization and extraction, the addon loaded and enabled, and a fresh first
  run adopted the account's existing API key, synced the time zone from the server and detected the account as
  admin. The harness passed 16 of 17 (the one failure is the prompt below, which the harness now skips); live
  timeshift seek, catch-up, recorded and in-progress recording playback and the timer create/delete all passed,
  with no packet, audio-sync, fatal or addon error lines in the whole log.
  *Android (2026-10-07, the published Android zips, Dispatcharr 0.32.0):* a 32-bit ARM Android device
  (armeabi-v7a) and a 64-bit one (arm64-v8a), both running Kodi 21.3 with a `0.10.1` addon already
  installed. The zip's `libpvr.dispatcharr-unofficial.so` was extracted over the old
  addon (`adb push`, Kodi stopped), so this is also an upgrade across several releases with the old settings in
  place: both loaded it, kept their settings and had PVR up. Before running anything, the published libraries were
  checked offline: right ELF class and machine, linked only against `libc++_shared.so`, `libm`, `libdl` and `libc`,
  the addon entry points exported, and differing from the unscrubbed build only inside the blanked build-path strings.
  *64-bit:* the harness passed 14 of 17 with 2 skips (nothing was recording) and 1 failure that is not the addon (the
  group check, explained in `docs/CLOSED_ITEMS.md`): live timeshift seek, catch-up, recorded playback and seek, and creating and deleting a
  one-off timer and a recurring rule all passed on a real arm64 device.
  A second run on the 64-bit phone with a 9-minute recording in progress on the server passed 16 of 18 (one skip, one
  group-check failure, both explained): the in-progress recording playback and seek, catch-up, both timer kinds and the
  real-time push all passed, and that recording was then played in real time to its real end, where the stream stopped by
  itself (see `docs/API_NOTES.md`'s "Dispatcharr 0.32.0" for what changed on the server).
  *32-bit:* after a clean start with a working network the harness passed 11, with its timer checks skipped by the
  guide-id trap below, and live timeshift was driven by hand: `canseek` true within a few seconds, seeks back and
  forward through the addon's seek path (the log shows both directions, clamped at the live edge), pause and
  resume, 239 segment fetches, and no `Packet corrupt`, audio-sync, fatal or addon error lines. 32-bit ARM timers
  are covered by the N2+ run above.
  Still not done anywhere: audio passthrough, a long soak, and HEVC.
- **The `Piers` addon (0.14.0, built by hand from the branch head) on Kodi 22.0-RC1, on a Mac, two Android
  phones, a Linux desktop and a CoreELEC box (2026-10-16).** Not the release artefacts: nothing is tagged yet, so these are the hand-built zips that the
  release gate's content checks accept (`docs/BUILDING.md`). Each device ran a fresh Kodi 22 RC1 profile against a lab
  server, Kodi 21.3 untouched (macOS: the RC1 app copied to a separate folder and started with `HOME` pointed at a
  throwaway profile; Android: the 21.3 profile backed up, 21.3 uninstalled, RC1 installed, the addon and its settings
  copied in).
  *macOS, Apple silicon:* the addon loads and connects. The smoke harness passed 15 of 15 attempted once the traps
  below were out of the way: live and server-side timeshift (seek back 20 s), a completed recording (a 30 s forward
  seek landed on target), an in-progress recording (play and seek, with a test recording running; the two live
  checks skip themselves then and passed on a rerun without it) and catch-up. Kodi 22 itself opened two streams of
  one recording at once, which the per-id state served (`openStreams=2`, then closed in turn).
  *Android, 64-bit and 32-bit:* the addon loads (Android needed the brotli link fix, `docs/BUILDING.md`), and each
  passed 12 of 15 with 3 skips on its first run, the 64-bit phone 13 of 15 with a test recording running. On both,
  an in-progress and a completed recording played and seeked, and catch-up played; on the 32-bit one catch-up only
  worked after Kodi finished its first-run guide write (trap 3 below; about 45 minutes).
  *Traps these runs added, none of them the addon:* (a) the first smoke run on a fresh Kodi 22 profile on the Mac
  failed its first playback check (position stuck at 0) and Kodi then hung for good. A stack sample showed Kodi's own
  deadlock: the main thread in Kodi's stop-playing path joining the `VideoPlayer` thread, which was waiting
  on the main thread to switch to full-screen video (its video-resolution switch). Stopping a player while
  it is still starting causes it; after a restart the same recordings played and seeked fine, so give a fresh profile
  a minute after its first start before running the harness. (b) The harness's in-progress check pairs a
  `recording`-state timer with the first recording of the same title, so a recurring rule can make it pick an older
  `interrupted` occurrence (zero bytes, playlist 404); with nothing really recording that fails the check's choice,
  not playback. Start a test recording on the channel under test before the run. (c) The recording seek checks used
  to read `canseek` once and skipped on a slow device; they now poll like the live one (`docs/TEST_COVERAGE.md`).
  *Linux desktop, x86-64 (Flatpak):* Kodi 22.0-RC1 from the Flathub beta branch (the same `28ea2eac1eb` commit CI pins;
  needs the `flathub-beta` remote and the `org.freedesktop.Platform//26.08` runtime), the addon zip CI built from the
  tree, on the lab VM with its Kodi 21.3 profile backed up and restored afterwards. The smoke harness passed 15 of 15
  attempted over three runs: 12 with a test recording running (its live checks skip themselves and catch-up skipped
  because the guide ids had not been written yet, trap 3), then 15 once it was stopped. The log has no `Packet
  corrupt`, audio-sync or fatal lines, Kodi 22 again opened two streams of one recording at once, and the only addon
  error is the 404 of the `interrupted` recording above, which Kodi 22 probes in the background. (d) Kodi 22 copies the
  21.x guide database (`Epg16.db`) to `Epg22.db` and then fails to upgrade it (`index
  idx_epg_idEpg_iStartTime already exists`), after which every guide read logs `no such column: sParentalRatingIcon`;
  deleting both guide databases (Kodi rebuilds the guide from the addon) cleared it. That is Kodi's own upgrade path,
  not the addon's, but a user who moves a long-lived Kodi 21 profile to Kodi 22 may see an empty or erroring guide.
  *CoreELEC, ODROID-N2+ (2026-10-16):* a freshly wiped box on the CoreELEC 22.0 Piers nightly of that day
  (`Amlogic-no`, aarch64; its Kodi reports `22.0-RC1 (21.90.901)` on a commit newer than the one CI pins and declares
  `kodi.binary.global.main` 2.0.4), with the hand-built CoreELEC zip (`0.14.0.1`, built from `Piers` against the
  `22.0-Piers_rc1` CoreELEC tree) unzipped into `/storage/.kodi/addons`. The addon built for 2.0.3 loaded and enabled
  without complaint. The smoke harness passed 13 of 13 attempted over three runs (the in-progress checks passed on a run
  with a test recording going, the live ones on a run without); live H.264 and recorded playback opened the Amlogic
  hardware decoder (`CAMLCodec::OpenDecoder`) and the log has no `Packet corrupt`, audio-sync or fatal lines. A fresh
  CoreELEC does not ship `inputstream.ffmpegdirect`: catch-up (which the addon sends through it) failed with no
  player until Kodi's "Add-on required" prompt was accepted, after which it played. One run's `recorded_playback_seek`
  failed once (it started 1159 s into the recording and the seek landed 2 s on) and then passed seven times in a row,
  by the harness and by hand at several positions including that one; not reproduced, so noted rather than explained.
  Still not done on Kodi 22: audio passthrough, a long soak, HEVC.
- **Traps the 2026-10-07 device runs hit, none of them the addon:**
  1. **Kodi's own "Play recording" / "Switch to channel" prompt** (a `DialogConfirm`) appears when a channel's
     current programme has a recording, and being modal it makes `Player.Open` hang and stalls the JSON-RPC calls
     that need Kodi's main thread (`XBMC.GetInfoBooleans` still answers, which is how to see it:
     `System.HasActiveModalDialog`). The harness's `isrecording` guard does not catch every case. The harness now
     skips such a check with that explanation instead of failing it; never dismiss the prompt with synthetic input
     from a script (the harness's own resume-dialog helper explains why), do it on the device or pick another
     channel.
  2. **Channel ids belong to a Kodi profile.** `--channel-id` taken from one device is meaningless in a fresh
     profile (`Invalid params` from `PVR.GetBroadcasts`); look the channel up in the profile under test.
  3. **Kodi's guide ids arrive minutes after a start** (found on the Android runs): a timer is created from a
     guide entry's `broadcastid`, which Kodi assigns when it writes the entry to its own EPG database. On a freshly
     started Kodi the guide is readable long before that: about 5 minutes on the 64-bit phone, over 10 on the
     32-bit one (the same slowness `docs/BUILDING.md`'s Android section describes).
     The harness now skips its timer checks with that explanation instead of crashing; wait and rerun.
  4. **Wireless debugging needs pairing once per computer** (`adb pair <ip>:<pairing port>`, then `adb connect` on
     the connect port); a connect port that is open but refuses is that, not a network fault. And a device on a
     network that cannot reach Dispatcharr shows as `Timeout was reached` for every startup read; the addon
     recovers on its own once the path opens, but the first harness run after it is not representative: restart Kodi.
  5. **A Kodi that starts on its profile Login screen has no PVR manager yet** (`PVR.GetProperties` answers `-32100`
     and `System.CurrentWindow` is `Login screen`), so a restart looks like a broken addon: load a profile
     (`Profiles.LoadProfile`) and the client is up in about ten seconds with no addon toggle.
- **Traps when scripting Kodi through JSON-RPC, on any platform:**
  1. `Player.Open` on a recording that has a resume bookmark raises a "Resume / Play from beginning" dialog that
     silently blocks every later call, and `{"resume": false}` doesn't suppress it. Use a fresh recording, or check
     `GUI.GetProperties` for a stuck dialog before sending any key.
  2. Never send blind `Input` keystrokes to get past a stall. On one real run the focus was Kodi's power menu and the
     keystrokes shut the machine down.
  3. `Player.Seek` returns at once with the old position; poll until the position changes.

## 3. Long-running conditions

- **Soak.** Play a live channel for at least 30 minutes, with a big step back
  every few minutes and a pause now and then, sampling the Kodi process's resident
  memory each minute. Pass: playback never stops by itself, memory settles rather than
  climbing steadily. Lab-checked (2026-10-02, plugin 0.8.0, server-side
  timeshift): 30 minutes, a step back every 5 minutes and a 10 s pause every 7,
  resident memory essentially flat between the first and last sample (29 samples), playback never stopped, zero `Packet corrupt`, zero fatal-stream
  lines, zero addon errors. Hours-long runs are still a person's job.
- **The rolling window.** Set the plugin's `buffer_minutes` to 1, play, pause for
  longer than two minutes, resume. Pass: playback continues from the oldest
  segment still held (the log says it moved forward), no fatal error.
  Lab-checked on `timeshift_buffer` 0.8.0.
- **A refresh on the server reaches Kodi within minutes.** With "Enable real-time recording/timer updates" on, refresh the EPG source in
  Dispatcharr (the Sources page, or `POST /api/epg/import/` with the source's id) and watch Kodi's log with debug
  logging on: when the source finishes parsing, a line says the guide will be fetched again shortly, and one to
  two minutes later (60 s, or 5 minutes after the last guide load if that is later, see `docs/EPG.md`) the guide is downloaded again and the
  channels whose guide changed are updated (the log says how many of how many). Refresh an M3U account that changes channels (or just trigger its refresh,
  `POST /api/m3u/refresh/<id>/`: one that changes none is correctly ignored) and the channel list is fetched again
  within a minute. Pass: both happen without waiting for the polling interval. See `docs/EPG.md`'s section on refresh events.
- **Rule renewal.** With a recurring rule the addon created, leave Kodi running
  across a renewal; the rule's end date should move forward without anyone touching it.
  Needs real elapsed time (the renewal fires on its own schedule).

## 4. When the server is unreachable or misbehaving

Lab-checked with a TCP forwarder in front of Dispatcharr that could refuse,
drop or hang connections on demand, and Kodi's addon host pointed at it
(the plugin's segment port needs forwarding too). Do the same on any new
platform, or by pulling the network cable.

| Cut | Expected | Lab result (2026-10-02) |
|---|---|---|
| Live timeshift, connections refused for 8 s and for 20 s | Playback stalls, then resumes | Both survive, measured at the live edge where Kodi has nothing buffered. **Before the fix it did not:** four refused fetches in a row, about two seconds, marked the stream dead for good; and a first version of the fix, which returned zero-byte reads to Kodi, still lost the stream after about five seconds there |
| Live timeshift, refused for 45 s | Playback ends cleanly, no hang, UI stays responsive | Ends (Kodi gives up at about 40 s, as does the plugin's 30 s idle timeout); UI answered every ping in 0.3 s |
| Live timeshift, connections hang for 20 s | UI never blocks; playback resumes | UI fine, playback resumed |
| Completed recording, refused for 12 s | Playback resumes | Survives. **Before the fix it ended** after about 8 s |
| In-progress recording, refused for 12 s | Playback resumes | Survives |
| Server down when Kodi starts | Channels and guide kept; recovers within about a minute of the server returning | Confirmed 2026-09-30, `docs/CLOSED_ITEMS.md` |

Not done: a provider-side concurrent-stream limit hit on purpose, and a full
disk during a recording (both need the real conditions).

## 5. Clean install and upgrade

- **Fresh first run.** Move the addon's `addon_data` folder aside, leave only the
  host and credentials, start Kodi. Pass: it adopts the account's existing API key
  rather than generating a new one (generating one logs out every other client of
  that account), fills in the timezone, loads channels and guide, plays live.
  Lab-checked on the addon side (channels, a channel's guide, recordings, timers
  and live playback all came up, no errors). A brand-new Kodi
  profile (empty PVR database) was not tried.
- **Upgrade in place.** Install the new zip over an older version with the old
  settings in place. Pass: the addon starts, settings survive, nothing re-prompts.
  Not lab-checked: it needs an older released build to install over.
- **Plugin pairings.** The addon with the previous `timeshift_buffer`, and the new
  plugin with the previous addon, both play (the lab checked 0.8.0 with the
  current addon, and 0.7.0 with it).

## 6. More than one client

- Two Kodi installs playing the same channel at once with server-side timeshift:
  both play, stopping one leaves the other playing, stopping the last tears the
  buffer down. Lab-checked at the plugin level with a second viewer added and
  removed through the plugin's own API while Kodi played (2 viewers, "buffer still
  active for other viewers", then none left once Kodi stopped); two real Kodi
  installs at once is the part to repeat by hand.
- Several recorded streams in one Kodi 22 (`Piers` branch only; Kodi 21 keeps one). Kodi opens a second recorded
  stream before it closes the first. With debug logging on, start a recording, then start another within a second
  or two (JSON-RPC `Player.Open` twice in a loop does it): pass is the second plays while the first tears down,
  `kodi.log` shows `OpenRecordedStream: ... streamId=` with different ids and `openStreams=` going 1, 2, 1. Repeat with a completed and an in-progress recording. Stop playback:
  `CloseRecordedStream: ... openStreams=0`. The same recording twice cannot be had this way (checked live
  2026-10-17): Kodi 22 does not reopen the item already playing (`Player.Open` of it leaves the one stream playing
  on), and its stream-details probe skips a recording it still counts as in progress. The case Kodi 22 does produce
  is that probe opening a recording that has just finished while it is watched: start a test recording, play it,
  stop the recording (`PVR.Record` with `record: false`), then show the Home or recordings window; the log has
  `CVideoThumbLoader ... trying to extract filestream details` and `openStreams=2` for the same recording id.
- Two installs sharing one account: neither should end up with a revoked key
  (`docs/CLOSED_ITEMS.md`, the two API-key entries).
