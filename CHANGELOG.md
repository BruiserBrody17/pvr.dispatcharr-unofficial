# Changelog

User-facing summary of what changed release to release. For the *why*
behind any of these -- root causes, investigations, things tried and
reverted -- see the `docs/` directory (start at
[docs/API_NOTES.md](docs/API_NOTES.md)); this file only covers what's
different, not the story behind it.

Versions before `0.2.0` aren't itemized here -- that was this project's
initial scaffold and buildout, before it had any tagged releases to
compare against.

## [0.14.12] - 2026-12-26

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.11`; it also runs on Kodi
22.0 RC2. Kodi 21 users want `0.13.12` (tag `0.13.12-Omega`), which has the same changes. It bundles `timeshift_buffer`
`0.8.25` and `recording_edl` `0.2.6`, the same as `0.14.11`, so neither needs redeploying if you have them. It carries the
same eight downloads as `0.14.11`.

**Before you update:** the resume points and watched marks your recordings have now disappear once with this version,
because the addon starts keeping them itself (below) and cannot read the ones Kodi stored. The last-played time and the
audio, subtitle and zoom settings Kodi remembers for a recording are reset too, and a Kodi favourite that points at a
recording has to be added again. All of these except the resume points and watched marks are lost again whenever a
recording or its channel is renamed.

### Changed

- A recording now shows the name of the channel it was made on. Kodi showed the provider's name there.

### Fixed

- A recording keeps its resume point and watched mark when it is renamed or when Dispatcharr fills in its title later.
  They used to be gone after the next Kodi restart. They are still kept separately on each device.
- An empty channel or group list right when Kodi starts, for example while Dispatcharr is being restored, no longer
  removes all your channels or groups along with their settings. Kodi keeps the ones it has while the addon asks again a
  minute later, and they go only if the list is still empty then.
- When Dispatcharr's channel list stays empty for longer, the addon now asks again every five minutes, and the channels
  come back with their TV guide. Without realtime updates that could take hours.

## [0.14.11] - 2026-12-25

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.10`; it also runs on Kodi
22.0 RC2. Kodi 21 users want `0.13.11` (tag `0.13.11-Omega`), which has the same changes. It bundles `timeshift_buffer`
`0.8.25` (below), which needs redeploying to Dispatcharr followed by a Dispatcharr restart, and an unchanged
`recording_edl` `0.2.6`. It carries the same eight downloads as `0.14.10`.

The macOS library was signed again after it was built, because the release check mistook a checksum in its first
signature for a file path. Its code is unchanged.

### Fixed

- If Dispatcharr briefly answers with an empty channel or group list, for example while it is being restored, Kodi no
  longer removes all your channels or groups along with their settings. The addon keeps what it has, asks again a minute
  later and takes an empty list only if it is still empty then. A list that is empty right when Kodi starts is still
  taken as it is.
- After a Kodi start, the TV guide no longer stays on its old version for up to two hours when the new one loaded very
  quickly.
- A recording padding you change while Dispatcharr can't save it is now retried over about half an hour. If Dispatcharr
  went down just after refreshing its guide, the addon gave up after a few minutes and dropped the change.

## `timeshift_buffer` [0.8.25] - 2026-12-25

Plugin only. **Requires redeploying the updated plugin to Dispatcharr, then restarting Dispatcharr.** Works with every
addon release.

### Security

- Someone who gets hold of a running buffer's address, token included, can no longer add viewers of their own to it, which
  kept the buffer and its provider connection going after everyone had stopped watching. They still can if a viewer
  disappeared without stopping (Kodi crashed or lost power).

### Fixed

- When Dispatcharr refuses a channel because your Dispatcharr user is at its own stream limit, the error says so instead
  of blaming the provider.
- On an install with separate web and Celery containers, disabling or deleting the plugin now also ends buffers that were
  started before **Storage path** was changed.
- A storage folder that can't be read no longer fills Dispatcharr's log with the same error many times a second.
- A channel stopped at just the wrong moment no longer logs an error about its missing playlist.

## [0.14.10] - 2026-12-25

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.9`; it also runs on Kodi
22.0 RC2. Kodi 21 users want `0.13.10` (tag `0.13.10-Omega`), which has the same changes. It bundles `timeshift_buffer`
`0.8.24` (below), which needs redeploying to Dispatcharr followed by a Dispatcharr restart, and an unchanged
`recording_edl` `0.2.6`. It carries the same eight downloads as `0.14.9`.

### Changed

- With **Live TV pause/rewind** on Server-side, a channel starts about 0.2 seconds sooner on average. This
  needs `timeshift_buffer` `0.8.19` or later on the server.

## `timeshift_buffer` [0.8.24] - 2026-12-25

Plugin only. **Requires redeploying the updated plugin to Dispatcharr, then restarting Dispatcharr.** Works with every
addon release.

### Fixed

- With Dispatcharr 0.35, a channel in Server-side mode no longer stops as soon as it starts. It happened now and then,
  about one start in five in testing.

### Changed

- Server-side mode now needs ffmpeg 4.4 or newer on the Dispatcharr server. Dispatcharr's own Docker image has a newer
  one.

## [0.14.9] - 2026-12-24

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.8`; it also runs on Kodi
22.0 RC2. Kodi 21 users want `0.13.9` (tag `0.13.9-Omega`), which has the same changes. It bundles `timeshift_buffer`
`0.8.23` (below), which needs redeploying to Dispatcharr followed by a Dispatcharr restart, and an unchanged
`recording_edl` `0.2.6`. It carries the same eight downloads as `0.14.8`.

### Fixed

- Stopping a recording that is still being made now saves a resume point, so it can be continued where you left off.
  Stopping close to its live end saves none, as with a finished recording.
- With real-time updates on, a guide refreshed in Dispatcharr reaches Kodi one to two minutes later instead of about six,
  or up to about six if Kodi had just loaded the guide.
- The guide shows a programme's own categories again when one of them matches a Kodi genre; it used to show only Kodi's
  name for that genre. The colours in the guide stay.

### Changed

- Loading the guide needs about 30% less memory at its peak and keeps less afterwards, which matters most for a large
  guide on a small box.
- After fetching the guide, the addon has Kodi update only the channels whose guide changed, and all of them about
  every 12 hours. It used to be every channel after every fetch, which kept slow devices busy for nothing.

## `timeshift_buffer` [0.8.23] - 2026-12-24

Plugin only. **Requires redeploying the updated plugin to Dispatcharr, then restarting Dispatcharr.** Works with every
addon release.

### Fixed

- When the plugin restarts a channel's buffer (after a stream switch, for example) and Dispatcharr's Redis fails at that
  moment, a new ffmpeg the plugin could not record is stopped. It used to run on unnoticed, holding a provider
  connection, until the buffer's files were removed.
- Disabling or deleting the plugin with a channel playing now ends its buffer on a modular install too (Dispatcharr's web
  and Celery services in separate containers), within about 20 seconds. The buffer's ffmpeg used to run on, holding the
  provider connection and filling the disk, until the plugin was enabled again or the Celery container restarted.

### Changed

- Stopping the last viewer's channel no longer waits until the buffer's files are deleted, so the next channel opens
  sooner after a long session (on Dispatcharr 0.34 or later). The files are deleted in the background.

## [0.14.8] - 2026-12-23

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.7`; it also runs on Kodi
22.0 RC2. Kodi 21 users want `0.13.8` (tag `0.13.8-Omega`), which has the same changes. It bundles `timeshift_buffer`
`0.8.22` and `recording_edl` `0.2.6` (below), which both need redeploying to Dispatcharr (restart Dispatcharr after
updating `timeshift_buffer`). It carries the same eight downloads as `0.14.7`.

### Fixed

- Linux: the x86_64 download no longer needs a libcurl detail only Debian-based systems have. Where libcurl lacked it,
  as on LibreELEC 13, Kodi refused the addon with "Unknown error" and the log said `version 'CURL_OPENSSL_4' not found`
  (GitHub issue #4). It still needs glibc 2.38 or newer.
- A new install, a second Kodi device or a reinstall that removed the addon's data no longer tags the account's existing
  recurring rules with `[Kodi]` and keeps extending them: rules made in Dispatcharr's web UI are left alone, as the
  README says. That one-time tagging was meant for upgrades from 0.11.0 or earlier; such an install adds the tag by hand
  to a rule it wants kept going.
- An account whose level Dispatcharr answers with something other than a number no longer gets the "isn't an admin"
  warning in Server-side mode; the level is treated as unknown.
- A programme's first-aired date written as a full date and time (`20240105060000`), as Dispatcharr's guide export is
  expected to write some dates after 0.34.1, is read as that date; Kodi showed a wrong month and day.
- Kodi reminders set from the guide no longer disappear within seconds on about half of all channels.
- With **Verify SSL certificate** off, live TV in Off and Local mode, catch-up and artwork from Dispatcharr accept a
  self-signed certificate too, as long as it names the address entered as **Host**.
- An answer from Dispatcharr with unreadable channel or recording ids no longer makes Kodi delete the real channels and
  their settings, or drop timers.
- A time zone picked by hand for recurring timers is no longer reset at every start when Dispatcharr's own zone isn't in
  the list.
- Adding a timer no longer blocks Kodi for 30 seconds or more when Dispatcharr is slow to answer a lookup the timer can
  do without.
- An empty guide from Dispatcharr, as while it rebuilds its own, no longer replaces the one already loaded.
- Two series rules saved close together both get their recordings right away, also when Dispatcharr is still busy with
  the first.
- When the recordings or timers can't be fetched, the addon waits 10 seconds before asking again instead of asking on
  every call, which could block Kodi for several timeouts in a row.
- A **Host** entered as a whole address (`http://name:9191/`), with a port or with a space around it now works. A port
  typed there is used instead of **Port**, and `https://` turns HTTPS on.
- With no username set, the addon says so instead of sending Dispatcharr a login that can only fail.
- A recording no longer stops when the account's API key was regenerated while it was paused or playing: the addon waits
  a few seconds for the new key, also when its first request for it fails.
- Changing the recording padding can no longer write a cut-down copy of Dispatcharr's DVR settings back when the settings
  could not be read whole and the login had to be renewed for that same request.

### Changed

- `kodi.log` says what each guide load brought (programmes, and how many channels have a guide), and names channel
  numbers used by more than one channel, which get no guide.
- Shorter help text for several settings (guide refresh interval, recordings refresh, the realtime-updates option and
  recording padding). The HTTPS setting's help now says to set Port to the HTTPS port too (usually 443).
- The "Can't reach Dispatcharr's timeshift file server" notification names the plugin's **Buffer server port** setting
  as Dispatcharr shows it.
- The catch-up option that routes playback through inputstream.ffmpegdirect is now labelled "Catch-up through
  inputstream.ffmpegdirect (experimental)": the old label promised better seeking, which its own help says it doesn't
  give.
- The **Verify SSL certificate** help says the certificate must still name the address entered as **Host**, and that with
  it off the provider's certificate isn't checked either for channels Dispatcharr redirects to the provider.
- Saving a recurring timer shows a notice when the addon doesn't know the clock rules of Dispatcharr's time zone and no
  manual offset is set, since the timer may then record at the wrong time.

## `timeshift_buffer` [0.8.22] - 2026-12-23

Plugin only. **Requires redeploying the updated plugin to Dispatcharr, then restarting Dispatcharr.** Works with every
addon release.

### Changed

- Shorter, plainer help text for every setting and action on the plugin's page in Dispatcharr.
- Dispatcharr's log now says why a buffer failed, and when a buffer ends. Stream addresses in it are cut to the host.
- Where Dispatcharr's own setting for how far behind live a new client starts can't be read, the plugin assumes 6 seconds,
  Dispatcharr 0.35's default, instead of 5.
- The "stream was refused with HTTP 403" message names Dispatcharr's **Stream Endpoints** setting, as Dispatcharr 0.34
  calls it.
- The README's install steps follow Dispatcharr 0.34's **Plugins -> My Plugins** page (older Dispatcharr: **Import**).
- The README says how to update: upload the new zip and replace the installed one; deleting it first resets its
  settings.

### Fixed

