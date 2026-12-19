# pvr.dispatcharr-unofficial

**This is an unofficial, community-maintained addon.** It is not
affiliated with, endorsed by, or supported by the
[Dispatcharr](https://github.com/Dispatcharr/Dispatcharr) project, nor
by Kodi/Team Kodi -- it's a third-party client built against
Dispatcharr's public API, using Kodi's public addon interface. Please
don't file addon bugs on Dispatcharr's or Kodi's own issue trackers,
and don't expect either project's maintainers to support this addon.

A Kodi PVR (Live TV / DVR) addon for [Dispatcharr](https://github.com/Dispatcharr/Dispatcharr),
built against Dispatcharr's native REST API rather than its Xtream Codes
compatibility layer, so channels, EPG, live TV, and recordings in Kodi map
directly onto Dispatcharr's own backend and settings.

**Get it** from the project's Kodi repository (see [Installing](#installing)): Kodi then picks the right build for your
platform and Kodi version and keeps it up to date.

**Which version**: a build for one Kodi major version is refused by the other.

- Kodi 21 ("Omega"): the `0.13.x` releases, from this branch (`Omega`).
- Kodi 22 ("Piers"): the `0.14.x` releases, from the `Piers` branch. They are built against Kodi 22.0 RC1 and marked
  pre-releases on GitHub while Kodi 22 is a release candidate, so GitHub does not show them as the "latest" release.

**Platforms**:

| Platform | Addon zip name ends in |
|---|---|
| Windows (64-bit) | `-windows-x86_64.zip` |
| macOS (Apple Silicon) | `-osx-arm64.zip` |
| Linux (x86_64) | `-linux.zip` |
| Android (64-bit / 32-bit ARM) | `-android-aarch64.zip` / `-android-armv7.zip` |
| CoreELEC (tested on an ODROID N2+) | Kodi 22: `-coreelec-aarch64.zip`; Kodi 21: `-coreelec-armv7.zip` |

There is no build for Intel Macs, 32-bit Windows or 32-bit x86 Linux.

**Status**: pre-1.0 and maintained by one person, so expect rough edges. Verified against Dispatcharr `0.34.1` (and
`0.33.0` and `0.32.0` before it). Dispatcharr's API has changed shape across releases before, so other versions may not
work; bug reports with the detail the issue template asks for help. On Dispatcharr 0.34, Server-side timeshift can stop
working until Dispatcharr is restarted; use addon `0.14.5` (Kodi 22) or `0.13.5` (Kodi 21) or later with
`timeshift_buffer` 0.8.19 or later, and see
[Troubleshooting](docs/TROUBLESHOOTING.md#server-side-live-tv-stops-working-on-every-channel-until-dispatcharr-is-restarted).

## Features

- Channel and channel-group listing, with EPG (posters, New/Premiere/Live
  badges, genre, cast, episode names where the EPG source provides them)
- Live TV playback, with optional pause/rewind/seek -- either server-side
  via a companion Dispatcharr plugin, or entirely on-device with no
  Dispatcharr admin account needed (see below)
- Recording playback, including watching a recording while it's still
  being written
- Recording pre/post padding, synced with Dispatcharr's own global
  setting (needs an admin account to change -- see below)
- Commercial-break markers on a recording's seekbar, for recordings
  Dispatcharr's comskip integration has marked (needs the
  `recording_edl` companion plugin)
- One-time, series and recurring (day-of-week) timers, editable from Kodi's timer list. A recurring rule made in Kodi
  shows a `[Kodi]` tag in Dispatcharr's web UI: the addon keeps extending the end date of tagged rules and never touches
  rules you made in Dispatcharr. Remove the tag to stop that, or add it to a rule's name to have it kept going
- Series rules made from Kodi can match the title exactly (the default), anywhere in it, or as whole words (the setting
  "Series rules made here: how the title is matched"); rules made in Dispatcharr are never changed by it
- Catch-up/archive playback ("play from guide") for channels whose
  provider supports it
- Optional real-time updates: most recording and timer changes made elsewhere (another Kodi, Dispatcharr's web UI) show
  up at once instead of at the next periodic refresh (5 minutes by default), and a finished EPG or M3U refresh in
  Dispatcharr brings the new guide or channel list within minutes instead of hours

## Companion Dispatcharr plugins

Two optional server-side plugins live in `dispatcharr-plugin/` in this
repo and install separately on your Dispatcharr instance (not through
Kodi):

- **`timeshift_buffer`** -- enables server-side live TV pause/rewind/seek
  (**Live TV pause/rewind (timeshift)** set to **Server-side (Dispatcharr plugin)**): one buffer per channel,
  shared across every device currently watching, torn down as soon as the
  last viewer stops. Needs an admin account (see [Configuration](#configuration)). Without one, use **Local (this device)**
  instead: pause/rewind buffered on the Kodi device itself via
  `inputstream.ffmpegdirect`, no admin account or server-side plugin
  needed, but local-only and gone on restart. **Off** (the default) is a
  plain live stream, no pause/rewind, no extra dependency.
- **`recording_edl`** -- exposes comskip commercial-break markers to Kodi.
  Also needs an admin account. Optional; without it
  (or with a non-admin account), recordings just show no markers --
  playback itself is unaffected.

Each has its own README with install steps.

## Installing

### From the repository (recommended: Kodi keeps it up to date)

The project's own Kodi repository (unofficial, like the addon) gives Kodi the right build for your platform and Kodi
version and installs new releases automatically.

1. In Kodi, allow add-ons from outside the official repository: **Settings -> System -> Add-ons -> Unknown sources**.
2. **Settings -> File manager -> Add source**, enter `https://bruiserbrody17.github.io/pvr.dispatcharr-unofficial/`
   and give it a name, for example `dispatcharr`.
3. **Add-ons -> Install from zip file**, open that source and select
   `repository.dispatcharr-unofficial-<version>.zip`.
4. **Add-ons -> Install from repository -> Dispatcharr PVR Client (Unofficial) Repository -> PVR clients ->
   Dispatcharr PVR Client (Unofficial) -> Install**.
5. Enable and configure it (below).

**Already installed it from a zip?** Kodi does not update an addon installed from a zip from any repository other
than Kodi's own, so do step 4 once anyway. Kodi warns that the manually installed version will be uninstalled and
replaced; answer **Yes**, then **No** when it asks whether to also remove the addon's data, which keeps your settings.

Kodi checks the repository for new releases on its own schedule. After an upgrade from Kodi 21 to Kodi 22 it
replaces the Kodi 21 build with the Kodi 22 one by itself. On Linux, the ARM build
offered is the CoreELEC one; it has only been tested on CoreELEC.

**32-bit CoreELEC on Kodi 21** (its `arm` images, such as Amlogic-ng): the repository can't offer the addon there, and
it shows only the repository itself. Install the `-coreelec-armv7.zip` from the newest `-Omega`
[release](https://github.com/BruiserBrody17/pvr.dispatcharr-unofficial/releases) with **Install from zip file**
instead (below), and repeat that for each new release.

### From a zip

1. On the [releases page](https://github.com/BruiserBrody17/pvr.dispatcharr-unofficial/releases), open the newest
   release whose tag ends in `-Piers` (Kodi 22) or `-Omega` (Kodi 21), and download the addon zip for your platform
   (table above). `timeshift_buffer.zip` and `recording_edl.zip` are the optional Dispatcharr plugins, not Kodi addons.
2. In Kodi: **Add-ons -> Install from zip file**, and select the
   downloaded zip. Updates are not installed automatically this way.

### Enabling it

Enable and configure the addon under **Settings -> PVR & Live TV ->
General -> PVR client add-ons** (or **Add-ons -> My add-ons -> PVR
clients**, the same list either way): select **Dispatcharr PVR
Client (Unofficial)**, enable it, then **Configure** (see below).

## Configuration

Set in Kodi's addon settings: Dispatcharr host, port, HTTPS toggle, username and password (your Dispatcharr login;
there is no separate "XC" login to enter). What the account needs, as set in Dispatcharr's user form (**User Level**,
and **DVR Access** for a Standard User):

| You want | Account |
|---|---|
| Live TV and the guide | Standard User or Admin |
| Also the recordings list and playback | Standard User with DVR Access **View** (the default) or **Manage**, or Admin |
| Scheduling, deleting and renaming recordings | Standard User with DVR Access **Manage**, or Admin |
| Server-side timeshift, commercial markers, changing recording padding | Admin |

A **Streamer** account can't be used: Dispatcharr refuses it the channel list, and the addon says so in a
notification. With a non-admin account the padding settings are greyed out (the current value is still read).
Repeated logins with wrong credentials can trip Dispatcharr's rate limit: nothing loads, and `kodi.log` has
`initial login failed: Dispatcharr returned HTTP 429`. Wait a few minutes before retrying.

This addon's "EPG refresh interval" is not Kodi's own Guide > "Update interval": see the setting's help text.

Most settings take effect immediately after saving. Connection settings
(host, port, HTTPS, username, password, API key, SSL certificate verification
and connection timeout) and real-time updates need the addon to restart: when
you save one, Kodi says so and restarts the addon by itself (playback stops
while it does). No Kodi restart is needed.

If something doesn't work as expected -- a channel that is slow to start, an empty guide, a recording that doesn't
show up on another device -- see [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md).

## Building

The addon builds only through Kodi's binary-addon build system, against a matching Kodi source tree; see
[docs/BUILDING.md](docs/BUILDING.md).

## More

[CHANGELOG.md](CHANGELOG.md) (what changed), [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md) (when something
doesn't work), [CONTRIBUTING.md](CONTRIBUTING.md), [SECURITY.md](SECURITY.md) (reporting a vulnerability). The rest of
`docs/` is engineering history, not user documentation; start at [docs/API_NOTES.md](docs/API_NOTES.md) if you want it.

## License

GPL-2.0-or-later, matching Kodi's own binary addon convention.
