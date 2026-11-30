# Troubleshooting

What to check when something doesn't work. If your problem isn't here, switch on **Enable verbose debug logging** in the
addon's settings and Kodi's own **Settings > System > Logging > Enable debug logging**, reproduce it, and look in
`kodi.log` for lines that start with `pvr.dispatcharr-unofficial`. The addon's switch is in its **Advanced** category,
which the settings dialog shows only at the Advanced or Expert settings level (the level button in the dialog); most of
the extra lines it adds appear only while Kodi's own debug logging is on.

Each entry says what you see, why, and what to do. The long investigations behind them (how each cause was confirmed,
what was tried) are in [TROUBLESHOOTING_DETAIL.md](TROUBLESHOOTING_DETAIL.md).

| You see | Go to |
|---|---|
| A channel fails to start, then plays when you try again | [Slow channel starts](#a-channel-fails-to-start-then-plays-when-you-try-again) |
| A spinner for about 30 seconds, then the channel closes (Server-side mode) | [Server-side spinner](#server-side-live-tv-a-spinner-for-about-30-seconds-then-the-channel-closes) |
| Live TV freezes, then recovers or ends | [Stalls](#live-tv-freezes-for-a-while-then-recovers-or-ends) |
| The picture freezes after a channel switches to another stream, while playback keeps running | [Stream format change](#the-picture-freezes-after-a-channel-switches-streams-while-playback-keeps-running) |
| The guide is empty but channels play | [Empty guide](#the-guide-is-empty-but-channels-and-recordings-work) |
| The guide is empty or errors after moving a Kodi 21 profile to Kodi 22 | [Guide after upgrading](#the-guide-is-empty-or-errors-after-moving-a-kodi-21-profile-to-kodi-22) |
| A recording made on another device isn't listed, or recording playback fails with 401 | [More than one Kodi client](#known-limitations-with-more-than-one-kodi-client) |
| No Record button or Timers window, or "You do not have permission" when recording | [Permissions](#recording-is-refused-or-record-and-delete-are-missing) |
| Deleting a series timer fails with a notice that it was left in place | [Series timers](#kodi-wont-delete-a-series-timer) |
| Nothing works after install or reboot, every PVR call fails | [Kodi startup](#kodi-does-not-start-the-addon) |
| The project's repository lists only itself, with no PVR clients (32-bit CoreELEC) | [Repository on 32-bit CoreELEC](#the-repository-lists-only-itself-on-32-bit-coreelec-kodi-21) |
| Something odd in Kodi's own screens (guide grid, timers list, a recording's length) | [Kodi quirks](#known-kodi-core-quirks-confirmed-not-this-addons-bug) |

## A channel fails to start, then plays when you try again

**You see:** a playback error after about 20 seconds; pressing OK and opening the channel again plays it at once.
**Applies to:** **Live TV pause/rewind (timeshift)** set to Off or Local. (Server-side mode waits up to about 30 seconds for a slow channel itself.)

**Why:** Dispatcharr's proxy sends nothing until it has buffered its first data. Kodi opens the stream itself and gives up
after 20 seconds without a byte. The second try works because the channel is already running by then.

**What to do:**

1. **Update Dispatcharr to 0.33.0 or later** if the channel uses Dispatcharr's **FFmpeg** stream profile. Before
   0.33.0 that profile held back the start of a channel for ten seconds or more when its source carries a data track
   that sends nothing, which is enough to pass Kodi's 20 seconds.
2. **Check whether the channel's source is an HLS playlist with several quality levels** (its stream URL in Dispatcharr
   ends in `.m3u8`). Dispatcharr's default **FFmpeg** stream profile opens every quality level before it sends the first
   byte, so the delay grows with their number; the built-in **Streamlink** profile sends one quality (the highest)
   and starts much sooner (measurements in [TROUBLESHOOTING_DETAIL.md](TROUBLESHOOTING_DETAIL.md#stalls-or-slow-channel-starts-that-come-from-the-stream-itself)). To try it, change the channel's (or its stream's) stream profile from FFmpeg to Streamlink in
   Dispatcharr.
3. **Otherwise, or as well, give Kodi more patience.** In Kodi's `userdata` folder create or edit `advancedsettings.xml`:

   ```xml
   <advancedsettings>
     <network>
       <curllowspeedtime>60</curllowspeedtime>
     </network>
   </advancedsettings>
   ```

   then restart Kodi. This is a Kodi-wide setting (any stalled download now takes 60 seconds to give up), and the addon
   cannot set it for you.

## Server-side live TV: a spinner for about 30 seconds, then the channel closes

**Why:** the timeshift buffer plugin serves its video from its own port (the plugin's **Buffer server port** setting, default
**9192**), not from Dispatcharr's port. If Kodi can't reach that port, the buffer still starts on the server, but nothing
can be played. Since 0.13.0 the addon shows a notification naming the port.

**What to do:** publish that port from the Dispatcharr container (for Docker, `-p 9192:9192`, the same number on both
sides) and make sure the Kodi device can reach it. To check by hand from the Kodi device:
`curl -i http://<dispatcharr-host>:9192/` should get an HTTP answer (`404 Not Found` for that bare address is normal);
"connection refused" or a hang means it can't be reached.

## Live TV freezes for a while, then recovers or ends

- **Server-side mode:** if a channel's stream stops sending data without closing, Dispatcharr switches to the channel's
  next stream after about a minute (about 25 seconds since Dispatcharr 0.33.0). The addon waits up to 70 seconds for
  that, so the picture freezes and then resumes by itself. If the channel has no other stream, playback ends after about
  a minute. Stop works throughout.
- **Server-side mode, "This channel's timeshift buffer can't be read from Dispatcharr any more":** the server ended the
  channel's buffer, most often because it stopped hearing from Kodi for 30 seconds (the server was busy or unreachable
  while playback was paused). Playback ends with that message; play the channel again to start a new buffer.
- **Server-side mode, "Can't reach the Dispatcharr server, so this channel stopped":** Dispatcharr stopped answering
  for about 30 seconds (a restart, a network drop). Kodi usually shows its own "connection lost" message first. Play
  the channel again once the server is back. If the message names a port instead, see the section above.
- **Off and Local mode:** Kodi's own player decides how long to wait.
- **Stalls that come from the provider** (a CDN that pauses, a timestamp break) can't be repaired by a client. If the
  addon's log shows nothing wrong and another player stalls the same way, look at the server. Dispatcharr's plugin hub
  has plugins aimed at this (Reservoarr, Profilarr and Segmentarr for gaps and timestamp breaks; Audio Buffer Tuner for
  the proxy's start-up prebuffer). They are named here from their descriptions only: none has been tried with this
  addon, so this is a pointer, not a recommendation.

## The picture freezes after a channel switches streams, while playback keeps running

**You see:** live TV was playing, the channel's source had a moment of trouble, and since then the picture stays on one
frame while the time display keeps counting (in Server-side mode it may also jump back every few seconds).
**Applies to:** channels that have more than one stream in Dispatcharr, when those streams use different video formats
(for example one H.264 and one HEVC). Kodi 21 in every live mode; Kodi 22 in **Server-side** mode with a
`timeshift_buffer` plugin older than 0.8.18.

**Why:** when a channel's stream fails, Dispatcharr switches to the channel's next stream without stopping playback. If
the next stream's video format is different, Kodi 21's player goes on decoding it as the old format. In Server-side
mode, a timeshift buffer from before 0.8.18 also went on recording the old format, so no new picture came out; 0.8.18
restarts its recording at the switch.

**What to do:**

1. **On Kodi 22 with Server-side mode, update `timeshift_buffer` on the Dispatcharr server to 0.8.18 or later.** Off and
   Local mode already switch formats on Kodi 22.
   - If the Dispatcharr account Kodi uses has a stream limit, also turn on "ignore same-channel connections" in
     Dispatcharr's user limit settings. Without it, the buffer cannot reconnect beside its old connection and keeps
     recording the old format.
2. **On Kodi 21, give a channel backup streams in the same video format as its main stream** in Dispatcharr where you
   have the choice: Kodi 21's player cannot follow the change in any mode. With `timeshift_buffer` 0.8.18 in
   Server-side mode, use addon 0.13.4 or later, or the picture also holds for about 10 seconds after every switch.

## The guide is empty, but channels and recordings work

**You see:** `Dispatcharr returned HTTP 403 for /output/epg` in `kodi.log`, with login, channels, playback and recordings
all fine.

**Why:** the guide endpoint is the one Dispatcharr endpoint that, by default, only accepts local-network addresses
(127.0.0.0/8, 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16 and their IPv6 equivalents). A Kodi that reaches the server from
elsewhere is refused: a Tailscale or other CGNAT address, a remote Kodi, or a LAN where the configured host resolves to a
global IPv6 address.

**What to do:** in Dispatcharr, open Settings, then Network Access, then "M3U / EPG Endpoints", and add the Kodi device's
address or range.

## The guide is empty or errors after moving a Kodi 21 profile to Kodi 22

**You see:** after you start Kodi 22 on a profile that was used with Kodi 21, the guide is empty or shows errors while
channels and recordings work. `kodi.log` has `index idx_epg_idEpg_iStartTime already exists` once, and then
`no such column: sParentalRatingIcon` on every guide read.
**Applies to:** Kodi 22 only, and only a profile carried over from Kodi 21.

**Why:** Kodi 22 copies the Kodi 21 guide database to a new file and then fails to upgrade the copy. That is Kodi's own
upgrade path; the addon is not involved, and a fresh Kodi 22 profile does not do it.

**What to do:** quit Kodi, delete the two guide databases in Kodi's `userdata/Database` folder (`Epg16.db` and
`Epg22.db`; the file names may differ slightly), and start Kodi again. Kodi rebuilds the guide from the addon. On a very
large channel list or a slow device the rebuild can take a long while.

## Known limitations with more than one Kodi client

These are not bugs; they come from running several separate Kodi installs against one Dispatcharr server.

- **A recording made on one device doesn't appear on another straight away.** Each install polls on its own schedule.
  The wait is at most the **Recordings/timers refresh interval** (5 minutes by default). Switching on **Enable real-time
  recording/timer updates (experimental)** makes most changes show up at once.
- **Resume position doesn't carry between devices.** Kodi keeps it in each install's own database. Kodi has a hook for
  server-side resume positions; this addon doesn't use it yet.
- **Recording playback failing with `HTTP 401` after another install started.** Dispatcharr keeps one API key per
  account. The addon adopts the account's existing key instead of replacing it, and retries once with a fresh one after a
  401, so this normally heals itself. If it still happens, check that the installs use the same account and are up to
  date.

## Kodi does not start the addon

- **Two PVR clients enabled at once.** If an older copy of this addon (`pvr.dispatcharr` or `pvr.dispatcharrai`) is still
  enabled next to `pvr.dispatcharr-unofficial`, Kodi's PVR manager can get stuck: every `PVR.*` call fails and the new
  addon logs nothing. Disable the old addon; the new one starts within seconds.
- **After a cold Kodi reboot, nothing works and the addon logs nothing.** Seen on CoreELEC hardware. In Kodi, disable the
  addon and enable it again a few seconds later; a plain restart doesn't reliably help.

## The repository lists only itself on 32-bit CoreELEC (Kodi 21)

On CoreELEC 21's 32-bit `arm` images, such as Amlogic-ng, opening **Dispatcharr PVR Client (Unofficial) Repository**
under **Install from repository** shows only the repository addon, with no **PVR clients** category. Kodi refreshes the
repository without an error, and its log shows it reading the addon's entry.

- **Why.** Kodi 21 lists a repository's addon only for the platforms its own build accepts. These images run 64-bit
  ARM processors in 32-bit mode, which Kodi 21 has no platform name for, so it accepts only entries meant for every
  Linux. The repository can't publish the CoreELEC build that way: Kodi installs the highest version it is offered, so
  every Linux PC on Kodi 21 would be given the CoreELEC build too. CoreELEC's 64-bit (`aarch64`) images, which the Kodi
  22 builds are for, aren't affected.
- **What to do.** Download `addon-pvr.dispatcharr-unofficial-<version>-coreelec-armv7.zip` from the newest `-Omega`
  release and install it with **Add-ons -> Install from zip file**. Kodi doesn't update an addon installed from a zip, so
  install each new release the same way.

## Recording is refused, or Record and Delete are missing

**You see:** no Record button, no Timers window and no Delete or Rename on recordings, from an account that can log in,
browse and play. (Before 0.12.0 the addon offered them anyway, and each failed with "You do not have permission to
perform this action".)

**Why:** Dispatcharr lets only an admin, or a standard account whose DVR access is `manage`, create or change recordings
and timers; a standard account is view-only unless an admin sets it. The addon reads the account's DVR access and hides
what it can't do. This is a Dispatcharr permission, not an addon bug.

**What to do:** an admin sets the account's DVR access to `manage` in Dispatcharr's user settings.

## Kodi won't delete a series timer

**You see:** deleting a series timer (a series rule) from Kodi fails, with a notice that it was left in place.

**Why:** Dispatcharr's own delete would remove more than that one rule, from Kodi or from its own interface, so the
addon refuses it:

- **A rule with no title** (empty name in Kodi; made in Dispatcharr with only a description filter): Dispatcharr deletes
  it together with every upcoming recording on its channel. Its own Remove button also deletes every other series rule
  on that channel.
- **Two rules for the same show and channel** (one made with Dispatcharr's guide button, one from Kodi): Dispatcharr can
  only delete them together.

**What to do:** for a rule with no title, open it in Dispatcharr's series rules and change its description to something
no programme will match; the rule then records nothing. For two rules, delete both in Dispatcharr and record the series
again from the one place you want to keep it.

## Known Kodi-core quirks (confirmed not this addon's bug)

None of these can be fixed from the addon; each was traced to Kodi's own code.

- **A completed recording shows a wrong, too-short length in the list.** Kodi remembers the length it measured if the
  recording was played while it was still being written, and prefers it over the addon's correct value, including after a
  restart. Playback itself is unaffected.
- **The guide grid jumps to an odd time of day after switching channel groups a few times.** Kodi tries to keep your
  selection across the switch and sometimes lands on a stale position. Paging a day forward and back, or reopening the
  Guide window, re-centres it.
- **A timer you edit keeps its old title in the open Timers window.** The change is saved; leave the window and re-enter
  it to see it.
- **Recording a programme that overlaps an existing timer on the same channel fails** with "The PVR backend does not
  allow to record this event." Kodi refuses it before the addon is called, even for a couple of minutes of overlap.
- **A channel group that has lost all its channels stays in Kodi as an empty group,** even after a restart. Kodi never
  removes a group a client stops reporting. Delete it in Kodi's group manager.
- **On Kodi 22, the "Skipped commercial" pop-up shows a wrong number** (such as "39:50" for a break that ends at 1:43) when a
  recording starts inside a commercial break at 0:00. The skip itself lands in the right place. Kodi 22 builds that one
  pop-up from the break's end in milliseconds but reads it as seconds. Kodi 21 shows no pop-up there, and the pop-ups for
  breaks skipped later in the recording are correct. To hide them, set
  `<edl><displaycommbreaknotifications>false</displaycommbreaknotifications></edl>` in `advancedsettings.xml`.