- Actions called with malformed parameters (`params` that isn't an object, a `username` or `client_ip` that isn't a
  string, an `access_token` that can't be encoded) answer with an ordinary error, or start the buffer anonymously,
  instead of failing with a server-log traceback. The addon never sends such values.
- A damaged buffer state, `earlier.json`, owner file or playlist costs only its own value, as intended, instead of an
  error out of the reaper or the manifest.

## `recording_edl` [0.2.6] - 2026-12-23

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.** Works with every addon release.

### Changed

- Shorter, plainer descriptions for the plugin's actions in Dispatcharr.
- The README's install steps follow Dispatcharr 0.34, and it now says markers need Dispatcharr's **Enable Comskip** on
  with **Comskip mode** set to **Mark**.
- The README says how to update: upload the new zip and replace the installed one; deleting it first resets its
  settings.

### Fixed

- `get_edl` called with `params` that isn't an object, or with a `recording_id` of infinity, answers with an ordinary
  error instead of failing with a server-log traceback. The addon never sends such values.
- **Delete Orphaned DVR HLS Directories** no longer deletes a library folder that is only named like one of
  Dispatcharr's staging folders (a programme titled `.dvr_999999_hls`), with the finished recordings in it. Such a folder
  is now listed as `unrecognized` and left alone.

## [0.14.7] - 2026-12-01

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.6`; it also runs on Kodi
22.0 RC2. Kodi 21 users want `0.13.7` (tag `0.13.7-Omega`), which has the same changes apart from the Kodi 22
shutdown fix below. It bundles `timeshift_buffer` `0.8.21` and `recording_edl` `0.2.5` (below), which both need
redeploying to Dispatcharr (restart Dispatcharr after updating `timeshift_buffer`). It carries the same eight downloads as `0.14.6`.

### Fixed

- Kodi 22: a settings save made while the addon was starting up could make the addon change a setting while Kodi was
  shutting it down (Kodi exiting, or the addon being disabled or updated). That is the same kind of write that crashed
  Kodi 22 on a change of server address. The addon now leaves it alone once it is being shut down.
- A server answer nested very deeply, from a misbehaving server or anything sitting between Kodi and a plain-HTTP
  server, no longer crashes Kodi when the addon connects. The too-deep part is left out, and the addon then refuses to
  write the DVR padding back over a server setting it could not read whole.
- A server answer or TV guide made of a huge number of tiny entries is refused before it can use up the device's memory.
  Real answers and guides up to the existing size limits still load.
- When Dispatcharr refuses the addon's API key and no working one can be had (for example, the account was deactivated),
  the addon stops resending that key for a minute. Before, it resent it many times a second, which tripped Dispatcharr's
  failed-key limit and locked out every other Kodi box at the same address for a minute.
- A recording no longer stops playing when Dispatcharr's failed-key limit is briefly in effect. The read waits for the
  limit to lift, as it does for a short server outage. Opening a recording while the limit is in effect now says so,
  instead of showing a generic error.
- A Dispatcharr account with the Streamer role, which can't read the channel list, now shows as "access denied" in Kodi
  with a notification saying so, instead of looking connected with no channels.
- An account deleted on the server and created again under the same name now logs back in. Before, the addon kept
  retrying its old session until Kodi was restarted.

### Changed

- The TV guide takes up to about a third less memory once loaded, depending on how many programmes carry artwork and
  credits, and less while it loads, which matters most for a large guide on a device with little memory.
- With `timeshift_buffer` 0.8.19 or later, Server-side timeshift uses less of the Kodi device's processor while a
  channel plays or is paused: the buffer's list of segments, fetched a few times a second, is no longer read again when
  it has not changed since the last time. Opening a Server-side channel also makes one request fewer to the timeshift
  file server.
- With `timeshift_buffer` 0.8.21 or later, Server-side timeshift uses much less network traffic between the Kodi device
  and the server while a channel plays or is paused: when the buffer's list of segments has not changed since the last
  time, the server now answers with a short "unchanged" reply instead of sending the whole list again. A full buffer
  (default settings) takes about 0.6 Mbit/s per viewer this way, against about 6.4 with the plugin's previous release,
  0.8.20. That matters most on Wi-Fi or over a slow link.

## `recording_edl` [0.2.5] - 2026-12-01

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- "Scrub Orphaned EDL/Logo Files" no longer scrubs `/data/recordings`, or `/data` around it, when the folder is also
  mounted somewhere else (a bind mount) and a DVR path template points there under that other name. A template folder
  that is the recordings folder, a folder above it or one of its dot-prefixed folders is skipped with an error. One
  further up is scrubbed without going into them, and the scrub reports and logs that it skipped them each time it
  runs. A network share mounted twice is caught only when the system reports both mounts as the same folder.
- The same scrub no longer goes into Dispatcharr's own folders beside `/data/recordings` (`/data/db`, `/data/plugins`,
  `/data/backups` and the others the Dispatcharr image creates, and `timeshift_buffer`'s `/data/timeshift`) when a DVR
  path template points inside one, or at one of them mounted somewhere else (a bind mount). Before, their empty folders
  were removed, which in the all-in-one image included some of the database's own. Such a template is skipped with an
  error; one further up is scrubbed without going into them, and the scrub reports and logs that it skipped them each
  time it runs.

## `timeshift_buffer` [0.8.21] - 2026-12-01

Plugin only. **Requires redeploying the updated plugin to Dispatcharr, then restarting Dispatcharr.** Works with every
addon release.

### Changed

- The manifest the addon polls in Server-side mode is about 40% smaller (two unused fields per segment are gone, and
  the JSON is compact) and quicker for the plugin to send: about 150 KB instead of 260 KB for a full hour's buffer at
  the default settings.
- With several channels buffering at once on slow storage, one channel starting or catching up no longer holds up the
  others' manifests.
- When the manifest has not changed since a client last fetched it, the plugin now answers with a short "unchanged"
  reply instead of sending it again, for an addon that asks that way (`0.14.7` and `0.13.7` or later). Older addons get
  the whole manifest as before.

## [0.14.6] - 2026-11-29

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.5`; it also runs on Kodi
22.0 RC2. Kodi 21 users want `0.13.6` (tag `0.13.6-Omega`), which has the same changes apart from the Kodi 22 crash
fix below. It bundles `timeshift_buffer` `0.8.20` and `recording_edl` `0.2.4` (below), which both need redeploying to
Dispatcharr (restart Dispatcharr after updating `timeshift_buffer`). It carries the same eight downloads as `0.14.5`.

### Changed

- The addon makes four fewer requests to the server when it starts, and the recordings and timers refresh one fewer
  each time it runs.
- Loading the TV guide needs less memory (about one guide's size less at its peak, which matters for a large guide on
  a 32-bit device), and replacing a large guide no longer holds up a channel change or the guide screen for the
  moment it took to free the old one (up to a few hundred milliseconds for a very large guide).
- Watching a recording that is still in progress from well behind its live end asks the server for the recording's
  progress every 5 seconds instead of twice a second. Near the live end, and just after a seek, nothing changes; far
  behind, the total length Kodi shows can lag by a few seconds.

### Fixed

- The **Dispatcharr API key** setting is now masked like the password.
- A TV guide programme's picture is shown only when the guide gives a web (`http` or `https`) address for it. Anything
  else, such as a network share or a local file path, is ignored, so a guide source can no longer make Kodi connect to
  a computer or service of its choosing just by being shown.
- Kodi 22 no longer crashes when you change the Dispatcharr server's address or port in the addon's settings and Kodi
  restarts the addon.
- Opening a recording that is still in progress no longer hangs for minutes when the server stops answering partway
  through the open (a Wi-Fi drop, a busy or sleeping server), and a slow server no longer makes the open take longer
  the further the recording has got. It now gives up, or starts playing, within about a minute and a half at the
  default 30-second timeout. Before, the wait grew with the recording: about half an hour for one an hour in.
- With the `recording_edl` plugin installed, opening a finished recording while Dispatcharr 0.34 is busy no longer
  shows a spinner for the whole connection timeout (30 seconds by default) before it plays. The recording now starts
  after about 5 seconds at most, without its commercial markers that time; a server that is not busy answers in well
  under a second, as before.
- A change to **Recording padding: start early** or **stop late** is no longer lost when it is saved while the addon
  is still starting, or saved together with a setting that restarts the addon (the server, the account or its
  password). A padding change saved together with a change of server used to be written to the server being left. It
  now goes to the new one once the addon has restarted.
- A series rule in **Contains** or **Whole words** mode whose title has an unclosed `(`, or a quoted phrase next to other
  words (`"late news" tonight`), now groups recordings the way Dispatcharr 0.34 schedules them.
- The settings help is corrected in three places. **Live TV pause/rewind (timeshift)**: a Server-side buffer is one
  per channel, not per account. **Enable verbose debug logging**: it adds diagnostic lines, not full request details.
  **Enable real-time recording/timer updates**: saving it restarts the addon, not Kodi. The README now says the same
  about the connection settings, and lists the API key among them. The troubleshooting guide now says to turn on
  Kodi's own debug logging too, and that the addon's switch shows only at the Advanced settings level.
- The README says correctly why a Dispatcharr account with the Streamer role cannot be used: on Dispatcharr 0.34 it
  logs in, but the server refuses it the channel list, so Kodi shows no channels.

## `timeshift_buffer` [0.8.20] - 2026-11-29

Plugin only. **Requires redeploying the updated plugin to Dispatcharr, then restarting Dispatcharr.**

### Changed

- Answering the addon's buffer checks during Server-side playback takes much less of the server's time: a few
  milliseconds less per check at the default buffer length, and over ten at the longest. The addon checks two or three
  times a second while you watch near live. The plugin uses up to about 1 MB more memory per watched channel in each
  of Dispatcharr's worker processes at the defaults, and about 3 MB more at the longest buffer.
- Each of those checks and each read of the buffer makes fewer trips to Dispatcharr's Redis: three instead of seven
  per check, and two instead of four per read.

### Fixed

- A channel started in Server-side mode at the moment the plugin was being disabled or deleted could keep recording to
  disk, without limit, until Dispatcharr restarted. It is now stopped.
- A change to the plugin's **Idle timeout (seconds)**, **Buffer storage path** or **Buffer server port** setting now
  reaches all of Dispatcharr's worker processes within about 15 seconds of the next channel start or stop. Before, some
  of them could keep the old value for hours, so an idle buffer was stopped on the old timeout, and after a storage path
  change some reads of a buffer failed. Changing the storage path or port still ends Server-side playback that is in
  progress; open the channel again.
- The README's disk-use section says correctly that the plugin, not `ffmpeg`, deletes old segments.
- A malformed request to the plugin's buffer server (an address in it that it cannot parse) is now answered with an
  error instead of being dropped with a traceback in Dispatcharr's log.
- The README lists the **Heartbeat** action and names Dispatcharr's **Stream Endpoints** network-access setting
  correctly. The help for **Buffer server port** and **Segment length (seconds)** on the Plugins page is shorter.
- A request to the plugin's buffer server for a file name too long for the disk is now answered "not found" instead of
  being dropped with a traceback in Dispatcharr's log.
- If Dispatcharr's Redis fails at the moment a Server-side buffer starts, the `ffmpeg` it just started is now stopped.
  Before, it could keep running unseen, holding its connection to the channel, for up to five minutes.
- A stream switch during Server-side playback no longer leaves an idle database connection open each time.

## `recording_edl` [0.2.4] - 2026-11-29

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Changed

- "Scrub Orphaned EDL/Logo Files" is much faster on a large recordings folder: a fraction of a second for a few
  thousand recordings on a local disk, where it took minutes (about 8 for 3,000), and from Dispatcharr 0.34 held up
  Dispatcharr's other background tasks while it ran. It decides what to remove the same way as before.

### Fixed

- The description of "List DVR HLS Staging Directories" on the Plugins page now says it also looks in every library a
  DVR path template points at, as it has since `0.2.1`.
- "Scrub Orphaned EDL/Logo Files" no longer follows a symbolic link anywhere: a DVR path template folder reached
  through one (the folder itself a link, or a link in the path above it, `/data/recordings` included) is skipped with
  an error naming the real folder, so point the template at that folder instead. Inside a folder it scrubs, it removes only in the folders it
  checked, even if one is moved or replaced while it runs. A link to an empty folder is no longer reported as an
  error.
- Commercial markers are read only from the recording's own `.edl` file (the recording's name with `.edl` in place of
  its extension, the name comskip writes). A recording whose stored EDL name points anywhere else shows no markers.
  File names in this plugin's log lines are quoted.

