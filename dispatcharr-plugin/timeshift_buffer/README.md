# Timeshift Buffer (Dispatcharr plugin)

Server-side rolling live-TV buffer per channel, held by Dispatcharr
itself. `pvr.dispatcharr-unofficial` uses it to give live TV real pause, rewind,
fast-forward, and live-follow -- no extra step, just plain Play.

Set the addon's **Live TV pause/rewind (timeshift)** setting to **Server-side (Dispatcharr plugin)** to use it.
How it is built, and why, is in [docs/TIMESHIFT.md](../../docs/TIMESHIFT.md) in the main repo.

## How it works, briefly

The plugin keeps one rolling buffer per channel on the Dispatcharr server, shared by every device watching that
channel, and deletes it as soon as the last viewer stops. Each device can rewind only as far back as it has itself been
watching since it opened the channel.

## Disk use, and watching live while a recording runs

- Each channel being watched uses up to about twice the **Buffer length (minutes)** on disk, under the **Buffer
  storage path**: about 9 GB at 10 Mbit/s with the default 60 minutes (the plugin keeps the older half a while longer, so
  a viewer still reading a segment is not cut off). It is deleted as soon as the last viewer stops.
- Lower **Buffer length (minutes)** to shrink it (15 minutes is about a quarter; rewind depth shrinks to match).
- Limits: 1440 minutes and 7200 segments. Past 4 hours, raise **Segment length** from its default 2 seconds (a day
  needs 12), or the buffer stops at 7200 segments and Dispatcharr's log says so. Longer segments start a channel slower
  and about three segments further behind live.
- The buffer is one `ffmpeg` (4.4 or newer) that copies the stream without re-encoding.

If Dispatcharr is also recording that channel, the recording and the buffer share the channel's one connection to your
provider (no second slot is used), but each keeps its own copy of the data. To watch without a buffer while a
recording of the current programme runs, answer **Play recording** at Kodi's "Play recording / Switch to channel"
prompt: Kodi then opens the recording itself, with pause, seek and rewind, and no buffer is started. It ends when the
recording ends. Kodi shows that prompt only when a recording matches the programme on air, so a recording started
without guide data has none; open it from Kodi's Recordings list instead.

## Installing

