#!/usr/bin/env python3
"""Builds the Dispatcharr plugin zips, the one definition of what a plugin zip holds.

CI's package-dispatcharr-plugins job and docs/BUILDING.md's by-hand rebuild both run this, and
tools/check_release_zip.py holds a release's plugin zips against plugin_members() over the tag's own tree.

A zip holds the plugin's own folder (Dispatcharr identifies a plugin by the folder name inside the zip, not by the
zip's name; a mismatch 404s every call with "Plugin not found"), less the folder's tests/ (Dispatcharr loads only
plugin.py and plugin.json, and the tests need this repository's layout and pytest: over half of timeshift_buffer's
zip by size) and any __pycache__/ a local run left. Every entry is stamped with the commit's time in UTC and carries
no extra field, which tools/normalize_zip.py --check and the release gate require: Info-ZIP's `zip` stored each
entry's local time beside its UTC time, which publishes the build machine's timezone. Modes are fixed (0755 for a
folder or an executable file, 0644 otherwise), so the zip depends only on the committed files.

usage: zip_plugins.py <commit-unix-time> <dispatcharr-plugin dir> <out dir> <plugin> [<plugin> ...]
       writes <out dir>/<plugin>.zip for each plugin
"""

import os
import stat
import sys
import time
import zipfile

PLUGINS = ("timeshift_buffer", "recording_edl")
PLUGIN_TESTS, PYCACHE = "tests", "__pycache__"


def plugin_members(plugin_source, plugin):
    """[(member name, path on disk or None for a folder)] of the plugin's zip, folders before what they hold."""
    members = []
    for root, dirs, names in os.walk(os.path.join(plugin_source, plugin)):
        relative = os.path.relpath(root, plugin_source).replace(os.sep, "/")
        dirs[:] = sorted(d for d in dirs if d != PYCACHE and not (relative == plugin and d == PLUGIN_TESTS))
        members.append((relative + "/", None))
        members.extend((relative + "/" + name, os.path.join(root, name)) for name in sorted(names))
    return members


def build(plugin_source, plugin, out_path, commit_time):
    """Writes the plugin's zip to `out_path`. Returns the number of entries."""
    stamp = time.gmtime(commit_time)[:6]
    if stamp[0] < 1980:  # the zip format cannot represent earlier dates
        stamp = (1980, 1, 1, 0, 0, 0)
    members = plugin_members(plugin_source, plugin)
    with zipfile.ZipFile(out_path, "w") as archive:
        for name, path in members:
            info = zipfile.ZipInfo(name, date_time=stamp)
            info.create_system = 3  # Unix, so external_attr's high half is read as the mode
            if path is None:
                info.external_attr = (stat.S_IFDIR | 0o755) << 16 | 0x10  # 0x10: the MS-DOS directory flag
                archive.writestr(info, b"")
                continue
            executable = os.stat(path).st_mode & stat.S_IXUSR
            info.external_attr = (stat.S_IFREG | (0o755 if executable else 0o644)) << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            with open(path, "rb") as handle:
                archive.writestr(info, handle.read())
    return len(members)


def main(argv):
    if len(argv) < 5:
        print(__doc__, file=sys.stderr)
        return 2
    try:
        commit_time = int(argv[1])
    except ValueError:
        print("the commit time must be a unix timestamp, got %r" % argv[1], file=sys.stderr)
        return 2
    plugin_source, out_dir = argv[2], argv[3]
    for plugin in argv[4:]:
        if plugin not in PLUGINS:
            print("unknown plugin %r (known: %s)" % (plugin, ", ".join(PLUGINS)), file=sys.stderr)
            return 2
        if not os.path.isfile(os.path.join(plugin_source, plugin, "plugin.py")):
            print("%s has no %s/plugin.py" % (plugin_source, plugin), file=sys.stderr)
            return 2
    os.makedirs(out_dir, exist_ok=True)
    for plugin in argv[4:]:
        out_path = os.path.join(out_dir, plugin + ".zip")
        count = build(plugin_source, plugin, out_path, commit_time)
        print(
            "%s: %d entries stamped %s"
            % (out_path, count, time.strftime("%Y-%m-%d %H:%M:%SZ", time.gmtime(commit_time)))
        )
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
