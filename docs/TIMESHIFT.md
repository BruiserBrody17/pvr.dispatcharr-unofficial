*(part of the pvr.dispatcharr-unofficial notes -- see [API_NOTES.md](API_NOTES.md) for the index)*

# Live TV pause/rewind ("timeshift")

Requested as "timeshifting with the live TV buffer held on the Dispatcharr
side, similar to how tvheadend does timeshifting with Kodi." Originally
concluded Dispatcharr has no equivalent to TVHeadend's server-side rolling
live buffer, since there's nothing in its *core* API for one -- correct as
far as it goes, but **superseded below**: Dispatcharr does have a real,
documented server-side Python plugin system (`Plugins.md`/`Plugin_repo.md`
at its repo root), which turned out to be enough to build one after all.

Three implementations have existed at various points, picked by the
`live_timeshift_mode` setting (was a plain `enable_live_timeshift`
boolean before the server-side mode existed -- a deliberate breaking
settings change, not preserved as a migration, since this addon was still
effectively single-user at the time). **Local was removed** once
server-side proved stable through real use -- one less thing to choose
between, and one less dependency on a separate addon for live channel
playback at all. `live_timeshift_mode`'s value `1` (what local used to
mean) was deliberately left unreused rather than renumbering server-side
down to `1`. **`live_timeshift_mode` itself was then removed too, once
server-side had proven stable through further real use** -- server-side
timeshift became unconditional for a while, with no setting at all.

**That turned out to be a real problem for anyone who doesn't want (or
can't get) an admin-level Dispatcharr account**: the companion plugin's
`run/` API requires one (`IsAdmin`, see below), so with no setting at
all, live TV playback failed outright for a non-admin account -- not
just pause/rewind, playback itself. `live_timeshift_mode` was
**reintroduced** as a result, defaulting to `2` (server-side, matching
what every install already had with no setting present, so existing
users see no change) with `0` (Off) as an explicit opt-out -- a plain
live stream via `STREAMURL`, no companion plugin, no admin account, no
pause/rewind. Value `1` (local) stayed retired at the time, not
reintroduced alongside it -- **superseded below**: it was brought back
ahead of 1.0 once the admin requirement above turned out to be
unloosenable.

**Default flipped from server-side (`2`) to Off (`0`) ahead of 1.0.** The
`2` default above was deliberately chosen at the time to match every
existing install's behavior from the unconditional-server-side era, so
reintroducing the setting wouldn't itself change anything for users who
already had it working. But `OpenLiveStream()` hard-fails every live
channel (returns `false`, no fallback) when the account isn't admin or
the plugin isn't installed -- exactly the state of a brand-new install
before anyone's done that extra setup, which is the common case now that
this project has no installed base yet to preserve continuity for. Off
now ships as the default: live TV works immediately with zero extra
setup, and server-side pause/rewind is an explicit opt-in once the admin
account and plugin are in place. Purely a shipped-default change --
`settings.xml`'s `<default>` only applies to a fresh profile, so anyone
who already has this addon installed keeps whatever value they already
have on disk regardless.

**Local (`live_timeshift_mode = 1`) reintroduced.** Investigating whether
the server-side admin requirement above could be loosened (it can't --
confirmed against Dispatcharr's current source, see the "permission
requirement" section below: it's a blanket restriction on every plugin's
`run/` API, not something this addon or its companion plugin can work
around) surfaced that Local fills the exact gap that leaves: real
pause/rewind for an account that isn't (or can't be) a Dispatcharr admin,
with zero Dispatcharr-side cooperation at all. It was only ever removed
for complexity reduction once server-side proved stable, not because it
was broken -- the code below (restored essentially unchanged from before
its removal, see git history) sets `inputstream.ffmpegdirect`'s
`stream_mode: timeshift`, landing on ffmpegdirect's own dedicated
`TimeshiftStream` class rather than the generic one that the snapshot
workaround further below hit a confirmed, unfixable seek bug in.