## [0.14.5] - 2026-11-21

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.4`; it also runs on Kodi
22.0 RC2. Kodi 21 users want `0.13.5` (tag `0.13.5-Omega`), which has the same changes. It bundles `timeshift_buffer`
`0.8.19` (below), which needs redeploying to Dispatcharr, and `recording_edl` `0.2.3` as it was in `0.14.4`. It carries
the same eight downloads as `0.14.4`.

### Changed

- Server-side mode with `timeshift_buffer` 0.8.19: while a channel plays or is paused, the addon reads its buffer from
  the plugin's own file server instead of sending Dispatcharr a plugin request several times a second. Dispatcharr
  0.34 loses a little with every plugin request and stops running them all after a few thousand, until it is
  restarted; one viewer used to get there in about a quarter of an hour. The wait for a newly started channel's
  first picture uses the file server too, so only starting and stopping a channel still go through Dispatcharr, plus
  a short spell after the file server fails to answer. With an older plugin nothing changes.

### Fixed

- Server-side timeshift keeps playing while Dispatcharr 0.34.0 is busy with other work, such as matching guide data to
  many channels at once. Before, a paused channel's buffer was ended after about 30 seconds, so playback stopped on
  resume, and a channel watched live could stop after a few seconds.
- Server-side timeshift reads the timeshift plugin's "not ready yet", "try again" and "buffer replaced" answers
  correctly on Dispatcharr 0.34.0, which reports them as server errors. Before, the addon gave up on channels slow to
  start, did not wait when the same channel was still starting or stopping elsewhere, and ended a buffer that was gone
  without saying why.
- Settings saved while the addon is still starting (for example, correcting the server address while it waits on the
  wrong one) are no longer ignored until the next save or a Kodi restart. Kodi applies them, or asks to restart the
  addon, once it has finished starting it.
- Editing or deleting a series rule in Kodi can no longer act on a different rule. In rare cases two rules shared one
  timer in Kodi; the addon now refuses to change either and asks you to do it in Dispatcharr.
- After changing the server address in the settings, Kodi's connection notices and PVR information screen name the
  server the addon is still connected to until it restarts, not the new address.
- A small internal list of recording titles no longer grows for as long as Kodi runs.
- Playing an aired programme again a few seconds after stopping it no longer fails. Between about 7 and 30 s after
  the first Play, the replay was handed a catch-up session Dispatcharr had already ended.
- Stopping playback, or starting a catch-up programme, while the addon is signing in to Dispatcharr again in the
  background now waits at most about 5 s for that sign-in. Against a server that had stopped answering, the wait could
  last the whole connection timeout (30 s by default).

## `timeshift_buffer` [0.8.19] - 2026-11-21

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up, before playing anything in Server-side mode: until then an older
worker can leave a new buffer's old segments on disk.

### Changed

- **The buffer server also answers a buffer's manifest** (`/<channel>/manifest.json`, with the buffer's token, on the
  same port as its segments), so the addon can follow a playing channel without a Dispatcharr plugin request, each of
  which costs Dispatcharr 0.34 server resources it does not give back until a restart. Starting a buffer names it
  too, so the addon also waits for a new channel's first picture there.
- **DVB subtitles and teletext in Server-side mode.** A channel's subtitle and teletext streams are now kept in the
  buffer, so Kodi offers its DVB subtitles in the subtitle menu and its teletext in the teletext viewer, as in Off
  mode. Before, Server-side mode left them out. A channel whose video ffmpeg cannot size at the start (a video stream
  that is listed but never sent, or rarely a start long before the next full picture) is buffered as before, with one
  audio track and no subtitles.

### Fixed

- **Disabling or deleting the plugin now stops it in every Dispatcharr worker** within about 20 s. Before, only one
  worker stopped, and the others kept the plugin's file-server port open and its background cleanup running until
  Dispatcharr restarted.
- **One buffer the background cleanup fails on no longer holds up the others.** Before, an error on one buffer ended
  that cleanup round, so the buffers after it went without their idle check and old-segment cleanup while the error
  lasted.
- **Stopping the last viewer during a stream switch** now stops the buffer. If the switch restarted ffmpeg at that
  moment, the new ffmpeg kept running, with its provider connection, until the idle timeout ended it.
- **A Kodi 21 viewer whose connection dropped for a while** no longer gets the picture held on stream switches
  meant only for Kodi 22, after another device opened the same channel in the meantime.
- **Buffers start on a modular Dispatcharr 0.34 install** (separate web and Celery containers, Dispatcharr's default
  `docker-compose.yml`). With **Internal base URL** left at its default, the plugin now reaches Dispatcharr at the
  address Dispatcharr's own recordings use, usually `http://web:9191`, when nothing answers on loopback; before,
  every start failed. A start that cannot
  connect is now reported as such instead of as a provider stream limit. The README has a new section on modular
  installs: the Buffer server port has to be published on the Celery container.
- **Buffers start on an all-in-one install whose `DISPATCHARR_PORT` is not 9191.** With **Internal base URL** left at
  its default, the plugin now uses that port; before, every start failed until the setting was changed by hand.

## [0.14.4] - 2026-11-14

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.3`; Kodi 21 users want
`0.13.4` (tag `0.13.4-Omega`), which has the same fixes less the first, which is Kodi 22's own. It bundles
`timeshift_buffer` `0.8.18` (below), which needs redeploying to Dispatcharr for its fixes, and `recording_edl` `0.2.3` as
it was in `0.14.3`. It carries the same eight downloads as `0.14.3`.

### Changed

- Server-side mode: the addon now tells `timeshift_buffer` which Kodi version it runs in, so that on Kodi 21, after a
  channel switches to a backup stream, the plugin from 0.8.18 does not hold the picture for a format change Kodi 21
  cannot show anyway. Nothing changes on Kodi 22.

### Fixed

- **Kodi 22: an in-progress recording opened again while another stream of it was playing no longer ends early or
  seeks onto nothing** after one of the streams had to skip a segment the server was slow to provide.
- A recording or repeating timer with an id the addon cannot represent (over about 537 million, or none) is now left
  out of the Timers list with a warning in the log. Before, deleting it could have deleted a different repeating
  timer.
- On 32-bit systems (CoreELEC, 32-bit Android), a repeating timer's occurrence with an unreadable start date no longer
  lets the addon change that timer while it records.
- **Deleting a series timer from Kodi no longer also deletes a second series rule for the same show and channel**
  (one made in Dispatcharr's guide, one from Kodi), with its upcoming recordings. Dispatcharr can only delete such a
  pair together, from Kodi or its own interface, so Kodi now leaves both in place and says so; to remove one, delete
  both in Dispatcharr and record the other again. Editing one keeps the old rule.
- The notice shown when Kodi refuses to delete a series rule with no title no longer advises deleting it in Dispatcharr:
  Dispatcharr's own Remove deletes its upcoming recordings too, and every other series rule on that channel. The notice
  now explains this and suggests changing the rule's description in Dispatcharr instead
  (`docs/TROUBLESHOOTING.md`, "Kodi won't delete a series timer").

## `timeshift_buffer` [0.8.18] - 2026-11-14

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **Every audio track of a channel now reaches Kodi in Server-side mode**, so another audio language can be selected
  during timeshift; only the first was buffered before. Reported, with a first version of the fix, in issue #1.
  Checked with addon 0.13.3 (Kodi 21) and 0.14.3 (Kodi 22); with an older addon, switching tracks at the live edge
  could end playback.
- **A channel carrying teletext now starts in Server-side mode**: the buffer failed before its first segment. Subtitle
  and teletext tracks are still not available in Server-side mode.
- A source that sends several video renditions at once is now buffered with its first one rather than its largest
  (the others were never shown). Use a stream profile that picks one rendition if the first is not the one you want.
- A channel whose stream lists a video track it never sends (some radio services) would not have started with the
  change above. Such a start is now restarted once after about 12 seconds (with the default segment length), with one
  audio track.
- A channel that takes about 30 seconds to start is no longer ended as idle while Kodi is still waiting for it (with
  `idle_timeout_seconds` set below 30, a quicker start could be ended too).
- **Kodi 22, Server-side mode: the picture no longer freezes after a channel switches to a backup stream in another
  video format** (for example H.264 to HEVC). The buffer now restarts its recording when Dispatcharr switches the
  channel's stream. Kodi 21 still cannot follow such a switch in any mode.
  - On Kodi 22 in Server-side mode, the picture now holds for about 10 seconds longer after every stream switch while
    the new stream settles. Kodi 21 is spared this with addon 0.13.4 or later; with an older addon it holds there too.
  - If the Dispatcharr account Kodi uses has a stream limit, turn on "ignore same-channel connections" in
    Dispatcharr's user limit settings for this to work. Otherwise the buffer keeps recording in the old format, as
    before.

## [0.14.3] - 2026-11-06

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.2`; Kodi 21 users want
`0.13.3` (tag `0.13.3-Omega`), which has the same fixes. It bundles `timeshift_buffer` `0.8.17` (below), which needs
redeploying to Dispatcharr for its fixes, and `recording_edl` `0.2.3` as it was in `0.14.2`. It carries the same eight downloads as `0.14.2`.

### Fixed

- **Server-side timeshift: each segment read now names this device's viewer**, so the `timeshift_buffer` plugin
  (0.8.17 or later) keeps a playing device on the buffer's viewer list while its heartbeat calls fail, and another
  device's Stop on the same channel no longer ends the buffer under it.
