# Recording EDL (Dispatcharr plugin)

Exposes a completed recording's comskip-generated `.edl` file (commercial
break markers) over Dispatcharr's plugin `run/` API, so `pvr.dispatcharr-unofficial`
can show skip/highlight markers on Kodi's own seekbar. Also provides
cleanup for two Dispatcharr-core issues it never handles on its own: `.edl`/
`.logo.txt` sidecar files and `.dvr_*_hls` staging directories left behind
by a deleted or failed recording.

Root causes, verification, and the incidents that shaped the safety
scoping below are in [docs/RECORDING_EDL.md](../../docs/RECORDING_EDL.md)
in the main repo.

## Installing

1. Download `recording_edl.zip` from the
   [latest release](https://github.com/BruiserBrody17/pvr.dispatcharr-unofficial/releases)'s Assets. In Dispatcharr
   open **Plugins → My Plugins**, click **Install Plugin** and upload the zip. (Dispatcharr 0.33 and older: the Plugins
   page's **Import** button.) Working from a repo checkout instead: copy this folder to `/data/plugins/recording_edl/`
   and click **Reload All Plugins**; the folder name must be exactly `recording_edl`.
2. Switch on **Enable now** in the same dialog and click **Enable** (or later: the plugin card's **…** menu → **Enable
   plugin**), then confirm with **I understand, enable**.
3. The account calling these actions must be a Dispatcharr **admin**
   account (`user_level >= 10`) -- same requirement as `timeshift_buffer`.
4. In Dispatcharr's **Settings → DVR**, switch on **Enable Comskip (commercial detection after recording)** and set
   **Comskip mode** to **Mark (store timestamps, keep file intact)**. **Cut** removes the commercials from the file
   instead, so there is nothing to mark.

Nothing to set in the plugin or in Kodi: recordings made from then on show the markers on Kodi's seekbar.

To update, upload the new zip the same way and answer **replace** when Dispatcharr says the plugin is already
installed. Don't delete the old one first: deleting a plugin discards its settings.

## Actions

| Action | What it does | Destructive? |
|---|---|---|
| `get_edl` | Returns a recording's comskip EDL entries (`{"recording_id": <id>}`). Empty list, not an error, if comskip never ran or ran in "cut" mode. | No |
| `scrub_orphaned_sidecars` | Removes `.edl`/`.logo.txt` files whose recording is gone, then any folder left empty (including ones already empty). Only inside your DVR path templates' folders; see the limits below. | **Yes** -- confirm dialog |
| `list_dvr_hls_staging_dirs` | Classifies every `.dvr_*_hls` directory found -- under `/data/recordings` and under any library an absolute DVR path template points at -- as `active`, `preserved_failure`, `referenced`, `unrecognized`, or `orphaned` (see table below). Reports only, changes nothing. | No |
| `delete_orphaned_dvr_hls_dirs` | Deletes only directories `list_dvr_hls_staging_dirs` classified `orphaned` -- never based on whether a directory is empty. | **Yes** -- confirm dialog |

`scrub_orphaned_sidecars` never touches the bare `/data/recordings` root, `/data`, Dispatcharr's own folders beside
the recordings (`/data/db`, `/data/plugins` and the like; each of these also when mounted somewhere else, such as a
bind mount) or anything dot-prefixed, and never follows a symbolic link (a template folder reached through one is
skipped with an error; point the template at the real folder). It also does not look in the fallback folders
Dispatcharr uses when a template cannot be filled in (`TV_Shows/`, `Movies/` or the TV fallback folder under
`/data/recordings`), so sidecars left there stay.

`.dvr_*_hls` classifications:

| classification | meaning |
| --- | --- |
| `active` | A Recording row with `status: recording` still points here. Never touched. |
| `preserved_failure` | Concat failed; Dispatcharr kept this as the only surviving copy. Never touched. |
| `referenced` | A Recording row exists but the signal above isn't confirmed. Needs manual review. |
| `unrecognized` | No Recording row with that id exists, but the folder holds something other than staging files, so it may be a library folder with recordings in it. Never touched; the action's message gives its full path, so look inside before removing it by hand. |
| `orphaned` | No Recording row with that id exists at all and only staging files are inside -- the only category `delete_orphaned_dvr_hls_dirs` acts on. |

## Testing manually

Open the plugin's page (**Plugins → My Plugins**, click **Recording EDL**) and run an action under **Actions**
(destructive ones ask for confirmation first; `get_edl` uses the recording id in the **Test recording ID** setting), or
call it directly:

```bash
curl -X POST http://<host>:9191/api/plugins/plugins/recording_edl/run/ \
  -H "Authorization: Bearer <admin JWT>" \
  -H "Content-Type: application/json" \
  -d '{"action": "get_edl", "params": {"recording_id": 1}}'
```

Swap `"action"` for `scrub_orphaned_sidecars`, `list_dvr_hls_staging_dirs`,
or `delete_orphaned_dvr_hls_dirs` (all take `"params": {}`) to run the
others the same way.