**Confirmed live, not just by inference from the code path being
different**: opened a real channel (Channel E) under Local, `TimeshiftStream::
Start`/`DoReadWrite` in `kodi.log` confirmed ffmpegdirect actually
instantiated the dedicated class, `canseek: true`. A backward seek (30s)
logged `demuxer seek to: 5755.827300` / `..., success` with
ffmpegdirect's own `TimeshiftBuffer::Seek`/`TimeshiftSegment::Seek`
locating the exact segment and packet index, then a forward seek (30s)
back toward live succeeded the same way -- playback resumed cleanly both
times (`speed: 1`, no stuck `speed: 0`, no repeated identical failure the
way the snapshot path's `av_seek_frame` bug produced 4/4). Real pause/
rewind, working, no admin account, no server-side plugin.

**`inputstream.ffmpegdirect` declared as an optional addon.xml dependency,
not a required one.** Before this, a user could pick Local without
realizing the separate addon isn't installed, and only find out when
every live channel silently fails. Considered making it a *required*
`<import>` instead (Kodi would then auto-install it alongside this addon)
but traced Kodi's actual install path first
(`CAddonInstallJob::CheckDependencies()`/`Install()` in
`xbmc/addons/AddonInstaller.cpp`, confirmed against Kodi's current
source, not assumed): a required dependency that isn't available from any
of the user's enabled repositories fails the *entire* addon install, not
just the one feature that needs it -- confirmed this applies to a
zip-sideloaded install (`InstallFromZip()`) exactly the same as a
repository install, since both funnel through the same
`CAddonInstallJob`. That's a real risk for every installer, not just
Local-mode users, for a payoff that only helps Local-mode users, so
`optional="true"` instead: per the same source, Kodi's installer
completely ignores a missing optional dependency (doesn't install it,
doesn't block anything), so this is purely a documentation/discoverability
improvement -- Kodi now lists the relationship in this addon's own
metadata (confirmed live via `Addons.GetAddonDetails`: `"dependencies"`
includes `{"addonid": "inputstream.ffmpegdirect", ..., "optional": true}`,
`"broken": false`) -- not a behavior change. The help text's existing
warning ("must be installed or live channel playback fails outright")
remains the actual mechanism protecting a user from this mistake.

**Off** (`live_timeshift_mode = 0`): `GetChannelStreamProperties()` sets
`STREAMURL` directly to Dispatcharr's own live proxy URL
(`GetLiveStreamUrl()`), the same URL the plugin's own buffer reads from.
Kodi's generic `CCurlFile` opens it directly -- no inputstream addon, no
addon-side stream callback, no companion plugin, no elevated account.
Confirmed live: `canseek: false` (by design -- a plain stream has no
buffer to seek within), stable playback with real elapsed time
progressing and zero decode errors.

**A real bug, found by a user right after Off was reintroduced: changing
`live_timeshift_mode` via Kodi's settings GUI had no effect on an
already-running instance until Kodi was fully restarted.** Root cause,
confirmed directly in source: `PVRDispatcharr`'s constructor read every
setting exactly once (`kodi::addon::GetSettingInt(...)` etc.) into a
plain member, and nothing in this addon ever overrode Kodi's
settings-changed notification -- every consumer
(`GetChannelStreamProperties()`, `OpenLiveStream()`, ...) kept reading
that now-stale cached value indefinitely. Isolated cleanly (not just
inferred): started fresh with Off on disk, confirmed the Off-mode
property signature via a real `Play`; without restarting, edited
`settings.xml` to server-side (isolating "does the addon ever re-read
this" from whatever mechanism the GUI itself uses to notify the addon);
played the same channel again on the same still-running instance and got
the *identical* Off-mode signature -- proving the instance never re-read
it. **Silently defeated the entire point of the fix that just
reintroduced Off**: a user switching to it specifically because their
account isn't admin-level would still get an immediate playback failure
on the very first attempt after changing the setting, since the addon
kept trying the now-stale server-side/admin-only path until they figured
out to restart Kodi.

Fixed by implementing `kodi::addon::CAddonBase::SetSetting()` (in
`addon.cpp`'s `CAddonDispatcharr`, which Kodi calls once per changed
setting whenever the user edits addon settings via the GUI, without
restarting Kodi -- there's no per-instance equivalent wired into the PVR
C++ API, only this addon-base-level one, so `CAddonDispatcharr` tracks a
pointer to the `PVRDispatcharr` instance it created and forwards to a new
`OnAddonSettingChanged()` there). `live_timeshift_mode` and every other
setting this addon can safely apply without reconnecting
(`channel_refresh_hours`, `epg_refresh_hours`,
`enable_catchup_ffmpegdirect_seek`, `recording_refresh_minutes`,
`recurring_rule_utc_offset_minutes`, `debug_logging`; the list at the
time -- `OnAddonSettingChanged()` holds the current one, and `addon.cpp`
now forwards to every instance it created) now take effect
immediately, no restart needed -- each was already read from more than
one thread (Kodi's own PVR-calling threads plus this addon's background
refresh threads), so each became `std::atomic` rather than plain,
matching this project's own established data-race-fixing standard rather
than introducing a new unsynchronized-write path deliberately. The
Dispatcharr connection settings (`host`/`port`/`use_https`/`username`/
`password`/`verify_ssl`/`timeout`/`api_key`, baked into
`DispatcharrClient`'s `Config` at construction) and
`enable_realtime_updates` (would need dynamically starting/stopping a
background thread outside its normal constructor/destructor lifecycle)
are deliberately left restart-only -- `SetSetting()` returns
`ADDON_STATUS_NEED_RESTART` for those specifically, rather than silently
doing nothing.

Verified the fix doesn't regress anything (both timeshift modes still
confirmed working correctly against a real build with every setting
above converted to atomic), and that `OnAddonSettingChanged()` correctly
stays silent at normal startup (doesn't fire spuriously just from Kodi
loading the addon's current settings) via a temporary diagnostic log
line, removed before landing. Neither this addon's own dev environment
nor the session that found the original bug had GUI automation available
(both API/log-only access) -- a disable/re-enable of the addon via
JSON-RPC was tried as a possible substitute trigger and ruled out
(confirmed via `kodi.log` timestamps that it fully destroys and recreates
the PVR client instance, equivalent to a restart, not a test of the
live-update path at all).

**Confirmed end-to-end afterward by the same user who found the original
bug, through Kodi's real settings dialog**: flipped `live_timeshift_mode`
both directions (Off -> Server-side and back) and played a channel each
time with no Kodi restart in between -- the new mode was picked up
immediately both ways, the exact scenario the original bug report
described, now clean. (A follow-up attempt to also drive that same
dialog via JSON-RPC synthetic input, purely to have an automated
supplement to the direct user confirmation, hit its own unrelated wall --
the AddonSettings dialog's content rendered blank under screencapture and
didn't respond to `Input.Down`/`Input.Select`, while the rest of Kodi's
UI navigated normally in the same session and the user's own real mouse/
keyboard interaction with that exact dialog worked cleanly -- read as a
JSON-RPC-synthetic-input limitation specific to that one dialog, not an
addon or fix problem, and not chased further given the direct
confirmation already in hand.)

**Re-attempted later (2026-09-14) on a different real device (Linux/Kodi
Flatpak) with real
screenshot tooling this time (`tools/kodi_screenshot.py`, unavailable to
either earlier session) -- reproduces identically.** Opened the dialog
via `GUI.ActivateWindow` (`window: "addonsettings"`,
`parameters: ["pvr.dispatcharr-unofficial"]`; note `Addons.ExecuteAddon`
does *not* open it for this addon type -- it returns `"OK"` but
`GUI.GetProperties`'s `currentwindow` stays on `Home`, unlike a
script/plugin addon), confirmed via `currentwindow` actually landing on
`{"id": 10140, "label": "Add-on settings"}`. The resulting screenshot
still shows every category tab, the settings list, and the values pane
as blank placeholder rectangles with no text at all -- not a screenshot-
capture artifact, since the rest of that same screenshot (the top-left
debug overlay, the FPS/CPU counters) renders fine, and not a GPU-
acceleration artifact either, ruling out the two most obvious
explanations left open by the earlier finding. `Input.Down` produced no
visible change in the screenshot and `currentwindow` still reported
`10140` unchanged afterward -- consistent with, not just similar to, the
original finding: this dialog specifically doesn't respond to JSON-RPC
synthetic input, on two different devices, two different Kodi builds,
now confirmed with actual visual evidence both times rather than
inference. Still not chased further -- this is a Kodi-core rendering/
input-routing quirk specific to `CGUIDialogAddonSettings`, not something
addressable from this addon's own code, and real mouse/keyboard-driven
settings changes (the only way this dialog is actually used in practice)
already work correctly, confirmed above.

**Re-confirmed a third time (2026-09-15) on native Windows Kodi**,
same blank-placeholder-rectangles rendering, same no-response to
`Input.Down`, via the same `GUI.ActivateWindow`/screenshot approach --
`kodi_screenshot.py` itself doesn't work unmodified on Windows (its
remote-listing command assumes a bash shell; Windows' SSH default shell
doesn't understand `ls -t`), so this pass used `Input.ExecuteAction`
`"screenshot"` plus a manual SSH file pull instead. Three real devices,
three different Kodi builds (Linux/Flatpak twice, native Windows once)
now confirm the same specific `CGUIDialogAddonSettings` quirk. One new
piece of evidence gathered this time: backing out of the dialog with
`Input.Back` (not `Input.Select` -- confirmed safe and effective, unlike
blindly guessing which control is focused) revealed a queued
`"Information: The PVR backend does not allow to record this event."`
dialog underneath -- confirming Kodi's core PVR manager *does* surface a
real, single-button, user-facing dialog for a rejected `PVR.AddTimer`
call (see `docs/TROUBLESHOOTING.md`'s scheduling-conflict entry), just
deferred/queued rather than blocking the JSON-RPC response synchronously
in this instance.

**Follow-up bug in the live-apply mechanism itself, found via real
CoreELEC testing: any settings save at all silently restarted the PVR
client, defeating live-apply for every setting, not just the connection
ones.** Root cause: Kodi has a documented quirk where a settings-dialog
save's terminal `SetSetting()` call can arrive mislabeled with the name
of the *last* setting defined in `settings.xml` (`api_key`, in this
addon at the time) even when nothing about that setting actually changed. Since
`api_key` is one of the settings `OnAddonSettingChanged()` treats as
always needing a restart, this spurious re-notification triggered a
restart on *every* save -- confirmed live, reproducibly: saving
`debug_logging` alone, isolated, with nothing else touched, restarted the
instance every time. Fixed by caching the addon's own last-known value
for each restart-triggering setting (`m_lastAppliedConfig` in
`PVRDispatcharr.h`) and only actually requesting a restart when the
incoming value genuinely differs from that cache -- a spurious
re-notification carrying an unchanged value becomes a no-op instead.
Confirmed live afterward: the identical isolated `debug_logging` toggle,
repeated, produced no restart at all.

**Update (2026-09-26, a 22nd-pass audit): `recording_refresh_minutes`
was the one settings branch left without this same guard, found via a
project-wide review, not itself independently reproduced.** Every other
branch in `OnAddonSettingChanged()` already compares against a cached
last-applied value before acting -- but `recording_refresh_minutes`
unconditionally set `m_recordingRefreshIntervalChanged = true` and woke
the refresh thread on *every* notification, restart-triggering or not.
Since this addon's own `PersistApiKeyIfChanged()` self-heal is itself a
`SetSetting*()` call (triggering the identical Kodi-wide
re-notify-every-setting behavior this section's own root cause already
documents), and any ordinary settings-dialog save does too, this
restarted the refresh thread's own wait with the *full* interval on
every single save -- postponing the next recording/timer refresh and
`RenewRecurringRules()` pass by a full cycle each time, with frequent
saves able to delay it indefinitely. Fixed the same way as every other
guarded branch: only wakes the thread when the value genuinely changed.

**Local** (`live_timeshift_mode = 1`; removed once server-side proved
stable, then reintroduced -- see above): `GetChannelStreamProperties()`
routes live channel playback through `inputstream.ffmpegdirect`'s
`stream_mode: timeshift`. Confirmed
via ffmpegdirect's own README this is exactly what that mode is for:
adding pause/rewind to a plain, continuously-arriving live stream with no
backend cooperation required at all, by recording it to a local on-disk
buffer as it plays. The buffer lives on the Kodi device's own storage
(size/path/retention controlled by ffmpegdirect's own addon settings),
not on the Dispatcharr server, so it doesn't persist across a Kodi
restart and isn't shared between devices. Requires
`inputstream.ffmpegdirect` to be installed; if it isn't and this mode is
selected, live channel playback fails outright (not just timeshift).

Re-verified live end-to-end (2026-09-14, Linux/Kodi Flatpak, via
`tools/kodi_smoke_test.py`) after a long stretch of this project's own
testing having defaulted to Server-side mode: switched `live_timeshift_mode`
to `1` (requires a full Kodi restart to take effect, same as any other
addon setting change made outside Kodi's own settings dialog -- there's
no JSON-RPC method to write an addon setting directly, see
`tools/kodi_provision_linux_flatpak.sh`'s own header), confirmed via `kodi.log` that
`GetChannelStreamProperties()` genuinely set
`inputstream.ffmpegdirect.stream_mode = timeshift` (not silently falling
back to the default `PVR_STREAM_PROPERTY_STREAMURL`-only path) on every
live channel open, and that both plain playback and a relative backward
`Player.Seek` succeeded cleanly with playback continuing afterward --
no regressions found in this mode.

Re-verified again (2026-09-15, native Windows Kodi, same
`tools/kodi_smoke_test.py`-driven approach) since this addon's own
`inputstream.ffmpegdirect` dependency isn't installed by default on a
fresh Windows Kodi and isn't part of Kodi's official addon repository
browsable through the GUI/JSON-RPC -- it has to be fetched directly
from Kodi's own binary-addons mirror
(`mirrors.kodi.tv/addons/<codename>/inputstream.ffmpegdirect+windows-x86_64/`)
and side-loaded the same way this project's own addon zip is deployed.
One real snag worth remembering if this happens again: the first
download attempt over HTTP/2 silently corrupted the zip despite
`curl` reporting a matching `Content-Length` and a clean `200` --
confirmed via an MD5 mismatch against the mirror's own advertised
`content-md5` response header, not just "unzip failed" -- forcing
HTTP/1.1 (`curl --http1.1`) fixed it. A side-loaded addon also isn't
enabled by default the way an installed-through-Kodi's-own-UI one is;
needed an explicit `Addons.SetAddonEnabled` call. Once enabled, both
plain playback and a relative backward seek succeeded cleanly, and
`kodi.log` confirmed the same `inputstream.ffmpegdirect.stream_mode =
timeshift` signature as the Linux run -- no platform-specific
regressions found here either.

Re-verified a third time (2026-09-15, CoreELEC on a real ODROID N2+,
same `tools/kodi_smoke_test.py`-driven approach). Unlike Windows,
`inputstream.ffmpegdirect` came bundled and already enabled with this
device's CoreELEC build -- no side-loading needed. Hit the
same cold-boot PVR-manager-start quirk documented in
`docs/TROUBLESHOOTING.md` after the `settings.xml` edit + Kodi restart
needed to flip the mode (fixed the same way, an `Addons.SetAddonEnabled`
false-then-true toggle). Once the PVR manager came up, plain playback
and a relative backward seek both succeeded cleanly, and `kodi.log`
confirmed the same `inputstream.ffmpegdirect.stream_mode = timeshift`
signature as the other two platforms -- no CoreELEC-specific
regressions found either. Reverted back to Server-side (`2`) afterward,
confirmed via the same settings.xml/PVR-manager-available check.

Re-verified a fourth time (2026-09-15, a real macOS Kodi
install, same `tools/kodi_smoke_test.py`-driven approach), completing
this mode's coverage across all four target platforms. `kodi.log`
confirmed the same `inputstream.ffmpegdirect.stream_mode = timeshift`
signature, with real on-disk segment buffering and real 4K HEVC demux
against this account's own content. Plain playback passed immediately;
the seek check initially saw `canseek=false` right after opening (the
same transient just-opened-buffer pattern already documented for
Server-side mode -- see the "canseek" skip-guard entries elsewhere in
this file) and passed cleanly on retry a few seconds later. Reverted
back to Server-side (`2`) afterward, confirmed reverted.

Re-verified a fifth time (2026-09-16, two real Android devices -- an
older 32-bit ARM device and a newer 64-bit ARM device),
completing this mode's coverage on every target platform this project
supports. `inputstream.ffmpegdirect` isn't bundled with the official
Kodi-for-Android APK (unlike CoreELEC's own distribution) -- side-loaded
the matching real ABI build from
[Kodi's own mirror](https://mirrors.kodi.tv/addons/omega/) (`21.3.8`,
same version used on the other platforms this session), MD5-verified
against the mirror's own `Content-Md5` header (see `docs/BUILDING.md`'s
HTTP/2-corruption note for why this matters on this same mirror).
`kodi.log` on both devices confirmed genuine on-disk segment buffering
(`AddPacket - Writing new segment`, `TimeshiftSegment`) and a real
`Seek - Seek segment packet` entry for the backward seek, not a silent
fallback. Reverted `live_timeshift_mode` back to Server-side (`2`)
afterward on both devices, confirmed reverted -- same as every other
platform, the side-loaded `inputstream.ffmpegdirect` itself was left
installed (harmless while unused).

**Server-side** (`live_timeshift_mode = 2`): a genuine, TVHeadend-like
rolling buffer, held on the Dispatcharr server, with real pause/rewind/
fast-forward -- via a companion Dispatcharr plugin this addon ships
alongside itself (`dispatcharr-plugin/timeshift_buffer/` in this repo),
**not** built into Dispatcharr itself and not installed through Kodi. See
"The plugin's moving parts" at the end of this file and the plugin's
`plugin.py` for its design and the several live-tested dead ends that led
to its current shape (Django's `MEDIA_ROOT` static route turned out to be
unreachable due to a routing-order bug in Dispatcharr's own `urls.py`; the
plugin now runs its own minimal file server instead).

On this addon's side, `GetChannelStreamProperties()` for this mode leaves
`STREAMURL` unset entirely -- **not** the `inputstream.ffmpegdirect`
passthrough this paragraph originally described (see the investigation
below for why that approach's seeking turned out to be unfixable). Kodi
instead calls this addon's own `OpenLiveStream()`/`ReadLiveStream()`/
`SeekLiveStream()` (`PVRCapabilities::SetHandlesInputStream`), which call
`StartTimeshiftBuffer()` to ensure the plugin's buffer is running, then
serve it as a growing, byte-seekable stream via the plugin's
`get_live_manifest` action and Range-read segment files -- see "The
actual fix: this addon demuxes the buffer itself, not ffmpegdirect" below
for the full mechanism and its live confirmation.

**The buffer's actual lifetime, current design** (not the reaper-only
design some of this file's older investigation notes further down
describe -- that was superseded, see "Provider concurrent-stream limits"):
`CloseLiveTimeshiftStream()` calls `StopTimeshiftBuffer()` synchronously
on every `Close()`, including the `Close()` Kodi runs as part of quitting
while a channel is playing, passing this session's own `viewer_id`. The
plugin only actually tears down the underlying ffmpeg process once every
registered viewer has been removed this way (`plugin.py`'s `_stop_buffer()`)
-- with a single Kodi client watching, that means **quitting Kodi kills
the server-side buffer immediately**, confirmed live: Dispatcharr's own
status page drops the stream the moment Kodi closes, not after the 30s
heartbeat idle-timeout. The buffer only outlives a Kodi close/restart if
another device is still registered as a concurrent viewer of that same
channel at the time. See "Provider concurrent-stream limits" below for
the full reference-counting mechanism this relies on.

Two things confirmed against Dispatcharr's actual source before writing
the addon-side call, not assumed from `Plugins.md` alone:
- **The REST wrapper's response shape**: `apps/plugins/api_views.py`'s
  `PluginRunAPIView` always wraps whatever the plugin's own `run()`
  returned inside a top-level `"result"` key, alongside its own
  `"success"`/`"error"` -- so a plugin-level *logical* failure (e.g. the
  plugin's own `max_concurrent_buffers` cap) comes back as a normal HTTP
  200 with `"result": {"status": "error", ...}`, not as a non-2xx status.
  `StartTimeshiftBuffer()` has to check both layers. Dispatcharr 0.34.0
  changed this: such a result now comes back as an HTTP 500 with
  `"success": false` and the same `"result"` alongside, which
  `RequestPluginRun()` hands on as if it were the 200
  (`CLOSED_ITEMS.md`, "Dispatcharr 0.34 answers a plugin's own error with
  an HTTP 500").
- **The permission requirement**: `permission_classes_by_method["POST"] =
  [IsAdmin]` in `apps/accounts/permissions.py`, confirmed by tracing the
  actual mixin the view uses -- the plugin run endpoint requires an admin
  account (`user_level >= 10`), not just any authenticated user. This
  addon's existing JWT auth mechanism works fine as-is (permissions
  resolve against the live DB user, not token claims), but **the
  Dispatcharr account this addon is configured with must be an admin
  account**, or server-side timeshift fails with a 403: `OpenLiveStream()`
  returns `false` with a log line naming both possible causes (plugin not
  installed/enabled, or non-admin account) rather than a bare, unexplained
  failure. (Corrected 2026-11-29: this said `GetChannelStreamProperties()`
  surfaced it as `PVR_ERROR_SERVER_ERROR`; that function makes no plugin
  call in Server-side mode.)

  **Confirmed this is a blanket restriction, not specific to this
  plugin.** `apps/plugins/api_views.py`'s `PluginRunAPIView` resolves
  permissions via a `PluginAuthMixin` reading a hardcoded
  `permission_classes_by_method` table in `apps/accounts/permissions.py`
  -- `POST` (i.e. every `run/` action, for every plugin) maps to
  `[IsAdmin]` unconditionally, checked before the request ever reaches a
  plugin's own `run()`, so no plugin can loosen this for its own actions.
  This is a real gap compared to how Dispatcharr gates its own native
  recording playback (`RecordingViewSet`'s `file`/`hls` actions): those
  only require `dvr_access` of `view` or `manage` (`apps/channels/
  dvr_access.py`) -- and `view` is the *default* for any standard,
  non-admin account. Dispatcharr's permission model clearly already
  supports this finer-grained tier (`IsAdminOrDVRManager`/`IsDVRViewer`
  exist and gate the recording endpoints), it's just never been wired up
  to the plugin `run/` endpoint. Loosening this would need an upstream
  Dispatcharr change (e.g. letting a plugin declare a permission class per
  action); nothing on this addon's or plugin's side can work around it.

**Update (2026-09-09): a proactive, visible warning added on top of the
log-line-only failure above.** The existing behavior (a `kodi.log` line
naming both possible causes once a channel actually fails to open) is
real but easy to miss -- a user just sees every live channel fail to
play, with no on-screen explanation. Now checked once at startup
(reusing the same `DispatcharrClient::IsCurrentUserAdmin()` call already
made for the recording-padding greyout, see `docs/API_NOTES.md`'s
`/api/accounts/users/me/` entry): if `live_timeshift_mode` is configured
as Server-side but the account isn't admin, a `kodi::QueueNotification()`
warning fires immediately, not just after a real channel-open failure.
Deliberately a one-time startup notification rather than restricting the
`live_timeshift_mode` dropdown itself -- confirmed against Kodi's own
source (`xbmc/settings/lib/SettingDefinitions.h`'s
`IntegerSettingOption`/`TranslatableIntegerSettingOption`) that a Kodi
addon settings list control has no per-option enable/disable mechanism
at all, only the whole-setting `<dependencies>` gate already used for the
padding fields -- which would be the wrong tool here anyway, since
`Off`/`Local` need to stay selectable regardless of admin status.
Confirmed live via a temporary forced-non-admin override: the warning
appeared, with the real admin account restored afterward and confirmed
silent (no notification) on the next restart.

`StartTimeshiftBuffer()` built the final playlist URL from this addon's
own configured Dispatcharr host plus the port/path the plugin reports back
for its own file server (since the addon stopped handing Kodi the plugin's
playlist, what is built that way is the file server's segment base URL,
`BuildTimeshiftSegmentBaseUrl()` in `PluginUrlUtil.h`, from the start
answer or the manifest refresh; updated 2026-11-29),
deliberately always as `http://` regardless of
the `use_https` setting -- the plugin's minimal file server has no TLS of
its own and isn't assumed to sit behind whatever reverse-proxy/TLS
termination the main API port might. If your Dispatcharr deployment splits
those (a reverse proxy that only forwards the main API port at a given
hostname, with the plugin's own port needing separate exposure), that's a
known, documented limitation, not something solved for -- see the plugin's
own `README.md`.

**Verified live end-to-end -- playback works, but pause/rewind itself
doesn't, for a confirmed, architectural reason.** First live attempt hit
a 404 (`"Plugin not found"`): the registry key is the plugin's *folder
name*, and the zip built for an earlier manual install had extracted to a
generic `plugin/` folder rather than `timeshift_buffer/` -- fixed by
reinstalling under the correct folder name, not an addon-side bug. After
that, a real channel (Channel B, via `Player.Open`) opened cleanly through the
whole chain: `StartTimeshiftBuffer()` reached the plugin, got back a real
port/route, `inputstream.ffmpegdirect` opened
`http://<host>:9192/<uuid>/live.m3u8` successfully (`Input #0, hls`, `start:
1.412000`, correct 1920x1080 h264 + eac3 5.1 streams, clean player start,
no errors).

But `Player.GetProperties` reported `canseek: false`, and a `Player.Seek`
call failed outright (`-32100 Failed to execute method`), not just a
UI-level no-op -- confirmed real, not a stale report. This is the *same*
root cause already documented above for in-progress-recording "Play
live": Kodi's own PVR layer gates `canseek` on a known, *finite* total
duration, independent of whatever `INPUTSTREAM_SUPPORTS_SEEK` the
inputstream addon itself advertises -- and a perpetually-growing live
playlist (`Duration: N/A`, confirmed in the same log) can never provide
one by definition, no matter how this addon or the plugin behave. Setting
`is_realtime_stream=false` (which is what actually unlocks seek support
for the in-progress-recording and catch-up cases elsewhere in this addon)
doesn't help here, because those cases eventually *do* get a real,
bounded duration (an `ENDLIST`-terminated playlist, or a catch-up
programme's known length) -- a rolling live buffer that never stops
growing structurally never can.

**Resolved, and confirmed live: the plugin now offers the same "Play
live" vs. "Play from start" trade-off already used for in-progress
recordings.** A new `snapshot_buffer` plugin action (params:
`channel_uuid`, requires `start_buffer` already running for that channel)
copies the buffer's currently-listed segment files into a separate,
non-recycled `snapshot/` subdirectory and writes an `ENDLIST`-terminated
playlist referencing the copies -- a real, finite, seekable window into
what's been buffered so far, while the live buffer itself keeps recording
in the background untouched. Copies rather than just re-listing the same
live files in a different shape, specifically because the live buffer's
own `-segment_wrap` keeps recycling those original files for as long as
it keeps running, which would risk a segment getting overwritten while a
client was still watching the "frozen" snapshot -- the same category of
"don't rely on something about to move under you" mistake this project
already got bitten by once before with `LocalPlaylistServer`'s gradual-cap
fix.

Confirmed live: a snapshot plays back correctly as a real, seekable file
(unlike the live buffer, which fails a `Player.Seek` call outright) --
**but seeking within it is confirmed broken, not just imprecise.** Four
separate live tests -- backward to an early point, backward near the
tail, forward mid-file, all at different real buffer sizes -- produced
the identical failure every single time, 4/4, both before and after a
real fix attempt (below):

```
demuxer seek to: <target>
AddOnLog: inputstream.ffmpegdirect: ffmpegdirect::FFmpegStream::SeekTime - unknown position after seek
demuxer seek to: <target>, success
CVideoPlayer::Process - eof reading from demuxer
```

`ffmpegdirect` logs that it doesn't know where the seek landed, then
Kodi's demuxer immediately reports end-of-file and playback sticks
(`Player.GetProperties` reports `speed: 0` indefinitely -- confirmed not
a slow resume by re-checking seconds later, still 0). Every target tried
was well inside the snapshot's real total duration (computed from the
`.m3u8`'s own `#EXTINF` sum), so this isn't an out-of-range seek either.

Root-caused by reading `inputstream.ffmpegdirect`'s own source
(`FFmpegStream.cpp`/`StreamManager.cpp`, `xbmc/inputstream.ffmpegdirect`
on GitHub): this addon's server-side stream properties never set
`inputstream.ffmpegdirect.stream_mode`, so ffmpegdirect falls back to its
generic `FFmpegStream` class and a bare `av_seek_frame()` -- the code
path above. This addon's *catch-up* feature avoids this entirely by
setting `stream_mode: catchup` (a specialized `FFmpegCatchupStream`
class with its own seek logic), and *local* live-timeshift mode avoids it
by setting `stream_mode: timeshift` (`TimeshiftStream`, its own local
buffer and seek) -- the snapshot path is the one place in this addon that
lands on the generic, broken one.

**Fix attempted and confirmed NOT to work:** the working theory was that
`_start_ffmpeg`'s `-reset_timestamps 1` (each segment's PTS restarting
near zero) defeats `av_seek_frame`'s global-target-PTS search, since no
single segment's local PTS space would contain the computed global
target. Removed it, redeployed, stopped the stale buffer, built a fresh
one, and re-tested live: **identical failure**, same log signature, same
`speed: 0` stuck state, on a target comfortably inside the new snapshot's
duration. This rules out `-reset_timestamps` as the cause; the flag was
left removed anyway (continuous timestamps across segments is closer to
how real-world HLS packaging works, and it's not implicated as harmful),
but the actual root cause of the `av_seek_frame` failure is still
unresolved.

**The paragraph above (and the "Instant replay from buffer" menu-hook
design that followed it) is SUPERSEDED -- kept for the history, not as
current behavior.** At the time, giving up on direct-live-buffer seeking
and routing pause/rewind through a menu-hook-armed, one-shot finite
snapshot (mirroring the in-progress-recording "Play live"/"Play from
start" trade-off) seemed like the only path forward, since every seek
attempt against `inputstream.ffmpegdirect`'s generic HLS path -- live
buffer or snapshot alike -- failed identically. That menu hook
(`kMenuHookInstantReplay`, `CallChannelMenuHook()`,
`m_pendingSnapshotChannelUid`) was built, and its own arm/consume
mechanics were confirmed working live (the notification fired, the
snapshot URL opened correctly, `canseek: true` was reported) -- the
plumbing was never the problem, only the seek underneath it. It's since
been removed from this addon entirely, not left in as a fallback: see
below for why it's no longer needed.

## The actual fix: this addon demuxes the buffer itself, not ffmpegdirect

The seek failures above all shared one root cause: they went through
`inputstream.ffmpegdirect`'s generic `FFmpegStream::SeekTime()` (a bare
`av_seek_frame()` against an HLS-parsed `AVFormatContext`), because
`GetChannelStreamProperties()` handed Kodi a `STREAMURL` for `ffmpegdirect`
to open, whatever shape that URL's playlist took. The fix wasn't a better
playlist shape -- it was routing around that seek path entirely.

Kodi's PVR client API has a mode where the addon itself owns live-channel
I/O: `PVRCapabilities::SetHandlesInputStream(true)`, plus
`OpenLiveStream()`/`CloseLiveStream()`/`ReadLiveStream()`/
`SeekLiveStream()`/`LengthLiveStream()`. Confirmed by reading Kodi-core's
own `PVRPlaybackState.cpp`: `StartPlayback()` only calls
`item->SetDynPath(url)` when `GetChannelStreamProperties()`'s `STREAMURL`
is non-empty -- leave it unset for a given channel and Kodi falls through
to these addon callbacks instead, exactly like this addon's own
already-working completed-recording playback
(`OpenRecordedStream()`/`ReadRecordedStream()`/`SeekRecordedStream()`)
already does. That's the load-bearing precedent: recordings never had a
seek problem in this addon, because they never went through
`inputstream.ffmpegdirect` at all -- Kodi's own internal demuxer
(`CDVDDemuxFFmpeg`) does the MPEG-TS parsing and seek refinement directly
against a plain byte-seekable source. Server-side live timeshift now uses
the identical mechanism.

What that needed from the plugin (`dispatcharr-plugin/timeshift_buffer/`):
Range-request support in its file server (previously whole-file-only),
and a new `get_live_manifest` action exposing the buffer's currently
-listed segments with byte sizes/durations and a stable,
`#EXT-X-MEDIA-SEQUENCE`-derived `sequence` number per segment. That
sequence number matters because the buffer's rolling window means a fresh
manifest fetch's own byte/time offsets aren't stable -- "byte 0" points at
different content an hour later as old segments roll off. `DispatcharrClient`
(`OpenLiveTimeshiftStream()`/`ReadLiveTimeshiftStream()`/
`SeekLiveTimeshiftStream()`/`RefreshLiveManifest()`) merges repeated
fetches by that sequence number into one append-only, fixed-origin address
space instead of trusting each fetch's own relative offsets -- the part of
this design most likely to have a subtle bug, since it's the one piece
with no direct precedent elsewhere in this addon.

`GetStreamTimes()` reports a `ptsEnd` that grows on every call (kodi-dev-kit's
own `PVRStreamTimes` doc comment: *"For Live TV, ... must point to end of
the timeshift buffer"*) -- confirmed via `inputstream.ffmpegdirect`'s own
`TimeshiftStream` class (what Local mode uses) that Kodi genuinely supports
a growing-duration, still-seekable real-time stream; this addon's server-side
mode now does the equivalent at the PVR-client level instead of the
inputstream level.

**Confirmed live, end-to-end, on a real channel:** plain Play opens
correctly with zero properties beyond `isrealtimestream=true` (no
`STREAMURL`, no `inputstream.ffmpegdirect` in the picture at all, per
`GetChannelStreamProperties()`'s own debug log) and real audio/video
decodes immediately. `canseek: true` from the start. Pause → Resume:
clean. A -10s and a +20s seek both landed within about a second of target
(`CDVDDemuxFFmpeg::SeekTime - seek ended up on time ...` -- Kodi's native
demuxer, not ffmpegdirect) and playback kept running afterward, unlike
every prior attempt. 4x fast-forward worked (with expected transient
decoder warnings from landing mid-GOP, not a functional break -- the same
class of noise fast-forwarding produces on any byte-seeked, non-frame
-indexed content). A -95s rewind spanning several manifest refreshes --
directly exercising the sequence-based merge logic, not just a single
fetch -- landed correctly and kept playing. Clean stop and clean reopen
afterward.

The "Instant replay from buffer" menu hook is retired as a result: plain
Play now gets everything it offered (and real scrubbing, which it never
could) with no extra step, the same way Local mode always has. The
plugin's `snapshot_buffer` action stayed in the plugin for a while as a
standalone capability; it was later removed too (`CHANGELOG.md`, the
`timeshift_buffer` "Removed" entry; updated 2026-11-29).

## Two follow-up bugs found via real use, and their actual root causes

The initial confirmation above was a single, freshly-started session per
channel. Real day-to-day use surfaced two bugs that scenario didn't cover:
a higher-bitrate channel (Channel B 1080p) hitching every few seconds, and
reopening a channel after Stop resuming from the old stale position
instead of live. Both traced back to the same place --
`OpenLiveTimeshiftStream()` -- and both are fixed by the same change.

**First hypothesis, tested and ruled out:** the hitching looked like a
throughput problem, and there was a real (separate) one to fix --
`CDVDDemuxFFmpeg::CreateDemuxer()` defaults its AVIO read buffer to a
hardcoded 4096 bytes unless the PVR client implements
`GetStreamReadChunkSize()`, which this addon didn't. Every ffmpeg demux
read was therefore one full HTTP round trip to the timeshift plugin's file
server per 4KB, confirmed in Kodi's own source
(`DVDDemuxFFmpeg.cpp:356-360`, `InputStreamPVRBase.cpp`'s `GetBlockSize()`).
Implemented it (256KB now, applies to both live and recording playback,
both going through the same `CInputStreamPVRBase`-backed path) -- a real
improvement, kept, but confirmed live it did **not** fix the hitching: the
exact same stall pattern persisted afterward, unchanged.

**Actual root cause:** `OpenLiveTimeshiftStream()` left `position` at its
default-constructed `0` -- the start of whatever's still known in the
buffer's fixed-origin address space, not "now". For a channel whose buffer
had just been started (or one whose buffer happened to be small), `0` is
also very close to `totalBytes` -- i.e., playback was starting essentially
at the live edge either way, with ~zero cushion. ffmpeg's segmenter only
exposes a segment once it's fully closed (`segment_seconds`, 6s by
default), so sitting right at the tail means there is *nothing* to read
until the next segment closes -- confirmed by the stall period tracking
`segment_seconds` almost exactly (a repeating "stream stalled" -> buffering
-> resume cycle roughly every 4-5 seconds in the actual test log).
Channel A's buffer, still running from earlier testing, had simply
accumulated more backlog by the time it was opened -- explaining the
apparent channel-to-channel difference without any real bitrate
dependency. The same zero-margin `position` is also exactly why reopening
resumed from the old position instead of live: `0` never moved, so every
open replayed from the same spot.

The fix (`OpenLiveTimeshiftStream()`): after the initial manifest fetch,
set `position` to the byte offset of the segment 3 segments behind the
current tail (or the true tail if fewer than that many segments exist yet,
e.g. right after a cold `StartTimeshiftBuffer()`) -- a real cushion of
already-available data for the demuxer's read-ahead to draw on between
segment arrivals, while staying clearly "live" to the viewer, comparable
to the inherent latency any real live-TV/DVR service already has.

**Confirmed live**, Channel B (1080p): 60+ seconds of continuous playback, zero
"stream stalled" events (was multiple per minute before), a -30s seek
landed cleanly and playback continued. Channel A: played ~40s, Stop,
waited a few seconds, reopened -- resumed near the current live edge
(matching elapsed real time), not the original stale start position.

## Fixed: seeking after a Stop/reopen didn't land on target

Real use surfaced a third issue the above testing didn't catch: seek
*within* one continuous session is fully accurate (confirmed repeatedly,
including the -95s multi-refresh rewind above), but after a Stop and
reopen of the *same* channel, a subsequent seek -- of any size -- didn't
land where requested. It was first suspected to be an addon-side bug
(tried preserving `m_liveTimeshiftStream`'s segment history across the
Close/reopen so "rewind" could reach further back than the plugin's
current rolling-manifest window) -- confirmed live this doesn't fix it,
and doesn't even change the observed behavior in practice, since the
plugin's own rolling window is usually still large enough on its own to
cover the whole session anyway.

Root-caused by tracing actual byte positions through temporary logging
added to `SeekLiveTimeshiftStream()`/`ReadLiveTimeshiftStream()`: Kodi's
`CDVDDemuxFFmpeg` creates a brand-new demuxer instance on every
`OpenLiveStream()`, with its own `m_startTime` PTS anchor established
fresh from whatever's first read *this session* -- it has no seek index
for anything it hasn't itself read yet, regardless of what this addon's
own byte-address-space nominally contains further back. A -90s seek
request was observed landing at literal byte 0 (`SeekLiveTimeshiftStream
(position=0, whence=0)`, confirmed via the log) rather than anywhere near
the intended target -- Kodi/ffmpeg's own generic fallback for a backward
seek it can't otherwise resolve, not a value this addon computed or
clamped to. Kodi's own `SeekTime()` (`DVDDemuxFFmpeg.cpp`) only waits for
*any* valid PTS after a seek, not one matching the requested target, so
playback didn't stall -- it just resumed forward from wherever the
fallback landed, exactly matching what was observed: "no matter what
seeking I did, it always started playing the feed from the beginning of
the initial playback."

`CInputStreamPVRBase` doesn't implement Kodi's `IPosTime` interface
(confirmed by reading its header) -- the one hook that would let an input
stream handle time-based seeks directly and bypass ffmpeg's generic
byte-domain guessing entirely -- so this couldn't be fixed by intercepting
the seek itself. **The actual fix: `OpenLiveTimeshiftStream()` now stops
and restarts the channel's server-side buffer on every Open()** (a new
`StopTimeshiftBuffer()`, calling the plugin's `stop_buffer` action, before
`StartTimeshiftBuffer()`), instead of reattaching to whatever's already
been running since a previous session. Every Play now gets a genuinely
fresh ffmpeg process and segment sequence, so "byte 0" of this addon's
address space and "where this session's demuxer started reading" are the
same point again -- restoring exactly the alignment that already made
seeking work within one continuous session, now for a freshly reopened one
too.

**Confirmed live**: reopened Channel B (1080p), let ~25s accumulate, then three
seeks in the same reopened session -- `-15s` landed at 12.9s, a follow-up
`+10s` landed at 95.0s (consistent with real elapsed time between them),
and a deliberately-oversized `-1000s` landed at 0.4s, correctly clamped to
the true start of the fresh buffer rather than some unrelated fallback
point. The debug log showed a genuine multi-step binary search (probing
byte 0, then near the tail, then narrowing between them) converging on
each target, instead of the single-probe fallback-to-0 seen before this
fix. No hitching on a cold buffer either (0 stalls across 45s on Channel B,
30s on Channel A) -- the margin-based near-live starting position
(above) still applies on top of this, so a fresh buffer still gets a few
seconds' cushion before playback starts rather than reading right at its
own bleeding edge.

**Trade-off, later found to be worse in practice than described here, and
superseded -- see "Concurrent viewers" further down**: stopping and
restarting the buffer on every Open() means a second Kodi client (or
profile) watching the same channel concurrently would have its buffer torn
out from under it mid-playback -- the plugin's `start_buffer` is otherwise
idempotent specifically so multiple viewers can share one upstream
connection per channel (see the plugin's own README). This trades that
sharing away for correct per-session seeking, which is the right trade for
a single-viewer setup but worth knowing if this addon is ever used from
more than one Kodi client against the same Dispatcharr account at once.

## Follow-up bug from the fresh-buffer fix: repeated "live playlist not found"

The fresh-buffer-per-Open fix above introduced its own regression, caught
via real use: a Stop followed by Play sometimes failed outright
(`failed to open server-side timeshift stream ...: live playlist not
found -- the buffer may not have produced any segments yet`), and once it
happened once, it kept happening on every retry until the stream was
stopped directly in Dispatcharr (not just re-tried from Kodi).

Root cause, confirmed via direct testing against the plugin's own actions
(`start_buffer`/`stop_buffer`/`get_live_manifest`) and Dispatcharr's own
`/proxy/ts/status/<uuid>`: when `start_buffer` reattached to an
already-running buffer (the old behavior), it returned instantly with
content already available. Now that every Open() forces a genuinely fresh
ffmpeg process, that process needs a real few seconds to connect to
Dispatcharr's live proxy and produce a full first segment
(`segment_seconds`, 6s by default) before there's a playlist to report at
all -- `OpenLiveTimeshiftStream()` was failing on the very first check
instead of allowing for that. Worse, retrying Play right after such a
failure made it *worse*, not better: each retry's own `StopTimeshiftBuffer()`
call killed the previous attempt's buffer moments before it would have
finished starting, repeating indefinitely -- a self-perpetuating failure
loop that only broke once a manual stop in Dispatcharr (not immediately
followed by a Kodi-triggered restart) let a buffer finally start
undisturbed.

Fixed by giving `OpenLiveTimeshiftStream()` a real cold-start grace
period: it now retries `RefreshLiveManifest()` for up to 15 seconds (30
attempts, 500ms apart) instead of failing on the first check. **Confirmed
live**: three consecutive Stop -> wait 2s -> Play cycles on Channel B (1080p),
all three succeeded cleanly with zero "live playlist not found" errors
(previously this failed every time); a genuinely cold first Open also
succeeded within the retry window with no hitching afterward (0 stalls).

## Seek latency: the catch-up-to-tail loop was the real cost, not the network

Seeking was functionally correct after the fixes above, but slow --
measured live at 4-6+ seconds for a single seek, most of it in one or two
long pauses rather than spread evenly. Diagnosed with real timing
instrumentation (temporarily logging curl's own `CURLINFO_TOTAL_TIME` per
request, and the catch-up-to-tail loop's own duration) rather than
guessing: individual HTTP requests to the plugin's file server were
consistently fast (never exceeded the 50ms logging threshold, confirming
this wasn't network latency or a throughput problem), and ffmpeg's own
multi-step binary search, once it had data to work with, converged in well
under 200ms. The actual cost was almost entirely in
`ReadLiveTimeshiftStream()`'s own catch-up-to-tail loop.

Two compounding problems, both found via the same instrumentation:

1. **The loop's budget (8 attempts * 250ms = 2s) was far shorter than the
   real gap between segments** (`segment_seconds`, 6s by default). It gave
   up almost every time, Kodi immediately retried the read, landed right
   back in the same loop, and repeated -- turning what should be one ~6s
   wait into 2-4 full "gave up" cycles (12-16+ seconds), confirmed via the
   loop's own logged attempt counts and elapsed time. This was firing
   constantly even during *ordinary* near-live playback, not just seeking
   -- usually absorbed by Kodi's own read-ahead cache without a visible
   stall, but real wasted time regardless, and it directly padded out any
   seek whose own internal probing landed at/near the live edge (routine
   for a seek originating near "now"). Fixed by sizing the budget off the
   *last known segment's own actual duration* (with margin) instead of a
   fixed guess, so one wait reliably covers one real gap regardless of how
   `segment_seconds` is configured.

2. **ffmpeg's own generic mpegts seek does a real multi-step probe**
   (confirmed via `SeekLiveTimeshiftStream` tracing -- several distinct
   byte positions probed in quick succession while it estimates), and one
   of those probes routinely overshoots right up to the current tail.
   Blocking that probe for a full segment interval was, on its own, the
   single largest contributor to seek latency measured live (a 4.2s wait
   out of one seek's ~4.4s total). Fixed by giving a read landing at the
   tail a fast, near-instant "not there" (a single attempt, no sleep)
   instead of the full wait when it's likely part of active seek probing
   -- ffmpeg can usually just try an earlier candidate rather than getting
   this exact byte. "Likely probing" isn't just a time window after the
   last seek (confirmed live that alone caused a *different* regression:
   normal decode reads landing at the tail right after a seek *completes*
   also fell inside the window and wrongly got the fast, wrong answer,
   visibly pausing playback) -- a read landing at the *same* position where
   a fast probe already gave up escalates to the full budget instead,
   since that's no longer a fresh candidate, it's a genuine stuck wait.

**Confirmed live**: a forward seek landing near the live edge -- the exact
scenario that previously took 4-6+ seconds -- now completes in 33-140ms,
landing within about a second of the requested target (segment-boundary
snapping, not a precision issue). A five-seek sequence (mixed forward and
backward, small and large) left playback healthy afterward with zero
stalls and zero "unknown position" errors.

## Not a bug: JSON-RPC's Player.GetProperties "time"/"totaltime" is EPG-relative, not buffer-relative

Testing this addon via JSON-RPC (as all of the above was), `Player.
GetProperties`'s `time`/`totaltime`/`percentage` properties for a channel
never match `GetStreamTimes()`'s own small, buffer-relative range -- they
instead look like "how far into the current EPG programme are we" (e.g.
showing ~38 minutes into a channel whose timeshift buffer has only existed
for under a minute, with `totaltime` matching the EPG programme's own
scheduled duration, e.g. a flat 1 or 2 hours). This is real, reproducible,
and initially looked like a serious bug -- an absolute `Player.Seek`
computed from that displayed value lands at/near the live edge every time,
regardless of target, while a small buffer-relative target lands
correctly. Confirmed by reading Kodi-core, not guessed: `PlayerOperations.cpp`
(`GetPropertyValue`, the `"time"`/`"totaltime"`/`"percentage"` branches)
hardcodes `epg->Progress()`/`epg->GetDuration()`/`epg->ProgressPercentage()`
for *any* `IsPVRChannel()` item, unconditionally -- this is a Kodi-core,
JSON-RPC-API-level design choice that applies to every PVR addon, not
something this addon (or any addon) controls or can opt out of.

**The real, in-GUI mechanism is unaffected and correct.** Kodi-core has a
separate, dedicated set of info labels for genuinely timeshift-capable PVR
streams (`PVR.TimeshiftSeekbar`, `PVR.TimeshiftProgress`, and friends,
`GUIDialogSeekBar.cpp`/`PVRGUITimesInfo.cpp`), and traced its data flow
end to end: `CPVRGUITimesInfo::UpdateTimeshiftData()` reads
`CServiceBroker::GetDataCacheCore().GetPlayTimes()`, which `CVideoPlayer`
populates directly from `state.time`/`state.timeMin`/`state.timeMax` --
which, per `VideoPlayer.cpp`'s `UpdatePlayState()`, come from
`m_pInputStream->GetITimes()`, i.e. `CInputStreamPVRBase::GetTimes()`,
i.e. this addon's own `GetStreamTimes()`. The *generic*, skin-standard
`Player.Time`/`Player.Duration` info labels (what virtually every skin's
actual OSD and seek bar are built on -- distinct from the JSON-RPC
`Player.GetProperties` properties above, a separate code path) come from
that same `state.time`/`state.timeMax`. **Confirmed live**, not just from
source: with a ~55s-old buffer, `Player.Time`/`Player.Duration` via
`XBMC.GetInfoLabels` correctly showed `00:40`/`00:55` -- small and
buffer-relative, nothing like the ~38-minute EPG figure `Player.
GetProperties` shows for the same moment.

**Practical takeaway for testing this addon (or any timeshift-capable PVR
addon) via JSON-RPC**: don't compute an absolute `Player.Seek {"time":
...}` target from `Player.GetProperties`'s `time`/`totaltime` on a PVR
channel -- it's EPG-relative by Kodi-core design, not stream-relative, and
feeding it back into an absolute seek silently targets the wrong domain
entirely. Relative seeks (`Player.Seek {"seconds": N}`, used throughout
all the testing above) are unaffected -- confirmed via `VideoPlayer.cpp`'s
`SeekTimeRelative()`, which computes its target from the player's own
internal clock, not from the EPG-derived display value. For precise
absolute-position testing, read `Player.Time`/`Player.Duration` via
`XBMC.GetInfoLabels` instead -- **not** the `PVR.Timeshift*` labels
mentioned here originally as an alternative; see the next section for
why those aren't buffer-relative either, just in a different way.

## Not a bug: the `PVR.TimeshiftProgress*` labels show programme-relative position, not buffer-relative -- by Kodi-core design

Reported live (Windows, addon 0.9.0, ~80 minute continuous session):
seeking around felt fine, but the on-screen seek bar's displayed
duration/position looked wrong -- specifically, seeking to the true
beginning of the buffer showed something like `01:46:46/02:00:00`
instead of anything close to `00:00:00`.

Traced end to end, confirmed against Kodi-core's actual source
(`xbmc/pvr/guilib/guiinfo/PVRGUITimesInfo.cpp`,
`CPVRGUITimesInfo::UpdateTimeshiftProgressData()`, `Omega` branch) --
**not a bug in this addon.** That function's own header comment states
the design intent directly: "General idea of the ts progress is always
to be able to visualise both the complete ts buffer and the complete
playing epg event (if any) side by side with the same time scale."
Concretely: `m_iTimeshiftProgressStartTime`/`EndTime` are the *union*
of the real timeshift buffer's bounds and the currently-playing EPG
event's own scheduled start/end -- whichever is wider wins on each
side. `PVR.TimeshiftProgressDuration`, `PVR.TimeshiftProgressPlayPos`,
and `PVR.TimeshiftSeekbar` are all computed from that unioned range,
not from this addon's actual buffer bounds alone.

This addon's own `GetStreamTimes()` (which drives the real, correct
buffer-relative values) was confirmed working perfectly throughout:
right after a seek landing on the addon's true byte 0 (confirmed via
its own `SeekLiveTimeshiftStream(position=0, whence=0) -> newPos=0`
debug log), `Player.Time`/`Player.Duration` via `XBMC.GetInfoLabels`
correctly showed `00:00:45`/`01:18:35` -- small, accurate, and
buffer-relative, growing normally as the session continued. Only the
`PVR.TimeshiftProgress*` family showed anything resembling the
reported symptom (`PVR.TimeshiftProgressDuration` stuck at a round
`02:00:00`, `PVR.TimeshiftProgressPlayPos`/`PVR.TimeshiftSeekbar` both
empty) -- consistent with the EPG programme in question (a 2-hour
scheduled block) being wider than the actual buffer built up so far,
which is exactly the condition `UpdateTimeshiftProgressData()`'s own
comment describes as intentional. "Beginning of buffer" and "beginning
of the current EPG programme" are two different points on that unioned
scale whenever the buffer didn't exist yet at the moment the
programme started airing -- which is the normal case any time a viewer
tunes in partway through a show, not an edge case.

**If a skin's on-screen seek bar binds to the `PVR.TimeshiftProgress*`
labels specifically, this is working as Kodi-core designed it** --
showing position within the full scheduled programme, not within the
physical buffer -- and isn't something this addon (or any third-party
timeshift-implementing PVR addon) can change from the addon side. The
`Duration` side of this (a round, EPG-scheduled number) genuinely is
by-design and stands as documented above.

**Update -- a second, separate, genuinely-broken mechanism was hiding
behind the same reported symptom, and unlike the above, this one *was*
a real bug in this addon, now fixed.** Follow-up live testing (same
session, seeking around further) found something the analysis above
didn't yet explain: the on-screen seek bar's *displayed position*
didn't just show a different range (the EPG-relative behavior above,
expected) -- it never moved backward or forward with an actual seek at
all, in either direction. Confirmed with before/after screenshots: a
-90s and a +80s seek both visibly changed the actual playing video
content, but the seek bar's numeric position and its
"Timeshift HH:MM:SS AM/PM (-offset)" indicator just kept climbing with
real wall-clock time regardless of seek direction.

Root cause, traced into `CPVRGUITimesInfo::UpdateTimeshiftData()`
(same file as above): this addon's `GetStreamTimes()` always reported
`startTime=0`. That function treats a falsy `startTime` as "no real
timeshift bounds available" and substitutes the *current playback
position* for both its own internal min and max time -- collapsing
them to the same value, which makes its "is timeshifting supported"
check (`end > start`) always false and falls back to raw wall-clock
tracking for position, independent of this addon's actual seek state.
`PTSBegin`/`PTSEnd` (this addon's real buffer bounds) were never wrong
-- the missing piece was that `startTime` itself has to be a genuine,
non-zero UTC anchor for Kodi-core to trust *any* of that bounds data
for position-tracking purposes at all.

Fixed by tracking a real wall-clock anchor -- the UTC moment this
session's local byte 0/PTS 0 corresponds to, captured once (`std::
time(nullptr)`) at the same point `OpenLiveTimeshiftStream()`'s
existing trim-to-live-edge-margin rebases the kept segments to local
0 -- and reporting that instead of a hardcoded `0`. Confirmed live
(Windows, addon 0.9.0) via before/after screenshots: pre-fix, `45:00`
stayed climbing through both a backward and a forward seek; post-fix,
a -90s seek moved it to `43:30` (the "Timeshift" wall-clock indicator
correspondingly moved back by about a minute and a half), and a +80s seek correctly hit the existing forward-clamp-
to-tail behavior. The in-progress-recording branch of `GetStreamTimes()`
has the identical `startTime=0` pattern and almost certainly the same
bug, but wasn't the confirmed/tested case here -- see
`docs/OPEN_ITEMS.md`.

**Update: fixed for in-progress recordings too, live-confirmed.** Same
mechanism, simpler fix: a recording always plays from true byte 0 (no
cold-start trim the way live timeshift has), and its real start time
is already known -- the recording time Kodi hands back at open,
the exact value `PVRDispatcharr::GetRecordings()` already populates
the recording with. `OpenRecordedStream()` now passes that value
through to `OpenInProgressRecordingStream()`, which stores it on
`InProgressRecordingStreamState::startTime`; `GetStreamTimes()`'s
recording branch reports it via the new
`GetInProgressRecordingStreamStartTime()` instead of a hardcoded `0`.
(Undone for recordings on 2026-12-24, and that function is gone: a start
time other than 0 costs a recording its resume point, and
`CPVRGUITimesInfo` only looks at it while a channel plays; see
`docs/CLOSED_ITEMS.md`, "An in-progress recording never gets a resume point
or a watched mark".)
Confirmed live (Windows, addon 0.9.0): started an instant recording of
Channel A, played it back while still in progress. A -45s seek from
01:21 landed at 00:38 (matches exactly); after playback resumed and
climbed normally for 5s to 00:56, a +90s seek landed at 02:27 (56+90=146s,
matches within rounding) -- position tracks real seeks in both
directions, the same result that change confirmed for live timeshift.

**Update: confirmed on CoreELEC/ODROID N2+ too (addon 0.9.1.1,
2026-09-09).** Same method, Channel B this time (Channel A
deliberately avoided this session). Started an instant recording,
played it back in progress: a -45s seek from a real pre-seek position
of 1:23 landed at 0:38 (exact match); after playback resumed to 1:00,
a +90s seek landed at 2:31 (60+90=150s=2:30, matches within a second).
Position tracks real seeks in both directions on this platform too --
three platforms confirmed now (Windows, and CoreELEC; macOS/Linux still untested for this specific fix).

## Buffer teardown was slow to notice a Stop

**This section's own fix is itself superseded -- see "Concurrent viewers"
further down**: the `StopTimeshiftBuffer()` call this section added to
`CloseLiveTimeshiftStream()` turned out to have the same concurrent-viewer
problem as the seeking fix's own stop-before-start, and has since been
removed; kept here for the history. Real use surfaced one more gap: `CloseLiveTimeshiftStream()` (called on a
plain Stop) only ever reset this addon's own local state -- it never told
the plugin to actually stop the server-side buffer. That only happened at
the *start* of the next `OpenLiveTimeshiftStream()` (see the fresh-buffer
fix above), so between a Stop and the next Play (or never, if the user
didn't come back to that channel), the buffer's ffmpeg process and
Dispatcharr's own upstream client registration for it just kept running
until the plugin's own idle-timeout reaper eventually noticed -- confirmed
against `idle_timeout_seconds`'s default of 120s in plugin.py, matching
what was observed live (Dispatcharr's own `/proxy/ts/status/<uuid>` still
showing `state: active` for about two minutes after Stop).

Fixed by having `CloseLiveTimeshiftStream()` also call `StopTimeshiftBuffer()`
(a new addon-side wrapper around the plugin's existing `stop_buffer`
action), on a detached background thread so the network round trip (plus
the plugin's own up-to-5s SIGTERM-then-SIGKILL grace period for the ffmpeg
process) doesn't block Kodi's calling thread just to tear this down. Safe
against a near-immediate reopen's own (synchronous) `StopTimeshiftBuffer()`
call for the same channel racing this one -- `stop_buffer` is idempotent
and its file cleanup already tolerates "already gone" (confirmed in
plugin.py's `_remove_channel_files`), so no plugin-side change was needed.

**Confirmed live**: Stop, then polled Dispatcharr's own
`/proxy/ts/status/<uuid>` every few seconds -- showed `Channel ... not
found` (cleared) within about 12 seconds of Stop, down from ~120s.
Immediately reopening the same channel afterward still worked cleanly (no
errors, no stalls), confirming the two `StopTimeshiftBuffer()` call sites
(this one and `OpenLiveTimeshiftStream()`'s) don't interfere with each
other in practice.

## Buffers showed as "Anonymous" from "127.0.0.1" in Dispatcharr's Stats

Because a server-side timeshift buffer's ffmpeg process reads from
Dispatcharr's own live proxy from *inside* Dispatcharr's own container --
not from the viewer's actual device -- its connection carried no
credentials and no meaningful IP, so Dispatcharr's Stats screen showed
every buffer as an anonymous client at `127.0.0.1`. Fixed entirely on the
plugin side (see `dispatcharr-plugin/timeshift_buffer/plugin.py`'s
`_stream_attribution_headers()` and its own detailed docstring for the two
separate Dispatcharr-core mechanisms involved -- DRF/JWT auth for the
user, and `get_client_ip()`'s `X-Real-IP` trust for the IP, the second of
which took a real correction: an initial `X-Forwarded-For` attempt looked
right but didn't work, because Dispatcharr's own XFF handling specifically
skips any hop that's itself a private-range address, silently discarding a
home-LAN client's own IP as if it were just another internal proxy).

**Token lifetime (`timeshift_buffer` 0.8.2, 2026-10-04):** that bearer token reaches ffmpeg as a `-headers` command-line argument, which `/proc/<pid>/cmdline` shows to every local user. ffmpeg authenticates once, when it connects (no `-reconnect` flag is set), so the token is now minted with a 120-second lifetime rather than the account's default; the exposure that remains is for those two minutes. See `docs/OPEN_ITEMS.md`.

**Redirect-profile channels (`timeshift_buffer` 0.8.16, 2026-10-28):** the proxy answers a channel whose stream profile is Redirect with a 302 to the provider's own URL, and ffmpeg re-sends its `-headers` to wherever it is redirected, so the token and the viewer's address went to the provider. `_ffmpeg_input_headers()` now looks the channel's profile up the way `stream_ts()` does (`Channel.get_stream_profile().is_redirect()`) and leaves both headers out for a Redirect channel, or when the lookup fails. Such a buffer is not attributed in Stats; it was not before either, since the proxy releases its slot before the client follows the redirect. Being anonymous has two more effects, both from `stream_ts()` reading the caller only when there is one: the addon account's stream limit and its M3U profile allowlist (`allowed_m3u_profile_ids`) no longer apply to a Redirect channel's buffer, and Network Access's STREAMS rule judges the plugin's own address (127.0.0.1 with the default `internal_base_url`) rather than the viewer's, so a STREAMS list without loopback refuses it. Restoring the account would mean the plugin making the request itself and handing ffmpeg the bare `Location`, which puts the provider's URL (often with the provider's credentials in it) on ffmpeg's command line instead. See `docs/CLOSED_ITEMS.md`.

The addon's only role here is supplying the two values `start_buffer` uses:
`OpenLiveTimeshiftStream()`/`StartTimeshiftBuffer()` pass `username` (the
Dispatcharr account this addon is already configured with) and `client_ip`
(cached from `CURLINFO_LOCAL_IP` on `Request()`'s own connection -- the
local interface this machine actually reaches Dispatcharr through, not a
separate platform-specific "what's my IP" lookup) as `start_buffer`
params. No new addon setting and nothing new to configure -- it's derived
from what was already there.

**Confirmed live**: `/proxy/ts/status/<uuid>`'s client entry went from
`user_id: "0"`, `ip_address: "127.0.0.1"` to the real account's id and the
actual LAN IP of the machine running Kodi, both through a direct plugin
action call and through actual Kodi playback.

## Real hardware (CoreELEC/ODROID N2+) surfaced four more real bugs

Everything above was developed and confirmed against Windows/macOS. A
dedicated live-TV stress-testing pass on a real N2+ found four further
issues -- all confirmed live on that device, not theorized -- because
real embedded hardware and a real home network surface timing edge cases
a dev machine's faster CPU and LAN rarely hit.

**A multi-worker-process port race in the plugin's own HTTP server.**
Dispatcharr's plugin `run()` calls can land on any of its several WSGI
worker processes, but `_ensure_http_server_running()`'s own
`_http_server`/`_http_server_thread` tracking was a plain module-level
global -- invisible across processes, exactly the reason buffer *state*
already lives in Redis instead (see this file's `plugin.py` for that
comment). Confirmed live: a real instance repeatedly logged `couldn't
bind http server on port 9192: Address already in use` from workers other
than whichever one happened to bind first, and when that first worker
later died or got recycled (routine for a WSGI server), port 9192 went
briefly unserved until another worker won the race to rebind -- during
that gap, this addon's HTTP reads against the buffer's file server failed
outright, producing a real live-playback stall. Fixed with `SO_REUSEPORT`
on the plugin's listening socket: every worker process binds its own
socket on the same port, the kernel load-balances incoming connections
across all of them, and no single worker dying creates a gap -- safe
specifically because every worker's listener serves identical content
(the same shared `storage_path` files on disk).

**The catch-up-to-tail retry margin (1.5x the last segment's duration)
ran thinner than intended.** Confirmed live: ordinary, non-error catch-up
cycles routinely used 60-95% of that budget just to catch up under normal
jitter, not just during a real outage -- leaving too little real margin
before a read genuinely gave up and reported a stall to Kodi. Widened to
3x.

**Seeking to the live edge left zero buffer margin, causing a predictable
stutter almost every time.** `SeekLiveTimeshiftStream()`'s `SEEK_END`
clamp landed exactly at the known tail (`totalBytes`, off by under 1KB in
one traced case) -- confirmed live that this meant playback immediately
re-caught-up to the tail within a couple of seconds of real playback and
had to wait through a full segment-production cycle a second time, long
enough to trigger Kodi's own stall/rebuffer right after what looked like
a completed seek. Fixed by backing the clamp off by roughly one segment's
worth of bytes (`m_liveTimeshiftStream.segments.back().byteSize`) instead
of landing exactly on `totalBytes` -- the same "live edge minus a little"
margin real-world HLS/DASH players keep for this exact reason. Confirmed
live: the same seek-to-live sequence that previously stuttered noticeably
completed with no unreasonable delay and clean playback afterward.

**A genuine crash, traced to a single noisy sample sizing a
safety-critical budget.** The catch-up loop's retry budget was computed
from the *single last segment's own duration* -- fine under the original
6-second default, but after tuning `segment_seconds` down to 2 (see
below) a real instance produced one segment just 151ms long (ffmpeg's
segment cutter targets `segment_seconds` but cuts at the next keyframe
at/after it, so real durations vary run to run). That collapsed the
budget to 2 attempts / 0.5s -- nowhere near enough margin -- and the read
gave up for real, repeatedly, until ffmpeg's own demuxer read the
resulting silence as genuine end-of-stream and closed playback outright
(`VideoPlayer: eof, waiting for queues to empty`, then Kodi kicked back
to the main menu). Fixed by averaging the last 5 segments' durations
instead of trusting the single most recent one, with a 1.5s floor
regardless (covers a fresh buffer's still-warming-up first few segments
too). Confirmed live afterward: the same rewind-then-seek-to-live
sequence that previously crashed played cleanly, with sane, stable
segment-duration estimates in the log instead of one-off outliers.

### Catch-up budget hardening shared between live and recording playback

All of the above (5-segment average, floor, widened margin) landed
only in `ReadLiveTimeshiftStream()`. `ReadInProgressRecordingStream()`
has its own, separate catch-up-to-tail loop and had quietly kept the
original, unhardened single-segment/1.5x-margin math -- the exact
vulnerability described above, just never exercised by the testing
that found it there. A pre-1.0 audit caught the divergence. Fixed by
extracting the segment-duration estimate and catch-up-attempt-count
calculation into two shared, free functions,
`EstimateSegmentDurationMs(totalDurationMs, segments)` and
`ComputeCatchUpAttempts(likelySeekProbe, segmentDurationEstimateMs,
catchUpSleepMs)`, and having both read paths call them instead of
keeping their own independent copies -- so a future hardening pass to
one can't quietly leave the other behind again. Confirmed live: a
forced tail-seek on a recording showed the seek-probe path getting its
fast 1-attempt budget and a genuine catch-up wait getting the full 3x
budget and succeeding, with `segmentDurationEstimateMs` matching
Dispatcharr's real segment time exactly. Shipped in the same commit as
some unrelated settings-help-text and `docs/RECORDING_EDL.md` gaps
found by the same audit.

## Concurrent viewers: the stop-on-Open/stop-on-Close fix above was itself a real bug

The "seeking after a Stop/reopen" fix a few sections up traded away
concurrent-viewer support deliberately (see its own "Trade-off" paragraph)
-- but real multi-device use surfaced that the actual consequence was worse
than "the first viewer loses pause/rewind": **a second viewer opening the
same channel killed the first viewer's playback outright, and the first
viewer's own eventual Stop then killed the second viewer's replacement
buffer too**, leaving both viewers broken in sequence rather than one.
Confirmed live: watching Channel B (1080p) on a Mac, then opening the same
channel on a second, separate device (a Linux machine) -- the Mac's
playback stopped, and the second device's own playback stalled
indefinitely a few seconds later. Dispatcharr's own `list_buffers` plugin
action showed zero active buffers afterward (the second device's own fresh
buffer had also been torn down), and the second device's `kodi.log` showed
a 20+ second gap with zero addon debug output between `VideoPlayer::OpenFile`
and an eventual `stream stalled`/`CloseFile` -- consistent with the addon
blocking inside a network call (most likely `CURLOPT_TIMEOUT`,
`m_config.timeoutSeconds`, default 30s) after its own buffer was killed
out from under it by the first viewer's Close.

Root cause: `OpenLiveTimeshiftStream()` unconditionally called
`StopTimeshiftBuffer()` before every `StartTimeshiftBuffer()` (the seeking
fix above), and `CloseLiveTimeshiftStream()` unconditionally called
`StopTimeshiftBuffer()` too (the "buffer teardown was slow to notice a
Stop" fix above) -- neither call site had any way to know whether another
viewer was still using the same channel's buffer, so each one's
"just tearing down my own stream" was actually "tearing down *the*
buffer, unconditionally," for however many viewers happened to be using
it.

**First fix attempted, and confirmed live NOT to work on its own:** the
working theory was that the failure the original fix prevented wasn't
really "a fresh demuxer instance can never seek into content it hasn't
personally read this session," but rather a *stale, discontinuous* buffer
(content from a much earlier, long-since-restarted or partially
plugin-side-evicted encoder run, with its own incompatible PTS timeline) --
and that simply no longer stopping the buffer at all (reattaching via
`StartTimeshiftBuffer()`'s existing idempotent `start_buffer`, which already
reports back an already-running buffer rather than restarting one) would
keep the whole addressed byte range one continuous, valid encoder run and
fix concurrency for free. **Tested live and confirmed wrong**: opened Channel B
(1080p) on Windows, played ~20s, Stop, waited ~22s, reopened the same
channel -- the reopen reattached to the still-running buffer instantly (no
cold-start wait; the manifest already had ~90MB/several minutes of history
from before this reopen, direct evidence the buffer had genuinely never
been restarted), then a plain `Player.Seek {"seconds": -20}` reproduced the
*exact same failure signature* the original fix was written to prevent:

```
SeekLiveTimeshiftStream(position=0, whence=0) from current=125829120, totalBytes=132120576 -> newPos=0
SeekLiveTimeshiftStream(position=564, whence=0) from current=524288, totalBytes=132120576 -> newPos=564
CDVDDemuxFFmpeg::SeekTime - seek ended up on time 95376117
```

`95376117` ms is ~26.49 hours -- unmistakably the MPEG-TS 33-bit PTS
wraparound point (2^33 / 90kHz ≈ 26.51h), not anywhere near a plain -20s
target. Decoding didn't stall (`speed: 1`, `Player.Duration` kept growing
normally throughout), but the reported playback position was garbage --
the demuxer had landed near byte 0 of this addon's own *entire* local
address space (all ~126MB/several minutes this reopen's cold-start fetch
had pulled in from the still-running buffer), not anywhere near -20s from
where playback actually was. **This confirms the original diagnosis was
right after all**: Kodi's own demuxer genuinely cannot reliably seek
backward into buffer content *this* demuxer instance hasn't itself read
forward through this session, regardless of whether that content belongs
to one continuous, never-restarted encoder run -- continuity alone doesn't
fix it. (It also directly answers, live, the "can a second viewer join a
running buffer and rewind into its pre-join history" question this was
investigated alongside: no, not with Kodi's current PVR API and generic
ffmpeg MPEG-TS seek -- the exact same mechanism that breaks a *single*
viewer's own reopen would break a second viewer's join identically.)

**The actual fix**: keep not stopping the server-side buffer (still
correctly fixes the concurrency bug -- see below), but after the
cold-start manifest fetch populates this addon's own local address space
from *everything* the buffer currently holds, `OpenLiveTimeshiftStream()`
now discards all but the trailing `kLiveEdgeMarginSegments` (3) segments of
it and rebases the byte/time offsets of what's kept so the oldest
surviving segment becomes local byte 0 -- i.e., this addon's own exposed
address space is trimmed back down to the same small, near-live-edge
window a genuinely fresh (just-restarted) buffer would have had, matching
exactly what made seeking reliable before, without ever telling the plugin
to stop or restart anything server-side. As playback continues past that
point, new segments accumulate locally via the normal sequence-based merge
in `RefreshLiveManifest()`, unaffected -- within-session backward seeking
into everything read *since* this Open() keeps working exactly as it always
has; only the pre-existing history from before this particular Open() is
no longer exposed.

`OpenLiveTimeshiftStream()` also no longer calls `StopTimeshiftBuffer()`
before `StartTimeshiftBuffer()` -- `start_buffer` is idempotent (reattach
if already running, start fresh if not), matching the design it was always
meant to support ("idempotent specifically to let multiple viewers share
one upstream connection per channel," per its own original comment) --
this addon's own stop-on-Open call was what had been overriding it.

**`CloseLiveTimeshiftStream()` no longer calling `StopTimeshiftBuffer()` at
all, relying purely on the plugin's heartbeat-driven idle-timeout reaper
for all cleanup, is itself superseded -- see "Provider concurrent-stream
limits" further down** for a real bug that design caused and the viewer
reference-counting fix that replaced it. Kept here for the history: joining
an already-running buffer and rewinding into history from before that join
is confirmed **not achievable** with Kodi's current PVR API (no `IPosTime`
hook on `CInputStreamPVRBase`, confirmed earlier in this file) and generic
ffmpeg MPEG-TS byte-domain seeking -- the trim above is what makes a
second viewer's join safe *for the first viewer*, not a way to grant the
second viewer any extra rewind range.

**Confirmed live on Windows after the trim fix**: the same Stop -> wait
~22s -> reopen -> `Player.Seek {"seconds": -20}` sequence above, repeated
against the trimmed design, this time landed on `CDVDDemuxFFmpeg::SeekTime
- seek ended up on time 100` (100ms -- a real, sane, small value) instead of
the ~26.5h wraparound garbage, with `Player.Time`/`Player.Duration` (via
`XBMC.GetInfoLabels`) correctly showing a small buffer-relative `00:02`/
`00:30` right after the seek, `canseek: true`, `speed: 1` throughout, and
`Player.Time` continuing to progress normally (00:02 -> 00:27 over the next
10 real seconds) with no stall or EOF in the log afterward.

**Confirmed live across two real, separate devices** (Windows and a Linux machine, the same two-device setup that originally surfaced this bug),
exercising the actual scenario rather than a same-instance stand-in:
Windows opened Channel B (1080p) and played cleanly (`speed: 1`, `Player.Time`
progressing normally); with Windows still playing, Linux opened the *same*
channel -- Linux started playing cleanly, and Windows's own `kodi.log`
showed no `ClosePVRStream`, no stall, and `Player.Time` continuing to
advance in real time throughout (previously, this exact step killed the
first viewer outright). Windows was then stopped while Linux kept
playing -- Linux's own playback continued unaffected (`speed: 1`,
`Player.Time` still advancing, no stall/EOF in its log) and a further
`-20s` seek on Linux landed correctly with no PTS-wraparound garbage and
playback continuing afterward (previously, this exact step killed the
second viewer's replacement buffer). Both halves of the original cascading
failure are confirmed fixed.

(Getting to this point on the Linux machine side also surfaced two purely
environmental issues, unrelated to this addon's code: a stale relaunch
script had grabbed display environment variables from `gnome-shell`'s own
process, which doesn't carry `WAYLAND_DISPLAY` -- fixed by sourcing it from
a real Wayland client process instead (`pipewire`, in this case) -- and
Kodi's local PVR cache database (`TV46.db`) had become unable to open
(`SQLITE_CANTOPEN`), which blocked `PVR.GetChannels` entirely until the
file was renamed aside and Kodi rebuilt it fresh on next launch. Neither
is a bug in this addon; noted here only because they blocked testing.)

**Not a bug, and expected: Dispatcharr's own Stats page only shows one
active client for a channel with several concurrent Kodi viewers.**
Confirmed real, via a genuine three-way test (Channel B 1080p played
simultaneously on Windows, macOS, and Linux, all with clean
playback) -- Dispatcharr's Stats page showed only the first (Windows)
device as active; macOS and Linux never appeared. Root cause is the
same shared-buffer design this whole section is about: a later viewer's
`start_buffer` call finds a buffer already running and just refreshes its
heartbeat (`plugin.py`'s `_start_buffer()`, the `existing` early-return
branch) -- it never re-invokes `_start_ffmpeg()`, which is the only place
`_stream_attribution_headers()` (the `username`/`client_ip` passed to
Dispatcharr's own live proxy) is actually applied. So there is only ever
one real upstream connection to Dispatcharr per channel no matter how many
Kodi viewers are sharing it, permanently attributed to whichever viewer's
Open() happened to create the buffer -- Dispatcharr's Stats page reflects
that one real connection, not the plugin's own local HTTP server's
separate, unrelated set of viewers reading segment files from it. Not
something to fix: re-attributing on every reattach would need the plugin
to track and periodically refresh a *set* of attributions per buffer
rather than one fixed pair, adding real complexity for a page that's
diagnostic/informational only -- nothing about playback, timeshift
correctness, or this addon's own behavior depends on Dispatcharr's Stats
page reflecting every concurrent viewer.

## Provider concurrent-stream limits: relying on the idle-timeout reaper alone was a real bug

The idle-timeout-reaper-only cleanup design a few sections up (no explicit
stop on Close, buffer torn down only once its heartbeat goes stale) traded
away *fast* cleanup deliberately (see its own "Trade-off" paragraph) --
but real use surfaced that this was a genuine bug for anyone whose
upstream provider caps concurrent streams, not just a slower version of
the same behavior. **Confirmed real**: with a provider's small
concurrent-stream cap already fully used by in-progress recordings and
a live channel being watched -- stopping that live channel, then
immediately switching to a *different* channel, played nothing at all.
Dispatcharr's own status page kept showing the *original* channel's
buffer as the active last stream (accurately -- it genuinely hadn't been
torn down yet, unlike the earlier, unrelated "Stats page shows a stale
client" question above, which really was just attribution/UI, not a
still-running buffer), so there was no free slot left for the new
channel to start with, and it failed outright. Waiting out the idle
timeout would eventually have freed it, but "de facto only one live
channel switch every 2 minutes" isn't a real fix for a provider-limited
account.

**The fix**: the plugin now reference-counts viewers per buffer instead of
relying solely on the heartbeat idle-timeout. `StartTimeshiftBuffer()` now
sends a `viewer_id` -- a random per-`Open()`-session token generated by
`OpenLiveTimeshiftStream()` (`LiveTimeshiftStreamState::viewerId`), unique
enough to not collide between concurrent viewers of the same channel, not
meant to be anything more -- which the plugin's `start_buffer` action adds
to a `viewers` list on the buffer's own state (a plain JSON list, not a
set, since state round-trips through Redis as JSON). `StopTimeshiftBuffer()`
is reintroduced (removed briefly by the previous fix once nothing called
it) and now called from `CloseLiveTimeshiftStream()` again, on every
Close(), passing that same `viewer_id` -- but its plugin-side `stop_buffer`
action no longer stops anything unconditionally: it removes just that one
`viewer_id` from the list, and only proceeds to actually stop the
underlying ffmpeg process (and delete the buffer state) once the list is
empty. A caller with no `viewer_id` at all (an older, un-upgraded addon
build, or a manual click of the plugin's own "Stop Test Buffer" button,
which calls `run()` with empty params) can't be tracked, so it always
falls through to the unconditional stop -- the same behavior `stop_buffer`
has always had for such callers, not a regression, since there was never
a way to reference-count them. The heartbeat idle-timeout reaper is
unchanged and still runs as a backstop, for a viewer that disappears
without cleanly calling Close at all (a crash, a network drop, force-quit).

This directly restores what the very first version of this addon's
concurrent-viewer handling got right (fast, ~12s cleanup) while keeping
what the trim-based seeking fix and the earlier reaper-only design each
got right in turn (no viewer's buffer torn out from under it by another
viewer's Open() or Close()) -- the three together are the complete,
correct design, not competing alternatives.

**Confirmed live**, reproducing the actual two-device scenario end to end,
not just the mechanism in isolation: Windows opened Channel B (1080p);
`list_buffers` showed `"viewers": 1`. Linux opened the same channel
while Windows kept playing; `list_buffers` showed `"viewers": 2`, both
devices still playing cleanly. Windows stopped -- Linux's own playback
was completely unaffected (`speed: 1`, no stall) and `list_buffers` showed
`"viewers": 1`, buffer still running, *not* torn down. Linux then stopped
too -- `list_buffers` returned `"buffers": []` within about 5-13 seconds
(two separate single-viewer stop/reap timings measured this way during
testing), nowhere near the old 120s idle-timeout wait. A follow-up Windows
reopen of the same channel afterward still played cleanly, confirming
nothing about ordinary single-viewer playback regressed.

## The reference-counted stop above still had a race -- switching channels could fail outright

The reference-counting fix just above was itself detached (a background
thread, matching how `CloseLiveTimeshiftStream()` had called
`StopTimeshiftBuffer()` before reference counting ever existed) -- real use
surfaced that this reintroduced a *different* provider-concurrent-stream-limit
failure, not fixed by reference counting at all. **Confirmed live**: with a
provider's small concurrent-stream cap already fully used by
in-progress recordings and Channel C being watched live -- switching
directly to Channel A (no explicit Stop in between, just picking a
different channel, which is exactly what "watch a live channel, then start
watching a different one" is from Kodi's own PVR API's perspective: a
`CloseLiveStream()`/`ClosePVRStream()` for the old channel immediately
followed by `OpenLiveStream()`/`OpenPVRStream()` for the new one) played
nothing at all and Kodi returned to the main menu outright. Channel C's
own stream *did* visibly go down in Dispatcharr's status a few seconds
later -- correctly torn down by the reference-counting fix -- but only
*after* Channel A had already failed to start, not before.

Root cause: this addon's own `CloseLiveTimeshiftStream()` handed the actual
`StopTimeshiftBuffer()` network call off to a detached background thread
and returned immediately, so Kodi's own next call --
`OpenLiveTimeshiftStream()` for Channel A, made essentially back to back
with the Close() that just returned -- reached the plugin's `start_buffer`
and tried to open another upstream connection to the provider while
Channel C's connection (still counted against the provider's own
concurrent-stream limit) hadn't actually been torn down yet. The provider naturally
refused it, `start_buffer` failed, and `OpenLiveTimeshiftStream()` had no
retry budget for *that* kind of failure (its existing cold-start retry
loop only covers `RefreshLiveManifest()` after a *successful*
`StartTimeshiftBuffer()`, for the ordinary "buffer just started, give
ffmpeg a moment to produce a first segment" case -- a hard failure to even
start the buffer at all was never something it retried).

**The fix**: `CloseLiveTimeshiftStream()`'s `StopTimeshiftBuffer()` call is
no longer detached -- it's a plain, synchronous call again, blocking
Kodi's own calling thread until it returns. This is safe to do (not a
regression to the very first, unconditional-stop design's own blocking
call) specifically *because* of the reference-counting fix above: when
other viewers remain, the call returns almost immediately (just a Redis
write to deregister one viewer id, no ffmpeg process to wait on); it only
takes real time when this genuinely was the last viewer, which is exactly
the case where the next operation (a different channel needing a free
provider slot) actually depends on the teardown having completed. The
plugin's own `_stop_ffmpeg()` (`plugin.py`) already blocks until the
ffmpeg process is confirmed dead (SIGTERM, poll every 200ms, escalate to
SIGKILL after a 5s deadline) before its HTTP response returns, so a
synchronous call here means Kodi's own sequential
`ClosePVRStream()`-then-`OpenPVRStream()` calling convention is what
actually guarantees the old channel's provider slot is free before the
new channel's own `Open()` ever asks for one -- no additional
synchronization needed on this addon's side beyond just not detaching the
call. Kodi's calling thread already blocks synchronously on comparable
network I/O elsewhere in this same class (every live-timeshift read/seek/
manifest call already does), so this isn't a new category of blocking for
it, just this one call site catching up to that existing pattern.

**Confirmed live**: the exact failing sequence above, repeated against the
synchronous fix -- opened Channel C, confirmed one registered viewer via
`list_buffers`, then switched directly to Channel A. `kodi.log` showed
`ClosePVRStream` for Channel C's own stream path, then `OpenPVRStream`
for Channel A's **2.3 seconds later** on the same log thread -- direct
evidence `CloseLiveTimeshiftStream()` was genuinely blocking on the
teardown, not returning immediately. Channel A started and played
cleanly (`speed: 1`), and `list_buffers` immediately afterward showed
exactly one buffer -- Channel A's own, with one registered viewer --
Channel C's buffer gone entirely, no leftover state. (This particular
run didn't have other recordings competing for provider slots alongside
it, so it directly confirms the race itself is closed -- the ordering and
timing that caused the original failure -- rather than re-proving the
provider-limit scenario end to end a second time; the mechanism is the
same either way.)

**Tuning note, not a bug: `segment_seconds` trades burst size for file
count.** The plugin's buffer is built from *closed* HLS-style segments --
ffmpeg only exposes a segment once fully written, so content arrives in
bursts sized by `segment_seconds`, not a smooth trickle, no matter how
generous the client's own retry margin is. Reducing it shrinks both the
burst size and the worst-case wait per cycle, measurably reducing stall
frequency/severity in live testing -- at the cost of more, smaller
segment files on disk and more frequent requests, exactly the trade-off
the setting's own help text documents. A deeper fix -- serving the
*currently-being-written* segment for partial reads instead of waiting
for it to close, eliminating the burstiness at the root -- would need a
real redesign of the plugin's manifest/addressing model (which currently
assumes a segment is stable once listed) and hasn't been attempted.

**Default changed from 6s to 2s**, after the value had already been
running live at 2s on a real instance for some time (left over from the
CoreELEC/ODROID testing pass above) with no issues surfacing, and after a
dedicated multi-buffer smoke test at the new default: several channels
started buffering concurrently via direct plugin API calls, polled
repeatedly over ~35s. Every channel but one produced steady, error-free
segment growth throughout (matching `segment_seconds=2` exactly) -- one
failed, but for an unrelated
reason confirmed via Dispatcharr's own `/proxy/ts/status/<uuid>`
(`Channel ... not found`, meaning that specific alternate-source channel
never even registered an upstream client at all -- a real provider-side
connection failure, not something segment length affects). The crash risk
that made 2s dangerous in the first place (the catch-up-retry-budget
collapse from a single short segment, described above) is already fixed
independently by that same section's segment-duration-averaging change,
which is what made flipping the default safe to consider at all.

## A provider's own concurrent-stream limit took ~15s to fail instead of failing fast

A real, separate gap surfaced around the same time: `start_buffer`
reports success as soon as it manages to *spawn* ffmpeg, not once ffmpeg
has actually confirmed a working upstream connection -- so a buffer that
will never succeed (most commonly because an upstream provider's own
concurrent-stream limit is already fully used, and Dispatcharr's live
proxy refuses the connection ffmpeg is reading from) looked identical, to
every caller, to a buffer that's simply still cold-starting. Two real
consequences followed from that, both now fixed:

1. **`OpenLiveTimeshiftStream()`'s cold-start retry loop had no way to
   tell the two apart**, so opening a channel that was genuinely (not
   racing against something about to free up -- that's the already-fixed
   synchronous-close race further up) pinned at a provider's limit still
   burned its full ~15s retry budget before failing, with a generic "not
   ready yet" message giving no indication why.
2. **A dead buffer could zombie forever.** `start_buffer`'s reattach path
   (`existing = _get_buffer_state(...)`) never checked whether the buffer
   it was reattaching to was actually still alive -- every subsequent
   `start_buffer` call against that same dead channel kept refreshing its
   `last_heartbeat`, which both kept reporting false success to callers
   *and* kept the idle-timeout reaper from ever reaping it (it never went
   idle), since nothing was actually fetching from it to notice. A channel
   that hit this once would silently fail the same way for every future
   viewer, indefinitely, until someone noticed and called `stop_buffer` by
   hand.

**The fix**: `_get_live_manifest()` now checks whether the buffer's tracked
ffmpeg process is still alive (`os.killpg(pid, 0)`, the same cross-worker
-process-safe existence check `_stop_ffmpeg()` already used) before
assuming "just cold-starting." If it's already exited, it raises a new
`BufferFailedError` (a `RuntimeError` subclass) carrying the tail of that
buffer's own `ffmpeg.log` for real diagnosis, `_get_live_manifest_action()`
catches it specifically and returns `"fatal": true` alongside the message
(and self-heals -- stops/removes/deletes the dead buffer's state right
there, rather than waiting for anything else to notice), and
`start_buffer`'s own reattach path runs the same liveness check up front,
treating a dead "existing" buffer exactly like no buffer at all instead of
reattaching to it. On the addon side, `RefreshLiveManifest()` gained an
optional `fatalOut` parameter that surfaces that flag, and
`OpenLiveTimeshiftStream()`'s cold-start loop breaks immediately when it's
set instead of continuing to retry.

**Confirmed live in two stages.** First, deterministically, against a
channel_uuid that doesn't exist in Dispatcharr at all (guaranteeing
ffmpeg fails immediately, independent of the real provider limit's
own -- confirmed separately -- inconsistent reproducibility): `start_buffer`
reported success (ffmpeg spawned), the first `get_live_manifest` call
returned `"fatal": true` with the exact real cause (`HTTP error 404 Not
Found`, `Error opening input file http://127.0.0.1:9191/proxy/ts/stream/
<uuid>`), a second call immediately afterward found the buffer already
gone (self-heal confirmed), and a fresh `start_buffer` against the same
channel started genuinely new rather than reattaching to a zombie. Second,
against the real, originally-reported condition: several real in-progress
recordings plus an attempt to play a live channel, with the provider's own
concurrent-stream limit already fully used -- failed in about
5 seconds, down from the ~15s this fix was written to address.

**Update (found via a project-wide review, 2026-09-26): that remaining
~5s floor was `WaitForTimeshiftPlaylistReady()`, not this fix's own
`fatal` detection.** `CallTimeshiftPluginAction()` -- called by
`StartTimeshiftBuffer()`, which runs *before* `OpenLiveTimeshiftStream()`'s
own `fatal`-checking cold-start loop even starts -- unconditionally
polled the playlist URL itself afterward (up to 20 attempts x 250ms
sleep, a leftover from server-side timeshift's original
STREAMURL+ffmpegdirect design, since removed -- see
`CallTimeshiftPluginAction()`'s own header comment). Against a
confirmed-dead buffer, every poll gets a fast 404, so this alone
accounted for essentially the entire observed ~5s -- the actual `fatal`
short-circuit this fix added runs only after that wait completes.
Removed entirely (dead code with no remaining caller once server-side
timeshift stopped handing a STREAMURL to ffmpegdirect); a fresh failure
against this same condition should now be closer to one HTTP round trip
than a multi-second wait.

## A plain Stop took ~5s, traced to ffmpeg's own slow SIGTERM response

Real use surfaced one more real delay, this time on the ordinary Stop
path rather than a failure path: pressing Stop on a single, ordinary live
channel (no concurrency, no provider limit involved at all) took about 5
seconds -- expected to be near-instant, since `CloseLiveTimeshiftStream()`
being synchronous (see "The reference-counted stop above still had a
race" further up) means its own duration is now directly what a user
feels pressing Stop.

Root-caused using Dispatcharr's own server-side log, not guessed:
timestamps for `live_proxy`'s own teardown (client disconnect ->
stream manager stop -> provider connection closed -> Redis keys cleaned
up) spanned under 40ms once it noticed ffmpeg's connection had dropped --
Dispatcharr's own side was never the bottleneck. What actually took the
time was the gap *before* that: `uwsgi_response_write_body_do(): Broken
pipe ... during GET /proxy/ts/stream/<uuid> (127.0.0.1)` -- Dispatcharr
mid-write to ffmpeg's own socket, discovering ffmpeg had already closed
its end -- landed almost exactly 5 seconds after Stop was pressed, the
same 5s deadline `_stop_ffmpeg()`'s own SIGTERM-then-SIGKILL escalation
used at the time. Confirmed via the plugin's own logging (its only log
line in that function is the SIGKILL warning, and the user confirmed no
such line appeared anywhere in what they could see of the log) that
ffmpeg exited cleanly on `SIGTERM` alone, well within the deadline --
just not *promptly*. No crash, no error, SIGKILL was never needed;
ffmpeg (reading a live HTTP MPEG-TS stream and writing plain copied
segment files, `-c copy`) simply isn't quick to act on a `SIGTERM` here,
for a reason not chased further (would need shell access to the
Dispatcharr container itself to actually trace ffmpeg's own signal
handling, e.g. strace or comparing SIGINT vs SIGTERM behavior -- not
available in this investigation).

**The fix, deliberately a mitigation rather than a root-cause fix**:
shortened `_stop_ffmpeg()`'s SIGTERM-to-SIGKILL escalation deadline from
5s to 2s. Safe regardless of why ffmpeg is slow to respond, specific to
this pipeline: a plain stream copy with no re-encoding has nothing
meaningful to lose from a more abrupt kill -- this plugin's own manifest
(`_get_live_manifest()`) only ever exposes segments ffmpeg has already
fully closed, so a segment truncated mid-write by SIGKILL was already
invisible to every client and gets cleaned up/overwritten normally
either way. Also added a debug-level log line on the clean-exit path
(previously silent -- only the SIGKILL warning branch logged anything at
all), specifically so a future investigation like this one has the
actual elapsed time on hand directly instead of needing to cross
-reference Dispatcharr's own live_proxy log timestamps by hand.

**Confirmed live, in two rounds** -- the first showed the fix hadn't
actually taken effect (~6.8s, barely different from before): this
plugin's own README already documents that a plain restart doesn't
reliably make already-running workers pick up new code (the background
HTTP file-server thread survives it), and this was a real instance of
exactly that gotcha, not a flaw in the fix itself. After a full
Dispatcharr restart (which does reliably reload everything), the same
Stop measured at ~2.2s (`ClosePVRStream` timing in `kodi.log`, cross
-checked against Dispatcharr's own `WARNING ... didn't exit
after SIGTERM, sending SIGKILL` line -- the two systems' log timestamps
agreed to within 19ms) -- confirming the shorter deadline
is what actually fired, and that this pipeline tends to need the full
escalation rather than exiting cleanly on `SIGTERM` alone.

**Addendum (a project-wide review, 2026-09-26, not yet re-confirmed
live): a second, related bug in the very poll loop this investigation
was measuring may fully or partly explain the "needs the full
escalation" conclusion above, rather than ffmpeg's own SIGTERM handling
being genuinely slow.** `_stop_ffmpeg()`'s poll used a bare
`os.killpg(pid, 0)` to check liveness -- signal 0 succeeds against a
zombie (already exited, not yet reaped by its real parent -- see
`_is_process_alive()`'s own docstring for why this poll's own worker
usually isn't ffmpeg's real parent) exactly the same as against a
genuinely still-running process. If ffmpeg actually exited promptly on
`SIGTERM` but went zombie, this poll had no way to tell and would still
wait out the *entire* remaining deadline before sending SIGKILL (itself
a harmless no-op against an already-dead zombie) -- meaning the
SIGKILL-warning line firing, and the ~2.2s measurement above, are
equally consistent with "ffmpeg exited almost immediately but this poll
couldn't detect it" as with "ffmpeg genuinely took ~2s to exit." Fixed
by switching the poll to `_is_process_alive()` (already zombie-aware).
Not re-measured live against a real instance since -- if a future
investigation ever revisits Stop timing, check whether it's now
near-instant before assuming ffmpeg itself is still the bottleneck.

**A further, real gap found via that same log line, deliberately left
open.** Dispatcharr's own upstream provider connection wasn't actually
closed until almost 6 seconds *after* the SIGKILL that
let this addon's own `Close()` call return. Root cause:
`_stop_ffmpeg()` only confirms the *local* ffmpeg process is dead; it has
no visibility into whether Dispatcharr's own `live_proxy` has separately
noticed and released the upstream connection. Traced (not guessed) to a
structural property of Dispatcharr's own response generator: it only
discovers a broken pipe on its *next* write attempt, paced by the live
stream's own data arrival, not by anything this addon or plugin controls
or could poll faster than. Deliberately not fixed further: actually
closing this gap (waiting for Dispatcharr to confirm the connection is
released before `stop_buffer` returns) would mean blocking for exactly
that same Dispatcharr-side write-cadence delay -- undoing the
responsiveness fix above, not improving it. Accepted instead: the residual
window is narrow (a channel switch has to land inside those few seconds,
*and* the provider has to be at its hard limit already), and when it is
hit, the fatal-detection fix from the section above already makes it fail
fast and clearly rather than hanging or silently misbehaving -- a
reasonable place to stop, not a gap this addon can close without either
reintroducing the delay or reaching into Dispatcharr's own internals.

## `idle_timeout_seconds` default lowered from 120s to 30s

Made sense as 120s back when the idle-timeout reaper was the *only*
cleanup mechanism a buffer ever had (before viewer reference counting
existed, above) -- worth being generous about, since going idle
prematurely meant actually losing a still-wanted buffer. It no longer
carries that weight: a clean Stop now tears the buffer down directly and
fast (~2s, see the SIGTERM/SIGKILL section above), regardless of this
setting. What's left for the idle timeout to actually do is purely a
backstop for a viewer that disappears *without* cleanly closing (a
crash, a force-quit, a network drop) -- and for that job, 120s means an
abandoned buffer can sit occupying one of a provider's own
concurrent-stream slots for up to two minutes, the exact failure mode
already fixed for the clean-Stop path.

Lowered to 30s. Not expected to risk killing a real, actively-watched
session, including a paused one: `GetStreamTimes()` is polled by Kodi's
own player-state machine on a regular interval regardless of play/pause
state (this addon's own growing-duration live-timeshift design already
depends on that being true), and that call refreshes the heartbeat on
this addon's own side via its throttled `RefreshLiveManifest()` -- so a
genuinely open session keeps its own heartbeat fresh without needing
active playback specifically. Not yet confirmed live (would need an
actual crashed/killed client left running long enough to watch the
reaper reclaim it, and a genuinely long pause to confirm the heartbeat
really does stay fresh throughout) -- both worth doing before trusting
this fully, consistent with this project's own standard.

*Update (note 2026-11-29):* the paused case was later tested and did fail:
a paused viewer's own heartbeat went stale and the buffer was torn down
under it. The fixes are the per-viewer heartbeat work below ("A crashed
viewer's own reference-count entry ...", then the file-server keep-alive,
`MaybeSendLiveTimeshiftKeepAlive()`) and "A dead ffmpeg no longer takes
the rewind window with it (0.7.0)".

## A buffer that died mid-playback retried forever with no indication anything was wrong

Found via a comparative-architecture review against `pvr.hts`/Tvheadend
(HTSP has explicit stalled-stream detection this addon's own read loop
didn't). `RefreshLiveManifest()`'s `fatalOut` parameter -- set when the
plugin confirms its own ffmpeg has exited and this buffer will never
produce another segment, most commonly a provider's own concurrent-
stream limit rejecting the connection -- was only ever wired up in
`OpenLiveTimeshiftStream()`'s cold-start retry loop. Every steady-state
call during actual playback (`ReadLiveTimeshiftStream()`'s catch-up-to-
tail loop, `SeekLiveTimeshiftStream()`, `GetLiveTimeshiftStreamLength()`)
passed no `fatalOut` at all.

So if the buffer died *after* playback was already under way -- the same
kind of failure the cold-start path already detects and gives up on
immediately, just happening later -- `ReadLiveTimeshiftStream()`'s
catch-up loop had no way to tell that apart from an ordinary "just
waiting for the next segment" gap. It retried its full bounded budget on
every single `Read()` call, forever, always returning 0 (Kodi's "no data
yet, keep waiting" signal), with nothing worse than a debug-level "gave
up" log line. To a user, that's indistinguishable from playback frozen
indefinitely with no error, no explanation, and no way for Kodi to
notice and give up on its own.

Fixed by wiring `fatalOut` into the steady-state catch-up loop too, and
adding `LiveTimeshiftStreamState::fatal` -- once a steady-state refresh
confirms the buffer is genuinely dead, it's logged at `ADDON_LOG_ERROR`
(not just debug, since this is a real failure worth surfacing) and
`ReadLiveTimeshiftStream()`/`SeekLiveTimeshiftStream()` return `-1`
(this codebase's established hard-error convention, e.g.
`ReadRecordingStream()`'s own `curl_easy_init()`-failure path) instead of
`0`, which is what actually lets Kodi's own player recognize the stream
has genuinely ended rather than continuing to wait on it. `fatal` is
checked up front on every subsequent call too, so a confirmed-dead
buffer short-circuits immediately rather than paying for another doomed
network round trip each time.

Confirmed live (Windows, server-side timeshift mode): the *normal*,
non-fatal catch-up loop behaves identically to before this change --
same log format, same successful "caught up" cycles, no regression.
The fatal path itself wasn't independently live-triggered (would need
deliberately killing the plugin's ffmpeg process mid-playback on the
server, not done this pass) -- confidence here comes from reusing the
exact same `fatalOut` mechanism already proven correct for the
cold-start case, not a fresh, untested code path.

*Update (note 2026-11-29): both halves of this have changed since.* A read
of a stream marked fatal answers `0`, not `-1`, since 2026-10-20: `-1` left
Kodi buffering, and only `0` ends a PVR channel (only the seek still answers
`-1`). And since plugin 0.7.0 an ffmpeg that exits mid-session makes the
buffer `ended`, not `fatal`; mid-playback `fatal` now means the buffer is
gone or was replaced. "Stalled streams: what each read path does" below has
the current behaviour.

### A crashed viewer's own reference-count entry never got cleaned up, silently defeating fast teardown

Found via a comparative architecture review of this plugin's own
implementation (not a user report). `plugin.py`'s viewer reference
counting (`_start_buffer`/`_stop_buffer`, see the "Concurrent viewers"
section above) tracks who's watching in a plain `viewers` list, but
liveness itself -- `last_heartbeat` -- was buffer-wide, not per-viewer:
*any* successful file fetch from *any* viewer refreshed the same single
timestamp (see `_touch_heartbeat`'s own comment for why that design
exists at all -- it's what lets a client with no viewer_id lifecycle,
like plain `inputstream.ffmpegdirect` passthrough, still work as a
liveness signal).

That's fine for the buffer-wide idle reaper, but it meant a specific
viewer's own entry in the `viewers` list was never independently
checked for staleness. If one viewer (device A) crashed hard enough to
never call `stop_buffer` -- a force-quit, a network drop, a power loss,
exactly the case the idle-timeout backstop exists for -- its `viewer_id`
just sat in the list forever, kept looking "alive" by device B's own
ordinary segment fetches continuing to refresh the buffer-wide
heartbeat. When B *later* stopped cleanly, `_stop_buffer` removed B's
own id, saw A's phantom id still present, and returned "viewer removed;
buffer still active for other viewers" -- so the underlying ffmpeg
process was never actually stopped and the provider's concurrent-stream
slot stayed occupied, even though nobody was left watching. That
silently defeated the entire point of the reference-counted fast-
teardown fix (and the provider-concurrent-stream-limit fast-fail fix
that depends on slots actually freeing up promptly), for precisely the
failure mode -- an ungraceful client exit -- most likely to trigger it.

Fixed by tracking a last-seen timestamp *per viewer_id*
(`viewer_heartbeats`, a parallel dict alongside `viewers`), not just one
buffer-wide value. `_prune_stale_viewers()` drops any viewer whose own
last-seen exceeds `idle_timeout_seconds`, called from `_stop_buffer()`
right before it decides whether the buffer is still in use by anyone
else, and from the reaper loop on every tick for ongoing hygiene (so
`list_buffers`'s reported viewer counts stay accurate too, not just the
teardown decision). *(Changed in `timeshift_buffer` 0.8.14: that function
compared two wall-clock stamps, so a host clock step could drop viewers that
were still watching. It is gone; `_stop_buffer()` removes only the stopping
viewer and the reaper (`_stale_viewers()`, `_IdleTracker`) ages the stamps on
a monotonic clock. When it drops the last viewer it ends the buffer in that
tick, so a phantom viewer left by a crash still frees the provider slot within
one reaper interval. Changed again in 0.8.15: dropping the last viewer no
longer ends the buffer by itself, because a viewer whose API heartbeats fail
while its segment reads go on is still watching; the buffer-wide idle check
ends it once segment reads stop too, so in that phantom case the slot is freed
up to the idle timeout plus one reaper interval after the last segment read,
`docs/CLOSED_ITEMS.md`'s "The timeshift reaper can end a buffer that is still
being read".)* A viewer with no recorded heartbeat yet -- state
written by a pre-upgrade plugin version, or a `start_buffer` call that
landed the same instant -- is treated as fresh as of "now", not already
stale, so a rolling upgrade can't mass-prune viewers that simply haven't
had a chance to report in.

Per-viewer liveness needs an explicit signal, since ordinary segment/
playlist fetches carry no `viewer_id` at all (they're plain HTTP GETs --
the plugin has no way to attribute one to a specific caller). The
`heartbeat` action already existed but was previously undifferentiated
(refreshed only the buffer-wide timestamp); extended to also accept an
optional `viewer_id` and refresh that viewer's own entry. The addon side
(`pvr.dispatcharr-unofficial`) now calls it periodically -- every 10s, piggybacked
on `ReadLiveTimeshiftStream()` rather than a dedicated thread (since 0.8.19's
manifest route, only while that route does not answer, see "The manifest from
the file server (0.8.19)"; note 2026-11-29), since
that function already runs continuously for as long as playback
continues -- comfortably under the 30s default `idle_timeout_seconds`,
so a genuinely-still-watching viewer's own entry never goes stale
between heartbeats. A client that doesn't send one (an older addon
build, or any client using plain passthrough with no viewer_id at all)
just doesn't participate in per-viewer pruning, same as it never
participated in reference counting to begin with -- no regression for
that case, since the buffer-wide heartbeat mechanism is untouched.

**Changed in `timeshift_buffer` 0.8.17 (2026-11-04): the addon's segment reads now name their viewer.** The
2026-10-23 bug sweep found the gap the 0.8.15 change above left in `stop_buffer`: a viewer whose API heartbeats fail for
longer than the idle timeout while its segment reads keep working is pruned from `viewers`, and another viewer's
`stop_buffer` then finds the list empty and ends the buffer under it. "Plain HTTP GETs that carry no `viewer_id`" was a
choice of the URL, not a limit of HTTP: `ReadLiveTimeshiftStream()` now appends `&viewer_id=<id>` to each segment URL
(`BuildTimeshiftSegmentUrl()`, `PluginUrlUtil.h`), and the file server's `_touch_heartbeat()` passes it to the same
`_apply_heartbeat()` the `heartbeat` action uses (`_viewer_id_from_query()`; ids longer than 128 characters are
ignored). `_apply_read_heartbeat()` adds two limits from the branch's review, since a read needs only the buffer's URL
token where the action needs a Dispatcharr login: a read whose token names a buffer replaced since it was authorized
writes nothing (the check the action makes inside its atomic update), and reads add a new viewer only while fewer than
32 are listed. So a viewer is kept listed by its reads alone, a stopped viewer's in-flight read does not add it back (the
0.8.16 stop mark), and a pruned one is re-added by its next read. A *paused* viewer reads nothing and never sends the
`heartbeat` action either (only the read path sends it): what keeps it listed is its manifest poll, which carries its
`viewer_id` (the `get_live_manifest` action, or from 0.8.19 the file server's manifest route), plus, since 2026-11-17,
a HEAD for the playlist (`MaybeSendLiveTimeshiftKeepAlive()`) whenever nothing else reached the file server for 10 s,
because Dispatcharr 0.34 can hold an action in its task queue past the idle timeout: `docs/CLOSED_ITEMS.md`, "A paused
viewer's timeshift buffer can be ended while Dispatcharr's task pool is busy". (Corrected 2026-11-29: this said the API
heartbeat keeps a paused viewer listed.) A client whose reads carry no `viewer_id` (an older addon, any other
client) behaves as before, and an older plugin ignores the extra query param.

**Changed in 0.8.25 (2026-12-25): a read no longer adds a viewer of its own.** The limit of 32 above bounded the state, not
what a leaked URL token was good for: a read naming any id was listed as a viewer, and the last real viewer's stop then
left the buffer running. A read now lists only a viewer an action has registered (`known_viewers` in the state), so a
pruned viewer is still re-added by its next read; an unknown id moves the buffer-wide stamp only. A stop removes its
viewer from that list. A buffer started by an older version has no such list; its listed viewers count as known.

**Update (2026-09-27, a 68th-pass audit): a non-string `viewer_id` broke
both halves of this, confirmed by direct reproduction against the
plugin module, not reproduced live.** `viewer_id` is caller-supplied
JSON and was used unchecked as both a `viewers` list element and a
`viewer_heartbeats` dict key. An integer id went into `viewers` as an
int but came back out of Redis as a *string* `viewer_heartbeats` key
(JSON object keys are always strings), so the stale-viewer check (then
`_prune_stale_viewers()`) never found its heartbeat and treated it as permanently fresh -- the
exact phantom-viewer leak this section's fix exists to prevent. A JSON
array/object id was worse: `start_buffer` raised `TypeError`
("unhashable type") at its own `viewer_heartbeats` write, which on a
fresh start comes *after* `_start_ffmpeg()` has already spawned ffmpeg
but before that buffer's state is saved -- an ffmpeg process nothing
tracks, holding a provider stream slot until the container restarts.
This addon itself always sends a string, so only another client of the
same action could hit either. Every action now reads the id through
`_resolve_viewer_id()`: a non-empty string passes through, an integer is
normalized to its string form (so such a client keeps working as a
reference-counted viewer rather than falling back to an unconditional
`stop_buffer` teardown), and anything else counts as no `viewer_id`.

Verified via isolated logic testing (the crashed-viewer scenario, the
ordinary both-fresh case, and the pre-upgrade-state case that must NOT
mass-prune, all confirmed to behave correctly) and confirmed live that
the addon-side change compiles and the addon loads and runs normally
(Windows, `Addons.GetAddonDetails` reports `broken: false` after
reload). The server-side half needs the updated plugin redeployed to a
live Dispatcharr instance to exercise end-to-end (a real second-viewer-
crash scenario isn't something this pass triggered against a live
buffer) -- not yet done as of this writing.

### The plugin's own file server had no access control at all

Found via the same comparative architecture review, not a user report or
a live incident. `_BufferRequestHandler` (the plugin's own minimal HTTP
server -- see the module docstring's "Since plugins can't register their
own URL routes" bullet for why it exists at all) only ever guarded
against path traversal; it had no concept of *who* was asking. Unlike
every other way into this data -- Dispatcharr's own stream endpoints
(gated by `network_access_allowed(request, "STREAMS")`), its API
(session/API-key auth), this plugin's own `run/` actions (admin-account
gated, confirmed via `apps/accounts/permissions.py`) -- this server had
none of that. The plugin's own docs ask users to expose `http_port`
through their container config "the same way 9191 already is", which in
practice often means the whole LAN and sometimes further (port-forwarded
for remote access). Anyone who could reach that port could read any
channel's currently-buffered live segments with zero Dispatcharr
credentials at all -- a real broken-access-control gap (OWASP A01), not
just a theoretical one, given how routinely this exact port gets opened
up per the plugin's own setup instructions.

Fixed by requiring a per-buffer access token (`secrets.token_urlsafe(24)`,
compared with `secrets.compare_digest` to avoid a timing side-channel) on
every request to `_BufferRequestHandler`. The token is generated once
when a buffer is first created (`_start_buffer`'s fresh-start branch) and
handed back in that same authenticated action's response -- the only way
to ever learn it is to already have Dispatcharr admin credentials, same
gate as everything else server-side. Checked in `_check_access_token`,
called from both `do_GET` and `do_HEAD` before touching the filesystem or
refreshing any heartbeat. A buffer already running under a pre-upgrade
plugin version (Redis state predates the `access_token` field) gets one
retrofitted the next time `start_buffer` reattaches to it, rather than
being permanently unreachable -- self-healing across an upgrade, the
same design principle as the crashed-viewer fix above.

Addon-side (`pvr.dispatcharr-unofficial`), the token comes back in
`StartTimeshiftBuffer()`'s own response (`CallTimeshiftPluginAction()`),
gets appended to the playlist URL there, cached on
`LiveTimeshiftStreamState::accessToken`, and reused for every later
segment range-read (`ReadLiveTimeshiftStream()`) -- no need for
`get_live_manifest`'s own response to carry it separately, since the
token doesn't change for the life of the buffer.
`secrets.token_urlsafe()`'s output is already URL-safe base64
(`[A-Za-z0-9_-]`, no padding), so it needs no escaping to sit directly in
a query string.

Confirmed live (Windows): the addon-side change compiles and the addon
loads and runs normally after reload (`Addons.GetAddonDetails` reports
`broken: false`). The full request-gets-rejected-without-a-token and
retrofitted-token-on-reattach paths need the updated plugin deployed to
a live Dispatcharr instance to exercise end-to-end -- not yet done as of
this writing.

**What the token does not cover (2026-11-30, from the 2026-11-28 security
audit sweep).** The addon's leg to the file server is always plain HTTP:
`PluginUrlUtil.cpp` builds the URL with `http://` whatever the addon's
HTTPS option says, so the token rides in clear in every request's query
string, where a reverse proxy's access log in front of the port or a MITM
on the LAN can see it. That gives read-only access to one channel's
segments for the life of that buffer; there is no path escape, and one
buffer's token does not open another's. It stays there by decision rather than moving to a
request header (`CLOSED_ITEMS.md`, "The file server's access token
travels in the query string"); the plugin's README now says
to keep the port off the internet. Separately, the plugin's *saved values*
are not admin-only: on Dispatcharr 0.34.1 any Standard (non-admin) account
can read every plugin's saved values through `GET /api/plugins/plugins/`
(the plugin views' read permission in `apps/plugins/api_views.py`), while
running, configuring and importing a plugin stay admin-only. Nothing
secret is stored there today (storage path, port, internal base URL, test
channel), so a credential must never be put in one, the Internal base URL
included; the README says so.

### `get_live_manifest` rebuilt its whole response from scratch on every call

Found via the same comparative architecture review, not a live incident
-- this was a genuine inefficiency, not a correctness bug (the manifest
returned was always accurate). `_get_live_manifest()` read and parsed the
entire `live.m3u8` playlist and called `stat()` on every currently-
visible segment on every single call, with no memory of what a previous
call already found. At this plugin's own defaults (`buffer_minutes=60`,
`segment_seconds=2`), the visible window is 1800 segments -- so a call
that found nothing new still cost up to 1800 `stat()` syscalls plus a
full playlist re-parse, and this function is called far more often than
the buffer could possibly have grown: pvr.dispatcharr-unofficial's own catch-up-
to-tail loop and throttled length checks (`RefreshLiveManifest()`) call
it repeatedly while waiting, not just once per new segment. Notably, the
*client*-side counterpart of this exact function (the addon's own
`RefreshLiveManifest()`) already only merges segments newer than what it
has cached -- this function just wasn't applying the same principle to
its own internal work.

Fixed with a per-worker-process, in-memory cache (`_manifest_cache`,
keyed by `channel_uuid`), not a Redis-backed one -- deliberately, to
avoid adding a second, differently-shaped piece of Redis-persisted state
alongside the buffer's own lifecycle state for what's purely a
performance optimization, and to avoid the JSON-(de)serialization cost
of round-tripping up to 1800 entries through Redis on every call, which
could plausibly have eaten into the very savings being chased. Freshness
is checked cheaply via the playlist file's own `mtime`/`size` (one
`stat()` call, unavoidable and cheap) rather than a content hash:

- If unchanged since this same worker process's own last read: the
  entire previous response is reused outright -- no re-parse, no
  re-stat, not even a re-read of the playlist text.
- If changed: the playlist is re-parsed (cheap -- a small text file), but
  each segment is looked up in the cache **by its `sequence` number**
  before deciding whether to `stat()` it again. A sequence number is
  never reused for the life of a buffer (HLS media sequence is
  monotonic) even though `-segment_wrap` does recycle *filenames* -- so
  a cache hit by sequence is guaranteed to be the exact same bytes, the
  same invariant the addon's own client-side merge logic already relies
  on. Only genuinely new segments (normally just one, in steady state)
  pay for a `stat()` call. Byte/time offsets are still recomputed on
  every call regardless of cache hits -- cheap, in-memory-only
  arithmetic, not themselves cacheable, since they're deliberately
  window-relative (see this function's own docstring). *Update
  2026-11-24 (`timeshift_buffer` 0.8.20):* no longer so. The list with its
  offsets is built when the playlist changes and returned as it is while
  it has not, with its JSON kept for the file server
  (`docs/CLOSED_ITEMS.md`, "`timeshift_buffer`: an unchanged manifest is
  rebuilt and re-serialized on every poll"). *Update 2026-11-30
  (`timeshift_buffer` 0.8.21):* the entries carry no offsets any more,
  only `filename`, `sequence`, `byte_size` and `duration_ms` (no addon
  release ever read the offsets), and the JSON is compact and kept as
  bytes (`docs/CLOSED_ITEMS.md`, "The live manifest carries two
  per-segment fields no client reads").

Being per-worker rather than cross-worker means the benefit depends on
how consistently Dispatcharr's WSGI layer routes one viewer's repeated
`get_live_manifest` calls to the same worker process -- not something
this pass confirmed either way. Worst case (a cold worker, or requests
bouncing across workers with no affinity) is identical to the old
behavior, never worse; it only helps, and how *much* it helps in
practice depends on that routing behavior. The buffer-lifecycle Redis
state itself is untouched by this change.

Verified via a functional test against the real, unmodified
`_get_live_manifest()` function (imported directly, not reimplemented)
against real files in a temp directory, with `Path.stat()` calls counted
via monkeypatching: confirmed a cold call stats every segment (3/3), an
unchanged-playlist call stats zero segments and returns a byte-identical
manifest, a call with exactly one new segment stats exactly that one
segment, and -- the trickiest case -- a call where the sliding window
drops a segment and a *new* segment recycles that dropped segment's
*filename* correctly treats it as genuinely new (stats it fresh, keyed
by its new sequence number) rather than incorrectly reusing the old
cached size for the reused filename. Not yet exercised against a live
Dispatcharr instance or measured for actual wall-clock savings.

### 1.0.5 regression: the new per-viewer heartbeat could stall playback permanently

Reported live (macOS, 1.0.5, first playback attempt after upgrading),
with real diagnostic work already done before this was even looked at:
a channel glitched on open with a burst of decode errors, then sat in
Kodi's "buffering" state for several minutes straight and never
recovered. The report itself ruled out the server side first --
fetching the three newest segments directly from the plugin's file
server while Kodi was stuck came back 200 with correct sizes and zero
MPEG-TS sync-byte misalignment across tens of thousands of packets checked, and the
buffer was actively producing new segments throughout. `kodi.log` showed
`ReadLiveTimeshiftStream`/`SeekLiveTimeshiftStream` simply stopped
logging anything at all for the rest of the session -- only
`GetStreamTimes` kept polling.

Root cause: `SendTimeshiftHeartbeat()`, added this same release (see "A
crashed viewer's own reference-count entry never got cleaned up" above),
called the shared `Request()`/`EnsureAuthenticated()` path. On a cache
miss, `EnsureAuthenticated()` triggers a full synchronous token refresh
or re-login (each its own `Request()` call, each allowed up to
`m_config.timeoutSeconds` -- default 30s), and `Request()`'s own
401-retry logic can trigger *another* refresh-or-login round before
retrying the original call once more. Stacked worst case: on the order
of 150s of possible blocking from a single call, entirely plausible from
an ordinary transient network hiccup landing at the wrong moment (right
as the access token needed refreshing) -- nothing exotic or rare about
the trigger condition. Confirmed via reading `Request()`/
`EnsureAuthenticated()`/`RefreshAccessToken()`/`Login()` directly (not
independently reproduced live in this pass) that this chain is real:
`Request()` defaults to `withAuth=true, retryOnAuthFailure=1`, `m_authMutex`
is recursive (rules out same-thread self-deadlock, but does nothing about
the sheer duration of the chain), and `m_accessTokenExpiry` is set to
only 4 minutes past each login/refresh (`Login()`/`RefreshAccessToken()`'s
own comment: SimpleJWT's default token lifetime is short), so this isn't
a rare edge -- every real playback session hits at least one "cache
miss" heartbeat roughly every 4 minutes it stays open.

The reason this was invisible to this project's own reasoning when the
heartbeat was first added: the design comment at the time explicitly
called the extra round trip "bounded and infrequent enough... well
within the waits this same function already tolerates from the catch-up
-to-tail logic" -- true for an *ordinary* fast round trip, but that
assumption was never actually checked against `SendTimeshiftHeartbeat()`'s
own worst-case call chain, which was unbounded in practice. Piggybacking
the heartbeat directly onto `ReadLiveTimeshiftStream()` -- the exact
thread Kodi's own demuxer depends on for continuous reads -- turns any
unbounded call on that path into an unbounded stall of live playback
itself; a stall long enough apparently trips something in Kodi's own
player/demuxer layer that doesn't self-recover even once the slow call
eventually completes and fresh data resumes (consistent with the
`ReadLiveTimeshiftStream` logging simply stopping rather than resuming
with a delay).

Fixed by rewriting `SendTimeshiftHeartbeat()` to never call
`EnsureAuthenticated()`/`Login()`/`RefreshAccessToken()` at all: it reads
whatever access token is already cached (a mutex lock, no network call)
and skips the heartbeat outright if that's empty, using its own
dedicated `curl` handle with a short, fixed 2000ms timeout instead of
`Request()`'s shared `m_config.timeoutSeconds`/retry logic -- building a
lightweight call directly instead of going through the shared
`Request()` helper, for the same reason (different timeout needs than
the general-purpose helper provides). Relies on
`RefreshLiveManifest()` -- called far more often than the heartbeat's
10s interval, every read-loop iteration -- to keep the cached token
fresh via the normal path in practice; a heartbeat skipped because the
cached token happened to be stale is simply retried 10s later, never
worth blocking a live read to guarantee. (Since 0.8.19's manifest route,
neither the refresh nor the heartbeat goes through the API while the route
answers, so nothing refreshes the token then and nothing needs it; note
2026-11-29.)

A background thread (so the read path never waits on the heartbeat call
at all, bounded or not) was considered and deliberately not used: every
`m_liveTimeshiftStream = LiveTimeshiftStreamState()` reset (three call
sites -- open, failed-open cleanup, close) would need to first join any
in-flight heartbeat thread from the outgoing state, or a still-joinable
`std::thread` destructor call embedded in that assignment calls
`std::terminate()` and crashes the whole process outright -- a real,
easy-to-get-subtly-wrong hazard for a project that has already hit real
threading bugs before (the JWT token pair/API key data races, see
`CHANGELOG.md`'s `[0.3.0]` entry). A bounded 2000ms worst case on the
existing synchronous path is a smaller, provably-safe change that
directly removes the actual root cause (the *unbounded* nested
refresh/login chain) without introducing a new lifetime hazard to get
right instead.

Not yet re-confirmed live against the exact original repro (would need
deliberately forcing a slow/failing token refresh mid-playback, not done
this pass) -- confidence here comes from the fix removing every call in
the chain that was capable of blocking longer than 2 seconds, verified
by re-reading the rewritten function against this same root-cause
analysis, plus a clean compile and a normal (non-stalled) reload in Kodi.

### 1.0.6 follow-up: a second, distinct freeze -- corrupt packets within seconds of open

Reported live (macOS, addon 1.0.6, plugin 1.0.2, confirmed both actually
running) immediately after the heartbeat fix above shipped: Channel B
(1080p) still froze, but with a different signature ruling out a
recurrence of the heartbeat bug -- stalled in ~10s with zero successful
`ReadLiveTimeshiftStream` catch-up cycles logged first (the heartbeat
incident had several successful cycles before it hung), and the first
sign of trouble was ffmpeg's own `[mpegts] Packet corrupt` at ~4.7s,
well before even one 10s heartbeat interval could have elapsed. The
report ruled out the data itself first: segments fetched directly from
the plugin's file server (via a real access token) had 100% correct TS
packet alignment across tens of thousands of packets checked and correct
`Content-Length` on every fetch.

`Packet corrupt` at the mpegts-demuxer level is a byte-structure error
(a PES length mismatch or continuity-counter break), not a "haven't
found a keyframe yet" situation -- combined with the underlying files
being provably intact, this means the wrong bytes were requested, not
that corrupt bytes existed on disk. Two candidates were investigated
with source access, as the report itself suggested would settle it
faster than further black-box log analysis:

**Investigated and not the cause: the addon's cold-start read position.**
`OpenLiveTimeshiftStream()`'s trim step (kLiveEdgeMarginSegments) and
its cold-start retry loop (`RefreshLiveManifest()` retried up to 30
times, breaking on the first response with at least one segment) were
read in full. Starting mid-GOP on a freshly-opened `-c copy` buffer is
inherent to how any live TS proxy works and isn't new -- and a mid-GOP
start produces missing-reference-frame warnings at the codec level
followed by a clean resync at the next keyframe, not TS-packet-level
corruption. Ruled out as the mechanism, though not necessarily unrelated
to why decode looked as bad as it did once real corruption was already
present.

**Root cause: a wrong segment size, once locked in, permanently
misaligns every later segment's computed offset.** This addon's own
`RefreshLiveManifest()` merges each newly-seen segment's `byte_size`
into its own cumulative address space exactly once (its own comment:
"an already-known segment's size can't legitimately change"), and every
*later* segment's `byteOffset` is computed by adding onto that same
running total -- never recomputed from the plugin's own response
offsets, which are deliberately window-relative (see the top of this
file; since `timeshift_buffer` 0.8.21 the plugin sends no offsets at
all). If the plugin ever reports a `byte_size` smaller than a
segment's real size, the addon requests exactly that (smaller) range,
gets a clean, fully valid 206 response for it (no error anywhere -- it's
genuinely a truthful subset of real, correctly-encoded bytes), advances
past what it believes is the segment's end, and starts reading the
*next* segment's file from byte 0 -- silently skipping however many
real bytes were missed at the end of the previous one. That skip lands
wherever it lands relative to TS packet boundaries, which is almost
certainly mid-packet, producing exactly a `Packet corrupt` signature at
the seam -- and unlike a clean read error, it's undetectable by fetching
either file whole and checking it in isolation (exactly what the
report's own verification did, and exactly why it couldn't have caught
this).

Whether `get_live_manifest` can *actually* report a wrong size
under real conditions wasn't conclusively proven live (a deliberate
attempt to force the exact race wasn't made this pass), but a plausible
mechanism exists in the manifest cache added for the "rebuilt its whole
response from scratch" fix above: a segment's size is cached the first
time it's observed and trusted from then on. Two changes address this,
at both ends independently, rather than betting on pinning down the
exact trigger:

- **Plugin side:** `_get_live_manifest()` now always re-`stat()`s the
  newest (last-listed) segment on any call that reparses the playlist,
  even if it matches a cached entry -- never trusting a cache hit for
  the one entry that could conceivably have been observed before a
  write was fully settled. Every other cached entry remains trusted
  outright, since a *later* segment having since appeared after it is
  itself proof it's done. Verified via a functional test against the
  real function: a cache entry deliberately poisoned with a wrong size
  for a still-newest segment is correctly discarded and re-verified the
  next time that segment's entry is touched by a reparse.
- **Addon side:** `ReadLiveTimeshiftStream()` now captures the real
  segment size the plugin's file server reports on every read (the
  `Content-Range: bytes X-Y/TOTAL` header any Range GET already
  receives, previously read and discarded) and compares it against the
  size this session cached for that segment. Any disagreement -- from
  this exact mechanism or any other future cause -- is now a loud,
  immediate, diagnosable failure (`ADDON_LOG_ERROR` naming the segment,
  its sequence, and both sizes, then `fatal = true`) instead of silent,
  permanent misalignment for the rest of the session. This is the more
  load-bearing of the two changes: it doesn't depend on correctly
  guessing the plugin-side trigger, and turns any future recurrence
  (from this cause or a new one) into an actionable log line instead of
  another multi-hour investigation.

Confirmed live (Windows): both changes compile cleanly and the addon
reloads normally. The plugin-side fix is verified via a functional test
against the real, unmodified function. Neither change was verified
against the exact original failure (would need the real Channel B 1080p
stream and a way to force the underlying race, not available from this
session) -- if this recurs after both ship, the new addon-side
diagnostic should name the exact segment and size disagreement, which
would be the fastest path to a fully confirmed root cause.

**Update -- verified live against the real failure (macOS, Channel B 1080p,
a separate Claude Code instance, relayed back):**
the permanent-freeze regression is genuinely fixed. Channel B (1080p) played
continuously for 4+ minutes, including a real -30s rewind seek partway
through (`demuxer seek to: ..., success`, `speed:1`/`canseek:true`
holding throughout) -- well past the ~10s mark that reliably killed it
under 1.0.6. Confirmed safe to tag.

**Update -- the plugin-side fix above only ever covered one of the two
paths this cache actually has, a real gap found via a project-wide
review (2026-09-26), not re-confirmed live.** "Any call that reparses
the playlist" (the bullet above's own phrasing) was accurate but
narrower than it needed to be: while the playlist itself is unchanged
since the last read, `_get_live_manifest()` took a *different*, faster
path that reused a cached entry's size outright with no re-stat at
all -- including for what was the newest segment. Under ffmpeg's own
normal one-segment-at-a-time behavior, a given segment is "newest" for
exactly the one call where it first appears (the reparse path, already
protected), then immediately demoted on every call after that (the fast
path, unprotected) -- meaning it only ever got the single earliest,
highest-risk sample this whole mechanism exists to double-check, with
no actual second look ever happening. The fast path now re-stat()s the
newest entry too, updating the cached value in place so a later fast
-path hit reuses the corrected size. Whether this ever actually
mattered in practice for the original failure above is unconfirmed
either way (needs the underlying cross-process stat() visibility lag to
be real, e.g. on some network filesystems) -- logged here as a
completeness fix to the existing mitigation, not a claim that it
explains a *new* observed failure.

However: `Packet corrupt` did **not** go away -- it just stopped causing
a permanent stall. Over the same session: many occurrences, recurring at
a strikingly regular ~2.5s interval (close to the plugin's 2s
`segment_seconds`) continuously throughout, not clustered near open;
a number of `hardware accelerator failed to decode picture` lines alongside it;
and -- the important part -- **zero** occurrences of the new
`ReadLiveTimeshiftStream: segment ... real size ... disagrees with the
manifest-reported size` diagnostic, despite `Packet corrupt` firing many
times in the same window.

That diagnostic exists specifically to catch the mechanism this fix
targeted (a cached size disagreeing with the file server's own
`Content-Range` total). It never firing, while the symptom kept
recurring, is real evidence -- not just an absence of proof -- that
*these* `Packet corrupt` occurrences are **not** caused by that
mechanism: segment sizes agree, every single time, on every read. Two
distinct things share the same ffmpeg log signature:

1. **The permanent-freeze mechanism this fix targets**: a wrong size,
   once locked in, permanently shifts every later segment's computed
   offset -- corruption that never resolves on its own, matching the
   original report (freeze within ~10s, never recovers). Fixed, and
   the diagnostic above would catch it if it ever recurs.
2. **A separate, apparently pre-existing, self-limiting artifact**:
   `Packet corrupt` recurring roughly once per segment boundary,
   throughout an entire session, that Kodi's own demuxer evidently
   resyncs from cleanly each time without visible playback impact.
   Given the interval lines up with `segment_seconds` almost exactly,
   this smells like something about the transition between two
   independently-produced segment *files* being concatenated into one
   continuous raw byte stream and handed to a demuxer that has no
   HLS-level awareness a segment boundary occurred at all (a genuine
   architectural property of this whole feature -- see this file's own
   "The actual fix: this addon demuxes the buffer itself" section --
   not something introduced by any change in this session) -- a PCR/
   continuity-counter discontinuity at the exact splice point is the
   leading guess, not confirmed.

**Update -- refined hypothesis, still not confirmed, deliberately not
pursued further.** `_start_ffmpeg()` invokes `ffmpeg -c copy -f segment
...` ([plugin.py](../dispatcharr-plugin/timeshift_buffer/plugin.py)).
Every time the `segment` muxer starts a new output file, it opens a
**fresh `AVFormatContext`** -- a new muxer session, not a continuation
of the previous one. `-c copy` skips re-*encoding* the codec payload,
but the TS *muxing* layer (packetization, PAT/PMT insertion, and each
PID's 4-bit continuity counter) is regenerated fresh per file -- normal,
correct behavior for HLS-style segmenting, where each segment is meant
to be independently playable, not byte-concatenated with its neighbors.
This addon's whole design treats the rolling buffer as *one continuous
raw byte stream* fed to a single demuxer instance instead (a deliberate,
effective workaround for `ffmpegdirect`'s broken HLS seeking -- see "The
actual fix" section above), so a byte-level discontinuity at each seam
becomes the demuxer's problem to survive, not something this
architecture actively smooths over.

Real corroborating precedent already exists in this same file: `-reset
-timestamps 1` was deliberately removed specifically because a
*different* piece of per-segment muxer state resetting broke something
(PTS continuity for seeking -- see the "Fix attempted and confirmed NOT
to work" section higher up, and the comment directly above `_start_
ffmpeg`'s own `cmd` construction). Continuity counters are a sibling
piece of the exact same underlying phenomenon -- per-segment muxer
reinitialization -- just never addressed, since nothing forced the
question until this investigation went looking for it.

Deliberately left unconfirmed and unfixed for now, by explicit
decision rather than time running out: a real fix would mean either
finding an ffmpeg flag to suppress the reset (no such flag is known to
exist -- carrying continuity-counter state across independent muxer
sessions isn't a normal use case ffmpeg is expected to expose a knob
for) or binary-patching each segment's continuity counters at the
splice point in this addon's own hot read path (technically
straightforward -- a well-defined 4-bit field at a fixed offset in
every 188-byte packet -- but real complexity and real risk added to
live playback, for a symptom currently confirmed cosmetic: Kodi's own
demuxer resyncs cleanly every time, no visible playback impact
confirmed over a 4+ minute real session). Revisit if it ever stops
being cosmetic, or if a lower-risk way to confirm the hypothesis
directly (e.g. capturing raw bytes on both sides of a real splice)
becomes worth the effort.

**Update (2026-10-02): confirmed by measurement, and fixed by switching the plugin's ffmpeg to the `hls` muxer (`timeshift_buffer` 0.8.0).**
The "lower-risk way to confirm the hypothesis directly" above turned out to be cheap: the plugin's file server hands out each segment whole, so consecutive segments of a running buffer can simply be downloaded and read. Fourteen consecutive segments from a real stream (plugin 0.7.0): every one of the five PIDs (PAT, SDT, PMT, video, audio) restarted its continuity counter at 0 at every file boundary -- a break at almost every PID at every splice -- and `ffmpeg -i` over the concatenation reported 14 `Packet corrupt` and 12 `corrupt input packet`, one per splice; rewriting just those 4-bit counters so they run on across the files brought the count to zero, which pins the cause. Binary-patching the counters at serve time was worked out and set aside (the plugin's file server runs in several worker processes, so the per-segment counter offset would need shared state), because the `segment` muxer is the cause and the `hls` muxer keeps one muxer, and so one set of counters, across its files: the same ffmpeg run over a captured stream with `-f hls -hls_time N -hls_list_size <visible> -hls_delete_threshold <visible> -hls_flags delete_segments+omit_endlist -hls_segment_filename seg_%05d.ts` produced the same `seg_%05d.ts` files and a playlist with `#EXT-X-MEDIA-SEQUENCE` and `#EXTINF` (the parser needed no change), with no break over 55 boundary checks. Old files are now deleted rather than renamed over, and `-hls_delete_threshold` set to the old window's extra half keeps the same 2x retention.

Live, against the real instance with 0.8.0: 14 consecutive segments from a real stream, byte sizes equal to the manifest's, 63 boundary checks and zero breaks, `ffmpeg` over the concatenation silent apart from one pre-existing source timestamp warning. In Kodi, the same scripted run (75 s of play, a pause, four step seeks, 20 s more) on 0.7.0 then 0.8.0: **82 `Packet corrupt` lines against 0**, with the audio-sync warnings (4 in each, right after the seeks) and `non-existing PPS 0 referenced` noise (41 and 43, a property of that channel's own stream) unchanged -- so those were never this mechanism. A 200 s pause on a 1-minute buffer, longer than the window, resumed and played on with the "behind the oldest segment" clamp logged and no fatal error; with that buffer length a segment 0 request answered 404 once it had aged out, so disk use stays bounded, while ones 40 behind the newest were still served. The segment sizes, durations and playlist shape the addon reads are unchanged; the new-plugin-with-old-addon and old-plugin-with-new-addon pairings work, since neither side depends on how files are named or reused. `plugin.py`'s `_build_ffmpeg_command()` carries the reason, and `tests/test_timeshift_buffer.py` runs the real ffmpeg (skipped when it is absent) over a generated stream and checks the counters across the files: 30 breaks with the old muxer, 0 with the new.

*Update (note 2026-11-29): since 0.8.19 the normal start is back on the `segment` muxer, with
`-individual_header_trailer 0`, which keeps one MPEG-TS muxer across the files so the continuity counters still run
on; the `hls` muxer is only the fallback for an ffmpeg with no usable audio map, the reaper's sweep deletes old files,
and `_build_ffmpeg_command()`'s docstring now carries the reason for the segment muxer. See "Subtitles and teletext in
the buffer (0.8.19)" below.*

**Deliberately left open, not chased further this pass** -- flagged
here rather than closed out, per the live-testing session's own
recommendation: it's the *same symptom* that started this whole
investigation, just not currently fatal, and "harmless so far" isn't
the same as "understood." Tracked in `docs/CLOSED_ITEMS.md`'s "Non-fatal
Packet corrupt on server-side live timeshift" entry.

### The "cosmetic" Packet corrupt noise stopped being cosmetic once -- first observed real failure

Reported live (macOS, addon build from the `chore/add-formatting-config`
branch -- a pure reformat plus a `0.x` version renumber on top of
current `master`, no logic changes on this path either in that branch
or predating it): live TV playback (a news channel, one mid-session
channel switch) hit two `Stream stalled, start buffering` events, the
second with a real, severe audio desync (`ActiveAE - large audio sync
error` climbing to and holding at -8000ms across dozens of consecutive
log lines) alongside `[h264] co located POCs unavailable` and `mmco:
unref short failure` next to the usual `hardware accelerator failed to
decode picture`. Zero occurrences of the `ReadLiveTimeshiftStream:
segment ... disagrees with the manifest-reported size` diagnostic
anywhere in the session, ruling out both previously-fixed mechanisms
above (the original size-mismatch bug and the pid-recycling cache gap)
as the cause here.

The `[mpegts] Packet corrupt` noise itself fired at its normal,
already-documented rate (a large number of occurrences across the session, roughly
every 2-4s -- consistent with the per-segment-muxer-reset hypothesis
this section already describes), so this isn't a new or different
mechanism triggering -- it's the *same* long-documented noise, just
this time not staying cosmetic. Unlike the original size-mismatch bug,
this didn't hang forever: Kodi's own player eventually gave up and
tore the stream down on its own (`Player.GetActivePlayers` came back
empty afterward, Kodi itself stayed up throughout, no crash).

This is the first observed occurrence, not yet a reliable repro -- one
data point, on one channel, after one channel switch. Deliberately not
chased further immediately (a formatting/version-renumber PR was the
actual focus of that testing round); tracked here and in
`docs/CLOSED_ITEMS.md`'s "Non-fatal Packet corrupt on server-side live
timeshift" entry as a real, needs-fixing signal
now rather than a purely theoretical "revisit if it stops being
cosmetic" trigger. Next step, whenever this gets picked back up: try to
force a live repro deliberately (let a channel run long enough to hit
the per-segment continuity-counter reset repeatedly) rather than
waiting on another incidental occurrence.

**Update -- a deliberate rapid-channel-switching stress test did not
reproduce it (Windows, addon 0.9.0).** 15 minutes, 105 switches across
six channels (Channel A, Channel B (1080p), Channel C, Channel D, Channel E,
Channel F), random dwell 2-15s per channel. Result: a large number of `Packet corrupt`
occurrences (the same already-documented benign rate), zero
size-disagreement diagnostic firings, zero addon errors/crashes/failed
opens. a number of `ActiveAE - large audio sync error` warnings and `timeout
waiting for buffer` warnings (this platform's DXVA render path logs a
different signal than the Amlogic build's `ttd`/`Level` lines) -- every
one checked against switch timing, and nearly all landed within
-7s to +5s of a channel switch, consistent with the ordinary
audio/decode pipeline reset every switch causes, not a standalone
problem. The single `Stream stalled` event was a clean cold-buffer
catch-up blip on a freshly-switched channel, resolved in under 200ms
with only a 109ms audio correction -- nothing resembling the original
report's sustained severe desync recurred.

Rapid switching specifically does not appear to be what triggers the
escalated failure -- the original report involved continuous playback
with only one switch, not rapid cycling. Narrows the next repro attempt
toward long continuous dwell on a single channel rather than switching
frequency.

**Update -- a 30-minute continuous single-channel dwell (the other half
of the narrowed-down approach above) also did not reproduce it
(Windows, addon 0.9.0).** Channel B (1080p), no switching at all after the
initial open. Result: a large number of `Packet corrupt` occurrences (same benign
rate as always, expected volume for 30 minutes), zero size-disagreement
diagnostic firings, zero audio desync warnings, zero stream stalls,
zero addon errors or crashes, and zero `catch-up-to-tail` "gave up"
exhaustions across the entire 30 minutes -- the buffer never once fell
far enough behind to need one. The only event in the whole window was a
single `timeout waiting for buffer` warning 4 seconds after the initial
channel open (the normal open-transition blip, same as every other
channel-open in this investigation), followed by nothing for the
remaining ~29.9 minutes.

Two different stress angles now tried -- 15 minutes of rapid switching
(105 switches) and 30 minutes of continuous single-channel dwell -- and
neither reproduced the escalation. It still stands as a single,
unreplicated occurrence. Next attempt, if pursued further, would need a
different angle: longer duration, a different channel, or looking at
this from the Dispatcharr/plugin server side rather than the Kodi
client side.

**Second occurrence -- escalated again, but this time self-recovered
(macOS, addon 0.9.0, ~20-hour continuous session, Channel A).** Same
underlying noise (a large number of `Packet corrupt` occurrences over the session,
usual ~2-4s background rate, consistent with the per-segment-muxer-
reset hypothesis above), but a burst of three `Stream stalled, start
buffering` events in ~3.6 seconds (12:00:00.000, 12:00:03.120,
12:00:03.659), each immediately preceded by `Packet corrupt`, with
audio desync peaking at -5000ms. Ruled out as either previously-fixed
mechanism: zero `disagrees with the manifest` diagnostic firings across
the full ~20-hour session's own log checked.

The meaningful difference from the first occurrence: this one
**self-recovered** entirely through Kodi's own normal resync machinery
(`CVideoPlayer::SetCaching` cycling 1->2->3->0, `ActiveAE::SyncStream`
pulling the desync from -5000ms down to -20.6ms -- back under the
30ms threshold -- within about a second), with no manual intervention
and no user-visible interruption. The first occurrence required the
player to be manually stopped after Kodi's own player gave up and tore
the stream down. Two data points now: same trigger noise, two
different outcomes (fatal vs. self-recovering). Suggests whatever
determines escalation-vs-cosmetic isn't the only branch point -- there
may be a second branch determining recoverable-vs-fatal once it does
escalate. Not enough signal yet to isolate what determines either
branch; recording per the standing decision to track real occurrences
rather than guess at a fix from two data points.

**Third occurrence, and a real breakthrough -- a reliable, on-demand
trigger found: seeking to the live edge (macOS, addon 0.9.0, that change's
seekbar fix testing session, Channel B (1080p)).** Reproduced 3-for-3 in one
session, every time immediately after Kodi's "skip to live" seek
(clamped to tail in the addon's own `SeekLiveTimeshiftStream` log, same
as any other seek landing past the known tail). Ruled out as a
regression from the seekbar fix landing in the same session (that change's
own diff only adds a `wallClockAnchor = time(nullptr)` capture in
`OpenLiveTimeshiftStream()` -- doesn't touch `SeekLiveTimeshiftStream()`
or any read/decode path) -- same symptom as the first two occurrences,
now with a specific, repeatable trigger instead of an incidental one.

Severity escalated across the three reproductions in the same session,
same channel: first recovered with no visible impact; second peaked at
~15,000ms desync, recovered within ~2 minutes; third peaked at
**250,000ms (over 4 minutes) of desync with 400 hardware-decoder
failures in that one occurrence alone**, still not fully recovered
after ~2 minutes (still dropping) when the user gave up
waiting and restarted instead.

Why this trigger makes sense: the live edge is, by definition, wherever
the buffer currently happens to end -- an arbitrary point with no
guarantee of landing on a clean H.264 keyframe/SPS-PPS boundary, unlike
a seek to an earlier, already-settled point in fully-written segment
data. This is a meaningfully more promising lead than anything found
so far for reproducing this deliberately rather than waiting for it to
happen incidentally during normal viewing -- see `docs/OPEN_ITEMS.md`
for the decision on whether/how this gets chased next.

**Follow-up -- the segment-wraparound hypothesis is ruled out; this is
channel/stream-specific, not a general live-edge-seek issue.** The
actual `timeshift_buffer` plugin settings for the instance both real
incidents happened on are non-default (a much larger `buffer_minutes`
value than the schema default), `segment_seconds=2` -- giving a real
segment-file-reuse threshold far larger than a typical buffer age, but
both real incidents had buffer ages measured in single-digit minutes,
nowhere near that. Confirmed independently on
Windows too: 6 deliberate live-edge-seek attempts on Channel B (1080p),
buffer age ~2 minutes, produced zero corruption of any kind.

Controlled trials (macOS) then isolated the real variable: **four
escalating trials on Channel B (1080p)** -- isolated seek, small burst,
larger burst, zero-wait overlapping burst, buffer ages 1:50 through
6:20 (exceeding both real incidents' ages and seek counts) --
correctly reproduced *some* decode-error noise (60 up to 1,500 errors,
scaling with seek aggressiveness) but **never once produced the
severe, sustained large-audio-sync-error state** seen in the real
incidents. Then **Channel A (720p) reproduced the severe form
instantly, on the first, mildest method tried** (a single isolated
seek, the same method Channel B's Trial A used) -- 220 decode errors and
180 large-audio-sync errors on the very first attempt, peaking at
100,000ms (~100s) of desync, where 20 escalating attempts across
Channel B's four trials produced zero audio-sync errors at all.

Same seek method, same client, same machine -- the only variable that
changed was the channel/stream itself (Channel A is a lower resolution;
Channel B is 1080p). Points at the corruption being sensitive to the
specific stream's own characteristics (resolution, bitrate, keyframe
interval, or provider-specific encode behavior), not a general
"seeking to live edge is unsafe" property of every channel. Next
steps: more Channel A trials to confirm this isn't a one-off, and a
same-resolution comparison channel (a different 720p channel, and/or a
second 1080p channel) to isolate whether resolution itself is the
driver or whether it's specific to this one stream's encode. One open,
still-untested confound: both original real-world incidents were
triggered by actual GUI keypresses (`HandleKey: right`/`StepForward`),
not `Player.Seek` via JSON-RPC -- doesn't explain the Channel B/Channel A gap
(Channel A's repro used JSON-RPC too, same as Channel B's non-reproducing trials),
but still an open variable for how representative these controlled
trials are of the original repro path.

**Cross-platform confirmation (Windows) -- Channel A reproduces the
severe form here too, ruling out "macOS-specific."** Same isolated
-60s/+600s seek method, same channel. First attempt: clean (65
`Packet corrupt`, matching normal background rate, zero audio-sync
errors) -- so not deterministic on the very first try even on this
channel. Second attempt, moments later: reproduced, peaking at
**170,000ms (~170s) of desync**, dozens of combined H.264 decode errors
(`co located POCs`/`non-existing PPS`), recovering at roughly
real-time pace afterward (consistent with the peer's own "still
recovering after 2 minutes" observation for their worse case -- a
~170s desync takes on the order of ~170 real seconds to fully drain
once it stops growing). Confirms the channel-specific finding
independently of platform: this is genuinely about Channel A's
stream specifically, reproducible on both macOS and Windows, not
something tied to one OS/client. Also confirms it isn't purely
deterministic even on the implicated channel -- it took a second
attempt here, same as it took escalating trials before Channel B's (still
unconfirmed) susceptibility could be ruled either way.

**Likely root cause found -- Channel A's raw Dispatcharr stream throws
PPS-reference decode errors continuously even with zero seeking, zero
Kodi, and zero addon involvement; Channel B's does not.** Probed both
channels' raw proxy URLs directly with `ffprobe` (`-headers
"Authorization: Bearer <token>"`, no seek, cold TCP connection, 10s
capture window):

```
ffprobe -v warning -headers "Authorization: Bearer $TOKEN" -select_streams v:0 \
  -show_entries frame=pict_type -read_intervals "%+10" -print_format json \
  http://<host>:9191/proxy/ts/stream/<channel-uuid>
```

Channel A: many `[h264] non-existing PPS 0 referenced` occurrences immediately
followed by an equal number of `no frame!`, spread evenly across the full 10s window
(not just a one-time cold-start artifact) -- roughly 12 decode failures
per second, sustained. Channel B (1080p): 1 total warning line (an unrelated
"No trailing CRLF" HTTP quirk) in the same 10s window -- essentially
clean.

This is the same `non-existing PPS 0 referenced` message that dominates
the severe escalation's error signature (see the peer reports above).
The stream-characteristic probe (`ffprobe -show_entries
stream=codec_name,width,height,profile,level,bit_rate`) also found both
of Channel A's duplicate Dispatcharr channel entries are actually the
same underlying video encode (they only differ in audio codec/bitrate) --
so the earlier channel-id-vs-UUID ambiguity doesn't affect this
comparison, either entry represents "Channel A." Channel B uses a
different resolution/codec/audio profile entirely.

GOP/keyframe interval (extracted via `ffprobe -select_streams v:0
-show_entries frame=pict_type,pts_time`, filtering `pict_type=="I"`)
is a further clue: Channel A's keyframes land at a rock-steady interval matching
exactly Dispatcharr's own `segment_seconds = 2` setting for this
instance. Channel B's keyframes land at a steady but different
interval, not aligned to the 2s segment boundary
at all. Put together, the working theory is: Channel A's upstream
encode already has a 2s-cadence GOP, so Dispatcharr's segmenter can cut
segments exactly on existing keyframes -- but something in that
exact-alignment path is dropping or mis-ordering the PPS NAL unit at
(or near) those same cut points, corrupting parameter-set delivery on
nearly every segment boundary. Channel B's GOP doesn't line up with segment
boundaries, so its segments routinely get cut mid-GOP -- a case
Dispatcharr's segmenter apparently handles cleanly (or re-injects
parameter sets correctly for). This would explain both ends of the
observation: Channel A's *baseline* "cosmetic" `Packet corrupt` noise
being worse to begin with, and why forcing an extra demuxer resync via
a live-edge seek tips it over into a severe, cascading decode-error
storm far more easily than on Channel B, which starts from a nearly clean
baseline.

*Note (2026-11-29): `segment_seconds` is the `timeshift_buffer` plugin's
setting, not Dispatcharr's, and the `ffprobe` above read the raw
`/proxy/ts/stream/<uuid>` URL, which has no segmenter in the path, so the
errors seen on it are the source stream's own -- what the later
"Packet corrupt" measurement concluded ("a property of that channel's own
stream").*

This points at Dispatcharr's own segmenter/muxer behavior for this
specific channel's encode characteristics as the likely actual root
cause -- not this addon, not Kodi, not the OS/client. Reproducible with
a bare `ffprobe` call against the raw proxy URL, no addon or Kodi
involved at all, which is a much cheaper repro path for whoever ends up
chasing this further on the Dispatcharr side. Not yet confirmed against
a second 720p-with-segment-aligned-GOP channel or a second
1080p-with-misaligned-GOP channel, so "segment-boundary GOP alignment"
is a strong correlated lead here, not yet proven causal.

**Update: real-world confirmation on Channel A via actual GUI
keypresses, not synthetic `Player.Seek` calls.** Peer report (macOS),
timed via `kodi.log`: `HandleKey: left` x7
(`StepBack`) drove `SeekLiveTimeshiftStream` to the buffer start (time
926s); ~13s later `HandleKey: right` x6 (`StepForward`) drove it back
to the live edge (clamped to tail, time 199066). Immediately after the
tail-seek: the same signature as the original Channel B incidents -- a
storm of `[h264] vt decoder cb: output image buffer is null: -12909`
and `non-existing PPS 0 referenced`, `ActiveAE - large audio sync
error` climbing to a peak of ~170,000ms (170s) of desync, recovering
at roughly real-time pace (no restart needed) -- from that ~170,000ms
peak down to a lower level about 41 seconds later, projecting full
recovery ~2 more minutes out.

This closes the GUI-vs-JSON-RPC confound noted above: real
`StepBack`/`StepForward` keypresses, the same input path as the
original Channel B incidents, trigger the identical failure mode on Channel A -- not an artifact of using `Player.Seek` for the controlled
trials. Also notable: this buffer had been open well over half an hour
(continuously, spanning several earlier controlled test seeks)
rather than freshly opened, so Channel A's reproducibility doesn't
appear to depend on buffer age either. Both points further strengthen
the channel/stream-specific framing above over any remaining
"macOS + live-edge-seek" framing.

**Update: mid-buffer seek control test -- the cascade is specific to
the live edge, not a general property of the corrupted stream.**
Direct A/B on the same Channel A buffer/session (Windows): seeking
to a genuine mid-buffer point (well into the buffer, nowhere near
either end) produced only ordinary baseline noise -- a handful of `Packet
corrupt`, a handful of `non-existing PPS 0 referenced`, one `co located POCs`,
**zero** `large audio sync error` lines. Moments later, seeking to the
live edge on that same buffer (`SeekLiveTimeshiftStream` logged
`clamped to tail`) immediately reproduced the severe cascade -- 4
`Packet corrupt`, 8 `non-existing PPS 0 referenced`, 2 `co located
POCs`, and **2,400** `large audio sync error` lines in the following
25s.

This matters because the earlier cold-open `ffprobe` probe (no seek at
all) found PPS-reference errors continuous throughout the *entire*
raw stream, which suggested backing off further from the tail
wouldn't help -- the same corruption seemed to be everywhere. This
control test shows otherwise: mid-buffer seeks land in that same
corrupted-baseline stream and self-correct fine; only the live edge
specifically triggers the cascade. That points at something particular
to the newest segment(s) -- most plausibly still being actively
written/finalized server-side when the demuxer resyncs into it -- as
the actual trigger, not a general GOP-alignment property of the whole
stream. This reopens the client-side mitigation floated earlier
(increasing `SeekLiveTimeshiftStream()`'s tail backoff from the
current 1 segment to something larger, matching the 3-segment margin
`OpenLiveTimeshiftStream()` already uses for its own cold-start trim)
as a plausible, worth-trying fix rather than a discarded idea.

**Update: implemented and tested -- backing off 3 segments instead of
1 eliminated the cascade across 12/12 trials.** `SeekLiveTimeshiftStream()`
in `src/DispatcharrClient.cpp` now sums the trailing
`kLiveEdgeSeekBackoffSegments = 3` segments' byte sizes for its tail
clamp instead of just the single last segment's, matching the margin
`OpenLiveTimeshiftStream()` already keeps for its own cold-start trim.
Tested on Channel A (Windows), same rewind-then-seek-to-live method
used throughout this investigation, two back-to-back batches of 6
attempts each (12 total): **zero** `large audio sync error` lines in
any attempt, only the ordinary baseline noise (~15-25 `non-existing
PPS 0 referenced`, ~15-17 `Packet corrupt`, occasional single `co
located POCs` per attempt -- unchanged from the pre-fix baseline
rate). Playback stayed healthy throughout (buffer time tracked real
time continuously across all 12 seeks, no stalls). This is a real
improvement over the pre-fix rate -- the original bug reproduced on
the *2nd* of a 6-attempt batch in earlier testing on this same
channel/machine/method (see the "Cross-platform confirmation" update
above) -- though 12 clean trials doesn't prove it's fully eliminated,
just meaningfully reduced; worth continued normal-use monitoring
rather than treating this as fully closed. Not yet tested against a
buffer as old as the one in the real GUI-keypress
confirmation above, nor on macOS/CoreELEC.

**Update: macOS confirmation -- clean pass, both scripted and real
keyboard input.** Peer report (macOS, arm64):
- 10 scripted attempts on Channel A, same JSON-RPC method used on
  Windows (seek -60s, wait, seek +600s to force clamp-to-tail): 10/10
  confirmed `clamped to tail`, **zero** `large audio sync error`
  lines. Matches the Windows 0/12 result on the exact channel/method
  that reproduced the cascade on the very first attempt before this
  fix.
- A second, unscripted pass using real keyboard `HandleKey`
  left/right presses (69 total, matching the original real-world
  incident input path rather than JSON-RPC) -- seek to buffer start,
  a cluster of arbitrary mid-buffer jumps, then a clamped-to-tail seek
  to the live edge. Zero `large audio sync error` lines anywhere in
  that session either.

Two platforms, two input methods (synthetic JSON-RPC and real
keyboard), the one channel confirmed to reproduce the cascade
instantly pre-fix -- all clean. Buffer age and CoreELEC remain
untested. Still calling this "meaningfully reduced" rather than
"proven eliminated," per the caveat above, but this is a strong
result.

**Update: CoreELEC/ODROID N2+ confirmation, clean pass -- under
harder conditions than either desktop platform saw (2026-09-09).** 12
live-edge-seek attempts (same method: seek -60s, wait, seek +600s to
force clamp-to-tail), this time deliberately on Channel B rather than
Channel A (avoided this run). Zero `large audio sync error` lines in
any of the 12 attempts.

Notable: the ordinary baseline `non-existing PPS 0 referenced` noise
ran substantially higher here than Channel B's own established clean
baseline on Windows/macOS (essentially zero there, from the earlier
`ffprobe` cold-probe comparison) -- a wide range of occurrences per ~20s
attempt window across this run, comparable to or exceeding Channel A's
own known-bad baseline rate on other platforms. Not investigated
further (this device's ARM SoC decode timing characteristics differing
enough from x86 to shift when/how often this manifests is a plausible,
unconfirmed guess), but worth noting: this means the fix held up under
meaningfully worse baseline decode-error conditions than either
Windows or macOS's clean pass tested against, which is a stronger
result than "also clean," not just an equally clean one.

**Update: re-run on Channel A itself -- the hardest channel, on
CoreELEC, still clean (2026-09-09).** Same 12-attempt method. Zero
`large audio sync error` lines across all 12 attempts, on the one
channel that's reliably reproduced the severe cascade instantly, on
the very first or second attempt, on every other platform tested
(Windows, macOS) -- the most demanding single test this fix has faced
yet. Baseline noise ran even higher than the Channel B run above:
`non-existing PPS 0 referenced` mostly in the 130-215 range per
attempt window (vs. Channel B's more variable 10-269, several low
outliers) and `Packet corrupt` in the 20-46 range (vs. Channel B's
10-26) -- consistent with Channel A's already-documented higher
baseline rate relative to Channel B on other platforms too. All four
platform/channel combinations tested now (Windows/Channel A, macOS/
Channel A, CoreELEC/Channel B, CoreELEC/Channel A) are clean.

**Update: the older-buffer condition tested too -- fully closed
(2026-09-09).** Every prior trial (this fix and its earlier
verification) used a fresh 2-5 minute buffer; the one real-world
incident that started this whole investigation happened on a buffer
that had been open well over half an hour. Opened a Channel A buffer on Windows
and left it completely untouched (no seeks, no interaction) for 40
minutes -- exceeding that real incident's age -- then ran the same
12-attempt live-edge-seek test against it. Zero `large audio sync
error` lines across all 12 attempts. Baseline noise (`Packet corrupt`
12-19, `non-existing PPS 0 referenced` 20-30, occasional single
`co located POCs`) stayed in the same ordinary range as every fresh-
buffer trial -- buffer age doesn't appear to change anything about
either the baseline noise or the fix's effectiveness.

This closes out the last open dimension for this fix. Every condition
that's been tested is now clean: two channels (the hardest known
reproducer and its resistant comparison partner), three platforms
(Windows, macOS, CoreELEC), two input methods (synthetic JSON-RPC and
real keyboard), and now both a fresh and a buffer aged well past the
original incident's own age. Still not literally provable as
"impossible to ever recur" -- no fix ever is, absent a root-cause
understanding of the underlying Dispatcharr-side corruption itself --
but this is about as thorough a confirmation as black-box testing
against a real instance can give.

### A consistent ~89.4s audio-sync-error reading appears once (or a few times) per fresh stream open -- harmless, distinct from the Packet corrupt investigation above

Found during routine log review, not a targeted investigation (Windows
addon 0.9.0 and Linux addon 0.9.0, two unrelated machines/
platforms, general viewing rather than a scripted test). Both logged
`ActiveAE - large audio sync error` readings clustered tightly around
**-89,400 to -89,500ms** -- Windows: one isolated occurrence mid-
playback (no channel switch nearby); Linux: three occurrences in
pairs, all within the first ~4 minutes after Kodi's own launch, none
after. Neither caused any visible playback impact -- no stall, no
elevated `Packet corrupt` rate afterward, no recurrence once past the
initial window.

That specific a magnitude repeating almost exactly across two
independent machines is too consistent to be coincidental noise, but
also doesn't match this file's other findings: no `CPtsTracker`/
`CDropControl` pattern-loss messages immediately preceded the Linux machine occurrences (unlike the one Windows case, which did show a
PTS-pattern recalibration right before it -- possibly two different
paths converging on the same downstream symptom, not necessarily one
mechanism). Leading guess at the time: a one-time measurement artifact
from how the addon's server-side timeshift buffer establishes its
initial live-edge/clock reference when a stream first opens, plausibly
related to the buffer's own configured visible-window duration
coincidentally landing in this range.

**Update: ruled out.** `timeshift_buffer`'s own source
(`dispatcharr-plugin/timeshift_buffer/plugin.py`) computes
`visible_segments = max(1, (buffer_minutes * 60) // segment_seconds)`
(capped at `_MAX_VISIBLE_SEGMENTS` since 2026-11-03, which at the default 2 s segments applies only from 240 minutes
up), so below that cap `visible_segments * segment_seconds` reduces to just
`buffer_minutes * 60` -- the buffer's *full* rewindable window in
seconds, not some smaller derived quantity. For that to land anywhere
near 89-90s, `buffer_minutes` would need to be configured to roughly
1.5 -- implausible for a "how far back can you rewind" setting; the
schema default is 60 (3,600s), and even the largest real configured
value seen in this project's history is still nowhere close -- several
orders of magnitude off. No realistic buffer configuration
produces this number.

**Update: reproduced a fourth time (Windows, addon 0.9.0, 2026-09-09),
and Kodi-core's own source explains exactly why this is a one-time
startup transient, not a recurring or addon-driven phenomenon.**
Reading Kodi's real `ActiveAE.cpp` (`xbmc/cores/AudioEngine/Engines/
ActiveAE/ActiveAE.cpp`, Omega branch): the `large audio sync error`
warning logs the *raw, uncapped* `playingPts - clock` difference
*before* it gets clamped to a sane `maxError` (1000ms normally, 5000ms
while already mid-correction) for actual use. Right at stream open,
before the audio clock has locked onto a stable reference against the
newly-opened stream's own PTS, that raw difference can transiently
read something enormous -- then, once the clock settles a moment
later, it never happens again for the rest of that same stream's
session. This matches every observation to date: only near the very
start of a stream, never mid-session, no playback impact (the actual
*used* error value was always safely clamped), and now reproduced a
fourth time within seconds of a fresh `Player.Open` (-89426.23ms then
-89426.56ms, landing just 4 seconds after this same session's own
`ActiveAE::SyncStream` event below). Purely informational,
addon-independent (this is Kodi-core's own audio clock bootstrap, not
anything `pvr.dispatcharr-unofficial` does), not chased further.

### A periodic, self-correcting ~8.6s `ActiveAE::SyncStream` spike -- resolved, not actually periodic

Found 2026-09-08 by the macOS peer, noticed in passing rather than
targeted: during ordinary steady-state Channel A playback with no
seeking involved at all (the peer was doing the earlier seek testing
elsewhere in this file at the time, but this wasn't caused by that --
it recurred on its own cadence independent of any seek). `ActiveAE`
logs a sync-error spike to ~300-400ms (above its own 200ms threshold)
roughly every 8.6 seconds, always self-correcting back to under 30ms
within about 300ms -- never escalating into the sustained, severe
`large audio sync error` cascade the Packet-corrupt investigation
tracks, and never requiring any intervention.

The ~8.6s interval doesn't cleanly match this addon's own 10s
live-timeshift viewer heartbeat interval
(`kHeartbeatInterval` in `ReadLiveTimeshiftStream()`'s read path, `DispatcharrClient.cpp`), so there's no
obvious correlation to this addon's own code.

**Update: tested on Windows (addon 0.9.0, Channel A, 2026-09-09) --
did not reproduce as a periodic phenomenon.** 14 minutes of continuous
playback, zero seeking, Kodi's own global debug logging on the whole
time: exactly one `ActiveAE::SyncStream` threshold-crossing pair in
the entire session (`average error of -123.834461, start adjusting`
immediately followed by `average error -23.834461 below threshold of
30.000000`, both logged the same millisecond), and nothing else for
the following ~13.5 minutes. If this were genuinely periodic at an
8.6s cadence, ~90+ occurrences would be expected in that window; zero
recurrences after the first is strong evidence against "periodic" as
originally framed.

More notable: that one occurrence landed **4 seconds after** this same
session's own reproduction of the ~89.4s large-sync-error transient
documented in the section above (12:00:00.000 vs. 12:00:04.040/.059) --
both right at the same fresh `Player.Open`. Raises a real possibility
that these aren't two separate phenomena at all: a single stream-open
clock-bootstrap transient could plausibly perturb both the raw
instantaneous error check (`large audio sync error`) and the separate,
windowed-average error tracker `SyncStream` corrects against, within
the same few-second startup window -- one underlying event, observed
through two different logging paths, rather than a distinct recurring
~8.6s issue. Not proven (the magnitudes differ by three orders of
magnitude, computed via genuinely different code paths -- raw
instantaneous difference vs. a windowed average), but the exact timing
coincidence across two independent code paths on the very first test
attempt is a real data point, not a coincidence to dismiss outright.

**Update: closed -- confirmed not periodic on macOS either, and a
plausible explanation for the original observation.** Re-ran the exact
scenario on the platform that first reported it: 21.6 minutes of
continuous Channel A playback, zero seeking, fresh buffer, addon 0.9.1.
Same result as Windows -- exactly one `SyncStream` threshold-crossing
pair in the whole session (`average error of -37.565231, start
adjusting` -> `-26.898564 below threshold of 30.000000`, both lines
the same millisecond), landing ~3.9s after the buffer opened, and
nothing for the following ~20.9 minutes. Zero `large audio sync error`
lines this run.

On review, the peer traced their original "recurring" observation to
a mislabeled sample: those log lines weren't captured during clean
steady-state playback at all -- they landed a couple minutes after a
batch of 10 scripted live-edge-seek attempts (the earlier testing
elsewhere in this file), not controlled for at the time. A clamped-
to-tail seek forces a real demuxer reseek/codec resync, which could
plausibly produce its own small, one-time clock-bootstrap-style
transient each time it happens -- several of those landing close
together in a log excerpt would look like "recurring every ~8.6s"
without being a genuinely time-based periodic phenomenon at all. Not
rigorously confirmed as *the* mechanism, but consistent with this
clean retest finding nothing periodic under zero-seek conditions on
either platform now tested.

Both platforms agree: a one-off, small, self-correcting clock-settling
blip at stream open, same family as the ~89.4s transient above, not a
recurring ~8.6s issue. Closed.

### 1.0.7 follow-up #2: the diagnostic caught a real, different mismatch -- a cross-buffer-instance cache gap

Reproduced live (macOS, addon 1.0.7, plugin 1.0.3, redeployed and
reloaded): Channel B (1080p) played fine, switched to Channel A (played
fine), switched back to Channel B -- froze within ~8s of the fresh buffer
being created (`already_running=0`, confirming this is a brand-new
buffer instance, not leftover state). The Content-Range cross-check
added for 1.0.7 fired exactly as designed:

```
ReadLiveTimeshiftStream: segment seg_00001.ts (sequence 1) real size (2621440, from Content-Range)
disagrees with the manifest-reported size this session cached (2883584) -- every later segment's
computed offset may already be misaligned; giving up on this stream rather than risk silent corruption
```

This is the first real, confirmed instance of the theorized mechanism
firing live, not just a plausible theory -- the diagnostic did exactly
its job (caught the disagreement, logged the segment/sequence/both
sizes, refused to keep reading). But net effect for the user was
unchanged from before 1.0.7: a clean detection that still results in
"frozen, never recovers," just now for a well-understood, logged
reason instead of a silent one.

**The size direction matters.** Cached (2,883,584) was *larger* than
real (2,621,440) -- the opposite of what a "sampled before the write
fully settled" race would produce (that would read *smaller* than
final, never larger). That ruled out the original 1.0.5-manifest-cache
race theory for this specific instance and pointed at something else:
the cached value wasn't stale-and-growing, it was **describing a
completely different file**.

**Root cause: `_manifest_cache` invalidation was per-process, not
per-buffer-instance.** `_delete_buffer_state()` (called by
`stop_buffer`/the reaper/dead-buffer cleanup) clears
`_manifest_cache[channel_uuid]`, but only in *that calling worker
process's own memory* -- Dispatcharr's multi-worker deployment means
the `stop_buffer` call tearing down the old Channel B buffer instance isn't
guaranteed to land on the same worker process that had cached
`get_live_manifest` data for it. A channel switched away and back gets
a brand-new ffmpeg process whose `live.m3u8` restarts sequence
numbering from scratch -- so its early segments have the *exact same*
`(sequence, filename)` pairs as the previous instance's, despite being
completely different files with different real content. Whichever
worker never got the (process-local) memo that the old instance was
torn down would happily "recognize" `sequence=1, filename=seg_00001.ts`
as a cache hit and serve the *old* instance's size for the *new*
instance's file -- exactly matching a wrong-in-either-direction size
(this time larger; the original 1.0.5-race theory would only ever
produce smaller), and exactly matching why it hit `sequence=1` this
early (the second segment of a fresh buffer is squarely within the
narrow window before that segment stops being "newest" -- see the
1.0.7 fix above -- so the *newest*-segment protection doesn't cover
it once a worker's stale entry pre-dates the new instance entirely: the
cache lookup itself was returning wrong data for a "known" segment,
which the newest-segment check never had a reason to distrust).

**Fixed:** every cache entry is now tagged with the buffer's own
`state["pid"]` (already tracked for dead-buffer detection) at write
time. On every lookup, a pid mismatch discards the *entire* cached
entry outright -- treated exactly like a cold cache, no partial trust
of any part of it -- rather than trying to reason about which parts
might still be safe. This closes the gap regardless of which worker
built the stale entry or whether `_delete_buffer_state()`'s own
cache-clear ever reached it: correctness no longer depends on
cross-worker message delivery at all, only on data (`pid`) already
present in the authoritative Redis-backed buffer state every worker
reads. The newest-segment-always-re-stat protection from the first
1.0.7 fix is kept alongside this, unrelated failure mode, still worth
having.

Verified via a functional test against the real, unmodified function,
directly reproducing the reported scenario: a cache entry built under
one `pid` or a channel's segment (matching sequence *and* filename)
served in a request carrying a *different* `pid`, with different real
file content at each name -- confirmed the stale entry is fully
discarded and both segments are freshly stat()'d, returning the new
instance's real sizes (both correctly reflecting the test's own files,
matching the exact values from the live incident).

Not yet re-verified against the exact live failure (would need another
macOS pass, channel-switch-away-and-back on Channel B specifically) -- if
this recurs, the same Content-Range diagnostic from the first 1.0.7 fix
will still catch it and log the disagreement, so any remaining gap
would at least be immediately visible rather than silent.

**Distinct from the still-open "recurring, non-fatal `Packet corrupt`
every ~2.5s" item above** -- that one never triggered this diagnostic
across many occurrences in a single, continuously-running buffer
instance (no channel switch involved), so it isn't explained by this
fix and remains open, untouched, tracked separately in
`docs/OPEN_ITEMS.md`.

**Update -- the pid-based version above wasn't good enough; verified
live it still failed under heavy testing churn.** Retested (macOS,
plugin 1.0.4) both with the exact repro sequence (no failure that time)
and, after a methodology mistake was caught and the test redone on a
genuinely fresh Kodi log, a cold open of Channel B with *no* channel-
switching involved at all -- the diagnostic fired anyway, on
`seg_00000.ts`, the very first segment of a freshly-created buffer. A
retry on the same fresh session fired again, on a different segment,
with different size values -- twice in a row, no channel switch either
time.

The size direction was the tell again: cached larger than real in both
new firings, the same pattern as the original incident and, like that
one, incompatible with a "sampled before the write settled" race
(which can only ever produce cached *smaller*). Still a cross-instance
identity confusion -- but the pid-based check should have caught it.
The report itself flagged the likely cause: "many hours of repeated
start_buffer/stop_buffer API calls... across many earlier test
rounds" that day. **OS pids get recycled.** Under that much churn (each
`start_buffer` spawning a new ffmpeg process, each `stop_buffer` or
idle-timeout killing one), the pid counter can and reproducibly did
wrap far enough that a stale `_manifest_cache` entry from hours
earlier -- tagged with a pid the OS has since reassigned to a
genuinely new, unrelated ffmpeg instance -- passed the pid-equality
check it should have failed. Not a scenario an ordinary user's normal
viewing pattern would produce (that much buffer churn in one session is
inherently a heavy-testing artifact), but the fix needed to not depend
on that being true.

Fixed by keying identity on `access_token` instead of `pid` -- already
a fresh, cryptographically random value (`secrets.token_urlsafe(24)`)
minted for every genuine new buffer instance (see `_start_buffer`'s own
comment), with no OS-level recycling risk at any timescale, however
much churn a session produces. Also fails closed: a missing/empty
token (state predating the access-token feature, or anything else
going wrong establishing identity) is never treated as matching another
missing token, unlike the pid version's implicit "unknown == unknown"
gap.

Verified via a functional test extending the same suite: the exact
pid-reuse scenario (same pid, different `access_token`, different real
file content) is now correctly treated as a new instance and returns
the real, current sizes -- including the literal real byte value
from the live report. A separate test confirms a missing token never
wrongly matches a prior missing-token entry. Not yet re-verified live
(would need another macOS pass, ideally including the same kind of
heavy same-day buffer churn that exposed the pid gap, to be confident
this specific failure mode is actually closed and not just harder to
hit).

### A malformed `#EXTINF:` duration could fail the whole manifest fetch

Found via a follow-up audit prompted by an analogous bug just found and
fixed in the companion `recording_edl` plugin (see that plugin's own
`docs/RECORDING_EDL.md` entry) -- not a live incident, and not something
this session's earlier reviews of this exact function happened to catch.
Every `int()`/`float()` conversion in this file was re-checked
specifically for the same failure shape: a value that parses
successfully as a float but then raises on the later `round()`/`int()`
conversion, outside (or not fully covered by) whatever `except` clause
was guarding the parse itself.

`_get_live_manifest()`'s own `#EXTINF:` duration parsing
(`int(round(float(...) * 1000))`) had exactly this gap: the whole
expression sits inside a single `try`/`except ValueError`, which
correctly catches `float("nan")`'s later failure (`round(nan)` raises
`ValueError`) but not `float("inf")`'s (`round(inf)` raises
`OverflowError`, a different exception class `except ValueError:`
doesn't match). An `#EXTINF:inf,` line would raise uncaught out of the
parsing loop, with no enclosing `try`/`except` in `_get_live_manifest`
itself either -- caught only by `_get_live_manifest_action`'s own
broad `except Exception as exc:` further up the call stack, which
degrades to a clean `{"status": "error", ...}` response rather than an
unhandled 500. Better than the `recording_edl` version of this bug
(which had no such backstop at all), but the *practical* effect is
still worse than it should be: one malformed duration value fails the
entire manifest fetch -- every segment, not just the one with the bad
duration -- for a function called continuously during active playback
(the addon's own catch-up-to-tail loop and throttled length checks).
Repeated failures here don't hang (the addon's own bounded
catch-up-attempts budget still applies), but they'd produce confusing,
hard-to-diagnose retries rather than a clean per-segment fallback.

ffmpeg is the only realistic writer of `live.m3u8` and isn't expected
to ever emit `inf` as a segment duration -- this is a defensive gap,
not a reproduced live failure, same as `recording_edl`'s. Fixed by
widening the `except` clause to `(ValueError, OverflowError)`; the
existing `duration_ms = 0` fallback already handles the degraded case
correctly, so no further restructuring was needed here (unlike
`recording_edl`, where the conversion had to be pulled inside the
guarded block in the first place). Every other numeric conversion in
this file was checked against the same failure shape and found safe:
the Range-header parsing (`_parse_range`) only ever calls `int()` on a
string directly, never `float()` followed by a separate `round()`/
`int()`, so there's no equivalent NaN/Inf-survives-the-parse gap to
begin with; the admin-configured settings reads (`idle_timeout_seconds`,
`segment_seconds`, etc.) are each either individually protected by a
call site's own broad exception handler (`_start_buffer`'s
`except Exception` around all of `_start_ffmpeg()`) or the reaper
loop's own per-tick `except Exception`, and are type-validated plugin
settings rather than generated file content in the first place.

Verified with a test confirming `round(float("inf"))` genuinely raises
`OverflowError` uncaught in the pre-fix code, then confirming the fixed
parser returns the segment with `duration_ms: 0` instead of failing the
whole manifest.


### `channel_uuid` path traversal in every `run/` action, found via a full-codebase security review

Found via a security-focused review pass (2026-09-10), not a live
incident -- `channel_uuid` arrives at every `run/` action
(`start_buffer`, `stop_buffer`, `heartbeat`, `get_live_manifest`) as a
caller-supplied string from `_resolve_channel_uuid()`, with no
format/UUID validation anywhere in the file and no server-side lookup
against a real Dispatcharr channel. It flowed unsanitized into
`_channel_dir()` (`Path(storage_path) / str(channel_uuid)`), used by
`_start_ffmpeg()` to `mkdir` a channel directory, persisted verbatim
into Redis-backed buffer state, and later re-read by
`_remove_channel_files()` to `shutil.rmtree(channel_dir)` -- reachable
via `stop_buffer`, the idle reaper, and the `BufferFailedError`
self-heal path in `_get_live_manifest()`.

Confirmed exploitable, not just theoretical: `_BufferRequestHandler.
_resolve_path()` (the plugin's own HTTP file server) already defends
against `..` traversal for file-serving -- a real `".." in parts`
rejection plus a `resolve()`-based containment check -- but that same
protection was never applied to `channel_uuid` values accepted by the
`run/` action handlers that build these mkdir/rmtree paths. The `run/`
API requires a Dispatcharr admin account, but that account is only
expected to have scoped control (starting/stopping a per-channel live
buffer under `storage_path`), not unscoped filesystem access. A caller
sending `{"action": "start_buffer", "params": {"channel_uuid":
"../recordings"}}` would resolve `_channel_dir` to
`storage_path/../recordings`; `mkdir(parents=True, exist_ok=True)`
silently no-ops since it already exists; a later `stop_buffer` (or the
idle reaper, or a triggered `get_live_manifest` self-heal teardown)
then runs `shutil.rmtree()` on that resolved path -- recursively
deleting a directory entirely outside `storage_path`, limited only by
what the Dispatcharr container process can reach on disk.

**Fixed at two layers.** Primary defense: `_resolve_channel_uuid()` now
validates the resolved value as a well-formed UUID (`uuid.UUID(...)`)
and returns `None` for anything else -- every action already treats a
`None` return identically to a missing `channel_uuid` (their existing
"channel_uuid is required" response), so this closes the normal attack
surface with no new error-handling code needed at any of the four call
sites. Defense in depth: `_channel_dir()` itself -- the one place every
caller actually builds a filesystem path from a `channel_uuid` --
raises `ValueError` for a non-UUID value too, in case a pre-fix
Redis-stored buffer entry still carries an unvalidated value written
by an older version of this plugin. `_remove_channel_files()` and
`_get_live_manifest()` (previously inlining `Path(storage_path) /
channel_uuid` directly rather than calling `_channel_dir()`) were
switched to call it, closing both the validation gap and a small
pre-existing code duplication at once. Each of the three call sites
that can now see this `ValueError` handles it consistently with its
own existing contract: `_start_ffmpeg()`'s caller (`_start_buffer`)
already has a broad `except Exception` around the call, converting it
to the normal `{"status": "error", ...}` response with no change
needed; `_remove_channel_files()` catches it locally and logs+skips
the removal (matching its existing best-effort-cleanup handling of
`OSError`), so `_teardown_buffer()` still proceeds to delete the
corrupted Redis entry either way rather than getting stuck retrying it
forever; `_get_live_manifest()` re-raises it as a `RuntimeError`,
matching its own established "can't produce a manifest" error
contract that its caller already handles.

Verified: the same UUID-validation logic tested standalone confirms a
real UUID passes and `"../recordings"` (along with empty/`None`/a
plain non-UUID string) is rejected.

**Confirmed live against a real instance (2026-09-10), fixed plugin
redeployed.** Deliberately didn't attempt the actual destructive path
(a traversal `channel_uuid` all the way through to `stop_buffer`'s
`shutil.rmtree()`) against real data -- the exploit's entry point is
what needed confirming, not the blast radius. Three malicious
`start_buffer` payloads (`"../recordings"`, `"not-a-uuid"`,
`"../../../etc"`) each came back `{"status": "error", "message":
"channel_uuid is required..."}` -- rejected by `_resolve_channel_uuid()`
before any path was ever built, confirmed via `list_buffers` showing
nothing was created. A real channel's `uuid` (fetched live from
`/api/channels/channels/`) still passed validation and worked
end-to-end: `start_buffer` returned a real `access_token`/`http_port`,
`list_buffers` showed it tracked, and `stop_buffer` cleaned it up
normally afterward -- confirming the fix doesn't break legitimate use.


### `client_ip` header injection in `start_buffer`, found via the same full-codebase security review

Found in the same review pass (2026-09-10) that caught the `channel_uuid`
traversal bug above -- same shape (a caller-supplied `run/` param used
unsanitized in a sensitive operation), different sink.
`_stream_attribution_headers()` takes the caller-supplied `client_ip`
param, `.strip()`s it (trims leading/trailing whitespace only, not
anything embedded in the middle), and interpolates it directly into an
`X-Real-IP: {client_ip}\r\n` line that becomes part of the `-headers`
string ffmpeg sends on its own connection to `internal_base_url`
(Dispatcharr's loopback proxy, `http://127.0.0.1:9191` by default).

A `client_ip` value containing embedded `\r\n` sequences is not filtered
at all. Since ffmpeg places caller-supplied headers immediately before
the request's own terminating blank line, an injected `\r\n\r\n` closes
the header block early -- everything the caller put after it in the same
string is sent as a second, pipelined HTTP request on that same
connection, originating from `127.0.0.1` as far as Dispatcharr's own
`get_client_ip()` can tell (it trusts `X-Real-IP` at face value once
`REMOTE_ADDR` is loopback -- see this file's own note on why `X-Real-IP`
was chosen over `X-Forwarded-For` in the first place). That's a real,
if capped, blast radius: forged headers/spoofed attribution on
Dispatcharr's own Stats screen, and blind request forgery against
whatever else is reachable on that loopback interface. Capped because
`run/` is already `IsAdmin`-gated (see "The permission requirement" above)
-- unlike the `channel_uuid` bug, which let an admin account reach
*outside* its own intended scope (`shutil.rmtree` beyond `storage_path`),
this one doesn't cross a privilege boundary an admin wasn't already on
the right side of; it's still a genuine, trivially-triggerable defect
worth fixing, just a narrower one.

**Fixed:** `client_ip` is now validated as a well-formed IP address
(`ipaddress.ip_address()`) before being used to build the header at all;
anything else (including any value carrying embedded `\r\n`) is rejected
with a logged warning, and the buffer still starts normally without
`X-Real-IP` attribution rather than failing the whole request -- the
same "don't let a bad optional field break the operation it's attached
to" posture this function already took for a bad `username`.

Verified: the same IP-validation logic tested standalone confirms a real
IPv4 (`"1.2.3.4"`) and IPv6 (`"::1"`) address both pass, while the actual
injection payload (`"1.2.3.4\r\nX-Forged: 1\r\n\r\nGET ... HTTP/1.1\r\n
Host: 127.0.0.1:9191\r\n"`) and a plain non-IP string are both rejected.

**Confirmed live against a real instance (2026-09-10), fixed plugin
redeployed.** A `start_buffer` call carrying the exact injection payload
above as `client_ip` came back a normal `{"status": "ok", ...}` with a
real `access_token`/`http_port` -- `list_buffers` showed it tracked and
`stop_buffer` cleaned it up afterward, confirming the malicious value is
rejected without breaking the request around it (matching the standalone
test's result, since Dispatcharr's own request-log surface for the
loopback proxy wasn't accessible from outside to directly confirm no
forged pipelined request landed -- the entry point closing is what
mattered here, same reasoning as the `channel_uuid` verification above).

**Update -- the fix above had a real, confirmed bypass, found via a
project-wide review (2026-09-26), not yet re-verified against a live
instance.** `ipaddress.ip_address()` alone does not universally reject
"any value carrying embedded `\r\n`" as claimed above -- its own IPv6
zone/scope-id handling (the `%...` suffix, e.g. `fe80::1%eth0`) only
rejects an empty scope id or one containing another `%`; anything else,
including embedded `\r\n`, passes straight through as a "valid" address.
Confirmed directly: `ipaddress.ip_address("fe80::1%x\r\nX-Injected:
evil")` does not raise. A zone/scope id is never legitimate for this
field anyway (it only disambiguates which *local* interface a
link-local address routes through, not something a *remote* client's
own attribution address would ever carry), so `_stream_attribution_headers()`
now also rejects any `client_ip` containing `%`/`\r`/`\n` explicitly,
closing the whole class rather than just this one payload shape.
A second `start_buffer` call with a real IPv4 `client_ip` worked
identically end-to-end, confirming the fix doesn't break legitimate
attribution.

## Resuming after the plugin's rolling buffer has moved on

*2026-09-30. Closes the open item "Live-timeshift address space never drops rolled-off segments".*

`timeshift_buffer` keeps a window of `buffer_minutes` listed in its manifest, but
ffmpeg's `-segment_wrap` is twice that: a rolled-off segment's *file* survives
untouched for one more window, then its filename is reused for new content. The
addon's own address space is append-only (fixed-origin byte addressing), so it kept
listing segments the plugin had long since let go of, and a position left behind the
window -- a long pause, or simply watching far behind live -- eventually pointed at a
recycled file.

**Reproduced live**, with the plugin's `buffer_minutes` set to 1 (so the wrap is two
minutes) and Kodi on Server-side timeshift: watched a channel, paused, resumed after 182
seconds. The first read behind the window logged `segment seg_00016.ts (sequence 16)
real size (1068968, from Content-Range) disagrees with the manifest-reported size this
session cached (1357924) -- ... giving up on this stream`, and a few seconds later Kodi's
playback had ended. That is the `Content-Range` cross-check doing its job on a file
reused for unrelated content, and being fatal because it can't tell this from real
corruption. (A pause between one and two windows would have worked by accident: the old
file was still intact.)

**Fix.** The manifest is the whole current window, so its lowest `sequence`
(`OldestLiveManifestSequence()`, `LiveManifestParser.h`) is what the plugin still holds.
`RefreshLiveManifest()` records it (`oldestAvailableSequence`, only ever moving forward),
and `FirstAvailableLiveSegmentIndex()` (`LiveEdgeMargin.h`) turns it into the first of
this stream's own segments that is still real. Three places use it:
- `ReadLiveTimeshiftStream()` moves a position behind it up to its byte offset (logged at
  info), so the stale read never happens; MPEG-TS segments start on a keyframe, so the
  demuxer resyncs there;
- `SeekLiveTimeshiftStream()` clamps a seek to it, the way it already clamps to the tail;
- `GetStreamTimes()` reports it as `PTSBegin` (`GetLiveTimeshiftStreamTimes()`), so the
  seek bar stops offering history that is gone.

Re-run with the same 1-minute buffer and the same 182-second pause: the first read after
resume logged `position 20580952 is behind the oldest segment the timeshift buffer still
holds -- continuing from byte 83896128`, and playback carried on with no
disagreement and no fatal. (With a window that small the viewer then sits on the trailing
edge, so the clamp repeats every few seconds; at the default 60 minutes it is a single jump.)
The server's `buffer_minutes` was set back to its previous value afterwards.

Only the part of the history that has been rolled off the *listed* window is dropped, not
the further window the files would have lasted: a segment inside the listed window has a
full window of life left, which is what makes the clamp safe against the recycling race.

## Newest-segment size, and what the plugin's re-stat can't do for the addon

*2026-09-30, a correction to how the "newest segment is re-stat()'d" mitigation above
reads.* That mitigation lives entirely in the plugin: `_get_live_manifest()` re-stats
the newest listed segment so a size sampled while ffmpeg was still writing it is
corrected in the plugin's own cache. It does not reach this addon. `RefreshLiveManifest()`
takes a segment's size once, the first time its sequence appears
(`ParseNewLiveManifestSegments()` skips everything already merged, on the reasoning that a
listed segment is closed), and never revisits it, so whatever it first sampled is permanent
for that stream; the only protection on this side is the `Content-Range` cross-check,
which ends the session rather than absorbing a corrected size. Whether this ever bites
depends on the stat-visibility lag the plugin's re-stat guards against being real in
practice (never observed here). (Corrected 2026-11-29: this said ffmpeg's segment muxer lists a segment after closing
it; it renames the new playlist into place before it closes the segment it lists, `segment_end()` in
`libavformat/segment.c`, which is why 0.8.19 writes with `+flush_packets`, see "Subtitles and teletext in the buffer
(0.8.19)".)
Left as a design decision, see `docs/OPEN_ITEMS.md`.

## Three small `timeshift_buffer` hardening fixes (0.6.6)

*2026-10-01. Closes three open items from the 11th/20th-pass audits; all three are covered by
unit tests, and all three were confirmed live on a real Dispatcharr (see `docs/OPEN_ITEMS.md`'s Fixed section).*

**A fresh start no longer inherits a leftover channel directory.** `_start_ffmpeg()` only
`mkdir(exist_ok=True)`'d the channel directory. One can survive without Redis state behind it
(a container restart wipes Redis, not the storage volume; `_BUFFER_STATE_TTL` can expire; a
teardown's `rmtree` can half-finish), and then, until the new ffmpeg closed its first segment and
rewrote `live.m3u8`, `_get_live_manifest()` served the stale playlist with sequence numbers far
above the new instance's. The addon trimmed to its last few segments, and once the new playlist
restarted at sequence 0 every entry of it was filtered out as "not new", so the viewer stalled at
the tail until the new numbers passed the old ones. A directory that kept its old mtime was also
fair game for a reaper tick's 300-second orphan scrub, and the missing `cwd` then surfaced from
`Popen` as a misleading "ffmpeg not found". `_clear_channel_dir()` now removes it first, on the
fresh-start path only (the caller holds the channel's start lock and has already established there
is nothing to reattach to), which also gives the recreated directory a fresh mtime.

**A teardown decided from a stale copy of the state no longer destroys its replacement.**
`get_live_manifest` read the buffer state, spent a few seconds building a manifest for a dead
ffmpeg, then called `_teardown_buffer()` with that copy; a concurrent `start_buffer` could have
classified the buffer dead and started a replacement in between, and the stale teardown then wrote
the old `stopping` marker over the new state, removed the directory the new ffmpeg was writing
into, and deleted the new state. `_teardown_buffer()` now re-reads the current state first and
returns False, touching nothing, if it holds a *different instance* (`pid` and `started_at`, both
set once at start and never rewritten). A state that has vanished is not a mismatch -- the old
instance still has an ffmpeg to stop. This narrows a read-then-write window rather than closing it;
a Redis transaction would close it.

**The file server listens on IPv6 too.** It bound `0.0.0.0` only, so a client whose host resolved to
IPv6 (a non-Docker install, which this addon's own timeshift URLs already allow for) could never
reach it. It now binds a dual-stack `::` socket (`IPV6_V6ONLY` off, so IPv4 clients still work) and
falls back to IPv4 alone where the host has no IPv6, the usual Docker case; it logs which it got.

## Guarded state writes and stale-listener cleanup (0.6.7)

*2026-10-01. Closes two open items from the 31st-pass and project-wide audits; both are covered by unit
tests, and both were confirmed live on a real Dispatcharr (below).*

**Every write to a buffer's Redis state is now a compare-and-set.** Heartbeats, viewer registration,
reattach, the reaper's pruning and the teardown's `stopping` marker each read the whole state blob, changed
a field and wrote the whole blob back, so two of them interleaving silently lost one. The three real
consequences: a heartbeat overwrote a just-registered viewer (the viewer then looked idle and was pruned), a
heartbeat overwrote the `stopping` marker (so `start_buffer` reattached to a buffer being torn down), and a
late heartbeat recreated a state `_delete_buffer_state()` had just removed (a phantom buffer with no ffmpeg
behind it, until its TTL ran out). `_update_buffer_state(channel_uuid, mutate)` re-reads, applies the
mutation and stores only if the stored JSON text still equals exactly what was read -- one Lua `EVAL`, so
the check and the write are atomic -- and on a lost race re-reads and re-applies, up to ten times, then
reports "contended". Comparing raw text rather than decoded fields means any change by anyone, including one
that reorders keys, counts. A mutator may return `None` to decline, and an absent state is never created.
`_teardown_buffer()` takes an `abort_if` predicate evaluated against the fresh state inside that same
mutation, so `stop_buffer` (a viewer joined after the last one left) and the reaper (a heartbeat landed after
the idle check) no longer destroy a buffer that has become active again; `start_buffer`'s reattach refuses a
`stopping` buffer with the existing retryable error. Redis servers that refuse scripts fall back to the old
unguarded write, with one logged warning, rather than breaking playback.

**A reloaded plugin stops what its previous copy started.** Dispatcharr's reload drops the plugin module
from `sys.modules` and imports it again without calling the old copy's `stop()` in the other workers, so each
reload left a listener on the file-server port and a reaper thread behind (observed live as per-worker
listener sockets multiplying across reloads, SO_REUSEPORT letting them coexist, each serving from a stale
copy of the code). The workers are gevent-patched, so the old copies' threads are visible in
`threading.enumerate()`. Each now carries its own handle (`tsb_server`, `tsb_stop_event`), and the first
`run()` of any import looks for threads with the plugin's thread names that are not its own and shuts them
down. Threads started by 0.6.6 or earlier have no handle to stop; the sweep names them in one warning and
leaves them, and a Dispatcharr restart is what clears them -- so the first reload on 0.6.7 can't prove the
fix, the second can.

*Confirmed live (2026-10-01).* The listener count on the plugin port, with the reload loop run so every worker
re-imports the plugin and starts the new copy, went 7, 10, 13, 16 on 0.6.6 and held at 4 throughout on 0.6.7 (after
a container restart, which the sweep needs once, since 0.6.6 threads have no handle). The three state races,
injected through the plugin's own heartbeat against the real Redis, all lost on 0.6.6 and all held on 0.6.7.

## Serialized startup of the file server and reaper (0.6.8)

*2026-10-02. Closes `docs/CLOSED_ITEMS.md`'s "HTTP-server and reaper startup checks are unlocked"; unit-tested only.*

Every `run()` calls `_ensure_http_server_running()` and `_ensure_reaper_running()` first, and the workers are gevent-patched, so several requests can be
inside them together on the first calls after a worker starts. Both were check-then-create with nothing serializing them. For the file server that meant two
binds (`SO_REUSEPORT` lets the second succeed) with the module keeping only the second server's handle, leaving the first listener impossible to shut down by `stop()`;
for the reaper, the second thread's stop event overwrote the first's, so the first could not be stopped either. The check-and-create is now under a lock in each
(the server's is reentrant, because a changed `storage_path` or port restarts it by calling the stop path from inside, and the stop path takes the same lock).

## A recycled pid is not our ffmpeg (0.6.9)

*2026-10-02. Closes `docs/CLOSED_ITEMS.md`'s "timeshift_buffer trusts a Redis-stored pid".*

`_stop_ffmpeg()` and `_is_process_alive()` acted on whatever pid the buffer's Redis state held. Once the ffmpeg it names has exited, that number can belong to an unrelated process -- a restart resets the process table while a separately-run Redis keeps the state, or the pid wraps under heavy buffer churn -- and then a stop would SIGTERM, and after two seconds SIGKILL, someone else's process group, while a liveness check would call a dead buffer alive. `_start_ffmpeg()` now records the process's start time (`/proc/<pid>/stat` field 22, in clock ticks since boot, read after the last `)` because the command name may contain spaces and parentheses) as `pid_start_ticks`; the pair (pid, start time) is never reused. A mismatch makes `_stop_ffmpeg()` log and not signal, and `_is_process_alive()` return false without reaping. State with no recorded value (an older plugin version, or no readable `/proc`) is trusted as before, and a pid with no `/proc` entry at all is not a mismatch, so the existing already-gone handling still applies. Checked against a real process on a Linux kernel as well as with unit tests.

## A dead ffmpeg no longer takes the rewind window with it (0.7.0)

*2026-10-02. Closes `docs/CLOSED_ITEMS.md`'s "Dead-buffer detection destroys a paused/rewound viewer's rewind window".*

When the buffer's ffmpeg exits mid-session -- an upstream drop, a provider limit; it runs with no reconnect -- the playlist and every listed segment stay on disk and stay valid; only growth stops. `_get_live_manifest()` used to treat that as fatal: it raised `BufferFailedError`, and the `get_live_manifest` handler answered `fatal: true` and tore the buffer down on the spot (`rmtree` plus the Redis state). A client that is paused polls that action, so the first poll after ffmpeg died wiped the buffered window of a viewer paused or rewound well behind live, who had plenty of valid content left to play. Dead is not exhausted. Now the frozen manifest is returned with `ended: true` and the buffer is left to the normal teardown paths (`stop_buffer`, the idle reaper once nobody is polling). Only a buffer that never produced a playlist at all still fails fast.

On the addon side `ended` is sticky on the stream state and `IsAtEndedTail()` decides what it means: a read behind the tail carries on, a read at the tail of an ended buffer stops waiting (no catch-up budget) and returns end-of-file. EOF, not `-1`: Kodi retries `-1` about five times a second and never ends playback, whereas EOF ends it cleanly -- the same result the in-progress-recording path already found. Verified live against the real instance by pausing a server-side-timeshift viewer ~45 s behind live, stopping the upstream channel through Dispatcharr's own stop endpoint, and resuming 25 s later: 0.6.9 had already torn the buffer down and playback ended 11 s after resume; 0.7.0 still had it (`ended: true`), played about 72 s of it, and ended by itself.

## Stalled streams: what each read path does (reviewed 2026-10-11)

Written down from the code (not its comments) after a review prompted by `pvr.hts`, which has one rule for a stalled live
stream: no demux packet for N seconds (default 10, a setting) drops the connection and reconnects once. This addon has no
such single rule, and the review's conclusion is that it should not: see "Why there is no single threshold" below. Nothing
here is a bug found; the unbounded-or-slow spots it did find are listed after the tables and are open items.

Every request on these paths is bounded by the `timeout` setting (`resources/settings.xml`, default 30 s, 5 to 180 s),
applied as `CURLOPT_TIMEOUT` in `ApplyStandardCurlOptions()`; no request has a low-speed limit. (Update 2026-11-29: three
requests on the live timeshift path have their own fixed bounds since: the file server keep-alive's HEAD, 2 s
(`kTimeshiftKeepAliveTimeout`, `Head()`), the manifest route poll, 3 s or the short bound if lower
(`kManifestRouteTimeout`, `FetchLiveManifestRoute()`), and the heartbeat action, 2 s (`SendTimeshiftHeartbeat()`). The
first two also set a connect timeout of the same length; otherwise only `WebSocketClient` has one.) A manifest refresh made while a stream is playing uses the short bound instead
(`ShortRequestTimeoutMs()`: the setting divided by six, clamped to 5 to 30 s, so 5 s by default). `ReadLiveStream()`,
`SeekLiveStream()` and `ReadRecordedStream()` in `PVRDispatcharr.cpp` hand the client's return value to Kodi unchanged and
add no timing of their own. In the tables, **0** is the end-of-stream answer (on a live channel a single 0 sets Kodi's end of
file, which only a seek clears, so playback ends the next time the reader runs dry: `CLOSED_ITEMS.md`'s "Server-side
mode: an HEVC channel's opening seek probe leaves Kodi at end of file, so its first stall ends playback"), **-1** is a read error. Kodi ends a recording after one (`CInputStreamPVRRecording::NextPVRStream()`
answers `NEXTSTREAM_NONE`), but retries a live channel's read every 100 ms until the stream reaches end of file
(`CInputStreamPVRChannel::NextPVRStream()` answers `NEXTSTREAM_RETRY` until then, the same in Kodi 21 and 22), so on a
channel only a 0 ends playback; a -1 there means "nothing yet, ask again".

### Live timeshift (server-side mode), `ReadLiveTimeshiftStream()`

| Stalled means | Tolerated for | Answer |
|---|---|---|
| A segment fetch fails (server unreachable, gateway error, 401/403/5xx, or a 404 for a segment the buffer recycled: the retry's forced refresh moves past it, since 2026-10-29) | Retried with a delay doubling from 250 ms to 2 s; a read still failing after a one-second slice (`kLiveTailWaitSliceMs`) is handed back so a Stop can land between reads (since 2026-10-29: it used to stay inside one `Read()` for up to 25 s; a read handed back mid-segment costs one frame, which FFmpeg logs as a decode error while the picture is frozen, measured live); the failure streak carries across calls | -1 per slice (Kodi retries); never 0 until the give-up below |
| The same failures keep going | Four in a row and 30 s since the first (`kMaxConsecutiveSegmentFetchFailures`, `kMinSegmentFetchFailureStreak`), or at once when a manifest refresh reports the buffer gone | 0 on this and every later call, stream marked fatal, logged at error level, the viewer told once (-1 until 2026-10-20, which left Kodi buffering) |
| Reader at the live tail, no new segment yet (normal for up to a segment's length) | One-second slices (`kLiveTailWaitSliceMs`) so a close can land between reads; budget 3 times the estimated segment length (mean of the last five, 6 s with no samples, floor 1.5 s, cap 60 s), counted across the slices of one episode at one position, **or 70 s (`kLiveStallWaitBudgetMs`) while the plugin keeps answering** (the last forced refresh got a manifest, so the ffmpeg is alive and a silent stall may be healed by Dispatcharr switching streams; since 2026-10-13, see "Upstream failover on a buffered channel: measured"; since 2026-11-17 also when the refresh went unanswered but the plugin's file server answered for the buffer, Dispatcharr 0.34's busy task pool, `DecideTailWaitFileServerCheck()`), with the refresh pause slowing from 250 ms to one per slice once the ordinary budget is spent; a call is also capped at twice the budget's own sleep time, at most 120 s | -1 per slice, 0 once the budget is used up, at once when the plugin reports the ffmpeg ended, and after the ordinary budget when a refresh fails; a seek probe gets one attempt, then -1 (`LiveTailGiveUpResult()`) |
| The buffer's ffmpeg has exited | Not a wait: the reader keeps playing what is on disk | 0 at the tail (`IsAtEndedTail`) |
| A manifest refresh during the wait says the buffer is dead | - | 0, fatal |
| The read sits in a gap | - | 0 (a recycled segment did too until 2026-10-29) |
| The segment server ignores a range or sends the wrong size | - | 0, fatal |

A sustained live outage therefore ends through the give-up rule: the reads are handed back as -1 once a slice until
the failure streak has reached four failures and lasted 30 s, and then the stream is marked fatal, with a notice. Until
2026-10-29 the first `Read()` also returned 0 after about 25 s on its own. Measured live (`docs/CLOSED_ITEMS.md`,
"A brief server outage ended playback for good"): an outage of 8 s and one of 20 s resumed; one of 45 s ended playback
at about 40 s. Both limits were chosen against that measurement and the plugin's own 30 s idle reaper, not tuned
further.

### Recording playback

| Path | Stalled means | Tolerated for | Answer |
|---|---|---|---|
| In-progress recording, `ReadInProgressRecordingStream()` | Reader at the tail of a recording that has not finished | The same budget formula as live, waited in one read (not sliced since 2026-11-02: Kodi ends a recording's playback after a -1 once its queue is empty), each attempt a manifest refresh | 0 when the budget is used up |
| | Segment fetch fails transiently (unreachable, 500/502/503/504) | 20 s inside one call (`kTransientReadBudget`), plus a request in flight | -1 |
| | 401 | One API-key regeneration, then the read is retried | - |
| | Permanent failure (403, an unexplained 404, a size disagreement) | Five failures over at least 3 s (`PermanentReadFailureTracker`) | -1 until then, then 0 for good |
| | The refresh confirms the recording is gone or finished | - | 0 |
| Completed recording, `ReadRecordingStream()` | Transient failure | 20 s inside one call, plus a request in flight | -1 |
| | Permanent failure or the file changed | Five failures over at least 3 s | 0 for good |
| | The server ignores the range | - | 0 for good |

Both recording paths keep their stall handling in tested decision functions (`RecordingHttpUtil.h`,
`SegmentFetchFailure.h`); the loops that use them are checked by the glue harness.

### Opening a stream (no data flowing yet)

| Open | Waits for | Gives up on |
|---|---|---|
| Live, `start_buffer` | Up to 20 tries 500 ms apart, only while the plugin answers "retryable" (a buffer mid-teardown) | Anything else at once |
| Live, first manifest | Up to 30 tries 500 ms apart (update 2026-12-24: every 100 ms for the first 10 s while the manifest route answers "not ready", the wait as long as before), any non-fatal failure retries, each request taking the full `timeout` (update 2026-11-29: with plugin 0.8.19 or later each try asks the file server's manifest route first, 3 s bound, and only the action it falls back to takes the full `timeout`; "The manifest from the file server (0.8.19)" below); also ends once 15 s plus one short bound (`ShortRequestTimeoutMs()`, 5 s by default) have passed (`ColdStartWallClockBudgetMs()`: 20 s, checked after each failed try, so a silent server ends the open after its first timed-out try, about 30 s). While the plugin itself keeps answering "live playlist not found" without `fatal` (its ffmpeg is alive, the channel is still starting) the limit is 60 tries, about 30 s (`ColdStartTryLimit()`); a try that got no answer from the plugin never earns the extension | A fatal answer from the plugin; on failure the viewer it registered is deregistered |
| In-progress recording, first manifest | Up to 90 tries 500 ms apart, but only a 404 "playlist not created yet" retries; also ends once 45 s plus one short bound have passed (50 s at the default). Each try sizes the backlog's segments 16 at a time, each HEAD taking the full `timeout`, and starts no further batch after one with a failed probe or once that budget has passed (`ShouldProbeNextBatch()`). A try that starts just inside the budget can still overrun it by its lookup, its playlist and its first batch, each up to one `timeout` (about 90 s in all at the default when the server goes silent mid-open); what the open left unsized is sized by later refreshes, at most one short bound of batches each | Any other failure at once |
| Completed recording | One one-byte ranged GET (two with an API-key refresh), 4 MB cap | The first failure |

Catch-up playback and the live mode "Off" (and "Local") hand Kodi a URL and read nothing in the addon, so Kodi's own
rules apply to them and they are out of scope here. (Update 2026-11-29: true of this branch; on Kodi 22 the `Piers`
branch also opens the proxy URL itself in Off and Local modes, as a background warm-up that starts the channel before
Kodi's own requests arrive and feeds Kodi nothing. Its account is in that branch's docs.)

### Why there is no single threshold

- `pvr.hts` has one stream of packets to watch. Here the data arrives as separate segment fetches from the buffer's file
  server, and the addon never sees "no packet": it sees a manifest with nothing new (normal for a segment's length), a
  fetch that failed (a fault between the addon and the server), or a dead encoder. They need different answers, and one
  number would have to exceed the longest legitimate gap (about three segments) while staying under what Kodi tolerates.
  The second limit was believed to be a few failing reads in five or six seconds; measured 2026-10-13 it is not, for the
  live tail wait: Kodi retried the one-second `-1` slices for over a minute and played on (see the follow-up in "Upstream
  failover on a buffered channel: measured"), which is why the live tail wait is now 70 s while the plugin answers.
- The one user-facing knob, the request timeout, scales every per-request bound. A second setting interacting with the
  25 s, 30 s and 20 s constants would be harder to reason about than the constants are.
- Every path ends playback cleanly within about 25 to 40 s of a sustained outage, which is what a user can see and
  what was measured.

So the thresholds stay fixed constants, documented here. If a device or a server ever needs different ones, the
constants named in the tables are the places to look.

### What the review found

Every wait is bounded, by a count times a request timeout at worst; none is unbounded. These are the soft spots:

1. **The in-progress recording's tail wait was not sliced (fixed the same day).** It is now taken in the same one-second
   slices as the live one, so a Stop at the tail of a recording still being written no longer waits out the budget
   (`docs/CLOSED_ITEMS.md`, "Slice the in-progress recording's tail wait the way the live one is": Stop took up to 5.8 s
   before, 1.4 s after). Reverted 2026-11-02: the slices ended playback a few seconds into a recorder stall
   (`docs/CLOSED_ITEMS.md`, "The in-progress tail wait hands back -1 every second").
2. **The open-time loops had no wall-clock cap (fixed 2026-10-11) and cannot be cancelled, by design of Kodi.** The live first-manifest
   loop was thirty tries each as long as the request timeout, about fifteen minutes against a server that accepts the
   connection and then goes silent after `start_buffer` succeeded; both cold-start loops now end once their own healthy wait
   plus one timeout has passed (`docs/CLOSED_ITEMS.md`, "Put a wall-clock cap on a stream open"; measured live, 61 s); the allowance beyond the
   healthy wait was then cut to one short bound, so a try that used a full timeout is the last (about 30 s).
   The abort flag (`AbortInFlightRequests()`) is still set only when the addon instance is destroyed, and a Stop during an
   open does not reach the addon at all: Kodi's `CVideoPlayer::CloseFile()` waits on its main thread for the open to return before
   calling `CloseLiveStream()`, so the UI is frozen for the rest of the open (measured live 2026-10-11, 55 s of a 61 s
   open; `docs/CLOSED_ITEMS.md`, "Find out whether a Stop during an open reaches the open's cold-start loop"). The bound
   is therefore the only lever, and it was shortened on 2026-10-13: a try that has used a full timeout is now the last, so a silent server
   ends the open after about 30 s and a Stop 5 s in held the UI for 26.8 s (`docs/CLOSED_ITEMS.md`, "Cut the time a stalled open holds Kodi's UI").
3. **No low-speed limit.** A server that trickles bytes holds a transfer for the whole `timeout` (up to 180 s if raised).
   Adding one risks cutting a legitimately slow link, and nothing seen in the lab trickles, so it is recorded here, not
   changed (decided 2026-10-11, with the open-time cap).
4. **One failing live `Read()` attempt is bounded only by curl's timeouts.** The one-second slice is checked between
   attempts, and an attempt is a segment fetch (the whole `timeout`, 30 s by default), a forced manifest refresh (the
   short timeout) and the retry delay (up to 2 s), so against a server that accepts connections and never answers one
   call, and a Stop, can take about 37 s. Until 2026-10-29 the call also kept retrying for up to 25 s. The catch-up
   wait has the same documented overshoot (`kMaxCatchUpWallClockMs`: the budget plus one attempt's requests).
5. **A recorded read that keeps returning -1 has no bound across calls.** Each call retries for up to 20 s and the budget
   restarts on the next, so Kodi's own give-up is the only end. Two comments in the source describe Kodi's behaviour
   differently ("does not keep retrying" in `SegmentFetchFailure.h`'s `IsTransientReadFailure` comment, "retries at once"
   beside the permanent-failure tracker); both are measurements of the same thing: Kodi retries a failed recorded read
   at once and ends playback if it keeps failing. How many tries it allows was not measured.

Dispatcharr 0.32.0's `channel_failover`, `channel_reconnect`, `channel_error` and `stream_switch` system events name the
active stream, so "the server is already failing over" is knowable rather than inferred from starvation. Whether the
plugin should subscribe belonged to the event-hooks item, not here (closed 2026-10-13, `docs/CLOSED_ITEMS.md`); it was measured on 2026-10-13 (the section
"Upstream failover on a buffered channel: measured" below) and the events turned out to arrive too late to help.

## Upstream failover on a buffered channel: measured (2026-10-13)

Written for the event-hooks item, which asked whether a `channel_failover`, `channel_error` or `stream_switch` hook would
tell the plugin or the addon anything the poll does not. **Setup:** a disposable channel with two streams on the lab
server (Dispatcharr 0.32.0), both served from a small HTTP server that relays one synthetic live MPEG-TS (a test
pattern, H.264 and AAC at about 0.8 Mbit/s) and can, per stream, close its connections and refuse new ones ("drop") or keep
them open and send nothing ("stall"). The plugin's buffer was started on the channel with `start_buffer`, polled once a
second with `get_live_manifest`, with `/proxy/ts/status` and `/api/core/system-events/` read alongside. Real Kodi (Linux,
Server-side live mode) then played the same channel. The channel and both streams were deleted afterward (204, then 404).

| Failure of the first stream | What Dispatcharr did | The buffer | A Kodi viewer |
|---|---|---|---|
| **Connection dropped** | `channel_reconnect` attempts 2 and 3 at 0.4 s and 1.0 s, `channel_error` (`connection_failed`), then `stream_switch` (`max_retries_exceeded`) at 1.2 s; the second stream was requested at 1.1 s | the same ffmpeg stayed the proxy's one client, never exited, never flagged `ended`; no segment for about 5 to 7 s (normal cadence 2 s), then growth resumed | playback never stopped (position advanced steadily for the 40 s after the drop) |
| **Connection kept open, nothing sent** | `channel_reconnect` attempt 2 at 27.7 s, `stream_switch` (`health_monitor`) at 57.9 s, the second stream requested at 57.9 s; no `channel_error` | no segment for about 60 s (last at 0.7 s after the stall began, next 62 s after), then growth resumed; the ffmpeg survived again | **playback ended 10.4 s after the stall began** (position stopped, `Player.GetActivePlayers` empty) |

**Why the viewer's playback ended at 10 s (before the longer wait below).** At the live tail `ReadLiveTimeshiftStream()` waits for a new
segment in slices of one to two seconds, handing the read back (`-1`) each time so a stop can land, up to a budget of three
segment durations (6.25 s here, "waited 5537ms of ~6250ms at the live tail"); a refused tail wait is then the end of the
stream and Kodi closes it. The failed-fetch rows in the stalled-streams table above (which answered 0 after about 25 s until
2026-10-29) are a different path: a stall that sends no error is the tail wait, and it is short by design (the longest legitimate gap is about three
segments).

**What this says about hooks.** (1) A dropped connection fails over in about a second with the buffer and the viewer
undisturbed; no event is needed and none would add anything. (2) A silent stall is the case where the viewer is hurt, and
the first event of it (`channel_reconnect`) arrives 28 s in, 18 s after Kodi has already ended playback, with the switch
itself at 58 s; a hook is told about the stall after the point where the addon would have had to act, and never announces
a failover before it happens. (3) The plugin's dead-ffmpeg detection is untouched by failover, since the ffmpeg survives
both. So the open item's candidate, the plugin reacting to failover events, has no case on this evidence. What the
measurement does show is a separate question that needs no hook: a silent stall on a channel that has a second stream ends
playback about 48 s before Dispatcharr heals it, because the tail wait is about three segments (filed as its own item and
fixed the same day, `docs/CLOSED_ITEMS.md`, "A silent upstream stall ended playback about 48 s before Dispatcharr healed it"). Not measured: a stall on a channel with no second stream (nothing to fail over to; the same ending), Dispatcharr's
`channel_buffering` event (never fired here), a different Dispatcharr version, and a real provider's failure modes, which
are more varied than these two.

**Follow-up: a longer tail wait survives the stall (2026-10-13), and is now what the addon does.** The tail budget was first
stretched twelvefold on a throwaway build and the silent stall repeated under Kodi: the picture froze 8 to 11 s after the
stall began, Kodi kept retrying the `-1` reads, and playback resumed 63 s after the stall began, when Dispatcharr switched
to the second stream, then played on (past two minutes). A Stop sent 20 s into the wait ended playback 3.5 s later,
including a 1.5 s polling interval: the wait is taken in one-second slices that each hand the read back, so a longer total
budget does not delay a stop. The shipped version (`ComputeLiveTailWaitBudgetMs()` and `ComputeTailWaitSleepMs()`,
`CatchUpUtil.h`, live read only) gives a quiet buffer 70 s while the plugin keeps answering, keeps the ordinary three-segment
budget when a refresh fails (an outage ends as fast as before; since 2026-11-17 a refresh that fails while the plugin's
file server still answers for the buffer counts as answering, for Dispatcharr 0.34's busy task pool,
`DecideTailWaitFileServerCheck()`), and stops the wait at once when the plugin reports the
ffmpeg ended. **Checked live with the shipped build** (two disposable channels on the lab server, synthetic streams
served from the VM): (1) a channel with a backup stream whose timestamps were shifted by an hour: the picture froze at
10.8 s, playback advanced again at 61.3 s and was still playing at two minutes, a screenshot after the resume showed
the test pattern with its running clock, and Kodi's log held no decoder or discontinuity message (141 slices were handed
back during the wait); (2) a channel whose only stream stalled: the picture froze at 8.7 s and **playback ended at 71.8 s**,
the whole budget with nothing to heal it (Dispatcharr did not stop the channel earlier), against 10 s before; (3) a Stop
sent 20 s into that wait ended playback 3.6 s later. So the price of surviving a failover is about a minute of frozen
picture on a channel that is simply dead. Not measured: a real provider's stall, and the A/V sync of the resumed picture
beyond a still frame and a clean log.

## An on-demand live buffer: what it would take (analysis, 2026-10-13; nothing built)

Written for the item on watching live while a recording runs (closed 2026-10-13, `docs/CLOSED_ITEMS.md`), where Tvheadend's optional
"on-demand" timeshift (buffer only from the first pause, rewind or fast-forward; `docs/PVR_HTS_COMPARISON.md`) came up
as the closest thing to what the reporter wants. The idea: Server-side live mode would read the channel directly and
start the plugin's buffer only when the viewer first pauses or seeks, so a viewer who never pauses costs no ffmpeg and
no disk. This is what was measured and read to see what that would involve. No code was changed.

**What the plugin can already do (measured on the lab server, one healthy channel, six start-to-first-manifest runs).**
`start_buffer` itself returns in 0.3 to 0.4 s. The first manifest with a segment arrived 2.9 to 4.1 s after the call
(the lab's segments were 2.5 s long; the plugin's `segment_seconds` default is 2 and ffmpeg's HLS muxer closes a segment at the next keyframe, the likely reason, not checked). By 15 s
the buffer held 22 to 26 s of content for 12 s of running, so a buffer started late **begins with roughly 10 s or more of
the channel's recent past**, which is consistent with Dispatcharr's proxy sending a new client a backlog when it
connects (the mechanism was not read from Dispatcharr's source; the measurement is the evidence). The plugin needs no
change to be started late: its ffmpeg is `-c copy` into an HLS playlist, a remux and no transcode. So the cost of waiting to start it is a few seconds of latency and a short backlog, not a
different plugin.

**What the addon would need, none of which exists today.**
1. **A direct live reader.** Server-side mode serves every byte of a live channel from the buffer's manifest
   (`OpenLiveTimeshiftStream()`, `ReadLiveTimeshiftStream()`); there is no code that streams the channel's own URL through
   the addon's callbacks. Off and Local modes hand Kodi the URL and read nothing in the addon (on this branch; `Piers`
also opens the URL as a background warm-up that feeds Kodi nothing, see "Stalled streams: what each read path does"; note
2026-11-29). A third stream path would
   be a long-lived curl read of `/proxy/ts/stream/<uuid>` with its own reconnect, stall and end-of-stream handling, next
   to the two stream paths (live buffer and in-progress recording) that each have a long incident history in this file.
2. **A trigger.** The addon does not implement `PauseStream()` at all (no override in `PVRDispatcharr.h`), so it is never
   told about a pause today; a rewind or fast-forward reaches it as `SeekLiveStream()`. The first of either would start the
   buffer. `CanPauseStream()` and `CanSeekStream()` would have to answer true from the start, since Kodi hides the controls
   otherwise.
3. **A splice from the direct reader to the buffer.** This is the hard part. Kodi has already read ahead of the playback
   position (its demux queue), and the direct stream keeps arriving while the viewer is paused; the buffer starts about
   10 s before the call and 3 to 4 s of latency after it. Resuming has to continue from the right place in a different
   source with a different byte address space, so it needs either a content alignment (parsing PTS out of the transport
   stream on both sides) or an accepted jump or repeat of a few seconds at the first pause, which Kodi's demuxer treats as
   a discontinuity. Neither is cheap to get right and neither can be unit-tested without a real Kodi; the glue harness's
   fake could model the two sources but not Kodi's queue behavior.

**What it saves and what it gives up.** It saves one `-c copy` ffmpeg and its rolling segment files per live viewer for as
long as they do not pause. That cost was not measured on the server (there is no shell on the Dispatcharr host, only its
HTTP API); a stream copy is light, and the plugin's own disk window is the larger part. It gives up the first rewind:
before the first pause the viewer can go back only about 10 s, as with Tvheadend's on-demand option ("because there is
no buffer on the first request rewinding is not possible at that point").

**Against the reporter's actual wish.** They want the in-progress recording to serve as the pause and rewind source, which
reaches back to the start of the recording (minutes to hours). An on-demand buffer reaches back about 10 s at first and then
only as far as the pause point, so it does not give them that; it only removes the cost they noticed. If that cost is the
whole concern, the on-demand route trades a large piece of new code (a third stream path and a splice) for a modest saving;
if pause and rewind into the recording is the wish, delegating to the recording (with a handover at its end, see the open
item) is the route that delivers it. Neither was built.

## Every audio track, not just the first (0.8.18)

*2026-11-09. Reported in issue #1, with a `-map 0` fix the reporter had run on their own
server.*

The buffer's ffmpeg had no `-map`, so ffmpeg's default stream selection applied: one video stream and one audio
stream (the one with the most channels), whatever else the proxy sent. Dispatcharr's default FFmpeg stream profile is
`-map 0 -c copy`, so a channel's other audio languages did reach the proxy; the buffer dropped them, and in
Server-side mode Kodi only ever offered the first. Reproduced locally with a generated two-language stream: the old
argv wrote video and the first language, `-map 0` wrote both.

The buffer now maps `-map 0:v:0?` plus every usable audio stream (`0:a:u?` or `0:a:u:?`, see the audio item). Any
explicit `-map` turns ffmpeg's default selection off for every stream type, so each type had to be chosen on its own.
Each choice below was measured against generated MPEG-TS sources run through the plugin's own argv (DVB subtitle and
teletext streams made with ffmpeg's raw `dvbsub`/`dvbtxt` demuxers from a few hand-written bytes, see the tests), with
ffmpeg 6.1 locally and again with ffmpeg 8.1.2 inside Dispatcharr 0.33.0's container (a throwaway plugin ran the
same matrix there):

- **Audio: every usable audio stream.** The stream specifier `u` (usable: codec known and, for audio, a sample rate)
  matters. A TS whose programme map lists a second audio track that never carries a packet (made by stripping that PID
  from a generated file) stops ffmpeg before its first segment with any mapping that includes the track (`-map 0`,
  `-map 0:a?`): `[hls] sample rate not set`, "Could not write header". The default selection never picked that track,
  so 0.8.17 started normally, and such a channel would have stopped working in Server-side mode.
  **No one spelling works on both ffmpeg versions**, found only when the container's ffmpeg was tried: ffmpeg 8.1
  refuses `0:a:u?` ("Trailing garbage after stream specifier: u?", every start fails) and takes `0:a:u:?`; ffmpeg 6.1
  takes `0:a:u?` and reads `0:a:u:?` as an invalid specifier, which it skips with exit 0, mapping no audio at all.
  Plain `0:a:u` parses on both but fails a channel with no audio ("matches no streams"). So `_usable_audio_map()` runs
  ffmpeg once per worker process over a two-stream `lavfi` input with each spelling and keeps the first whose "Stream
  mapping" lists both streams (a one-stream input is not enough: with its only `-map` skipped, ffmpeg 6.1 falls back
  to its default pick and maps the stream anyway). If neither works the buffer runs 0.8.17's argv plus `-sn` (one
  audio track, but a teletext channel still starts). A probe that could not run (a timeout, a fork failure; the second
  review's point: a busy worker can let the 5 s timeout fire first under gevent) is not kept, so that start gets the
  fallback and the next probes again, rather than the worker buffering one track until it restarts. In the container
  the matrix also ran a video-only source: `0:a:u:?` starts it, where plain `0:a:u` "matches no streams". The probe runs
  before the channel directory is cleared, since it yields under gevent, and the start locks are re-checked after it.
  ffmpeg 8.1 also writes a harmless `Parsed 'usable only'` line to `ffmpeg.log` at every start.
- **Subtitles: not mapped.** The `hls` muxer does not put subtitle streams into the TS segments; it hands them to a
  separate WebVTT muxer, which accepts only WebVTT. A mapped DVB subtitle or teletext stream fails the start: "Exactly
  one WebVTT stream is needed", "Could not write header". A first version of this change mapped `0:s:u?` and failed
  every channel carrying DVB subtitles (found by the branch's review). The same failure explains a bug that was already
  in 0.8.17: ffmpeg's default selection picks a teletext stream for any output that takes subtitles (teletext is
  neither a text nor a bitmap format), so a channel with a teletext PID never started in Server-side mode. Not mapping
  subtitles fixes that too. Subtitles could only reach Server-side mode by moving the buffer off the `hls` muxer, which
  is there for the continuity counters ("Packet corrupt", above). 0.8.19 did that ("Subtitles and teletext in the
  buffer (0.8.19)", below).
- **Video: `0:v:0?`, the first video stream, without `:u`.** For video, `u` needs a picture size, which the probe only
  learns from a keyframe. A source cut mid-GOP, with no keyframe within the probe's window (up to 7 s for MPEG-TS,
measured for 0.8.19 below), probes as 0x0; `0:v:u?` then
  dropped the video and the segments were audio only, with no error. ffmpeg copies such a stream fine (0.8.17 did).
  Only the first: a source with several renditions in one TS (Dispatcharr's FFmpeg profile, `-map 0`, on an HLS master
  playlist; `docs/CLOSED_ITEMS.md`, "A channel that is slow to start") would otherwise be buffered whole, three
  renditions taking about twice the disk of one. Kodi plays the first video stream when none is flagged default
  (`PredicateVideoFilter` in `VideoPlayer.cpp`), and MPEG-TS has no default flag, so the others would only cost disk and
  read bandwidth. The cost: ffmpeg's default selection, which 0.8.17 used, took the largest rendition, and the first
  may be a smaller one. A single-rendition profile avoids the question, and the slow start that page describes.
- **Not `-map 0`**: besides the audio and subtitle failures above, it copies data streams (timed ID3, SCTE-35, unknown
  private PIDs) Kodi does nothing with. A generated binary data track muxed without error, so that one was not seen
  failing.
- **The `?`**: a radio channel with no video, or a stream with no usable audio, still starts.

It also sets `-max_interleave_delta 100K`, as Dispatcharr's own FFmpeg profiles now do (`docs/CLOSED_ITEMS.md`,
"Slow starts"): there, with `-map 0`, a stream that never sent a packet held the output back about 10 s. Locally
neither a track that stopped after 0.3 s nor a never-sent one (which `:u` now drops anyway) showed a holdback, with or
without the flag, so it is there for a mapped audio track that goes quiet in the real world, on Dispatcharr's evidence
rather than ours.

**Checked live (2026-11-09, Dispatcharr 0.33.0, its container's ffmpeg 8.1.2, Kodi 21.3 on Linux, addon 0.13.3,
Server-side mode).** Each worker's probe picked `0:a:u:?`. Disposable channels pointed at generated sources served at
their real-time rate from the Kodi test machine (two languages; plus DVB subtitles; plus teletext; two renditions;
radio with two languages):

- Two languages: both reached the segments and Kodi listed both. `Player.SetAudioStream` switched each way at the live
  edge, after a 30 s pause and after three skip-backs across segment splices; playback kept advancing 14 s after every
  switch, with no "Packet corrupt". Kodi re-seeks to the current time on a switch (one `SeekLiveTimeshiftStream` per
  switch, clamped to the tail at the live edge). On 0.8.17 the same channel gave Kodi one track.
- Kodi's first pick on a channel it had not played before was the first track; on a channel played before it took the
  track last selected there (Kodi's per-item settings).
- DVB subtitles and teletext: both start and play with both languages. On 0.8.17 the teletext channel's buffer failed
  ("webvtt muxer supports only codec webvtt", no segment) and Kodi never started playing it, which confirms that bug.
- Two renditions: the first (smaller) one is buffered and played, as intended.
- Radio: plays with both languages. A 2 x 64 kb/s source never played in either version: Dispatcharr's own proxy sent
  no byte in 50 s to a direct client either (it stays "connecting" until some initial amount has arrived); at
  2 x 320 kb/s the proxy started after 16 s and the buffer and Kodi then worked.
- Cold start on two real channels (`start_buffer` to the first listed segment, three runs each): 3.0 to 4.5 s on
  0.8.18 against 3.2 to 4.3 s on 0.8.17. The first start on a worker also pays for the probe, once.
- With the older addon 0.13.0 the first switch, made at the live edge, ended playback about 12 s later: Kodi caught up
  to the tail with one segment queued, and during the next tail wait it logged "VideoPlayer: next stream, wait for old
  streams to be finished" and stopped. The same sequence did not end playback with 0.13.3, which changed its tail
  waits since. One run each, so this says what to use, not why.

**Kodi 22 (same day, Kodi 22.0 RC1 on Linux, addon 0.14.3, the plugin at its probe-retry and `-sn` commit).** The
same channels and script: both languages offered (Kodi 22 names them `en`/`es`), first pick the first track,
switches each way at the live edge, after a 30 s pause and after three skip-backs, each still playing 14 s later; 49
`SeekLiveTimeshiftStream` calls (13 of them real jumps back), no "Packet corrupt", no early end. DVB subtitles,
teletext, the two-rendition source (first rendition) and radio all played with the expected streams.

**Real channels and the probe's failure paths (2026-11-13, Dispatcharr 0.33.0 and its ffmpeg 8.1.2, Kodi 21.3 on
Linux with addon 0.13.3, Server-side mode, the plugin at the `Piers` tip on every worker).** Dispatcharr's stream
stats record no channel with several audio tracks, so candidates were probed with `ffprobe` through Dispatcharr's own
proxy, one at a time. A few real channels qualified, carrying several audio tracks in mixed
codecs and layouts.

- Every track reached the segments (`ffprobe` of a segment inside the container), mapped with `0:a:u:?`.
- Kodi offered all of them and first picked the first. Switches each way at the live edge, after a 30 s pause and after
  three 20 s skip-backs all kept playing (13 to 16 s of position gained in each 14 s window), each opening that track's
  own decoder; no "Packet corrupt". Kodi lists an AAC track's channels as 0 until it
  has decoded it.
- Each switch logs a burst of `non-existing PPS 0 referenced` (and a few other h264 complaints) from the video decoder:
  on a switch Kodi re-seeks with a time seek through its demuxer, which lands between keyframes, and flushes. Plain
  skip-backs on the same channel logged none. Screenshots 0.15 to 3 s after two switches showed clean pictures, so it
  does not reach the screen.
- The probe's failure paths, forced in the real workers by a throwaway plugin that replaced the module's `subprocess`
  with a wrapper (the plugin's own code unchanged). A 1 ms timeout on both probe runs raised a real `TimeoutExpired`,
  the worker logged "could not run ffmpeg to check its -map syntax", and the buffer ran 0.8.17's command line plus
  `-sn` (video and one audio track); Kodi played that one track after 10.7 s. The next start that worker served probed
  again (on 8.1.2 `0:a:u?` exits 234, `0:a:u:?` exits 0) and buffered every track. With both spellings made to fail
  (a suffix appended to each) the worker logged "this ffmpeg accepts none of 0:a:u?, 0:a:u:?", ran the same fallback,
  Kodi played one track after 6.6 s, and the worker kept that answer, as designed.
- Stopping one of these buffers needed the SIGKILL after 2 s in four or five stops of six, with all tracks mapped and
  with the one-track fallback alike, so the mapping does not slow ffmpeg's exit.

Not found or not checked: a channel with other audio codecs or an audio-description track; a declared but never-sent audio track
and a mid-GOP start long enough to hide the picture size on a real channel (the real-ffmpeg tests and the container
matrix only); Kodi 22 against these real channels (the segments are the same whichever Kodi reads them).

### A video stream that is declared and never sent

*2026-11-10. Found by the 2026-11-10 bug-hunting sweep before 0.8.18 was released; fixed in 0.8.18 by the
maintainer's choice of the two options in `docs/CLOSED_ITEMS.md`'s entry. Describes the `hls` muxer of 0.8.18: from
0.8.19 the mapped start's `segment` muxer refuses the stream and ffmpeg exits, and the restart comes at once ("Subtitles
and teletext in the buffer (0.8.19)", below); the restart's argv and the timed check for a live ffmpeg are unchanged.*

The `?` in `-map 0:v:0?` forgives only a stream that is not declared at all. A video stream the programme map lists and
no packet ever arrives for (a radio service that declares a video PID, or a dead first video PID beside a live second
one) is mapped, and ffmpeg then never cuts a segment (the muxer is waiting on a stream that sends nothing): no segment
file appears, `live.m3u8` never does, ffmpeg stays alive and the buffer never becomes ready. ffmpeg's own pick of streams
(0.8.17's command line, and the fallback with `-sn`) passes over a video stream it found no picture size for, and
buffers the same input. Measured with ffmpeg 6.1.1 on a generated stream with its video PID's packets removed, served
at its real rate: the mapped command had no segment file after 16 s, the other a playlist after 2 s; read as a file,
the mapped command cut one segment, at the end of the input (the real-ffmpeg test pins that).

Nothing in ffmpeg's log tells this apart from a slow start. It prints "Could not find codec parameters for stream 0
(Video: ...): unspecified size", but so does a start between two keyframes when the GOP is longer than the probe; and
such a start also writes no segment file until its first segment closes (measured: a 10 s GOP joined 3 s in wrote
its first segment file and its playlist together, 16.8 s in). So the plugin goes by time. When `get_live_manifest`
finds no playlist, ffmpeg alive, the start made with the audio map and not already restarted, the warning in the first
64 KB of `ffmpeg.log`, and enough time gone since the start, it restarts the buffer once without the audio map
(`_restart_without_audio_map()`): under the channel's start lock, only for the same instance (pid and start time),
with the viewers and the access token kept, so the addon, which waits up to 30 s for a first playlist while the plugin
answers "not ready", simply gets one. The new ffmpeg connects with the account and viewer address of the original
start, which the state keeps for that (`input_params`; never the `-headers` string, which holds a token).

"Enough time" is `segment_seconds` plus 10 s, a playlist clearly overdue, but never so late that the restarted ffmpeg
(a reconnect and one segment, about 6 s plus a segment) cannot finish inside the addon's 30 s, and never under 6 s
(`_unsent_video_restart_due_seconds()`): 12 s at the default 2 s segments, 16 s at 6 s, 14 s at 10 s, 6 s from 18 s.
The first version used `segment_seconds` plus 10 s alone, and from about 10 s segments its restart came too late to
help (found by the branch's review). With long segments the earlier restart catches more merely slow starts (below).

Three details keep the restart safe against another request for the same channel (each found by the branch's review):

- The state is marked (`restarting_since`, compare-and-set, same instance) before the old ffmpeg is stopped. Until the
  new one is adopted Redis names a dead ffmpeg, and a second viewer's poll in that window used to tear the buffer down
  as failed, ending both viewers. A poll whose teardown is declined, because a restart is under way (for 30 s at most)
  or because the instance was replaced since it read the state, now answers "not ready" rather than fatal; a
  replacement with another token answers that caller's next poll as replaced, as before. A restart that fails after
  the kill clears its marker, so the failure is reported at once.
- The old ffmpeg is killed with SIGKILL, not SIGTERM: on SIGTERM the muxer would most likely flush what it holds into
  a first segment and playlist (read as a file, the stuck command cuts one at the end), which a poll could be served (and a worker could have cached) under the access token the new
  instance keeps, with different bytes behind the same segment names.
- A stop that must end the channel's buffer whichever instance runs it (`stop_all` on disable, a stop with no
  `viewer_id`, and from 0.8.19 a last viewer's stop that leaves nobody listed) and that read the state just before the restart adopted its ffmpeg used to be declined as "replaced",
  leaving the new ffmpeg running. The adopted state records `restarted_from`, and such a stop follows it once
  (`_teardown_following_a_restart()`).

End to end with the plugin's own start and manifest actions, real ffmpeg 6.1.1 and the stream served over HTTP at its
real rate: restarted at 12.2 s and ready at 19.7 s with 2 s segments, restarted at 14.0 s and ready at 24.5 s with
10 s segments, and a healthy stream ready at 5.5 s, not restarted; no ffmpeg left running after each stop.

The price, on such a channel, is one audio track (ffmpeg's pick) for the life of that buffer. A start that is merely
slow and prints the warning (a GOP long enough that the join misses a keyframe within the probe and the first
playlist takes longer than the time above) is restarted too and pays the same, plus a second start's wait;
ffmpeg's pick keeps its video (checked: a 24 s GOP joined mid-GOP gave video and audio segments). A start that is merely slow without
the warning is never restarted.

**Checked live (2026-11-11, Dispatcharr 0.33.0, its container's ffmpeg 8.1.2, Kodi 21.3 on Linux, addon 0.13.3,
Server-side mode, the branch's plugin on every worker).** Disposable channels on Dispatcharr's default Proxy stream
profile pointed at generated streams served at their real rate from a test machine: one with its video PID's packets
removed (two AAC tracks left, the video still in the programme map), one healthy (video and the same two tracks). The
plugin's segment length was 3 s, so the restart was due at 13 s; one pass used 10 s (due at 14 s).

- Dispatcharr's proxy passes such a programme map through unchanged: the first ffmpeg wrote no segment file and logged
  the same "Could not find codec parameters for stream 0 (Video: h264 ...): unspecified size" line, which the plugin's
  pattern matched.
- ffmpeg 8.1.2 logs that line later than 6.1.1, after roughly 15 to 17 s of stream: 14.7 s after the start when the
  source sent 2 s of stream at connect, 2.4 s when it sent 20 s. So on 8.1.2 the restart waits for the warning
  rather than the timer unless the upstream bursts at connect, as many upstreams do.
- Started through the plugin's own actions: restarted at 14.4 to 15.1 s, the first playlist 0.8 to 0.9 s later at 3 s
  segments (the new ffmpeg joins a proxy channel that is already running and gets its buffer), and at 18.5 s with 10 s
  segments. The restarted buffer held one audio track. No ffmpeg was left after each stop.
- Kodi played the channel after 19.7 s (3 s segments) and 20.3 s (10 s segments), one audio track, position
  advancing. The proxy's client list showed the restarted ffmpeg with the viewer's address and account, as for the
  first one.
- Not restarted: the healthy generated channel (Kodi played video and both tracks after 9.9 s, and 15.8 s with 10 s
  segments) and two real channels (5.2 s each, video kept).
- Two viewers at once (Kodi and a second viewer through the plugin's actions): one restart, the second viewer's poll
  during it answered "the buffer is being restarted -- retry in a moment" and then got the playlist at 15.3 s, Kodi
  played at 18.0 s, one ffmpeg served both, and the two stops left none.

Not checked: a real channel of this shape (none could be identified to test against); Kodi 22 (its addon waits for the first playlist with the same code); and a stop or
disable landing inside the restart itself (unit tests only).

**A slow upstream (2026-11-13, same setup, addon 0.13.3 in Kodi 21.3, 3 s segments).** The stream with its video PID's
packets removed again, served from a test machine that could hold back its response or its first byte:

| Upstream | Restart | First playlist | Kodi |
|---|---|---|---|
| 2 s of stream sent at connect | 21.3 to 21.4 s | 22.3 s | played one track at 25.2 s |
| response 10 s late | 41.8 s | 43.0 s | gave up at 30 s ("Playback failed") |
| response 18 s late, or 10 s of silence after the headers | none | none (the buffer was reaped) | not run |
| healthy stream, response 18 s late (control) | none | 33.5 s | gave up at 30 s |

- The restart came later than on 2026-11-11 (21 s rather than 14 to 15 s, from a different generated source), and
  still finished inside the addon's 30 s, with about 5 s to spare.
- Dispatcharr's proxy asks a silent upstream again after about 8 s, so a response 10 s late cost about 18 s before the
  first byte.
- Past the addon's 30 s the restart cannot help: the addon has already given up, and the plugin ends such a buffer at
  about the same time anyway. A `get_live_manifest` that answered "not ready" did not refresh `last_heartbeat` (fixed
  the same day, below), so a buffer with no playlist yet looked idle to the reaper from its start and was ended 30 to
  45 s in (`idle_timeout_seconds` plus the 15 s reaper tick). In the 18 s runs ffmpeg was stopped while still waiting
  for the proxy's response ("Immediate exit requested").
- The healthy control shows the addon's 30 s limit on a first playlist (`CLOSED_ITEMS.md`, "A channel that is slow to
  start") applies to any slow upstream; the restart only adds a few seconds to a start that is already near it.
- No buffer, ffmpeg or proxy channel was left after any run.

**A "not ready" poll now counts as activity (2026-11-13, still 0.8.18).** `get_live_manifest` refreshes
`last_heartbeat` and the caller's stamp when it answers "not ready" too, so a buffer still waiting for its first
playlist is not idle while someone polls it. Checked on the lab's Dispatcharr 0.33.0 with `idle_timeout_seconds` set
to 10 and a healthy generated stream whose response came 18 s late, polled every 0.5 s through the plugin's own
actions: with 0.8.17 the buffer was reaped at 23 s with no playlist; with the fix it was still there at its first
playlist, 32.5 s and 33.0 s in. Control: the same start with the fix and no polls was reaped at 24 s. A trap for the
next such check: a plugin reload restarts each worker's reaper, and a new reaper gives every buffer one full
`idle_timeout_seconds` before it can be idle, so a run straight after a reload does not show the reap.

## A stream switch that changes the video format (0.8.18)

*2026-11-13. Closes `CLOSED_ITEMS.md`'s "Server-side mode freezes the picture after a stream switch that changes codec
(and Kodi 21 does in every mode)" for Server-side mode on Kodi 22.*

**Why the buffer froze.** When a channel's stream fails, Dispatcharr's proxy moves the channel to its next stream on
the same connection, so the buffer's ffmpeg (`-c copy -f hls`) reads on without noticing. Its MPEG-TS demuxer sets a
PID's stream type once: a programme map that changes the type on the same PID is ignored (libavformat's `mpegts.c`, in
its programme-map handler, sets a stream's codec only `if (pes && !pes->stream_type)`; read in ffmpeg 6.0.1's
source). So after a switch from H.264 to HEVC the buffer went on writing segments whose programme map says H.264
and whose packets are HEVC. Seen on the lab's server (its ffmpeg 8.1.2): after such a switch, ffprobe of the
buffer's newest segments read `h264` with a width of 0. Kodi then sent HEVC to its H.264 decoder: the picture stayed
on the last good frame, the log filled with `[h264] ... no frame!`, and the player time reset every few seconds. A
switch onto different PIDs would have its new video stream left unmapped, since the stream map is fixed at start
(read, not run).

**The fix.** Dispatcharr's live proxy records the stream a channel is playing in Redis
(`live:channel:<uuid>:metadata`: `stream_id` and `stream_switch_time`; the same key in v0.30.0, v0.32.0 and v0.33.0) and
rewrites both on every switch to another of the channel's streams, automatic or manual, but not on a reconnect to the
same stream. Each `get_live_manifest` poll that returns a manifest reads them (one HMGET) and `_stream_switch_step()`
decides:

1. **Record.** The first sighting is stored in the buffer's state (`upstream_stream_id`), unless the switch came after
   the buffer started (ffmpeg may then have probed the stream before it), which is followed like any other.
2. **Hold, then settle.** A new id is followed only once the switch is `new_client_behind_seconds` (Dispatcharr's
   Stream Settings, 6 s by default from 0.35.0 and 5 s before, read from its config) plus 3 s old. The proxy starts a new client that far behind
   live, so a restart sooner reads the old stream's last seconds first, probes the old format again and is mislabelled
   as before, with no second restart to come (checked live: on an abrupt drop, a restart about 1 s after the switch
   left Kodi on its H.264 decoder with a frozen picture; and once, on a manual switch, a restart 1 to 2 s after it
   raced the proxy's own switch and the channel stayed on its old stream). Meanwhile the buffer's ffmpeg is frozen
   (SIGSTOP, `_freeze_for_stream_switch()`): left running, it wrote the new stream's packets under the old label for
   those seconds, and Kodi 22, fed them, changed decoder at the join but showed a black picture (checked live, below).
   Frozen, it writes nothing, so the client waits at the tail on the last good picture, and its connection stays
   open. A switch that goes back before it settles resumes it (SIGCONT, `_thaw_after_stream_switch()`). The hold is
   only for a Kodi that can use it (below, "Only Kodi 22 pays for the hold").
3. **Restart.** `_restart_after_stream_switch()`, under the channel's start lock, shares its core with the restart
   without the audio map (`_restart_ffmpeg_locked()`: the `restarting_since` mark, the stored connection params, the
   adoption with viewers, heartbeats and the access token kept). What differs: the directory is kept, and the new
   ffmpeg runs with `-hls_flags ...+append_list+discont_start`, so it reads the playlist the old one left, numbers on
   from its last segment and marks the join with `#EXT-X-DISCONTINUITY`. The client sees one playlist under one token
   and reads on across the join. (From 0.8.19 the plugin carries the playlist on itself, `earlier.json` and a start
   number; "Subtitles and teletext in the buffer (0.8.19)", below.) The new ffmpeg starts while the old one is still frozen, and the old one is killed
   once the new one has run for 1.5 s (`_OVERLAP_SECONDS`): the proxy's channel never has no client. With Dispatcharr's
   default channel shutdown delay of 0, the last client leaving stops the channel at once, and a kill before the
   reconnect left it stopping (a 503 "Channel is stopping") or started again on its first stream. A new ffmpeg that
   exits inside the overlap is not tried again: the old one is resumed and kept, and the switch is recorded as handled.
   The restart runs in a thread beside the poll that found the switch settled (`_start_stream_switch_restart()`), which
   answers at once: inside it, the restart (the lock, a database read and a token for the new connection, a first
   audio-map probe on a worker that has not run one, the overlap) could outlast the addon's 5 s limit on that poll,
   and a refresh the addon gives up on at the live tail ends playback (found by the branch's second review).

Guards on the hold, from the same review: a `restarting_since` mark counts only while fresh (`_restart_in_progress()`,
30 s), so one a failed restart left behind cannot keep the buffer held; a lock check that raises after the hold
resumes the old ffmpeg; a buffer whose storage path or port changed since it started, which a restart cannot serve, is
neither held nor restarted, and one already held is resumed; a resume is decided on fresh state and never during a
restart's overlap; and a Redis error reading the proxy's hash changes nothing, where "no stream" (a proxy channel that
went away) resumes. A first sighting is followed, not recorded, when the switch came less than the settle time before
the buffer started, since ffmpeg joining that far behind live may have probed the old stream.

**Accounts with a stream limit.** Dispatcharr counts every connection of an account with a stream limit unless its
user limit settings ignore same-channel connections, and over the limit it ends the account's oldest connection by
default (`terminate_on_limit_exceeded`, `terminate_oldest`; `apps/proxy/utils.py`). Checked live with a limit of 1: the
restart's new connection ended the old one, the channel was left with no client and stopped, the new one got 503, and
the buffer ended; killing the old one first instead let the proxy start the channel again on its first stream, which
lost a manual switch. So for such an account (`_stream_limit_blocks_reconnect()`; a limit whose settings cannot be
read counts as such) the plugin neither holds nor restarts:
the switch is recorded as handled and the buffer goes on in the old format, as before 0.8.18 (checked live: it kept
running). Turning on "ignore same-channel connections" in Dispatcharr's user limit settings lets it follow switches.

**Segments a continued playlist leaves behind.** `append_list` rebuilds only the segments the playlist lists, so the
ones the killed ffmpeg kept past the list (`-hls_delete_threshold`, a whole buffer's worth at the defaults) were never
deleted by anyone (found by the branch's review; reproduced with ffmpeg 6.1: a 3-segment list with 3 kept past it left
those 3 for good). The reaper's tick now deletes, for a buffer whose playlist was continued, segment files numbered
below the first listed one by more than that threshold (`_sweep_stray_segments()`), which is ffmpeg's own rule. (From
0.8.19 the sweep runs for every buffer, since the `segment` muxer deletes none, and a restart no longer continues the
playlist with `append_list`: "Subtitles and teletext in the buffer (0.8.19)", "Deleting old segments"; note 2026-11-29.)

Every switch is followed, whether the format changed or not: the proxy fills its `video_codec` field only for the
FFmpeg, VLC and Streamlink stream profiles (from their log output), not for the default Proxy profile. The price is
on every switch: the picture holds about 10 s longer than the switch itself took (the settle and the overlap), on top
of whatever outage caused it. `input_params` (the account and viewer address the new ffmpeg connects with) is now kept
for every buffer, not only for one started with the audio map.

**Only Kodi 22 pays for the hold.** Kodi 21 cannot follow a change of video format in any mode (below), so the hold
bought it nothing and cost it about 8 s of frozen picture on every switch, a same-format one included. The addon now
sends the major version of the Kodi it runs in with `start_buffer` (`kodi_version`, read with `kodi::KodiVersion()`;
addon 0.14.4 and 0.13.4). The plugin keeps it per viewer (`viewer_kodi_versions`; from 0.8.19 an entry goes with its viewer's stop
rather than with another viewer's start, so a viewer the reaper pruned keeps its version for its re-adding poll) and holds a buffer only when one of its viewers is on Kodi 22 or later, or does not say
(`_stream_switch_needs_hold()`): an older addon gets the hold as before, and so does a buffer with no listed viewers.
A client reading without being listed (no `viewer_id`, or a viewer the reaper pruned that its next poll has not
re-added yet) is not seen: beside a listed Kodi 21 viewer it goes without the hold (found by the review; rare, since a
polling viewer is re-added on every poll). For such a buffer the stream-limit and settings checks run only at the
restart, under its lock, not on every poll of the settle. A
watched only from Kodi 21 plays on through the settle and is frozen only by the restart's own overlap, so a
same-format switch there costs what the restart costs. The restart itself still happens on every switch: it is what
lets a Kodi 21 viewer who stops and opens the channel again get the new format.

Checked live (2026-11-13, same lab and disposable channels as below, the branch's plugin on every worker). Plugin
only, a manual H.264 to HEVC switch: a viewer started with `kodi_version` 21 was recorded as such, never held, and
restarted about 8 s after the switch with HEVC at 1920 in the first segment after the join; with 22 the buffer was
held from the next poll, restarted at the same point and released. Kodi 21.3 (addon 0.13.x, which does not send the
version; the probe plugin wrote `viewer_kodi_versions` into the buffer's state as 0.13.4's start would), a manual
H.264 to H.264 switch on a healthy stream, with the player clock sampled every 0.5 s: held (no version), the picture
stopped for 7.6 s three seconds after the switch, then 1.7 s again at the join, and the clock lost 6 s over 50 s (a
second run, with the player further behind live, stopped for 2.2 s and lost 3 s); marked Kodi 21, it never stopped
until the join (1.7 s) and the clock kept wall time, with the restart (a new ffmpeg, the playlist continued) about
12 s after the switch. The addon's side, the param itself, is the glue scenario `live_stop_token`.

Checked live with the addon (2026-11-14, the `Omega` CI build of the port that becomes 0.13.4, on Kodi 21.3 in
Server-side mode; same lab, plugin and kind of channels). The addon's `start_buffer` reached the plugin through
Dispatcharr's run endpoint as the integer 21 (`viewer_kodi_versions` read back from the buffer's state). A manual
H.264 to H.264 switch: never held, restarted about 10 s after the switch, no stop longer than 2.2 s after it, and the
clock kept wall time (50 s over 50 s). With a second viewer started through the API with `kodi_version` 22 on the same
buffer, both versions were kept and the buffer was held from the first poll after the switch, then restarted and
released at the same point. A manual H.264 to HEVC switch with Kodi 21 alone: not held, restarted; Kodi stayed on its
H.264 decoder and its time went back to 0 at the join, as without any restart (Kodi 21's own limit, below). With a
second Kodi 21 viewer keeping the buffer up, stopping and opening the channel again played HEVC at 1920 from the
continued playlist. Which worker answers did not matter (the same day, `timeshift_buffer` 0.8.18 on every worker
and the `Omega` tip's build, with a probe logging the answering worker and the map after every start, stop and poll):
the two viewers' starts landed on different workers, each keeping the other's entry; in about 400
polls spread over every worker, no listed viewer was ever missing from the map; a switch was held while the Kodi 22 viewer
was listed, and after it left (its entry still in the map, which is pruned only on a start) a switch was not held and
the restart went ahead.

**Checked live (2026-11-13, Dispatcharr 0.33.0 with its default proxy settings, Server-side mode).** Disposable
channels on the Proxy profile, each with two generated streams served at their real rate from a test machine: 720p
H.264 (2.4 Mb/s) and 1080p HEVC (4.8 Mb/s), both on PID 0x100. The first stream either sent 20 s and then held the
connection silent (the health monitor switched at about 44 s), dropped the connection after 20 s (the proxy retried it
until about 63 s, each retry a fresh 20 s, then switched), or stayed healthy while the channel was switched by hand
(`POST /proxy/ts/change_stream/<uuid>`). The picture was judged by screenshots 15, 40 and 70 s after the switch (a
cropped md5 of each; equal hashes mean a frozen picture), and by Kodi's player time and decoder labels. Plugin-only
runs drove the plugin's own actions and probed the segments around each `#EXT-X-DISCONTINUITY`.

- Without any restart (0.8.17), after a switch from H.264 to HEVC: the newest segments read `h264` with width 0, Kodi
  22.0-RC1 (addon 0.14.3) stayed on its H.264 decoder at 1280, the player time reset to 0 every few seconds, and the
  three screenshots after the switch were identical (a visibly corrupt frame).
- First design (restart about 1 s after the switch, kill before spawn), on the stalled stream: Kodi 22 changed to its
  HEVC decoder about 6 s after the switch in both directions, the time ran on, every screenshot differed, a skip back
  across the join went back to the old decoder and forward again, and an H.264 to H.264 switch played on about 2 s
  behind. But on the dropped stream the same build left Kodi on its H.264 decoder with a frozen picture, and on a
  manual switch one run in two lost the switch. The stalled stream had hidden it: after 24 s of silence the proxy had
  no recent old-stream data to hand the new ffmpeg.
- Settle and overlap without the hold, on the dropped stream: Kodi 22 changed to HEVC at 1920, but the picture was
  black from the join on (all three screenshots identical and black) and the time display started again from 0.
- The shipped design: manual switches 3 of 3 and dropped-stream failovers 2 of 2 put HEVC at 1920 in the first segment
  after the join; five manual switches 20 s apart were each followed once, about 10 s after the switch, the joins
  alternating H.264 and HEVC correctly, one ffmpeg at a time and none after the stop. On Kodi 22, the dropped-stream
  failover changed to HEVC at 1920 with the time running on without a reset (0:58, 1:01, then steadily), every
  screenshot differed and showed the picture.
- Kodi 21.3 with addon 0.13.3 and the first design: no help. Its demuxer does not act on the new stream type in the
  programme map, so the decoder stayed on the old format in both directions. That is Kodi 21's own limit, seen in Off
  and Local mode too on 2026-10-25, and nothing on the addon's side changes it.

Not checked: a switch between real channels' streams (no real channel with streams of different formats was available); a switch
onto different PIDs;
and a buffer kept for over an hour before a switch, where the sweep has real leftovers to delete (the real-ffmpeg test
covers the rule).

## A disable or delete reaches every worker (0.8.19)

*2026-11-15. Closes `docs/CLOSED_ITEMS.md`'s "`timeshift_buffer` keeps running in Dispatcharr's other workers after it
is disabled or deleted".*

Dispatcharr calls a plugin's `stop()` on a disable or delete in the one worker process that served the request
(`PluginEnabledAPIView` and `PluginDeleteAPIView`, `apps/plugins/api_views.py`, v0.33.0); the loader tells no other
worker. Each worker runs its own file-server listener (`SO_REUSEPORT`, see "Guarded state writes and stale-listener
cleanup" above) and its own reaper, and until 0.8.19 the other workers' copies ran on until Dispatcharr restarted: the
listeners answered 403 and 404 on the segment port and kept it from anything else, and the reapers went on electing a
leader and scrubbing the old `storage_path` every 15 s. `_stop_orphaned_threads()` did not help, since it runs on the
first `run()` of a fresh import and a disabled or deleted plugin is never run.

`stop()` now writes a fresh random token to `timeshift_buffer:stop_token` (`_REDIS_STOP_TOKEN_KEY`, a 24 h TTL) for
every reason but `reload`, twice: before its teardown, so the other workers stop reaping and scrubbing while it runs, and
again at the end of its `finally`. Every `run()` reads the key and keeps what it read as the worker's adopted token
(`_adopt_stop_token()`, one GET per action), before it ensures the listener and the reaper. Every reaper reads the key at
the top of its tick, before the leader election, and when it holds a token its worker has not adopted stops its own
module's file server and returns, so a worker that was not leading stops too. Since only an enabled plugin's `run()`
is called, adopting a token amounts to "this worker has run an action since that stop"; after a re-enable the first
action in each worker adopts the token and restarts whatever its reaper had stopped (the reaper that stopped left
`_reaper_thread` dead and `_http_server` cleared).

**Why two writes, and why a token rather than a marker: two rounds of the branch's independent review.** Dispatcharr
commits the disable only after `stop()` returns (`PluginEnabledAPIView` holds the row under `select_for_update()`
across it), so `run_action()` still sees the plugin enabled for the whole teardown, about 2 s per buffer plus the
scrub. Actions keep arriving in that window while anyone is watching: heartbeats, manifest polls, and the `stop_buffer`
the addon sends after the teardown's own fatal manifest. The stopping worker's reaper has already ended by then, since
`stop()` sets its stop event first, so such an action there starts a new one.
- The first version deleted a `timeshift_buffer:stopped` marker whenever a reaper started, so one such action in the
  stopping worker undid the stop for every worker.
- The second version wrote a never-deleted token once, before the teardown. An action in the window, in any worker,
  adopted it and kept that worker running.
- The final write leaves a token that no action in the window can have adopted. What is left is the gap from `stop()`
  returning to Dispatcharr's commit (one `suspend_schedules()` and the save).

The reaper re-checks the token under `_http_server_lock` before it stops the listener (`_stop_for_stop_token()`), since
`run()` adopts before `_ensure_http_server_running()` takes that lock. An action that adopted while the reaper was
deciding keeps its listener, and one that adopts while the reaper holds the lock finds the listener gone and starts it
again. It may still find the reaper alive and return without starting a new one, so that worker is without a reaper
until its next action, which matters little while the leader's reaper runs elsewhere.

What it does not cover, on purpose:
- **An action that passes Dispatcharr's enabled check between `stop()`'s last write and the commit.** It keeps its
  worker running until a restart, as before 0.8.19.
- **A quick disable and re-enable.** A worker that runs no action between the two still finds a token it has not
  adopted on its reaper's next tick, stops, and is without a listener until its next action. A worker that does run
  one adopts the token first and keeps its threads. Clients see nothing of it while another worker still listens: the
  kernel hands a new connection only to a socket in the `SO_REUSEPORT` group that is still listening, so fetches are
  refused only if every worker has stopped (seen live: no refused fetch across two quick toggles).
- **A `stop()` that cannot reach Redis.** The token is best effort and its failure is logged; the teardown goes on. With
  neither write landing, nothing stops an action that ran during the teardown from keeping its worker running, the
  stopping worker included (its reaper ended first, so such an action starts a new listener and reaper there), as
  before 0.8.19. A `run()` that cannot read the token keeps the one it had (logged at most once a minute), so its
  reaper may stop the threads and the next `run()` restarts them.
- **Workers still running 0.8.18 or older.** Their reapers do not read the key, so the first deploy of 0.8.19 still
  needs the Dispatcharr restart the README already asks for.

No token (never stopped, expired, or a flushed Redis) stops nothing. A missing reason (something other than Dispatcharr
calling `stop()`) writes the tokens too, matching the full teardown `stop()` already does for it; if the plugin is in
fact still enabled, each worker's next action restarts its threads.

**Confirmed live 2026-11-16** on a real Dispatcharr 0.33.0 with several workers, the branch's plugin deployed to every one
(the module's md5 checked in each), observed by a throwaway probe plugin. The probe read each worker's listening
sockets on the segment port from `/proc/net/tcp6` and `/proc/<pid>/fd`, read the `timeshift*` threads and each
module's adopted token, and wrapped `_stop_for_stop_token()` and `_mark_plugin_stopped()` to log each call to a Redis
list. The results are in `docs/CLOSED_ITEMS.md`'s entry. Two things the unit tests could not show:
- **The race the second write is for happens every time.** Simulated viewers (three viewer ids on six to nine polling
  threads) kept polling `get_live_manifest` through a real buffer while the plugin was disabled. In each of four rounds,
  and in the delete run, actions in other workers adopted the first token during the teardown and were stopped only by
  the second. In two of the rounds and in the delete run, the stopping worker's own action did the same.
- **Dispatcharr re-imports the module.** This happens in the worker that serves an enable or disable, and a reload
  while the plugin is disabled drops the module from every worker. The threads of the earlier import run on beside a
  module that has adopted nothing, or beside none. Each such thread acts on its own import's globals, so its reaper still stopped its own listener on
  the new token. It is also why a wrapper on the module's functions sometimes missed `stop()`: the probe's Redis
  failure had to be injected in `core.utils.RedisClient.get_client` instead, for callers in this module only.

## A disable on a modular install (0.8.23)

*2026-12-23. Closes `docs/CLOSED_ITEMS.md`'s "Disabling or deleting `timeshift_buffer` on a modular Dispatcharr install
leaves its ffmpeg running".*

From Dispatcharr 0.34 actions run in Celery, while `stop()` still runs in the web process that served the disable or
delete. On one container both see the same processes. On a modular install they don't: `stop()` deletes the buffers'
state, finds no such pid, and on 0.35.0 may not remove the files either (Celery runs as root there, the web workers as
`dispatch`).

A worker that learns of a new stop token (above), from its reaper or on its next action, therefore starts
`_sweep_after_stop()`: every 5 s for up to 60 s it takes each buffer directory that has no state and whose owner file
names an ffmpeg alive in this container, stops that ffmpeg under the channel's start lock and removes the directory. It
ends as soon as nothing is left to wait for. Choices:
- **No state, checked under the lock, rather than "started before the stop".** After a quick disable and re-enable a new
  buffer may already play when an idle worker's reaper sees the old token. It has state, or its start holds the lock, so
  it is never touched, with no clocks to compare.
- **Only where the ffmpeg runs.** No state in this Redis says nothing about another Dispatcharr that shares the storage
  path from a container of its own, which the README allows. The first version took such an install's live buffers too
  (found by the branch's review). So a buffer whose ffmpeg had already exited keeps its folder until the orphan scrub of
  an enabled plugin takes it (after a delete, until the plugin is installed again); it holds no connection and no longer
  grows. While it still has state it is waited for, though: a poll may be replacing that ffmpeg just then.
- **Several looks.** The first token is written before `stop()` deletes any state, so a first look can come too early.
- **A thread of its own.** `_ensure_reaper_running()` starts no reaper while the old thread is alive.
- **On an action too, not only from the reaper.** After a quick disable and re-enable the first action runs in a fresh
  import, which ends the old reaper before it has read the token. The first version swept from the reaper only, and live
  the two stopped buffers ran on after such a toggle, up to the orphan scrub at five minutes. That sweep's first look
  comes 5 s later, so that it does not hold the start lock of the channel the action is starting.
- **Folders `stop()` renamed and could not empty** (the storage folder writable for the web user, the channel's root's)
  are taken as well. The normal command's ffmpeg exits by itself when its folder is renamed; the `hls` fallback's
  (used without the audio map) runs on in it (ffmpeg 6.1.1).

Since 0.8.25 (2026-12-25) the sweep also looks in the storage paths of the buffers `stop()` found, not only in the one the
**Storage path** setting names now: a buffer keeps the path it was started with, and only its state knew it. `stop()`
adds them to a Redis set before it writes the token (`_record_stopped_storage_paths()`), with the token's TTL. Not the
reaper's memory: after a quick disable and re-enable the import that had it is gone. The channel reopened after such a
toggle has state again, for its new folder, so "no state" above became "no state about this folder": state naming another
directory and another ffmpeg does not protect it, and anything unclear does (`_state_is_of_another_directory()`).

Dispatcharr 0.35.0 itself answers a delete on such an install with a 500 when the plugin has run: its loader, in the
Celery container, created `/data/plugins/_data/timeshift_buffer` as root, which the web process may not remove. The
plugin's folder is gone by then, and its buffers were ended as above.

## The manifest from the file server (0.8.19)

*2026-11-18. The mitigation chosen for `docs/OPEN_ITEMS.md`'s "Dispatcharr 0.34 leaks two Redis connections per
plugin action": the user's decision was to make the addon send fewer plugin actions, by reading the manifest from the
plugin's file server.*

From Dispatcharr 0.34 every `run/` call leaks about two Redis sockets in the uwsgi worker that dispatches it, and the
workers stop dispatching plugin actions once they reach their 1024-descriptor limit, about 2,000 calls after a
restart. A viewer at the live edge polled `get_live_manifest` two to three times a second (1,229 polls and 55
heartbeats in 9.5 minutes, measured on the lab server), so one viewer used up a freshly started server in about a
quarter of an hour. The poll is the whole cost: nothing in it needs Dispatcharr, only the plugin's Redis state and
the files under `storage_path`, which the plugin's own file server already reads.

The action itself runs not in that uwsgi worker but in a Celery prefork child of Dispatcharr's `celery,plugins`
worker, with nothing gevent-patched there (socket, threading, time, select, os and subprocess all unpatched; Dispatcharr
loads its gevent patch only into uwsgi): confirmed live 2026-11-29 on 0.34.1 with a throwaway probe plugin. So the
plugin's file server and reaper threads in that child are real OS threads.

**The plugin.** The file server answers `GET /<channel_uuid>/manifest.json?token=...&viewer_id=...`
(`_MANIFEST_ROUTE_NAME`, `_BufferRequestHandler._serve_manifest()`) with the same JSON object the action returns
inside Dispatcharr's envelope, including its own errors ("not ready", `fatal`, "being restarted"), as a 200. Both go
through one function, `Plugin._answer_live_manifest_poll()`, so the teardown of a failed buffer, the restart of one
stuck on a video stream that is never sent, the stream-switch follow and the viewer refresh are the same either way.
The differences:
- **Access.** The route needs the buffer's token, as its segments do, and no Dispatcharr login. So its viewer refresh
  is the segment read's (`_apply_read_heartbeat()`: since 0.8.25 only a viewer an action registered is refreshed or
  re-added), not the action's, which adds any. A bad or missing token is a 403
  and a uuid that is not canonical, or any other path, is an ordinary file request. A token holder could already make
  the buffer's poll happen through the segments' heartbeat; what the route adds is that it can also make the poll's
  reactions happen (a stream-switch restart, the stuck-video restart, the teardown of an ffmpeg that has died), all
  of which follow server-side state the caller does not choose.
- **Settings.** The action gets the plugin's settings with each call. Every action also records them in Redis
  (`_publish_settings()`), and the route reads them there (`_route_settings()`), falling back to the ones the last
  action in its own process ran with (`_latest_settings_dict`, as the reaper does). Since 0.8.20 it reads them only
  when the poll is about to use one, to restart the buffer or follow a stream switch (`_settings_of()`); a steady poll
  does not ("Fewer Redis round trips per file-server request (0.8.20)" below). A process's own copy alone moves
  only when an action runs there, which with the addon on the route is rarely, so a stream switch followed from a
  stale copy would have seen "storage path or port changed" after a settings change and not followed it (found by the
  branch's review). A process's file-server listener picked up a changed `storage_path` or `http_port` only when an
  action ran there until 0.8.20, which has each reaper tick compare (see "A start that races a disable, and settings
  that reach every worker" below).
- **A disabled plugin.** Dispatcharr's enabled check is on `run/`, not on the file server, so the route answers until
  the stop token stops each worker's listener (about 20 s, "A disable or delete reaches every worker" above), as the
  segments do.
- **Failures.** The route answers 503 when it cannot read the token or the poll raises, and 404 for HEAD. An older
  plugin's file server answers the path with a 403 or 404 (it is not a servable name).
- The action's answer names the route (`manifest_route_name`, with `segment_route_prefix`), and so does
  `start_buffer`'s (`_manifest_route_fields()`), so a client learns of it before its first poll.

**The addon.** `RefreshLiveManifest()` asks the route first once `start_buffer`'s answer or a manifest has named it
(`ReadStartAnswerManifestRoute()`, `IsValidManifestRouteName()`:
a plain file name, since it goes into the URL unescaped) and the retry delay after its last failure has run out
(`ShouldTryManifestRoute()`). A 200 whose body is a JSON object with a string `status` is wrapped as the action's
envelope (`WrapManifestRouteAnswer()`) and goes through the same `UnwrapPluginRunResult()` and merge. Anything else
(any other status, a transport failure or the route's own 3 s bound running out, `kManifestRouteTimeout`, or a body
that is not the plugin's) asks the action instead, logged at debug level with the token redacted, and the route is
tried again 10 s later (`kManifestRouteRetryDelay`): a failing route
means the buffer is gone (the action then says so, with `fatal`), the file server is out of reach (so are the
segments), or Redis is, none of which a retry a quarter of a second later at the live tail would find changed. With an
older plugin, whose `start_buffer` names no route, a cold start polls the action until its first manifest arrives.
When the file server cannot be reached at all, the cold start's first route poll fails at once (or within the 3 s
bound for a port that drops packets), the action answers, and the probe after the open names the port as before.

An answered route poll also counts as an answered keep-alive (`TimeshiftFileServerKeepAlive.h`): it refreshed the buffer
and the viewer on the file server, so a paused viewer sends no HEAD while its polls go there. And a live read skips its
heartbeat action (every 10 s) while the route is known and the file server answered within that interval
(`ShouldSendTimeshiftHeartbeatAction()`): the action would write the same refresh. With an older plugin, or while the
route fails, both are sent as before. Nothing refreshes the Dispatcharr login while the route answers, so the first
action after a long stretch of it (a Stop, a fallback refresh) pays for one token refresh within its own short bound.

**An unchanged answer as a 304 (`timeshift_buffer` 0.8.21; note 2026-12-01).** The route tags each manifest answer with
an `ETag` (`_encode_manifest_answer()`: a hash of the answer without its segment list together with the
list's kept digest, so it covers every byte of the body) and answers an `If-None-Match` naming it with a 304 and no
body, decided after the poll has run, so a 304 refreshes the viewer and follows a stream switch exactly as a 200 does.
Errors carry no tag and are always sent whole. The addon keeps the tag of the last route answer it applied
(`lastAppliedRouteEtag`), sends it with the next route poll, and handles a 304 to it as it handles a byte-identical
answer (`ClassifyManifestRouteResponse()`, `IsUnchangedManifestRouteAnswer()`). With 2 s segments about five polls in
six at the live edge bring nothing new, so a full default buffer's 153 KB answer goes out about every two seconds
instead of three times a second: about 0.6 Mbit/s per viewer instead of 3.7 (6.4 before 0.8.21 dropped two fields
per segment; computed, `CLOSED_ITEMS.md`, "An unchanged live manifest is still sent in full"). An older plugin sends no
tag and an older addon no `If-None-Match`; either way the route answers 200 as before.

What is left on `run/` per viewer: `start_buffer`, `stop_buffer`, and the action while the route fails. The cold start's
polls ("not ready" until the first segment closes, 6 to 7 of them on the lab) went to the action until `start_buffer`
named the route as well (added before 0.8.19's release, after the live checks below): a channel start had cost about
ten `run/` calls, and now costs two (confirmed live, below), so a viewer changing channels reaches the limit several
times later. That slows the leak to what starting and stopping channels costs; it does not stop it, and `recording_edl` and
anything else that calls a plugin action still feed it. Only a Dispatcharr fix (or a restart) cures it.

**Confirmed live 2026-11-18** (Kodi 22 RC1 on the Linux test VM with the branch's CI build, Dispatcharr 0.34.1 with
`timeshift_buffer` 0.8.19, every request counted by a logging TCP forwarder between the addon and the server, a
disposable two-stream channel):
- **17 minutes at the live edge:** 9 `run/` calls in all (`start_buffer`, 7 `get_live_manifest` polls in the first
  5 s while the buffer had no segment yet, 1 heartbeat), against 1,615 route polls, all answered 200. The same stretch
  before the change would have been about 2,600 calls.
- **A 5½-minute pause:** no `run/` call. Kodi kept reading at the tail, so its 585 route polls went on and kept the
  buffer and the viewer refreshed (`list_buffers`: 1 viewer, idle 0 s).
- **Resume, a seek back two minutes and forward again, Stop:** played through; `stop_buffer` went out on Stop.
- **Two viewers, mixed protocols:** with a scripted second viewer on the action alone (the pre-route protocol), the
  buffer counted 2 viewers; Stop in Kodi left it to the other viewer, and it ended when that one stopped.
- **A stream switch** (`next_stream`) mid-play: played through, still no `run/` call.
- **Dispatcharr restarted mid-play:** the route's connection was refused and the addon fell back to the action
  ("asking the get_live_manifest action instead" in its debug log); the restart had dropped the buffer, so the action
  answered `fatal` and the stream ended with the usual "can't be read any more" notice, as it did before the change.
- **New addon, old plugin** (0.8.18): 124 `get_live_manifest` polls and 8 heartbeats in 75 s and no route request, the
  behaviour before the change.

**Kodi 21, confirmed live the same day** (Kodi 21.3, the `Omega` port's CI build, otherwise as above):
- **19 minutes of play with a 5½-minute pause, a seek back and forward and Stop:** 25 `run/` calls in all
  (`start_buffer`, 6 cold-start polls, 1 heartbeat, `stop_buffer`, and 16 polls in one fallback below), against about
  2,100 route polls. The pause, as on Kodi 22, took none.
- **One route failure:** the file server closed one route request without answering (`curlResult=52`, "Server
  returned nothing"), as a Celery child exiting under it would (the Celery item in `OPEN_ITEMS.md`). The addon asked the
  action for the next 10 s, then the route again, with no visible effect on playback.
- **An upstream stall:** about six minutes in, the buffer wrote no segment for nearly two minutes, and Kodi waited at
  the live tail. Dispatcharr's proxy then recorded a switch to the same stream (`stream_switch_time` in its channel
  metadata, read with the probe plugin); the plugin followed it from a route poll, restarted ffmpeg, and play resumed.
  The route did not cause the stall: Dispatcharr's own proxy channel had stopped receiving.
- **Two viewers, mixed protocols, and a `next_stream` switch:** 2 viewers counted, play continued through the switch,
  and Stop in Kodi left the buffer to the other viewer. Kodi's clock went back to about 0 at the join here, because the
  scripted viewer sent no `kodi_version` and so the plugin held the buffer for it. The same switch with Kodi alone
  kept the clock running (a jump of about 13 s at the join, then wall time), as in the 2026-11-14 check above.

**`start_buffer` naming the route, confirmed live the same day** (Kodi 22 RC1, the branch's CI build, the branch's
plugin after a Dispatcharr restart, the same forwarder and a fresh disposable channel):
- **A cold start:** Play to Stop took 2 `run/` calls, `start_buffer` and `stop_buffer`. The 6 "not ready" polls before
  the first segment went to the route, no heartbeat action was sent, and no answer was a 500.
- **Joining a running buffer** (a scripted viewer had started it 40 s earlier): 2 `run/` calls; the first route poll,
  40 ms after `start_buffer` answered, returned the full manifest and the picture was up within a second.
- **12 s segments** (`segment_seconds` changed through the plugin's settings endpoint between two plays): the cold start
  waited on the route (9 polls, no fallback) and the 12 s segments took effect, which also shows a settings change
  reaching the route.
- **The file server's port refused:** the first route poll failed at once (`curlResult=7`), the action answered, and
  the open failed after about 2.8 s with the notice naming the port, as before.
- **Plugin 0.8.18 imported again without a restart:** its `start_buffer` named no route, and the addon polled the
  action with a heartbeat every 10 s and played, as before.
- **Kodi 21, the next day** (Kodi 21.3, the `Omega` port's CI build, the merged plugin after a Dispatcharr restart): a
  cold start took 2 `run/` calls with its 6 "not ready" polls on the route; joining a buffer a scripted viewer had
  started took 2, with the first route poll 40 ms after `start_buffer`; the refused port and plugin 0.8.18 behaved as
  on Kodi 22. While Kodi had joined, the buffer wrote no segment for about 18 s (its ffmpeg had run since the scripted
  viewer's start, so nothing restarted it): Kodi waited at the tail with the route still answering, and played on.

Not checked live: Dispatcharr 0.33, and a port that drops packets instead of refusing them (the route's 3 s bound
then delays a cold start once).
The Stop after 24 minutes on the route answered within 2 s, but the addon's background login refresh had run seconds
before it, so the Stop's own token refresh noted above was not exercised.

## Subtitles and teletext in the buffer (0.8.19)

*2026-11-20. Closes `docs/CLOSED_ITEMS.md`'s "`timeshift_buffer`: DVB subtitles and teletext never reach Kodi
in Server-side mode", whose live checks the same day showed what Off mode offers: the DVB subtitles in Kodi's subtitle menu
and teletext in its teletext viewer, on Kodi 21 and 22 alike.*

The buffer's ffmpeg writes with the `segment` muxer and `-individual_header_trailer 0`, and maps every subtitle stream
with a known codec (`0:s:u?`, or `0:s:u:?` on an ffmpeg that reads the audio map that way: the subtitle map is the audio
map with its stream type changed, so it is always a spelling the probe found this ffmpeg reads). The `hls` muxer, used
from 0.8.0, cannot carry subtitles in the MPEG-TS: it hands them to a WebVTT muxer, which refuses DVB subtitles and
teletext and fails the start. `-individual_header_trailer 0` keeps one MPEG-TS muxer across all the files, so the
continuity counters run on across each splice the addon makes, which is what 0.8.0 moved to `hls` for ("Packet
corrupt", above: the `segment` muxer's default starts a fresh muxer, counters at 0, in every file). Each file still
starts with the SDT, PAT and PMT (the segment muxer turns on the MPEG-TS muxer's `resend_headers`), and the playlist is
written to a temporary file and renamed, as the `hls` muxer's was.

Measured with ffmpeg 6.1 over a generated source (video, two audio languages, a DVB subtitle stream and a teletext
stream): both subtitle streams in every segment, no continuity break across the concatenated segments, no corrupt
packet; the real-ffmpeg tests pin the subtitle streams, the continuity and every case below. Text subtitles (WebVTT,
SubRip), which an HLS upstream behind a redirecting channel could bring, still start: the MPEG-TS muxer carries them
as private data with a warning, and Kodi ignores such a stream.

What the `hls` muxer did besides, the plugin does now:

- **Deleting old segments.** The segment muxer deletes nothing. The reaper's sweep (`_sweep_stray_segments()`, 0.8.18's
  cleanup after a stream-switch restart, now run for every buffer on each 15 s tick) deletes the files numbered below
  the first listed segment by more than `segment_keep_extra`, the same margin `-hls_delete_threshold` kept. A file is
  deleted up to one tick later than the `hls` muxer deleted it, about 8 more files at 2 s segments; while no reaper
  runs (Redis down), nothing is deleted. Each buffer's share of a tick is guarded on its own (`_reaper_tick_buffer()`):
  a failure on one used to end the whole tick there, so with a failure that repeated, the buffers after it would never
  have been swept (found by the branch's review; fixed after the merge, with its own tests and review, which added a
  log throttle per channel and skips a state whose channel is not a string).
- **The playlist across a stream-switch restart.** The `hls` muxer's `append_list` read the killed ffmpeg's playlist
  and continued it; the segment muxer writes a list of its own segments only. Before the new ffmpeg starts,
  `_carry_playlist_over()` writes what the playlist lists then to `earlier.json` (not served), and the readers
  (`_listed_segments()`, for the manifest and the sweep) put those entries before `live.m3u8`'s, keeping only those
  older than its first and the newest `visible_segments` in all, so the window stays the size it was. The new ffmpeg
  numbers its first segment one past the highest file on disk, not past the last listed: the frozen old ffmpeg holds
  its next segment open, and if the new one is refused and the old one resumed (the restart's `keep_old()`), a reused
  number would have truncated that file under it. The number skipped leaves a gap in the sequence, which the addon
  takes as it comes (it appends whatever is newer than what it has), so `earlier.json` keeps each entry's own
  sequence rather than one `#EXT-X-MEDIA-SEQUENCE`. A second restart carries both earlier runs over. `earlier.json` is
  read only for a state with `visible_segments`, which every 0.8.19 restart's adoption sets: a state from before
  0.8.19 whose restart was refused and kept its old ffmpeg would otherwise list that snapshot for good, after its
  `hls` muxer had deleted the files (found by the branch's review).

Until every worker runs 0.8.19 (the restart the CHANGELOG asks for), the reaper's leader can be an older copy, which
sweeps only buffers continued after a switch, and an older worker reads a carried-over playlist by
`#EXT-X-MEDIA-SEQUENCE` without `earlier.json`: a buffer started in that window is not swept until the restart.
- **Listing a segment only once it is whole.** The segment muxer renames the new playlist into place before it closes
  the segment it lists (`segment_end()` in `libavformat/segment.c`, read in 6.1.1 and 8.0), so up to an I/O buffer of
  that segment could reach the disk after a poll had stat()ed it short, and the addon keeps the first size it is told
  (found by the branch's review, from the source; not seen happen). `-fflags +flush_packets` reaches the MPEG-TS muxer
  inside (the segment muxer copies its flags), and that muxer's flush at each segment's end then writes every byte
  before the rename. The `hls` muxer closed each segment before listing it.
- **Sequence numbers from the file names.** The segment muxer started at a `-segment_start_number` writes
  `#EXT-X-MEDIA-SEQUENCE:0` until its first entry leaves the list (ffmpeg 6.1: `seg_00003.ts` listed under sequence
  0), which after a restart would number the new segments below the carried-over ones for a whole window. Both muxers
  name each file by its sequence (`seg_%05d.ts`), so `_listed_segments()` takes the sequence from the name.

**A video stream with no picture size.** The segment muxer refuses a video stream the probe found no picture size for
("dimensions not set") and ffmpeg exits, where the `hls` muxer copied it. Two cases produce one: a video stream that is
declared and never sent ("A video stream that is declared and never sent", above), and a join between two keyframes
further apart than the probe. ffmpeg's MPEG-TS probe waits up to 7 s for a stream it lacks parameters for, so the
second needs the next keyframe more than 7 s after the join (measured with ffmpeg 6.1: a 10 s GOP joined 4 s before
its next keyframe starts with video; a 24 s GOP joined mid-GOP fails). ffmpeg's own pick of streams passes over the
first case's video but still takes the second's, so on the segment muxer the fallback would fail too. The fallback argv
(no audio map) therefore stays 0.8.18's own, on the `hls` muxer, with `-start_number` added for a stream-switch
restart, and a mapped start whose ffmpeg exited with the probe's "Could not find codec parameters ... (Video" warning
and the refusal at the end of its log is restarted on it at once (`_should_restart_without_audio_map()` with
`alive=False`, from the poll that finds it dead, before the failure would be reported). The same refusal can end a
stream-switch restart's ffmpeg after its adoption: its probe outlasts the 1.5 s overlap, so the old ffmpeg is already
gone (found by the branch's review). A buffer with a playlist whose ffmpeg exited that way can only be such a
restart's, and the poll that would report it ended restarts it once on the fallback with the playlist carried on
(`_restart_if_switch_was_refused()`), instead. Such a channel is buffered as 0.8.18's fallback did, with one audio
track and no subtitles; the never-sent video is restarted after the probe's few
seconds instead of after the 12 s the timed check waited. A raised `-analyzeduration` would have caught the long-GOP
join without a restart, but the MPEG-TS probe reads its whole duration even when every stream is found, so it would
have delayed every start (measured with ffmpeg 6.1, a 1 s-GOP stream served at its real rate: first playlist at 4.0 s
with the default probe, 13.9 s with `-analyzeduration 15M`).

**Checked live (2026-11-20, Dispatcharr 0.34.1's image and ffmpeg 9.0.2, Kodi 21.3 and Kodi 22 RC1, Server-side
mode):** the DVB subtitles in the subtitle menu and on the picture, teletext in the teletext viewer, through pause,
resume and rewind; stream switches carried over and numbered on; a switch onto a stream joined far from its next
keyframe restarted on the `hls` fallback after the refusal; the sweep held a 1-minute buffer at 61 to 67 files. The
details are in `docs/CLOSED_ITEMS.md`'s entry.

## A start that races a disable, and settings that reach every worker (0.8.20)

*2026-11-23. Closes `docs/CLOSED_ITEMS.md`'s "`timeshift_buffer`: a buffer started while a disable is in progress can
be left with no reaper" and "The elected `timeshift_buffer` reaper and the other workers' file servers never see a
settings change", both LOW, from the 2026-11-21 sweep; traced through both codebases, pinned in pytest and confirmed
live against a throwaway all-in-one Dispatcharr 0.34.1 with six Celery children, 0.8.19 as the control (the closed
entries have the numbers).*

**The race.** `stop()` writes stop token T1, tears down every buffer it finds, scrubs, stops its listener and writes
T2. Dispatcharr commits `enabled=False` only after `stop()` returns, and `_run_action` checks `enabled` without a lock,
so a `start_buffer` can run in another worker during the teardown. One that adopted T1 and registered its buffer after
the scan lost its worker's reaper to T2, since that worker never adopted T2. With the `segment` muxer (0.8.19) only the
reaper's `_sweep_stray_segments()` deletes old segments, so the buffer wrote to disk without bound (about 4.5 GB/h at
10 Mbit/s) and held its provider connection until Dispatcharr restarted. Before 0.8.19 the `hls` muxer kept disk
bounded.

Two changes close it between them. `stop()` scans again after T2 (`_stop_all()` only; the scrub removes nothing
younger than five minutes, so a second one would find nothing such a start left). And `_start_buffer_locked()`, after
its state write, checks whether the token has changed since its worker adopted one (`_stopped_since_adopted()`); if so
the worker's reaper stops at its next tick, so the start tears its own buffer down and answers an error. Every start
is covered: one whose check comes before T2 registered before the second scan, which finds it; one whose check comes
after T2 either adopted T2, so its reaper lives, or sees a token it did not adopt and stops itself. The module-wide
`_adopted_stop_token` is the right thing to compare: it is what the reaper compares, so a concurrent action in the
same worker that adopted T2 also keeps that worker's reaper, and with it the buffer's segment sweep. The check reads
the token twice before it gives up and keeps the buffer: one failed read right after a successful state write is most
likely a blip, and the reaper reads the token again at its next tick, so keeping the buffer on a single failure left
the original gap open (found by the branch's review). Only Redis staying unreadable leaves it open, and then the
reaper cannot stop either until it can read again.

**Settings.** The reaper read `_latest_settings_dict`, a copy that changes only when an action runs in its own
process. Since 0.8.19 the addon polls the manifest route, so actions are few, and reaper leadership is sticky: after a
change of `idle_timeout_seconds` the elected reaper kept the old value, and after a change of `storage_path` it kept
scrubbing the old one, until an action happened to run in its process. Each listener's `storage_path` and port were
likewise set only by an action in its own process, and with `SO_REUSEPORT` sharing segment reads between listeners,
the share answered by a stale one returned 404 after a `storage_path` change, which the addon reads as "segment gone".
The README's restart instruction is for updating the plugin, not for a settings change. Now the reaper's getter is
`_route_settings()`, the latest action's settings whichever process ran it, with the process's own copy as the
fallback, and every reaper tick, leader or not, restarts its worker's listener when the storage path or port no
longer match (`_refresh_http_server()`). Since every listener now follows `_route_settings()`, its fallback matters
more: the key lives a day past the last action and goes with a Redis flush, and a worker that fell back to its own
older copy moved its listener back to an old `storage_path` until the next action published again. So the process
remembers the newest settings it has seen, from its own action or a read of the key (`_last_known_settings`), and
falls back to those (found by the branch's review). It never starts a listener that is not running: that one was stopped by
`stop()` or a stop token, or failed to bind, and only `run()` starts one, as before. The check and the restart run
under the server lock, which `stop()` also takes, so a restart that races `stop()` is either stopped by it or skipped.
A reaper left by an earlier import of the module (`_stop_orphaned_threads()`, on a reload) still sees its module's
`_http_server`, which the sweep shuts down through the thread's handle without clearing, and could bind a listener the
sweep never saw. So the refresh checks the reaper's stop event before and after a restart and closes what it bound if
the event was set meanwhile, and the sweep now sets every old reaper's event before it enumerates the listeners: a
listener bound before the event was set is in that list, one bound after it is closed by its reaper (found by the
branch's review).
The settings in Redis move only when an action runs somewhere, so the listeners follow within a reaper tick of the
first action after a change, not of the save itself. A buffer still running under the old `storage_path` or port is
not moved: once every listener has followed, none serves it (before, the listeners that had not moved still did, so
its reads failed only in part) until a `start_buffer` for its channel restarts it under the new settings (the
`stale_config` classification). Its viewers lose the stream at such a change either way.

## Fewer Redis round trips per file-server request (0.8.20)

*2026-11-26. From the 2026-11-22 refactoring and optimization sweep (`docs/CLOSED_ITEMS.md`, "`timeshift_buffer`: each
file-server request re-reads state it already holds and asks Redis for the time").*

A manifest poll on the route made seven Redis round trips: the state GET for the token check, a GET of the published
settings, the state GET again at the top of the poll, a TIME for the heartbeat stamp, the state GET again before the
compare-and-set, the EVAL itself and the stream-switch check's HMGET. A segment read made four: the token check's GET,
the heartbeat's GET, TIME and EVAL. A viewer at the live edge polls two to three times a second and reads a segment
every couple of seconds, all of it against the same Redis as Dispatcharr's own proxy.

Now three and two:
- **The token check's read is the poll's and the heartbeat's.** `_check_access_token()` returns the state it read, and
  `_answer_live_manifest_poll()` and `_touch_heartbeat()` go on from it. `_update_buffer_state()` takes it as
  `initial` and tries it first: the compare-and-set compares the stored text with the text that was read, so a write
  by anyone else in between (a viewer registered, a teardown, another request's heartbeat) refuses the attempt and the
  loop re-reads as it always did. That window is the manifest build for a poll (`_manifest_cache` makes a warm one
  well under a millisecond) and an open and `fstat()` for a segment read. `mutate` gets a copy parsed from the text,
  never the caller's dict, which the poll goes on using. On a Redis that refuses scripts the first attempt is not
  used, as the unguarded fallback write would store a state built from the older read. The flag is the existing
  one-time fallback warning's, so any refusal of the script (also a passing one, such as a read-only replica during a
  failover) keeps that process on the re-read until it restarts: a cost of 0.8.19's round trips, not a risk.
- **Settings only where a setting is used.** The route hands the poll `_read_once(_route_settings)` and the poll calls
  it (`_settings_of()`) only to restart a buffer stuck on a video stream that is never sent, to restart one whose
  switch was refused, or to freeze or restart for a stream switch. The action still has its settings with the call.
- **The shared clock is read every 5 s, not per stamp.** `_shared_now()` keeps the last Redis TIME with the process's
  monotonic time at the reading and carries it forward (`_shared_clock_reading()`), asking again after
  `_SHARED_CLOCK_RESYNC_SECONDS`, for another client object, or if the monotonic clock reads earlier. A step of the
  Redis host's clock reaches a process up to 5 s late; the stamps are compared against 30 s and 120 s windows, and the
  reaper's idle checks do not subtract them at all (`_IdleTracker`, 0.8.14). A failed TIME is not remembered. The
  cross-host property the function was written for (0.8.11) is kept: every process counts from Redis's answer, not
  from its own wall clock.

What is left per request: the token check's GET, the heartbeat's EVAL and, for a poll, the HMGET of the channel's
stream metadata. The sweep's further option, skipping a heartbeat write whose stamps are under a second old, was not
taken: it changes when the reaper sees a viewer, which has a long incident history.

## Cold starts on Dispatcharr 0.35.1 (measured 2026-12-24)

`timeshift_buffer` 0.8.23 with `segment_seconds` at 3, Channel A and Channel E, one start at a time with nothing else
playing, driven through the API with no Kodi: `start_buffer`, then the manifest route polled about every
0.1 s until it lists a segment, then `stop_buffer`, waiting for the channel to be gone before the next start. The time runs from
`start_buffer`'s reply, which leaves the client's network delay out. Ten starts per cell, none failed:

| `start_buffer` reply to first listed segment | Advanced stream analysis on | off |
| --- | --- | --- |
| Channel A, median (range) | 2.35 s (2.14 to 2.59) | 2.35 s (2.30 to 2.78) |
| Channel E, median (range) | 1.86 s (1.61 to 2.06) | 1.73 s (1.25 to 2.22) |

- **Nearly all of it is Dispatcharr's own start.** A plain client asking the proxy for the cold channel got its first
  byte after about 2.2 s (Channel A) and 1.8 s (Channel E; medians of three, analysis on, one network round trip taken
  off). 12 to 20 s of video followed within a few seconds, so ffmpeg's input probe adds 0.2 s at most.
- **The analysis switch makes no real difference.** The 0.13 s on Channel E is about the polling's own error, and the
  proxy's first byte did not move either. The setting was put back afterwards.
- Do not read this against the 3.0 to 4.5 s measured on 0.8.18: that was timed from sending `start_buffer`, by polling
  the action.
- What the addon can still shorten is how late it notices the segment: since the same day it looks every 100 ms
  instead of 500 (`LiveColdStartSleepMs()`; `docs/CLOSED_ITEMS.md`, "A live cold start polls for the first segment every
  500 ms").

A third channel failed every start with ffmpeg's "Invalid data found when processing input": the proxy sent one
188-byte packet and closed, so its feed was down.

## A first packet with no timestamp (0.8.24)

*2026-12-25. Found while timing cold starts on Dispatcharr 0.35.1: about one Server-side start in five played a moment
and ended, on two channels, with "the timeshift buffer's ffmpeg has exited".*

**What the server sends.** Since 0.35.0 a new client's first bytes are cut to a keyframe. When that keyframe's first
packet does not carry the SPS and PPS, `inject_decoder_init()` (`apps/proxy/live_proxy/join_trim.py`) puts them in front, in
packets built by `build_parameter_set_packets()` (`ts_nal.py`), whose own docstring says "PES, no PTS". Read in the
`v0.35.1` source, and seen in a stream saved from the proxy: SPS and PPS in a PES packet without a timestamp, then the
keyframe with one.

**What ffmpeg does with it.** Its parser joins the two into one frame, which takes the first packet's timestamp, none.
Stream copy estimates a decode time for it but leaves the presentation time unset, and the MPEG-TS muxer refuses that on
a stream's first packet: "first pts and dts value must be set", "Error muxing a packet", exit. By then one video and one
audio packet are written, so the playlist lists one segment of about 0.15 s and the plugin reports the buffer as ended.
Both the `segment` and the `hls` muxer do this, so the plugin's fallback would not have helped. Only a join on a keyframe
is affected: stream copy skips the frames before the first keyframe, which is why the test puts the packet there.

**The fix.** `-bsf:v setts=...` (`_FIRST_VIDEO_TIMESTAMP_ARGS`) sets the first video packet's presentation time to its
decode time when it has none. That is ffmpeg's estimate, about the start of the input, so where the audio leads the video
the first frame is early by about that lead and shows as a still until the second; every later frame keeps its own time.
Tried on the saved stream with ffmpeg 6.1: `-fflags +genpts` and
`-max_error_rate 1` did not help; dropping the packet worked but throws away the keyframe; the next packet's time worked but
shows the frame out of order. With no video stream (radio) the option matches nothing: tested on 6.1, and read in 8.1 and
9.0's `ffmpeg_mux_init.c`, where filters are looked up per output stream.

**Why `-time_base:v 1:90000` goes with it.** On ffmpeg 6.1 any video bitstream filter, `null` included, makes the `segment`
and `hls` muxers round every video timestamp to the stream's declared frame period. The branch's review found it: healthy
generated streams came out 6 to 18 ms off their audio, and one with uneven frame spacing juddered. With the time base
given, all of them match the source exactly on both commands. The 8.1 and 9.0 source takes the input's time base for a
copied stream, so the option changes nothing there.

**Older ffmpeg, from the source only.** The expression compares with a number because `setts` in 4.4 has no `NOPTS`
constant (5.1 has). Before 4.4 there is no `setts` at all, and Server-side mode would not start.

**Measured on the same 0.35.1 server, two channels at once, the same script:**

| | Starts | Ended early |
| --- | --- | --- |
| 0.8.23 | 21 | 6 |
| 0.8.24, first version | 39 | 0 |
| 0.8.24, final command | 39 | 0 |

One of five further starts on the first version had the filled-in timestamp in its first segment; its first two segments decoded
without an error. The first version had no `-time_base` and used `NOPTS` in the expression. With the final command, one
start per channel was also compared with the same channel read straight from the proxy, packets matched by hash: 960 and
1,080 video packets, all 0.000 ms off the audio (the first version's timing was not measured there).

**In Kodi 21.3 (2026-12-25; Linux, the `Omega` port of this fix and of the 100 ms first-segment poll, the same server):** 22
opens in a row of the two channels, a second or two apart, and each was still playing when it was stopped. The same
script with 0.8.23 and addon 0.13.7 had one of 8 opens end as it started. A pause and a seek back behaved the same on both.
An open that finds its first segment within about 0.5 s is one Dispatcharr still had running from the open before (its
event log has no channel start for it), not a fault.

Not checked live: radio, and a server older than 0.35, which sends no such packet. The failed starts'
own `ffmpeg.log` was not read: the plugin removes it with the buffer.

## The plugin's moving parts

*(moved from `dispatcharr-plugin/timeshift_buffer/README.md`, which now keeps only the user-facing summary)*

`start_buffer` launches `ffmpeg` per channel against Dispatcharr's own live proxy, writing rolling `.ts` segments and a
playlist under `storage_path`, served by the plugin's own minimal HTTP server (bound to `http_port`) rather than Django's
`MEDIA_ROOT` route (unreachable because of a routing-order issue in Dispatcharr's own `urls.py`). `get_live_manifest`
returns the current segment list with a stable sequence number; the file server answers HTTP Range requests against
the segments, letting the addon treat the buffer as one growing, byte-seekable stream. Viewers are reference-counted --
the ffmpeg process stops as soon as the last one deregisters -- with a background reaper (leader-elected across worker
processes) as the backstop for viewers that vanish without deregistering (crash, network drop, force-quit), reaping
anything idle past `idle_timeout_seconds`.

Devices watching the same channel share one buffer process, and Dispatcharr opens a single upstream connection per
channel regardless of viewer count. That sharing doesn't extend to rewind depth: the addon trims what it exposes locally
to a small near-live-edge window on every fresh channel open, so a device can only rewind into what it has itself
watched since opening the channel, never another device's earlier viewing ("Concurrent viewers" above has why).

**Picking up a new copy of the plugin.** Redeploying (even through Dispatcharr's "overwrite" import) doesn't reliably
make every running worker use the new code: the plugin's file server and reaper are threads that keep running under the
code that started them. `POST /api/plugins/plugins/reload/` (reloads all plugins, no plugin key needed) re-imports it,
and since 0.6.7 the first `run()` of a new import stops the previous copy's threads ("A reloaded plugin stops what its
previous copy started" above); a per-plugin enable/disable toggle isn't enough. A Dispatcharr restart is the one step
that always works, which is why the plugin's README gives only that. On Dispatcharr 0.32.0 (checked live 2026-10-19)
neither an import nor `reload/` reaches every worker: each takes effect only in the worker process that served that
request, and the others keep the plugin instance they already had, old code and old threads included, until something
reloads there. A throwaway probe plugin that reported each worker's pid, its reaper threads and the version of the
module each thread came from found one worker still running, and leading with, the previous version's reaper about a
quarter of an hour after the import. Sending `reload/` as a burst of parallel requests (more than there are workers),
then one burst of parallel `run()` calls so each worker's new copy stops its predecessor's threads, reached every worker in that check; a restart is still the step that needs no checking.