- **Hardening: running out of memory inside the addon no longer takes Kodi down with it.** The failing request is
  logged and answered as an error (an empty list, a failed recording action, a channel that won't play), and Kodi
  keeps running.
- **Kodi no longer keeps showing an out-of-date connection state for Dispatcharr** when the connection changed while
  Kodi wasn't listening (during a PVR restart, or on Kodi 22 while the device slept): the addon now repeats its connection state
  on wake and every recording refresh interval, so Kodi catches up.
- **A server whose account details don't include the account's access level no longer stays "unreachable" in Kodi
  for the whole session** after a start with the server down. Recording, deleting and renaming then stay offered, and
  Dispatcharr's own permission checks decide.
- **No more password logins every other token refresh on a server that rotates its login tokens**: if Dispatcharr is
  set to hand out a new refresh token with each refresh (it is not by default), the addon kept the old one, so every
  second refresh was refused and it logged in with the password again, which could run into the server's login limit.
- **A recording opened right after switching Dispatcharr accounts can no longer leave the old account's key marked as
  the new account's** if Kodi closed during that open; the next start then used the old account's key without noticing.
- **Hardening against bad server data**: a guide search reply whose programme fields are not plain text (or an
  integer id) can no longer crash Kodi when a timer is created from the guide, and server error text written to the
  log has its C1 control characters (terminal escape sequences) blanked like the others.
- **Server-side timeshift: a guide-time update landing at the wrong moment no longer ends playback later**: if Kodi
  asked for the stream's times on another thread while a read was waiting, the read could find its spot in the buffer
  gone and report the end of the stream, so playback carried on and then stopped, with no message, at the next stall.
  It now carries on from the oldest part of the buffer still there. Kodi 21 and 22 on Linux do not ask from another
  thread; other platforms were not checked.
- **Recording folders for titles that start or end in non-ASCII spaces**: a title with, say, a no-break or ideographic
  space at either end is now filed under the same folder name Dispatcharr gives it, and on Windows a title ending in
  "à" can no longer lose part of that letter from its folder name.
- **Channel groups: a failed refresh no longer tries a second address** that Dispatcharr does not have, so in an outage
  it gives up after one timeout instead of two, and the log shows the server's real error.
- **Dates before 1970 and after 3000 from the server are read correctly on Windows**, and on Windows and 32-bit
  systems a date that far out no longer produces nonsense guide, catch-up or recording lengths. Only a damaged or
  unusual server date is affected.
- **A series rule with hundreds of search terms can no longer stall the timers list**: Kodi checks
  each rule against every upcoming recording, and a rule like that against a long programme description could take
  seconds per recording. A repeated term is now looked up once, and a rule too costly to check against a recording is
  left unlinked from it, as a regular-expression rule is.
- **Server-side timeshift: resuming a long pause after Dispatcharr ended the buffer no longer keeps another viewer's
  buffer running**: if someone else had started the same channel meanwhile, the resumed viewer was counted on their new
  buffer, which kept it and its provider connection running after they stopped. The addon now ends the stream with the
  usual "Play the channel again" message without contacting the new buffer, and sends the buffer's token with its
  heartbeat, which `timeshift_buffer` 0.8.17 checks.
- **Watching a recording that is still in progress at its live edge: a pause in the recording no longer ends
  playback after a few seconds.** Since 0.13.0, if the recording stopped growing for more than a few seconds (the
  provider stalled, say, and on Kodi 22 sometimes just the wait for its next piece), playback ended. It now waits for
  the recording to grow again, as it did before 0.13.0; a Stop pressed during such a wait can again take up to about
  three segment lengths.

## `timeshift_buffer` [0.8.17] - 2026-11-06

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **A space pasted before or after the Storage path or Internal base URL setting no longer breaks the buffer**: a
  leading space on the storage path made every live channel fail to start with "live playlist not found", and a
  trailing space on the base URL made every start fail with a message about the provider's stream limit. Both are now
  trimmed.
- **Segment length is capped at 20 seconds**: a mistyped value such as 3600 meant no segment ever finished, so live
  channels never started in Server-side mode. Above about 25 seconds the first segment takes longer than the addon
  waits for it.
- **A start refused by Dispatcharr's Streams network-access list now says so in Kodi's log**: it used to blame the
  provider's stream limit. The plugin's README now says that a narrowed Streams list has to allow each Kodi device and
  loopback.
- **Quieter, cleaner failures from the buffer's file server**: while Redis is down it answers each request with
  "503 Service Unavailable" instead of dropping the connection, a symlink loop in the storage path is a plain 404, and
  neither logs a traceback per request any more. A buffer port that is already taken is logged as an error once every
  five minutes, not on every plugin call.
- **A buffer no longer keeps running after its last viewer stops because of a viewer it had replaced**: a viewer whose
  buffer ended during a long pause, while someone else started the same channel, could be counted on the new buffer
  when it resumed, so the provider connection stayed open for up to the idle timeout after the other viewer stopped.
  A heartbeat carrying an older buffer's token is now refused, as a manifest request already was, and a buffer that
  replaces another while a manifest is being built no longer picks up that request's viewer. The heartbeat check needs
  addon 0.14.3 (Kodi 22) or 0.13.3 (Kodi 21) or later, which sends the token with it.
- **A long buffer no longer makes every manifest request slow and large**: a day of 2-second segments was about 6 MB
  per request, asked for up to twice a second per viewer. The buffer now lists at most 7200 segments, 4 hours at the
  default segment length; a longer Buffer length is shortened to that, with a warning in Dispatcharr's log. A day still
  fits with a Segment length of 12 seconds or more.
- **A start held up by other work on a busy Dispatcharr worker can no longer stop another viewer's buffer**: if
  a start was delayed for more than 30 seconds (for example, while the same worker deleted a large buffer), another
  start of the same channel could begin meanwhile, and the delayed one then stopped it and took its place, so that
  viewer's playback failed. The delayed start now checks that it is still the one starting the channel before it
  starts or registers anything, and otherwise asks the addon to try again.
- **Another viewer pressing Stop no longer ends a buffer you are still watching** in the rare case where your device's
  heartbeat calls to Dispatcharr had been failing for more than the idle timeout while playback carried on: the buffer
  dropped you from its viewer list, so the other viewer's Stop looked like the last one. The buffer's file server now
  counts each segment read that names its viewer as that viewer's heartbeat. Needs addon 0.14.3
  (Kodi 22) or 0.13.3 (Kodi 21) or later, whose segment reads name the viewer.

## [0.14.2] - 2026-10-31

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.1`; Kodi 21 users want
`0.13.2` (tag `0.13.2-Omega`), which has the same fixes. It bundles `timeshift_buffer` `0.8.16` (below), which needs
redeploying to Dispatcharr for its fixes, and `recording_edl` `0.2.3` as it was in `0.14.1`. It carries the same eight downloads as `0.14.1`.

### Fixed

- **Live TV keeps playing when Dispatcharr's default output format is not MPEG-TS** (Off and Local live mode): if
  Dispatcharr's Settings → Stream Settings → Default Output Format was set to HLS (new in Dispatcharr 0.33.0) or fMP4,
  live channels did not play in Kodi. The addon now always asks for MPEG-TS, whatever that setting says.
- **An HEVC channel no longer stops at its first stall** (Server-side live mode, Kodi 21): when an HEVC channel's
  stream stalled, playback ended after a few seconds instead of waiting for Dispatcharr to switch to another stream. It
  now waits as long as an H.264 channel does.
- **Server-side live mode no longer stops at a stall after the buffer drops the part being read**: when the server's
  timeshift buffer let go of the segment Kodi was about to read, playback carried on but ended at the next stall, with
  no message, instead of waiting for the stream to recover. It now skips ahead to the oldest part the buffer still
  holds.
- **Stopping playback while the server refuses connections or answers with errors no longer freezes Kodi**
  (Server-side live mode): pressing Stop while the addon was retrying a failed read froze Kodi's whole interface for up
  to 25 seconds. It now stops within a couple of seconds. A server that accepts connections and never answers can still
  hold a Stop for up to the connection timeout.
- **A server outage no longer ends live playback with a message blaming your setup** (Server-side live mode): when the
  whole Dispatcharr server stopped answering, playback ended with "Can't reach Dispatcharr's timeshift file server on
  port ... Publish that port", which pointed at a configuration problem. It now says the Dispatcharr server can't be
  reached. The port message still appears when the server answers but its timeshift port does not.
- **Recurring timers in Manitoba (`America/Winnipeg`) stay on time after 2026-11-01**: Manitoba no longer changes its
  clocks and stays on UTC-5, but the addon still moved it back to UTC-6, so recurring timers set for dates after that
  day would have recorded an hour off. A Dispatcharr server whose time zone data predates the change is still
  followed, once it has scheduled occurrences after 2026-11-01.

## `timeshift_buffer` [0.8.16] - 2026-10-31

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Changed

- **The buffer always asks Dispatcharr for MPEG-TS**, whatever Default Output Format or Output Format Override applies
  to the addon's account. With HLS (new in Dispatcharr 0.33.0) or fMP4 there, playback already worked, but Dispatcharr
  ran an extra HLS segmenter or fMP4 conversion for every buffer; it no longer needs to.

### Fixed

- **Stopping a channel no longer sometimes keeps its server-side buffer running for a while**: if one of the addon's
  check-ins was still on its way when the channel was stopped, the plugin could count that viewer back in, so the
  buffer and its provider connection stayed up until the idle timeout ended it. A check-in that arrives after its
  viewer stopped is now ignored.
- **A slow cleanup can no longer leave two buffers running for one channel**: when a channel was restarted after its
  buffer had died, or after a settings change, the old buffer's files were removed while other starts for that channel
  were held off, but only for 30 seconds. On slow (for example network) storage, or with a long buffer, that removal
  could take longer, and a second start then ran beside the first: a second provider connection, and a buffer the
  plugin lost track of. The old files are now moved out of the way at once and deleted afterwards.
- **A channel set to the Redirect stream profile no longer hands the provider a Dispatcharr login token**: the buffer's
  connection carried a short-lived token for the addon's account and the viewer's local IP address, and when
  Dispatcharr redirected it to the provider, both went along to the provider's server. For those channels the buffer
  now connects without them.

## `repository.dispatcharr-unofficial` [0.1.0] - 2026-10-23

New: a Kodi repository for the addon (unofficial, like the addon). Install it once and Kodi installs the right build
for your platform and Kodi version and keeps it up to date, including switching to the Kodi 22 build after an upgrade
from Kodi 21. Steps in README.md's "Installing"; an addon installed from a zip needs to be installed once from the
repository to start getting updates.

## [0.14.1] - 2026-10-22

For Kodi 22 only, and still built against Kodi 22.0 RC1, so it is a pre-release like `0.14.0`; Kodi 21 users want
`0.13.1` (tag `0.13.1-Omega`), which has the same fixes. It bundles `timeshift_buffer` `0.8.15` (below), which needs
redeploying to Dispatcharr for its fixes and for the late-stop fix in this list, and `recording_edl` `0.2.3` as it was
in `0.14.0`. It carries the same eight downloads as `0.14.0`.

### Changed

- **Two streams of one recording that is still being recorded no longer ask the server twice as often**: should two
  be open at once, they share the recording's playlist and status checks and the segment sizes either has already
  learned, so the server sees about what one stream costs. Kodi 22 was not seen opening two such streams in normal use,
  so for now this is a safeguard rather than something you will notice.

### Fixed

- **Editing a recurring recording no longer undoes a change made elsewhere while the edit dialog was open**: if the
  rule was changed from Dispatcharr's web interface or another Kodi while you had Kodi's timer dialog open, and Kodi
  refreshed its timers in the meantime, saving your edit could put the other change back. Only what you changed in
  the dialog is sent now.
- **Stopping a live channel can no longer stop someone else's newer timeshift buffer** (Server-side mode): the addon
  now tells the plugin which buffer it is stopping, so a late stop for a buffer the server has already replaced
  leaves the new one alone. Needs the `timeshift_buffer` plugin 0.8.15; with an older plugin nothing changes.
- **No extra API-key lookup at every start after changing how the server's address is written**: when the Dispatcharr
  address in the settings changed form but still reached the same server and account (a name instead of an IP address,
  say), the addon looked its API key up again each time Kodi started. It now records the new address the first time
  and stops asking.
- **A live channel whose timeshift buffer is gone on the server now ends with a message instead of buffering forever**
  (Server-side mode): when Dispatcharr had ended the buffer, for example after it stopped hearing from Kodi during a
  long pause, Kodi showed the channel buffering until you stopped it. Playback now ends and says the buffer can't be
  read any more; playing the channel again starts a new one.
- **Pressing Play on a recording or a catch-up programme no longer freezes Kodi when the server stops answering**:
  Kodi waited the whole connection timeout (30 s by default, up to 3 minutes) before playback started or failed. A
  recording now skips that check entirely, and a catch-up programme gives up after a few seconds. Catch-up also asks
  for the programme's full length instead of up to a minute less.
- **A rare crash when Kodi exits or the addon restarts**: if the addon was just about to tell Kodi the connection
  state at that moment, Kodi could crash while closing it.
- **A recording with very deeply nested extra data on the server no longer crashes Kodi on Android**: the addon
  copied that data in a way that ran out of thread stack, so Kodi crashed each time it refreshed the recordings list.
  It now reads the data in place.
- **No more "no file for this recording" pop-ups while browsing** (Kodi 22): Kodi opens recordings by itself to
  read their details, and each failed open showed the message. It now appears only when you press Play on such a
  recording.
- **A finished recording whose live copy is gone opens from its file**: the server can leave a recording marked as
  still having its live copy after it ended, and the addon then failed to open it; it now plays the finished file.
- **A recording that finishes while you watch it is no longer re-checked segment by segment right afterwards** (Kodi
  22): when Kodi reads the finished recording's details, the addon reuses the segment sizes it already knows instead of
  asking the server about every segment again (thousands of requests for a long recording).
- **Realtime updates work behind a server or proxy that writes `Upgrade:websocket` without a space.** The addon looked
  for the exact text `Upgrade: websocket` and, without it, silently fell back to refreshing on a timer. Dispatcharr's
  own server was never affected.
- **Hardening against bad server data**: a timeshift buffer address the plugin reports that would send its access token
  to another host is refused; a guide entry's season or episode below zero, a buffer playlist listing a segment twice,
  a series rule's weekday outside Monday to Sunday and a login reply without a usable token are rejected instead of
  passed on; a few date and catch-up calculations that could overflow on 32-bit devices no longer do; and search terms
  in requests are always escaped.
- **A struggling server is no longer asked more often**: while the server was failing to answer (an error, or a proxy
  saying "too many requests"), the addon asked again for a live timeshift buffer's or an in-progress recording's
  playlist on every progress-bar update, about three times as often as when everything works. It now waits at least
  half a second between tries either way.
- **The guide download follows at most five redirects, and only to `http`/`https` addresses**, so a misconfigured proxy
  that redirects in a loop fails at once instead of at the timeout.
- **Fewer settings-file writes during playback**: when the API key was renewed while a recording opened, the addon
  rewrote two other settings that had not changed (each write makes Kodi save the settings file and hand every setting
  back to the addon).
- **`timeshift_buffer` README**: the disk use per buffered channel is up to about twice the earlier estimate (about 9 GB
  for 60 minutes at 10 Mbit/s), and the port check now says that a `404` for the bare address means the server is
  reachable (the README and the troubleshooting guide said to expect `403`).

## `timeshift_buffer` [0.8.15] - 2026-10-22

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **A buffer that is still being watched is no longer stopped when the viewer's check-ins fail for a while.** If the
  addon's periodic check-ins to the plugin failed for longer than the idle timeout (the server refusing requests for a
  moment, an expired login) while playback itself kept working, the buffer was stopped mid-playback. It now stays up as
  long as playback is reading from it. A viewer that crashed just before the last other viewer stopped now frees its
  provider slot up to the idle timeout plus 15 seconds after playback stopped, instead of up to 15 seconds.
- **One damaged buffer record no longer stops the cleanup of leftover buffer folders.** A record the plugin could not
  read made the periodic cleanup give up for every channel until the record expired; it now skips just that one.
- **A viewer that stops mid-download no longer prints a traceback in the Dispatcharr log**: it is logged as one line.
- **A buffer whose ffmpeg has gone is noticed even when its process number was reused by another account's process**;
  before, such a buffer was treated as still running.
- **A channel restarted while its old buffer was still being removed keeps working.** Removing a large buffer can take
  longer than half a minute; a viewer who started the same channel again in that time could have the new buffer's
  record and folder removed by the old removal, and then saw playback fail. Also, a stop that arrives late for a buffer
  that has since been replaced no longer stops the replacement (with the addon's matching change).

### Changed

- **Limits on three settings**: Buffer length is at most 1440 minutes (a day), Max concurrent channel buffers at most
  64, Idle timeout at most 300 seconds. A larger value is used as the limit.

## [0.14.0] - 2026-10-17

The first release for Kodi 22 ("Piers"), built against Kodi 22.0 RC1. **It works with Kodi 22 only**: Kodi 22 refuses a
binary addon built for Kodi 21 ("not supported"), and this one is refused by Kodi 21 the other way round. Kodi 21 stays on the
`0.13.x` line, kept on the project's `Omega` branch. The release tags now carry the branch they were cut from (`0.14.0-Piers`;
Kodi 21 releases from `0.13.1` on will end in `-Omega`); the addon version itself is the plain number. It bundles `timeshift_buffer` `0.8.14` and `recording_edl`
`0.2.3` as they were in `0.13.0`, so there is nothing to redeploy to Dispatcharr if you already run them, and carries the same
eight downloads.

### Added

- **Kodi 22 support**: the addon is rebuilt against Kodi 22's addon interface, which changed how recordings are played and
  how a guide entry can be played as live television.
- **Several recordings can be open at once**: Kodi 22 opens the next recording before it closes the previous one, and this
  addon now keeps each one's playback state separate, so starting a second recording while the first is still shutting down
  no longer replaces the first. Two viewers of the same recording each have their own position. A paused recording
  that is behind the end of one still being recorded keeps telling the server it is watching, so the server keeps that
  recording's playlist, which can hold back the end of the recording for another viewer who has reached it.

### Changed

- Pause, seek and live-edge state of a recording are answered per recording by Kodi 22; the live-television answers are
  unchanged.

### Fixed

- **A channel nobody was watching failed to play the first time in Off and Local mode (Kodi 22)**: the first attempt
  gave an error and the second one worked. It now plays on the first attempt. Server-side timeshift and Kodi 21 were not
  affected.

## [0.13.0] - 2026-10-14

Addon changes since `0.12.0`. This release bundles `timeshift_buffer` `0.8.14` and `recording_edl` `0.2.3` as they
were in `0.12.0` (only the `timeshift_buffer` README gained a section on disk use), so there is nothing to redeploy to
Dispatcharr if you already run them. It carries the same eight downloads as `0.12.0`: Windows, Linux, macOS (Apple
silicon), Android (64-bit and 32-bit ARM), CoreELEC and the two Dispatcharr plugins. This list is the user-visible
part; the reasoning for each change is in `docs/CLOSED_ITEMS.md`'s Fixed entries. A short guide to common problems
is now in `docs/TROUBLESHOOTING.md`.

### Added

- **Kodi says when the address is not a Dispatcharr server**: if the host and port in the addon's settings reach something
  that answers but is not Dispatcharr (a plain web server, a proxy with nothing behind it, a login page), Kodi now shows
  "Server does not respond properly" with the address, and keeps it in the Event Log, instead of leaving an empty
  channel list and a line in the log file. It is reported for a 404, 405, 501, a redirect, or an answer to the login
  that has no token in it. A server that is simply down is still "Server is unreachable", and a refused password is
  still "Access denied". A proxy that answers 404 for a few seconds while Dispatcharr restarts shows the same message,
  followed by "Connection established" when the login works again.
- **Choose how a series rule made in Kodi matches the title**: a new setting, "Series rules made here: how the title is
  matched" (Exact by default, as before; Contains; Whole words). With Contains, a rule made from the guide for "News" also
  records "Late News" and "Newsreel"; Whole words matches "Late News" but not "Newsreel". It applies to rules created
  after you change it, never to rules that already exist, and rules made in Dispatcharr's web interface keep their own
  settings when edited from Kodi.
- **Connection problems are shown by Kodi**: when Dispatcharr cannot be reached, or refuses the addon's username and
  password, Kodi now says so itself ("Server is unreachable", "Access denied", and "Connection established" once it is
  back), with the host and port, in its own language, and keeps the entries in its Event Log. Before, the only trace was
  in the log file and the channel list simply stayed empty. Kodi does not pop up the first "unreachable" after it starts
  (a server that is not up yet at boot is common); it is in the Event Log. A server that goes away while Kodi is running
  shows "Connection lost" after about ten seconds of failed requests (a shorter blip says nothing), and "Connection
  established" when it answers again. This is noticed only while the addon is making requests, which it does at least
  every few minutes and constantly while a channel is playing.
- **Backend hostname**: the addon now tells Kodi the Dispatcharr host's name. Kodi uses it to tell whether a recording
  is running on the same machine as Kodi itself, and then asks before it powers that machine down mid-recording. Nothing
  changes when Dispatcharr is on another machine, and Kodi's information screen shows the same host and port as before.
- **Radio channels**: a channel Dispatcharr 0.32.0 flags as radio now appears in Kodi's Radio section instead of the TV
  list, with its own radio channel groups (a group holding both kinds is listed in both), and its recordings are marked
  as radio. A server older than 0.32.0 sends no flag, so every channel stays TV as before.

- **Recording posters and numbers**: a recording whose programme had artwork now shows it in Kodi's recordings list and
  information dialog, and a recording whose programme had a season and episode number shows them, the same as the guide
  entry it came from. Recordings without either look as before. Parental ratings are not shown: Kodi has no place for
  one on a recording.

### Fixed

- **Server-side live TV survives a stalled stream when Dispatcharr has a backup**: if a channel's stream stopped sending
  data without closing the connection, playback ended after about 10 seconds, although Dispatcharr switches to the
  channel's next stream after about a minute. In Server-side mode the addon now waits up to 70 seconds for it (the
  picture freezes, then resumes by itself), and Stop still takes effect within a few seconds. The wait is short as before
  when Dispatcharr or the network is down, and it ends at once when the buffer's ffmpeg has stopped. The price: a channel
  whose only stream stalls now shows a frozen picture for about a minute before playback ends, instead of 10 seconds.
- **A series rule with no title can no longer be deleted from Kodi, which could remove other recordings**: a series rule
  made in Dispatcharr's web interface with only a description filter (no title) shows in Kodi with an empty name.
  Dispatcharr's own delete of such a rule removes every upcoming recording on its channel (every one on the server for a
  rule with no channel), whichever rule or timer made them. Kodi's "Delete timer rule" on it now does nothing except
  say to delete it in Dispatcharr, and an edit that would change such a rule's channel or search text is refused the
  same way. Editing it in a way that keeps its identity, and deleting or editing any rule that has a title, work as before.
- **No more "Restart Kodi" advice for an account that cannot manage recordings**: if Kodi started while Dispatcharr was
  unreachable and the addon's account turned out to be view-only, the addon said to restart Kodi to hide the Record,
  delete and rename actions. Kodi hides them on its own once the connection is established, so the message was wrong
  and is gone.
- **A name you type for a manual timer is kept**: a timer made with "Add timer..." (not from the guide) and a name you
  typed showed that name for about three minutes and then fell back to the channel's name. The addon now stores the name
  on the server when it creates the timer, so it stays after that, after a restart of Kodi, on other Kodi devices and in
  Dispatcharr's own interface. A timer left at Kodi's default name,
  an instant recording and a timer made from the guide are unchanged and keep the title Dispatcharr finds for them. A
  manual timer you name by hand no longer gets a description or poster filled in by Dispatcharr, since a name set by hand
  takes priority.
- **A channel that is slow to start no longer fails the first open (Server-side live mode)**: the addon gave up on a
  channel's first segment after about 15 seconds, so a channel whose provider was slow to start showed a playback error
  and played at once on the second try. It now keeps waiting, up to about 30 seconds, for as long as the timeshift buffer
  plugin reports its stream is running but has produced nothing yet; a buffer whose stream has failed, or a server that
  stops answering, still fails as quickly as before. The log now also says when it gives up.
- **Recordings made from Kodi's guide keep their title and description**: a recording made from the guide could come out
  named "Recording <number>", with no description, when Dispatcharr's pre/post padding
  was large for the programme (a short show, or a few minutes of padding on a half-hour one) or when it spanned two
  programmes. The addon now sends the programme's details with the recording, the way Dispatcharr's own guide does.
  With an older Dispatcharr that cannot look the programme up, nothing changes from before.

- **A recording whose commercial markers cover all of it no longer plays to its end at once.** Comskip can mark a
  whole short recording as one commercial break; Kodi then skipped to the end and marked the recording watched. The
  addon now ignores a skip that covers nine tenths or more of the recording and plays it normally.
- **Stopping a recording that is still being written no longer waits for the next segment.** With playback caught up to
  the end of a recording in progress, Stop (or a channel change) could take up to six seconds, the same wait the live
  buffer had before its fix; it now takes about a second at most.
- **A server that stops answering while a channel is opening no longer holds the open for minutes.** If Dispatcharr
  accepted the request to start the live buffer and then stopped responding, Kodi's channel spinner could run for about
  fifteen minutes before an error. The open now gives up after about 30 seconds (one connection timeout, at the default) and
  releases the buffer it had started.
- **A server timeshift that cannot reach the buffer's file server now says so.** The plugin serves the buffer from its own
  port (`http_port`, 9192 by default), which the Dispatcharr container has to publish; when it was not reachable, the
  channel spun for about 30 seconds and then exited with no explanation. The addon now checks that port when the channel
  opens and shows a message naming it, within a few seconds.
- **A recording nothing titled now shows its channel's name instead of "Recording" and a number.** When a channel had no
  guide data for the time a recording was made, Dispatcharr had no programme to name it after and Kodi listed it as
  "Recording 1234". It now shows the channel's name, which on a channel named for its event is the event.

### Changed

- **A readable troubleshooting guide**: `docs/TROUBLESHOOTING.md` is rewritten as a short, symptom-first guide (what you
  see, why, what to do), linked from the README. New in it: slow channel starts on HLS sources (Dispatcharr's default
  FFmpeg stream profile opens every quality level first; the built-in Streamlink profile starts much sooner) and Kodi's
  own 20-second limit. The long investigations moved unchanged to `docs/TROUBLESHOOTING_DETAIL.md`. Documentation only.
- **`timeshift_buffer` README explains its disk use**: a short section says how much a buffered channel writes (about 4.5 GB
  an hour at 10 Mbit/s with the default 60-minute buffer length, and how to lower it), that a recording and the buffer on
  the same channel share one provider connection, and that answering "Play recording" at Kodi's prompt watches a
  running recording with pause and rewind and no buffer. Documentation only; the plugin itself is unchanged.
- **Clearer help for "EPG refresh interval"**: the setting's help text and the README now say what it is (how often the
  addon downloads the whole guide from Dispatcharr) and how it differs from Kodi's own Guide "Update interval" (how
  often Kodi re-reads the guide from the addon). Neither overrides the other. Nothing about how they behave changed.
- **Guide requests name the channel-id source**: the guide is now asked for with `tvg_id_source=channel_number`,
  Dispatcharr's own default, so a later Dispatcharr release that changed that default could not mismatch channels and
  their guides. The guide you get is identical.

- **Opening a recording where comskip found nothing no longer asks the `recording_edl` plugin.** The addon reads what
  comskip recorded about the recording and skips the request when there can be no markers (no commercials found,
  commercials already cut out, or comskip not installed); a recording with markers, and one comskip has said nothing
  about, are asked as before.
- Checked against Dispatcharr `0.32.0`: no addon change was needed. In-progress recording playback (Dispatcharr now
  writes those as event playlists), catch-up, timers and recurring rules, the real-time recording push and live
  timeshift all work against it, on a 64-bit Android phone and on the other devices tested.

## [0.12.0] - 2026-10-07

Addon changes since `0.11.0`. This release also bundles `timeshift_buffer` `0.8.14` and `recording_edl` `0.2.3`
(their own entries are below, from `0.6.3` and `0.2.1` on): **redeploy both plugins to Dispatcharr and restart
Dispatcharr** so every worker runs them. This list is the user-visible part; the reasoning for each change is in
`docs/CLOSED_ITEMS.md`'s Fixed entries (`docs/OPEN_ITEMS.md` in the 0.12.0 tag itself).

**Update 2026-10-10: `timeshift_buffer.zip` on this release was replaced with `0.8.14`** (it was `0.8.13`). A change of the host's clock could make the idle reaper stop buffers that were being watched, and closing one viewer could drop the others; both are fixed (the `timeshift_buffer` `0.8.14` entry below). The addon zips and `recording_edl.zip` are unchanged. If you installed `timeshift_buffer` `0.8.13` from this release, redeploy it and restart Dispatcharr.

**Release downloads**: every release now carries a zip for each platform: Windows, Linux, macOS (Apple silicon),
Android (64-bit and 32-bit ARM) and CoreELEC, plus the two Dispatcharr plugins. Each one is checked before it is
published for build-machine paths, leftover debug information and timestamps that reveal where it was built.

### Fixed

- **Faster updates from Dispatcharr** (with "Enable real-time recording/timer updates" on): when Dispatcharr
  finishes refreshing an EPG source, the addon fetches the new guide about six minutes later (after
  Dispatcharr's own cache of it has expired), and when an M3U refresh changes channels it fetches the new
  channel list within a minute, instead of waiting for the next polling interval (hours).
- **Slow servers**: how long stopping a stream, refreshing a playing stream and the startup check wait for a
  server that has stopped answering now follows the "Connection timeout" setting (a sixth of it, 5 seconds at
  the default of 30), so a server that answers slowly can be accommodated by raising that one setting.
- **Recurring timers**: if Dispatcharr applies a different UTC offset than the addon's built-in time zone table
  (a server with older or newer time zone data), the addon now notices from the occurrences Dispatcharr has
  already scheduled and uses the offset Dispatcharr applies, instead of recording an hour off. It looks only at
  occurrences still to come, accepts a difference of at most an hour, follows the zone's older rules instant by
  instant when that is what the server is doing (British Columbia and Alberta on a server with time zone data
  from before 2026c), and takes two checks in a row to agree before it changes anything.
- **Recurring timers**: on the one day a year a clock change falls between a rule's start and end time, the
  end time shown in Kodi's Timers list was an hour off (the stored rule was right).
- **Playback with an unresponsive server**: stopping live timeshift, a read waiting at the live edge and
  Kodi's startup each waited up to a full request timeout against a server that accepts connections and never
  answers; they now give up after about five seconds, authentication included (opening a stream still waits the
  configured timeout, so a slow server can start one). A recording whose file can no longer be read (removed,
  or refused by the server) now ends playback with a notification after a few seconds instead of retrying
  without end, and one segment Dispatcharr cannot size no longer makes the player re-check the whole backlog
  on every refresh or merge a long backlog one segment at a time. Stopping an in-progress recording while
  the server is unreachable waits seconds instead of minutes, and a proxy that drops `Range` no longer makes
  a recording read download the whole file before giving up. Opening a recording that has no file (stopped
  before anything was recorded) now says so instead of showing only a generic playback error. A recording read no longer ends for good
  on a few seconds of server errors (HTTP 500).
- **Recurring timers**
  - Times and weekdays are now converted correctly when Kodi and Dispatcharr are in different time zones,
    including around daylight-saving changes; British Columbia and Alberta (which stop changing their
    clocks on 2026-11-01) are handled.
  - An unchanged recurring rule is no longer re-sent, and its occurrences regenerated, every time it is
    edited; moving just the end time no longer shifts the start; seconds carried by Kodi's dialog are
    dropped; a rule with no end date can be edited again.
  - Moving a single occurrence of a recurring rule is refused (Dispatcharr would recreate the original slot),
    and rules the addon renews are marked so a rule you made in Dispatcharr is never renewed for you.
- **Series rules**: editing a rule no longer resets its hidden settings (title mode, description, EPG
  source) or deletes a source-pinned rule that shares its title; rules are linked to their recordings for
  every title mode Dispatcharr offers, in any script.
- **Recordings and timers**
  - Deleting or editing a timer that had already started (or already finished) no longer deletes the
    recording.
  - A recording whose title contains a slash no longer shows as a nested folder.
  - Pressing Record on a programme already under way now links the timer to the guide entry, with your
    padding applied.
  - A scheduled recording's channel change is no longer dropped.
  - Edits no longer overwrite a real title with a placeholder.
- **Playing a recording that is still being made**: opening one within its first seconds works; pausing past
  its end no longer loses the last minutes; a user Stop no longer cuts off the final segment; a recording
  deleted while you watch ends cleanly instead of hammering the server; one unreadable segment no longer
  stops playback.
- **Live timeshift**: a brief server outage no longer ends playback for good, a long pause no longer ends it
  when the server's rolling buffer moves on, and seeking forward at the live edge never moves backward.
- **Channels and guide**
  - Fractional channel numbers (5.1) and channels with no number get their own guide.
  - Two channels sharing a number no longer show each other's guide.
  - A server that was unreachable at Kodi's start no longer empties your channel list, and recovers by
    itself.
  - Catch-up is only offered when Dispatcharr allows it.
  - The guide now carries enough history for catch-up on a fresh install.
  - A guide entry's genre is no longer guessed from a keyword in the middle of a word, and a series rule whose
    title differs from a programme's only in capitals is matched to it.
  - A programme whose number is only given as "E12" (no season) now shows its episode number.
  - A channel group whose name is over 1023 bytes no longer shows as empty.
  - A series rule with nothing to record yet is no longer shown as 1 January 1970.
  - Choosing catch-up playback asks Dispatcharr for one session, not two, which starts it about 0.3 s sooner.
- **Account and security**
  - Wrong credentials, or an account whose role cannot use the API, are retried with a growing wait instead
    of on every request (which tripped Dispatcharr's own login rate limit).
  - A view-only Dispatcharr account is no longer offered timer, delete and rename actions it cannot use, and a
    finished recording keeps its link to its guide entry after the guide drops the programme.
  - A response with text that is not valid UTF-8 no longer terminates Kodi; the request fails cleanly.
  - The addon no longer replaces your Dispatcharr API key on first run or on a 401, which signed out every
    other client of the account.
  - The API key and login are never sent to another host, even through a redirect or a playlist that names
    one; a proxy that rewrites the WebSocket handshake is detected.
  - Oversized or malformed server responses are refused instead of exhausting memory.
- **Settings and shutdown**: the recording padding you set is no longer reverted by an older value, a saved
  API key is not lost while the settings dialog is open, and Kodi exits within seconds even while a request
  is hung.
- **Stability**: concurrent requests no longer risk crashing libcurl (the connection cache is no longer shared
  between threads), and text matching no longer misbehaves under a Turkish or other non-English character
  locale.
- **Packaging**: the add-on no longer declares an icon that was never shipped.

## `timeshift_buffer` [0.8.14] - 2026-10-09

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **A change of the host's clock no longer makes the idle reaper stop buffers that are being watched.** A clock
  stepped forward by more than the idle timeout (a manual change, a VM resume, a clock correction) used to drop
  every viewer and end playback at once; a step backwards kept a really idle buffer, and its provider slot, until
  the clock caught up. Neither a clock step nor a suspend matters now. An idle buffer is reaped after the idle
  timeout plus up to 15 seconds.
- **One viewer stopping no longer drops the other viewers of the same buffer** after a clock step. A viewer that
  crashed without stopping still frees its provider slot within 15 seconds.

## `timeshift_buffer` [0.8.13] - 2026-10-06

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- The "help" link on the Plugins page points at the project's `Omega` branch (it named `master`, which the
  project no longer has).

## `timeshift_buffer` [0.8.12] - 2026-10-06

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **The file server can no longer be made to hold hundreds of megabytes by a client that sends no token.** A
  request whose headers run past 16 KiB (a real client sends under 1 KiB) is now dropped.
- **The per-client connection limit now works for IPv6**: a host with an IPv6 /64 could use a new source
  address for every connection and so never reach the limit; peers are counted by their /64 (an IPv4-mapped
  address by its IPv4 address).
- **Disabling or deleting the plugin while Redis is down** no longer leaves its file server listening in that
  worker until Dispatcharr restarts.
- **A single unreadable buffer entry in Redis** no longer stops the reaper, the orphan scrub and the list and
  stop-all actions; it is skipped and logged once. Listing buffers uses `SCAN` instead of `KEYS`, so it no
  longer blocks the Redis that also carries Dispatcharr's own traffic (a key `SCAN` returns twice is counted once).
- The orphan check compares a buffer's age on the same clock it was stamped with, and the `ffmpeg.log` trim
  uses the buffer's own storage path after the setting has changed.

## `timeshift_buffer` [0.8.11] - 2026-10-06

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **Clock differences between Dispatcharr workers no longer make buffers look idle.** The idle checks
  compared timestamps written by one worker with the clock of another, which differ when Redis runs on
  another host. They now use Redis's own clock, which all workers share. (This entry first said a clock
  stepped on the host itself was handled too; it is not, because Redis shares that clock: see 0.8.14.)

## `timeshift_buffer` [0.8.10] - 2026-10-05

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **"Max concurrent channel buffers" now holds across channels.** Two channels starting at the same moment each
  counted the same running buffers and could both start, going over the limit; counting and registering
  a new buffer is now one step, and a start that arrives during another one is told to retry in a moment.
- **A buffer's `ffmpeg.log` can no longer grow without limit.** A source that makes ffmpeg warn on every
  packet could add hundreds of megabytes a day; the log is trimmed to its last lines once it passes
  16 MB.
- The "Segment length" help text names the right ffmpeg option (`-hls_time`).

## `timeshift_buffer` [0.8.9] - 2026-10-05

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **A Dispatcharr worker no longer keeps a cached playlist for every channel it ever served.** Each
  worker held one entry per channel (about 400 KB at the defaults) until the process ended, since only
  the worker that stopped a buffer dropped its entry; the cache is now limited to the 16 most recently
  used channels, and a dropped one is simply rebuilt on its next request.

## `timeshift_buffer` [0.8.8] - 2026-10-05

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **The manual test from the README can be followed again.** The file server answers 403 to
  any request without the buffer's own access token, and the Plugins page only shows an
  action's message, so a plain `http://<host>:<http_port>/<channel-uuid>/live.m3u8` always
  failed. "Start Test Buffer" now prints the playlist URL with its token, and the README says
  to use it. A buffer started by the Kodi addon never has its token printed.

## `timeshift_buffer` [0.8.7] - 2026-10-04

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **A step of the system clock no longer cuts short the two-second grace ffmpeg gets
  to exit before it is killed.** The grace now runs on a clock that cannot be set.
- **A Redis server that denies scripting to the plugin's user is handled.** Releasing
  the per-channel start lock and updating a buffer's state fall back to their
  non-script path for every "response error" Redis reports (a permission denial is a
  subclass of one), where the fallback only ran for the base class.
- **An infinite number in a numeric plugin setting falls back to the default** instead
  of breaking every action of the plugin.

## `timeshift_buffer` [0.8.6] - 2026-10-04

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **A request for `live.m3u8` that landed while ffmpeg was replacing it could get a
  truncated playlist.** The response size now comes from the file that was actually
  opened rather than an earlier look at the path.
- **Releasing a channel's start lock is now one atomic step** (where Redis allows
  scripts), so a lock that expired and was taken by the next caller can no longer be
  released by the previous one.