1. Download `timeshift_buffer.zip` from the
   [latest release](https://github.com/BruiserBrody17/pvr.dispatcharr-unofficial/releases)'s Assets. In Dispatcharr
   open **Plugins → My Plugins**, click **Install Plugin** and upload the zip. (Dispatcharr 0.33 and older: the Plugins
   page's **Import** button.)
2. Switch on **Enable now** in the same dialog and click **Enable** (or later: the plugin card's **…** menu → **Enable
   plugin**), then confirm with **I understand, enable**. Like every Dispatcharr plugin, it runs server-side code.

   Working from a repo checkout instead: copy this folder to `/data/plugins/timeshift_buffer/` inside the container
   (Dispatcharr's plugins folder unless `DISPATCHARR_PLUGINS_DIR` overrides it) and click **Reload All Plugins**. The
   folder name must be exactly `timeshift_buffer`, or every call fails with "Plugin not found" (the release zip is
   already right).
3. **Set Buffer storage path (`storage_path`) to real, persistent storage** before using it -- left on the container's
   own unmapped filesystem, continuous rolling writes will fill up whatever's backing that (often a small cache volume)
   fast.
4. **Publish the Buffer server port (`http_port`, default `9192`)** in your container config, the same way `9191`
   already is, with the same number as in the setting (on a modular install, below, on the Celery container). If they
   differ, the buffer starts but Kodi can't read it and says so in a notification. To check from the Kodi device,
   `curl -i http://<host>:9192/`: `404 Not Found` means it is reachable; "connection refused" or a hang means it is
   not. Kodi reads this port over plain HTTP, even with the addon's HTTPS option on, with the buffer's access token in
   each URL, so keep it on a network you trust and never forward it to the internet.
5. Check **Internal base URL** matches how this plugin reaches Dispatcharr's
   own web service from inside the container (default
   `http://127.0.0.1:9191`). Left at that default, the port follows `DISPATCHARR_PORT` if you set it, and on a modular
   install the plugin uses the address Dispatcharr's own recordings use, usually `http://web:9191`.
   Don't put a username or password in it: any standard Dispatcharr account, not only an admin, can read this plugin's
   saved values.
6. The account calling these actions must be a Dispatcharr **admin**
   account (`user_level >= 10`).
7. If you have narrowed **Settings → Network Access → Stream Endpoints**, it must allow each Kodi device's address **and**
   loopback (`127.0.0.1`). The buffer reads the stream from inside the container: most channels are checked against
   the Kodi device's own address (as Kodi sees it on its local network, which is not the same address behind NAT or a
   VPN), and channels whose stream profile is Redirect against loopback. A refused start shows in Kodi's and
   Dispatcharr's logs as "the stream was refused with HTTP 403".
8. If the account has a stream limit in Dispatcharr, each buffer counts towards it. At the limit Dispatcharr by default
   ends one of the account's other streams to make room. If it is set not to, or can't, the start is refused and shows
   as "the stream was refused with HTTP 429".

### Modular installs (Dispatcharr 0.34 and later)

Dispatcharr's default `docker-compose.yml` runs the web service and the Celery worker in separate containers. From
Dispatcharr 0.34 plugin actions run in the Celery worker, so this plugin's buffers and its file server run in the
Celery container:
- Publish the Buffer server port on the `celery` service (for example `- 9192:9192` under its `ports:`).
- Leave **Internal base URL** at its default, or set it to the web container's address (`http://web:9191` with the
  default compose file). `127.0.0.1` inside the Celery container is not Dispatcharr; a start that cannot connect shows
  in Kodi's and Dispatcharr's logs as "the buffer could not connect to ...".
- In step 7 above, the Celery container's own address (on its Docker network) takes loopback's place. If you set
  `DISPATCHARR_TRUSTED_PROXIES`, include that address too, or every buffer is judged by it instead of by the Kodi
  device's address.

## Testing manually

Open the plugin's page (**Plugins → My Plugins**, click **Timeshift Buffer**), paste a channel's UUID into **Test
channel UUID**, then use these under **Actions**:

| Action | Button | What it does |
|---|---|---|
| Start Buffer (manual test) | **Start Test Buffer** | Starts a buffer for the test channel and prints a playlist URL to try |
| Get Live Manifest (manual test) | **Get Test Manifest** | Shows the test channel's current segment list |
| List Active Buffers | **Refresh List** | Lists every running buffer |
| Stop Buffer | **Stop Test Buffer** | Stops the test channel's buffer and deletes its files |
| Stop All Buffers | **Stop Everything** | Stops every buffer, for every viewer; cleanup if something is stuck |
| Scrub Orphaned Buffer Directories | **Scrub Now** | Deletes leftover buffer folders nothing is using; the plugin also does this by itself on a timer |
| Heartbeat | **Run** | Refreshes the test channel's idle timeout. The Kodi addon uses it to keep a buffer alive; there is nothing to check by hand |

Segments and a playlist should appear under the storage path. The file server answers 403 to a request for a buffer's files
without that buffer's access token, so use the URL **Start Test Buffer** prints
(`http://<dispatcharr-host>:<port>/<channel-uuid>/live.m3u8?token=...`); a plain URL without `?token=` is refused on
purpose. A buffer started by the Kodi addon gets its token in the response instead and never prints it.

## Notes

- Don't share one storage path between two Dispatcharr instances that can see each other's processes (the same
  container, or `--pid=host`): each treats a buffer folder its own Redis doesn't know as abandoned and stops the ffmpeg
  that owns it, after five minutes or as soon as the plugin is disabled in either.
- Buffers that were running when Dispatcharr restarted leave their folders under **Storage path**, several gigabytes each
  after a long session. The plugin deletes them the next time someone plays a channel in Server-side mode. If you have
  stopped using that mode, press **Scrub Now** (above) once.

## Updating the plugin

Upload the new zip the way you installed it and answer **replace** when Dispatcharr says the plugin is already
installed. Don't delete the old one first: deleting a plugin discards its settings, so **Storage path**, **Buffer server
port** and the rest would go back to their defaults.

Then restart Dispatcharr. A per-plugin disable/enable is not enough for the plugin's background file server to pick up
new code.