## `recording_edl` [0.2.3] - 2026-10-06

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- The "help" link on the Plugins page points at the project's `Omega` branch (it named `master`, which the
  project no longer has).

## `recording_edl` [0.2.2] - 2026-10-04

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- **`get_edl` no longer reads whatever file a recording's stored data names.** It only
  reads a regular `.edl` file that lies inside a DVR directory, never more than 1 MiB of
  it, and never opens a device or pipe. A path pointing at the recording's own video or at
  a device used to be read whole into memory until the Dispatcharr worker was killed.
- **`delete_orphaned_dvr_hls_dirs` re-checks each directory right before removing it**,
  so one that became live since the listing is left alone.

## `timeshift_buffer` [0.8.5] - 2026-10-04

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **Stopping a buffer whose state had already been lost could remove a buffer started in
  the meantime.** That teardown now takes the channel's start lock and re-checks first.
- **A client draining a response body very slowly could hold a connection for far longer
  than intended.** A response body now has one overall deadline (the 60 second timeout
  plus the time the body needs at a 32 KiB/s floor) instead of a fresh timeout per chunk.
- **The idle-buffer reaper no longer stops for good if Redis is briefly unavailable when it
  starts,** and a Redis outage now logs one error per five minutes instead of one every
  fifteen seconds.

## `timeshift_buffer` [0.8.4] - 2026-10-04

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **The orphan scrub could stop a buffer that had only just been started and
  delete its directory** (most likely right after Redis loses its state, when
  every buffer is an orphan at once). The scrub now takes each channel's start
  lock and re-checks it before touching anything.
- **The file server no longer serves `ffmpeg.log` or any file but the playlist
  and its segments, and sends responses in chunks** instead of reading a whole
  file into memory first.

### Changed

- A `storage_path` must not be shared between two Dispatcharr instances that can
  see each other's processes.

## `timeshift_buffer` [0.8.3] - 2026-10-04

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **A buffer whose state was lost (a Redis restart or flush while Dispatcharr kept
  running) no longer leaves its ffmpeg running forever, and the next start no longer
  runs a second ffmpeg into the same directory.** Each buffer's directory now records
  which ffmpeg owns it; the orphan scrub stops an untracked one that has been running
  for over five minutes, and a fresh start stops one before clearing the directory.
- **A large segment read slowly was cut off after about ten seconds** (0.8.1
  regression: the time left over from the request deadline became the write timeout).
- **One client address can no longer fill every connection slot** (64 per address of
  the 256), and refused connections are reported at most every 30 seconds.

## `timeshift_buffer` [0.8.2] - 2026-10-04

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Changed

- **The access token placed on the buffer's ffmpeg command line now lasts two
  minutes instead of the account's default access lifetime.** The command line
  is readable by every local user through `/proc`, and ffmpeg authenticates
  only once, when it connects, so nothing needs the longer life.

## `timeshift_buffer` [0.8.1] - 2026-10-04

Plugin only. **Requires redeploying the updated plugin to Dispatcharr**, and a
Dispatcharr restart for every worker to pick it up.

### Fixed

- **A client that sent a request one byte at a time could hold a connection
  open indefinitely.** The file server now gives a request line plus headers
  one absolute 10-second deadline (a late client is disconnected), and
  caps concurrent connections at 256.

## `timeshift_buffer` [0.8.0] - 2026-10-02

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Changed

- **The buffer's ffmpeg now writes segments with the `hls` muxer instead of
  the `segment` muxer.** The `segment` muxer restarts every stream's MPEG-TS
  continuity counter in each file, and the addon splices the files into one
  byte stream, so every splice was a demuxer "Packet corrupt" line in Kodi's
  log (14 of 14 splices measured; none after). Same file names and playlist
  shape, so no addon change is needed; old segments are deleted rather than
  overwritten in place.

## `timeshift_buffer` [0.7.0] - 2026-10-02

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- **A viewer paused or rewound behind live kept their rewind window when the
  buffer's ffmpeg died.** The first poll after ffmpeg exited used to tear the
  whole buffer down, wiping the segments that viewer could still have played.
  The manifest is now returned frozen and flagged `ended`, and the addon ends
  playback only once everything that was recorded has been played.

## `timeshift_buffer` [0.6.9] - 2026-10-02

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- **A recycled process id is no longer mistaken for the buffer's own ffmpeg.**
  The buffer records its ffmpeg's start time and refuses to signal, or call
  alive, a process whose start time differs -- after a container restart the
  stored pid can belong to an unrelated process.

## `timeshift_buffer` [0.6.8] - 2026-10-02

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- **Two requests landing together on a fresh worker could start two file
  servers or two reapers.** Starting either is now serialized, so the second
  caller finds the first one's instead of binding beside it.

## `timeshift_buffer` [0.6.7] - 2026-10-01

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- **Buffer state updates no longer lose each other's writes.** Every
  read-modify-write of a buffer's state (heartbeats, viewer registration, the
  stopping marker) now goes through a compare-and-set, so a heartbeat can no
  longer overwrite a viewer another request just registered, or resurrect a
  buffer that was just torn down.
- **A plugin reload no longer leaves a stale file server and reaper running
  in every worker.** Threads left by an earlier load of the plugin are found
  and stopped on the next import.

## `timeshift_buffer` [0.6.6] - 2026-10-01

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- **A fresh buffer no longer starts on top of a previous instance's leftover
  files.** A stale playlist with high sequence numbers used to stall a new
  viewer at the tail until the new numbers caught up, and an old directory
  timestamp exposed the fresh buffer to the orphan scrub.
- **A teardown decided from a stale copy of the state no longer destroys a
  buffer that was restarted meanwhile.**
- **The file server now binds a dual-stack IPv6 socket where one is
  available**, falling back to IPv4 only where there is no IPv6, so a client
  reaching Dispatcharr over IPv6 can reach the buffer's segments too.

## `recording_edl` [0.2.1] - 2026-10-01

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- **The `.dvr_<id>_hls` staging-directory listing and cleanup now cover every
  directory a DVR path template points at**, not only the default
  `/data/recordings` root. Dispatcharr creates the staging directory beside the
  recording's final file, so an absolute template put it somewhere the scan
  never looked.

## `timeshift_buffer` [0.6.5] - 2026-09-29

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- **A viewer pruned as stale during a long network stall is counted again on
  its next heartbeat** instead of being ignored for good, so its buffer is no
  longer torn down under it once every other viewer stops.
- **A client whose buffer was replaced by a newer one for the same channel
  is told so** (`fatal`) instead of being served the new buffer's unrelated
  segments.

## `timeshift_buffer` [0.6.4] - 2026-09-29

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- **Two near-simultaneous `start_buffer` calls for one channel could each
  start their own ffmpeg, leaving one untracked forever.** A per-channel lock
  now serializes the start; the loser gets a retryable error and the addon
  retries briefly.

## `timeshift_buffer` [0.6.3] - 2026-09-29

Plugin only. **Requires redeploying the updated plugin to Dispatcharr.**

### Fixed

- **A paused viewer's own heartbeat went stale and could get its buffer torn
  down.** `get_live_manifest` -- the only call a paused client still makes --
  now refreshes that viewer's own heartbeat, not just the buffer-wide one.

## [0.11.0] - 2026-09-16

Addon only -- neither companion plugin changed for this pass.

### Added

- **Android support (arm/arm64).** Confirmed live end to end on two
  real physical devices, an older 32-bit ARM device and a newer 64-bit
  ARM device: real channel/EPG data, live playback, live
  timeshift seek (both Server-side and Local/`inputstream.ffmpegdirect`
  modes), recorded and in-progress recording playback and seek,
  catch-up playback, timer and recurring-rule creation, and real-time
  push updates. See [docs/BUILDING.md](docs/BUILDING.md)'s new Android
  section for build instructions and known limitations.

## [0.10.1] - 2026-09-15

Addon only -- neither companion plugin changed for this pass.

### Fixed

- **Channels with real, working catch-up/archive support were never
  actually marked as such to Kodi.** `GetChannels()` never set Kodi's own
  per-channel `hasarchive` flag, so it always reported `false` even
  though catch-up playback itself worked correctly once selected from
  the guide -- the channel-level flag Kodi (and, by extension, a skin's
  own catch-up-availability indicator) uses to know catch-up exists at
  all for a channel was simply never wired up. See
  [docs/CATCHUP.md](docs/CATCHUP.md) for the full root cause.

## [0.10.0] - 2026-09-12

Addon only, but this release also bundles the already-published
`timeshift_buffer` `0.6.2` security fix (see its own entry below) --
redeploy that plugin to Dispatcharr separately if you haven't already
applied it.

**The addon's Kodi id changed from `pvr.dispatcharr` to
`pvr.dispatcharr-unofficial`.** Same situation as the previous
`pvr.dispatcharrai` -> `pvr.dispatcharr` rename: Kodi treats an addon-id
change as a brand-new addon, not an in-place upgrade, so this is not a
seamless update -- install the new addon, copy your old `settings.xml`
over by hand (its format is unchanged), then disable the old addon once
the new one is confirmed working (see `docs/TROUBLESHOOTING.md`, "Two PVR
clients enabled at once"). The GitHub repository itself was also renamed to match
(`BruiserBrody17/pvr.dispatcharr-unofficial`); old repo URLs redirect
automatically.

The addon's name and description now explicitly say "Unofficial" and
state that this project isn't affiliated with, endorsed by, or
supported by the Dispatcharr project or by Kodi/Team Kodi -- visible in
Kodi's own add-on browser at install time, not just in this repo's own
docs.

## `timeshift_buffer` [0.6.2] - 2026-09-11

Plugin only -- the addon and `recording_edl` didn't change for this fix.
**Requires redeploying the updated plugin to Dispatcharr** for the fix to
take effect server-side.

### Fixed

- **Security: a caller-supplied `client_ip` on `start_buffer` was never
  validated before being interpolated into an HTTP header ffmpeg sends
  on its own connection to Dispatcharr's internal proxy.** A value
  containing embedded `\r\n` could smuggle a second, pipelined HTTP
  request onto that connection, appearing to originate from Dispatcharr's
  own loopback interface. Found via the same full-codebase security
  review that caught the `channel_uuid` path-traversal fix below.
  `client_ip` is now validated as a well-formed IP address before use;
  anything else is rejected (logged, buffer still starts normally
  without that attribution header) rather than used as-is. See
  `docs/TIMESHIFT.md`'s "client_ip header injection" section for the
  full write-up.

## [0.9.4] - 2026-09-11

Addon only -- neither companion plugin changed for this pass (a few of
this release's commits touch plugin doc/comment text for the rename
below, but not their behavior or version).

**The addon's Kodi id changed from `pvr.dispatcharrai` to
`pvr.dispatcharr`.** Kodi treats an addon-id change as a brand-new
addon, not an in-place upgrade, so this is not a seamless update:
install the new addon, copy your old `settings.xml` over by hand (its
format is unchanged), then disable the old addon once the new one is
confirmed working (see `docs/TROUBLESHOOTING.md`, "Two PVR clients enabled
at once"). The GitHub repository itself was also renamed to match
(`BruiserBrody17/pvr.dispatcharr`); old repo URLs redirect automatically.

### Fixed

- A series rule ("record all episodes"/"record only new episodes")
  could create successfully and report success, yet never actually
  schedule the upcoming episode. Root cause: a channel's own `tvg_id`
  can drift from what its effective (possibly overridden) EPG data
  actually resolves to, so the rule was silently created against the
  wrong EPG data. The addon now resolves the rule's tvg_id from the
  channel's real effective EPG data instead of the channel's own
  (possibly stale) field.
- A series rule's own row in Kodi's Timers list showed `12/31/1969` as
  its start/end time instead of a real date, since a series rule has no
  fixed schedule of its own. It now shows its earliest matched
  upcoming/in-progress recording's real time, and nests under it in
  Kodi's UI the same way a recurring rule already did.
- A recording's date badge could show a misleading, years-old date for
  a genuinely new episode of a long-running daily show -- the guide
  data's `<date>` field is a series-level placeholder for a show like
  that, not a real per-episode fact, when the guide provides no
  season/episode identifier alongside it. The addon now only shows a
  first-aired date/year when the guide data also identifies a real
  season or episode number.

### Changed

- A hot path during in-progress-recording playback that re-fetched and
  parsed every recording just to check one recording's status now
  fetches only that one recording instead.
- Recordings and timers are now cached for a short 2-second window
  (invalidated immediately on the addon's own writes) instead of being
  re-fetched from scratch on every one of Kodi's back-to-back
  count-then-list calls, cutting redundant REST traffic during normal
  browsing without adding any real staleness.

## [0.9.3] - 2026-09-10

Addon only, but this release also bundles the already-published
`timeshift_buffer` `0.6.1` security fix (see its own entry below) --
redeploy that plugin to Dispatcharr separately if you haven't already
applied it.

### Added

- Recording pre/post padding settings now grey out automatically when
  the configured Dispatcharr account isn't an admin -- pushing a
  padding change needs admin access, and Dispatcharr silently rejects
  the write otherwise, so this makes that limitation visible instead
  of a silent failure. Re-checked on every restart.
- A one-time startup warning if live TV pause/rewind
  (`live_timeshift_mode`) is set to Server-side but the configured
  account isn't an admin -- that combination fails live channel
  playback outright, not just timeshift, with previously nothing but a
  `kodi.log` line explaining why.

### Removed

- The "Extra padding for sports (minutes)" setting, and the automatic
  end-of-recording padding it applied to one-time recordings created
  from EPG entries tagged as sports. Originally added in `1.0.0`.

## `timeshift_buffer` [0.6.1] - 2026-09-10

Plugin only -- the addon and `recording_edl` didn't change for this fix.
**Requires redeploying the updated plugin to Dispatcharr** for the fix to
take effect server-side.

### Fixed

- **Security: a caller-supplied `channel_uuid` on any `run/` action
  (`start_buffer`, `stop_buffer`, `heartbeat`, `get_live_manifest`) was
  never validated as a real UUID before being used to build a
  filesystem path.** A value like `"../recordings"` could make
  `start_buffer`'s directory creation and a later `stop_buffer`/idle-
  reaper `shutil.rmtree()` operate entirely outside the plugin's own
  `storage_path`, deleting an arbitrary directory the Dispatcharr
  process can reach. Found via a full-codebase security review.
  `channel_uuid` is now validated as a well-formed UUID at the point
  every action resolves it, plus defensively wherever a filesystem path
  is actually built from it, in case a pre-fix Redis-stored buffer
  entry still carries an unvalidated value. See `docs/TIMESHIFT.md`'s
  "channel_uuid path traversal" section for the full write-up.

## [0.9.2] - 2026-09-09

Addon only -- neither companion plugin changed for this pass.

### Added

- Recordings can now be renamed from Kodi's own recordings list.
- Recordings now show their real file size.
- An in-progress recording can now be extended (add more time to a
  still-recording timer) directly from Kodi's Timers screen.
- The PVR backend version shown to Kodi is now Dispatcharr's real,
  live version instead of a placeholder string.
- Broader timezone coverage for the recurring-timer timezone setting
  (about twice as many zones now auto-detect their UTC offset,
  including daylight saving).

## [0.9.1] - 2026-09-08

Addon only -- neither companion plugin changed for this pass.

### Fixed

- The on-screen seek bar for server-side live TV pause/rewind didn't
  move when you seeked -- it kept climbing with real time regardless of
  where you'd rewound or fast-forwarded to, even though the actual
  playback position was correct. Now reflects the real position.
- The same seek bar bug, for playback of a recording that's still in
  progress.
- A rare but severe playback corruption (garbled video, audio badly out
  of sync, sometimes needing a restart) that some channels could hit
  after fast-forwarding all the way to the live edge. Fast-forwarding to
  live now leaves a little more buffer margin, which resolved it in
  testing.

## [0.9.0] - 2026-09-07

Versioning scheme change only -- no code changed in this entry. All three
pieces stepped back from `1.0.x` to `0.x`: addon `1.0.8` -> `0.9.0`,
`timeshift_buffer` `1.0.6` -> `0.6.0`, `recording_edl` `1.0.2` -> `0.2.0`.
This project is still single-user and still turning up real bugs in
testing, and depends on Dispatcharr, which is itself still pre-1.0
(`0.30.0`) -- `1.0.x` signaled more stability than actually existed. Per
SemVer, `0.x` means "still changing," which is the honest state of things
right now. Future `1.0.0` releases (for any of the three pieces) will
happen once that's genuinely true, not on a fixed schedule.

## [1.0.8] - 2026-09-07

Addon only -- neither companion plugin changed for this pass.

### Fixed

Three findings from a project-wide code review of the addon's full C++
source (following the same review already done for both companion
plugins), none reproduced live -- all defensive gaps caught by
deliberately re-checking the whole codebase for failure shapes already
found once elsewhere this cycle:

- The real-time-updates WebSocket client (`WebSocketClient::SendAll()`)
  had no overall deadline on a stalled/zombie connection, unlike its
  sibling read-side function -- could have silently hung the background
  update thread indefinitely. See `docs/API_NOTES.md`'s
  "`WebSocketClient::SendAll()` could hang this thread indefinitely"
  section.
- EPG broadcast IDs were computed from a channel id and only the low 16
  bits of each entry's start time, risking collisions between different
  programmes on the same channel roughly every 18.2 hours apart -- a
  real, non-negligible risk given how many entries a multi-day guide
  holds per channel. See `docs/EPG.md`'s "Broadcast IDs could collide
  across a channel's own EPG entries" section.
- An in-progress recording's HLS playlist duration parsing could hit
  undefined behavior (not a clean, catchable error) on a malformed
  `inf`/`nan` value. See `docs/RECORDINGS.md`'s entry on the same.

## `timeshift_buffer` [1.0.6] - 2026-09-07

Plugin only -- the addon didn't change for this fix, per the decoupled
versioning policy.

### Fixed

- A malformed `#EXTINF:` duration value (`inf`, not expected from
  ffmpeg in practice) in a channel's live playlist could fail the
  entire `get_live_manifest` fetch instead of just defaulting that one
  segment's duration to zero. Found via a follow-up audit prompted by
  an analogous fix in the companion `recording_edl` plugin (see below)
  -- every numeric conversion in this plugin was re-checked against the
  same failure shape. See `docs/TIMESHIFT.md`'s "A malformed `#EXTINF:`
  duration could fail the whole manifest fetch" section.

## `recording_edl` [1.0.2] - 2026-09-07

Plugin only -- the addon didn't change for this fix, per the decoupled
versioning policy.

### Fixed

- A single malformed line in a recording's `.edl` file (a `nan` or
  `inf` timestamp -- not expected from comskip in practice, but not
  something a parser reading a file should assume) could take down the
  entire `get_edl` result for that recording instead of just being
  skipped, showing zero commercial markers rather than whatever other
  entries were valid. Found via a comparative architecture review of
  the plugin (the same pass that reviewed `timeshift_buffer` earlier).
  See `docs/RECORDING_EDL.md`'s "A malformed `.edl` line could take
  down the whole result, not just itself" section.

## [1.0.7] - 2026-09-07

`timeshift_buffer` also bumped, to its own independent `1.0.5` -- this
release **requires redeploying the updated plugin to Dispatcharr** for
the plugin-side half to take effect.

### Fixed

- Live TV server-side timeshift: a second, distinct freeze from the
  1.0.6 fix below, reported immediately after upgrading -- playback
  could still stall permanently, this time within seconds of opening,
  with `ffmpeg`'s own demuxer logging `Packet corrupt`. Root cause: if
  the plugin ever reports a segment's byte size before a write has
  fully settled, this addon locks that size in permanently and every
  *later* segment's computed position silently drifts out of alignment
  with its real file for the rest of the session -- producing
  corrupted-looking playback with no error anywhere, since each
  individual read still "succeeds." Fixed at both ends: the plugin no
  longer trusts a cached size for the newest segment on any given call,
  and the addon now cross-checks the real size the file server reports
  on every read against what it has cached, treating any disagreement
  as an immediate, clearly-logged failure instead of silent corruption.
  See `docs/TIMESHIFT.md`'s "1.0.6 follow-up: a second, distinct freeze"
  section for the full investigation, including what was ruled out.
- `timeshift_buffer`: found via the diagnostic above actually catching a
  real, live disagreement -- switching away from a channel and back
  could still hit the same "wrong cached segment size" failure, this
  time because the plugin's own manifest cache wasn't invalidated
  reliably across a buffer restart in a multi-worker deployment (a
  channel's new ffmpeg process reuses the same segment filenames and
  sequence numbers as its previous instance, and a worker holding a
  stale cache entry from the old instance had no way to know it was
  gone). An initial fix tying cache entries to the buffer's process ID
  was itself confirmed live to have a gap under heavy testing churn --
  OS pids get recycled, and a stale entry tagged with a since-reassigned
  pid passed the check it should have failed. Fixed properly by keying
  on the buffer's own access token instead (already a fresh, random
  value per genuine instance, with no reuse risk regardless of churn).
  See `docs/TIMESHIFT.md`'s "1.0.7 follow-up #2" section, including the
  "pid-based version wasn't good enough" update.

## [1.0.6] - 2026-09-07

Addon only -- `timeshift_buffer` didn't change for this fix.

### Fixed

- **1.0.5 regression:** Live TV server-side timeshift could get
  permanently stuck in "buffering" and never recover, reproduced on the
  very first playback attempt after upgrading to 1.0.5. Caused by the new
  per-viewer heartbeat (added in 1.0.5) riding along on the same thread
  Kodi's own demuxer depends on for continuous reads, with no bound on
  how long that call could take -- an ordinary transient network hiccup
  at the wrong moment (roughly every 4 minutes, whenever the access token
  needed a routine refresh) could stack into minutes of blocking on a
  single read call, long enough to permanently stall playback even after
  the slow call eventually completed. Fixed by bounding the heartbeat to
  a short, fixed 2-second timeout and never letting it trigger a token
  refresh or re-login itself. See `docs/TIMESHIFT.md`'s "1.0.5
  regression: the new per-viewer heartbeat could stall playback
  permanently" section for the full root cause.

## [1.0.5] - 2026-09-07

Addon only. `timeshift_buffer` also bumped, to its own independent
`1.0.2` (per the decoupled versioning policy) -- the addon-side and
plugin-side halves below are paired, so this release **requires
redeploying the updated `timeshift_buffer` plugin to Dispatcharr** for
any of it to take effect server-side. All three items found via a
comparative architecture review of the plugin's own implementation, not
user reports or live incidents.

### Fixed

- Live TV server-side timeshift: a viewer that crashed (force-quit,
  network drop) without cleanly stopping could leave its own reference-
  count entry stuck on the shared buffer forever, silently preventing the
  *next* viewer's clean stop from actually tearing the buffer down --
  defeating the fast-teardown guarantee the whole viewer reference-
  counting design depends on. Fixed by tracking each viewer's own
  last-seen time separately instead of one buffer-wide heartbeat; the
  addon now pings the plugin with a per-viewer heartbeat every 10s while
  a stream is open. See `docs/TIMESHIFT.md`'s "A crashed viewer's own
  reference-count entry never got cleaned up" section.
- Live TV server-side timeshift: the plugin's own segment/playlist file
  server (a separate port from Dispatcharr's own, exposed the same way
  per the plugin's own setup instructions) had no access control at all
  -- anyone who could reach that port could read any channel's currently-
  buffered live segments with zero Dispatcharr credentials. Fixed by
  requiring a per-buffer access token, issued only via the already
  admin-gated `start_buffer` action. See `docs/TIMESHIFT.md`'s "The
  plugin's own file server had no access control at all" section.

### Changed

- `timeshift_buffer`'s `get_live_manifest` action no longer rebuilds its
  entire response from scratch on every call -- at this plugin's own
  defaults that was up to 1,800 `stat()` syscalls and a full playlist
  re-parse for a call that found nothing new, and it's called far more
  often than the buffer could possibly have grown. Now caches per-worker-
  process and only re-stats genuinely new segments. See
  `docs/TIMESHIFT.md`'s "`get_live_manifest` rebuilt its whole response
  from scratch on every call" section.

## [1.0.4] - 2026-09-06

Addon bumped to 1.0.4. Both companion plugins also bumped, to their own
independent `1.0.1` (per the decoupled versioning policy) -- not tied to
this addon release number.

### Changed

- Trimmed the longest addon-settings help texts (`live_timeshift_mode`,
  the recording-padding/recurring-timezone settings, sports padding,
  catch-up seek, real-time updates -- several were 800-1,260 characters,
  slow-scrolling walls of text in Kodi's help popup). Cut down to the
  essential decision-relevant info, with a pointer to the relevant
  `docs/*.md` file for anyone who wants the full explanation. Also fixed
  a rendering artifact (extra-looking spacing) in `live_timeshift_mode`'s
  help text caused by a repeated `" -- "` separator.
- `Recurring timer: manual timezone offset from UTC` is now greyed out
  and uneditable whenever `Recurring timer: timezone` is set to anything
  other than "Manual", since it has no effect in that case.
- Trimmed the longest help text in both companion plugins' own settings
  (`timeshift_buffer`'s idle-timeout and test-channel-UUID fields,
  `recording_edl`'s test-recording-ID field) the same way, for the same
  reason -- same content, tighter wording. Both plugins bumped to
  `1.0.1` for this (their own independent version, per the decoupled
  versioning policy -- the addon didn't change).

## [1.0.3] - 2026-09-06

Addon only.

### Fixed

- Live TV server-side timeshift: if the buffer died mid-playback (not
  just failing to start), playback froze indefinitely with no error --
  the addon kept silently retrying forever instead of recognizing the
  buffer was gone. Found via a comparative-architecture review against
  `pvr.hts`/Tvheadend. See `docs/TIMESHIFT.md` for the full root cause.
- If Kodi ever requested a second concurrent PVR instance, creating it
  could silently break settings-apply-live for the first one. Not known
  to have happened in practice -- hardened defensively. See
  `docs/API_NOTES.md`'s "Single-instance assumption" section.

### Added

- The optional real-time-updates WebSocket now reconnects immediately on
  an OS/device wake from sleep, instead of waiting out however much of
  its current (up to 60s) reconnect backoff was still left. See
  `docs/API_NOTES.md`'s "OS sleep/wake" section.
- A one-time recording created directly from an EPG entry Dispatcharr's
  guide data tags as sports can now get extra end-of-recording padding on
  top of the normal recording padding, since sports broadcasts commonly
  run long in a way scripted programming doesn't (new
  `sports_extra_padding_minutes` setting -- off by default, opt-in).
  Doesn't apply if the timer's end time has already been manually
  adjusted, or to recurring/series rules. See `docs/EPG.md`'s "Sports
  events get extra recording padding automatically" section (removed
  in a later release).

## [1.0.2] - 2026-09-06

Addon only, same as 1.0.1.

### Fixed

- **1.0.1 regression, macOS only:** opening an in-progress recording could
  crash Kodi outright (a real concurrency bug in macOS's own system
  libcurl, triggered by 1.0.1's concurrent segment-probing). Fixed by no
  longer sharing the connection cache specifically for that concurrent
  probe burst -- see `docs/RECORDINGS.md` for the full root cause. The
  speed fix from 1.0.1 is unaffected: still ~5-6s to open a multi-hour
  in-progress recording cold, near-instant on a reopen.
- A self-heal API-key regeneration during an in-progress recording's open
  or a completed recording's read could immediately kill the playback
  that had just started, prompting a spurious "needs to restart" dialog.
  Not a regression from the macOS crash fix above or the 1.0.1 speed fix
  below -- an older, separate bug this session's testing happened to
  surface. See `docs/RECORDINGS.md` for the
  full root cause.

## [1.0.1] - 2026-09-06

Addon only -- neither companion plugin changed, so neither's own version
moved (see `CLAUDE.md`'s versioning note: the addon and each plugin version
independently as of this release).

### Fixed

- Opening an in-progress recording got slower the longer it had already
  been recording, and re-paid that full cost on every open, not just the
  first -- a ~2h-in recording took 29.4s to open. Fixed by probing new
  segments' byte sizes concurrently instead of one at a time, and caching
  already-probed segments across opens for the same recording (see
  `docs/RECORDINGS.md` for the full root cause). Confirmed live: the same
  kind of open now takes ~4.7s cold, and well under a tenth of a second on
  a reopen.

## [1.0.0] - 2026-09-05

### Changed

- `live_timeshift_mode` now defaults to `Off` instead of `Server-side`.
  A fresh install with no admin account or `timeshift_buffer` plugin set
  up was hard-failing every live channel; `Off` plays live TV immediately
  with zero extra setup. Existing installs are unaffected -- this only
  changes what a brand-new profile starts with.
- Clarified in the docs (no behavior change): both companion plugins
  (`timeshift_buffer` and `recording_edl`) require a genuine Dispatcharr
  **admin** account -- a blanket restriction in Dispatcharr's own plugin
  API, not something specific to either plugin. Native channel/EPG/
  recording access does not need admin.
- Clarified in the docs (no behavior change): pushing a recording-padding
  change back to Dispatcharr also needs an admin account (reading the
  current value doesn't). A non-admin push currently fails silently --
  not yet fixed, just now documented.
- All three READMEs rewritten to be concise; engineering narrative moved
  into `docs/`.
- `timeshift_buffer` plugin tuning, found via real hardware/load testing:
  `segment_seconds` default lowered 6s -> 2s and `idle_timeout_seconds`
  default lowered 120s -> 30s (both for snappier catch-up and faster
  cleanup of abandoned buffers), and ffmpeg's SIGTERM-to-SIGKILL grace
  period on stop shortened 5s -> 2s. A buffer that can't start because a
  provider's own concurrent-stream limit is already exhausted now fails
  fast instead of hanging for a slow timeout.
- `recording_edl` plugin: diagnostic action results (e.g. the `.dvr_*_hls`
  cleanup actions) now surface through Dispatcharr's own result toast
  instead of a field nothing displayed; added a `test_recording_id`
  setting for easier manual testing from the Plugins page.

### Added

- **`Local` live-TV pause/rewind reintroduced** (`live_timeshift_mode`
  value `1`): real pause/rewind buffered entirely on the Kodi device via
  `inputstream.ffmpegdirect`, needing no Dispatcharr admin account and no
  server-side plugin. Fills the gap `Off`'s new default leaves for anyone
  who wants live pause/rewind without granting admin access.
- `recording_edl` plugin: orphaned `.edl`/`.logo.txt` sidecar file cleanup,
  and `.dvr_*_hls` staging-directory diagnostics plus cleanup of
  confirmed-orphaned ones.
- Recurring (day-of-week) timers now auto-compute their UTC offset for
  ~25 common timezones instead of requiring manual entry, staying correct
  across DST transitions.
- Both companion plugins (`timeshift_buffer`, `recording_edl`) are now
  packaged as downloadable zip assets on GitHub Releases, alongside the
  addon itself -- previously only the addon had a release zip.
- `inputstream.ffmpegdirect` declared as an optional addon dependency, so
  Kodi's own addon info reflects the relationship.

### Removed

- `timeshift_buffer`'s `snapshot_buffer` plugin action -- superseded by
  later fixes to seeking directly against the live buffer, so the
  workaround it existed for is no longer needed.

### Fixed

- Recording playback failing immediately after stopping a recording,
  while Dispatcharr was still finalizing the HLS-to-MKV concat in the
  background.
- Live-edge seek stall on in-progress (still-recording) playback.
- A crash-prone catch-up-retry calculation (could collapse to almost no
  retry budget on an unlucky short segment, ending playback outright) --
  previously fixed only for live-TV timeshift, now also applied to
  in-progress-recording playback, which had the same bug.
- An invalid XML comment that broke CoreELEC builds specifically (not
  caught by Windows/macOS/Linux builds, which don't validate addon.xml as
  strictly).
- README incorrectly claimed a second device joining an already-running
  server-side timeshift buffer could rewind into another device's earlier
  viewing history. Live-tested and found false: the underlying buffer
  *process* is genuinely shared per-channel, but each device's own
  rewind window is still capped to its own viewing session either way --
  corrected, with the accurate explanation moved into
  `timeshift_buffer`'s own README.

## [1.0.0-beta.3] - 2026-09-04

### Fixed

- Provider concurrent-stream-limit failures when switching or stopping a
  live channel.

## [1.0.0-beta.2] - 2026-09-04

### Fixed

- Concurrent live-timeshift viewers killing each other's buffers -- a
  second device opening the same channel could kill the first device's
  still-playing buffer outright.
- CI packaging so a tagged release actually gets its build zips attached
  (was silently broken).

## [1.0.0-beta.1] - 2026-09-04

Re-verified `0.4.0`'s fixes on real Linux hardware; no
functional changes of its own.

## [0.4.0] - 2026-09-04

### Fixed

- Recurring-rule flooding, a settings-restart quirk, and live-timeshift
  stability issues -- all found via real CoreELEC/ODROID N2+ hardware
  testing.

## [0.3.0] - 2026-09-03

### Added

- Timer editing in place (`UpdateTimer()`) for all timer types, instead
  of delete-and-recreate.
- Recording folder organization and global recording padding as an addon
  setting.
- Recurring (day-of-week) timer rules.
- Commercial-break markers (comskip EDL) on the recording seekbar.

### Changed

- Settings apply live instead of requiring a Kodi restart.
- Channel/EPG loading moved to a background thread instead of blocking
  Kodi's calling thread.
- Reintroduced `Off` as a `live_timeshift_mode` option.

### Fixed

- Data races on the JWT token pair and API key across concurrent threads.

## [0.2.0] and earlier

Initial development and scaffold -- this project's first tagged release.
