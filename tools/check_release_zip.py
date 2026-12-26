#!/usr/bin/env python3
"""The privacy gate every release zip passes, whoever built it (CI or by hand): exits 1 when one fails.

A release zip is what a stranger downloads, so it must not say where or by whom it was built. This is the one
check CI runs on the zips it builds and the one a release is cut with for the hand-built ones (macOS, Android,
CoreELEC), so no platform gets a weaker gate than another. Per zip it checks:

- zip metadata: no extra field on any entry, in the central directory or in an entry's own local header (the
  extended-timestamp field is the build machine's timezone, the Info-ZIP Unix field is its uid/gid), one timestamp
  shared by every entry (what tools/normalize_zip.py writes: a zip made without it carries the build machine's local
  clock, whose difference from the commit or upload time is its timezone), no zip comment and no entry comment, no
  byte of the file outside its entries, central directory and end record (prepended data or a gap between entries,
  which every unzipper skips and an entry-by-entry scan never reads), no directory entry carrying data, no local
  header or data descriptor that differs from the central directory (its name, time, flags, method, CRC or sizes), no
  central entry with a disk number, internal attributes or low external-attribute bits beyond the few real writers
  set, no encrypted entry, no absolute, `..` or drive-letter entry names, no entry name holding a build-machine path
  or a blocklist term (read as its stored bytes, as UTF-8 and as zipfile reads it), no entry name repeated (compared
  without case: zipfile reads the last copy and Kodi the first) or holding a control character (zipfile cuts a name
  at a NUL), no compression method but stored or deflated (the two Kodi reads), no byte of an entry's data that
  decompression does not return (after a deflate stream's end, past the file's size, or a stored entry longer than
  its file), no symlink pointing outside the zip, no archive inside the zip (its contents would go unchecked), no
  debug-symbol or log members (`.pdb`, anything in a `.dSYM` bundle, `.debug`, `.map`, `.log`), no desktop folder
  metadata (`.DS_Store`, `._*`, `__MACOSX/`, `Thumbs.db`, `desktop.ini`);
- every member's bytes, as plain text and as UTF-16 (Windows binaries keep wide strings), for build-machine paths
  (`/home/`, `/Users/`, `/root/`, `/var/folders/`, `/media/`, `/run/media/`, `/Volumes/`, a CI runner's work
  directory, a `C:\\` or `C:/` path, a UNC path) except the few known-benign upstream strings in ALLOWED_PATH_STRINGS,
  each with the reason it is safe. For these and the blocklist below, the page checksums of a macOS library's code
  signature are left out where they match the page they cover (verified_code_hashes());
- every member's bytes for each term of a private blocklist (one term per line, case-insensitive, a term with a
  letter beyond ASCII also matched in the member's text decoded as UTF-8 and normalised to NFC, and in its bytes as
  cp1252 and latin-1, the 8-bit code pages a Windows narrow string or a text file can be stored in; the file is
  never in the repository: `--blocklist FILE`, else `$PRIVACY_BLOCKLIST`, else `~/.privacy-blocklist.txt`);
  `--require-blocklist` fails when none is found or the one found has no terms, which is how a release is cut -- CI
  has no blocklist and checks the patterns only; a `--blocklist` path or a set `$PRIVACY_BLOCKLIST` that does not
  exist is an error, never a fallback to another list;
- ELF members: no `.debug_*`, `.zdebug_*` or `.symtab` section (an unstripped library carries the build machine's
  source paths, which is how the hand-built Android libraries once shipped them);
- the generic Linux zip (`-linux.zip`): no symbol-version need on libcurl in any ELF member. Linked against Debian's
  or Ubuntu's libcurl, a library needs `CURL_OPENSSL_4`, which LibreELEC 13's libcurl does not define, so Kodi there
  will not load it (not privacy, but this is the one check every release zip passes). The CoreELEC zips are built
  against their own system's libcurl, whose versions they may need (CoreELEC 21's defines `CURL_OPENSSL_4`);
- a repository addon's `addon.xml` (one declaring `xbmc.addon.repository`): no `http://` URL. Its index is read with
  hashes off, so a plain-HTTP index, checksum or datadir lets anyone on a user's network choose what Kodi installs.

An empty `--blocklist` or `--expect-release` (an unset shell variable) is an error, as is a VERSION that is not three
dot-separated numbers. `--expect-release VERSION` additionally fails unless the given zips are exactly the release's
asset set, so a platform cannot be left out of a release by forgetting a step, and checks what is inside them, so a
stale or mixed-up zip renamed to the new release's name does not pass:

- each addon zip holds only `pvr.dispatcharr-unofficial/`, its `addon.xml` carries that id and VERSION (CoreELEC's,
  VERSION plus its package revision), and the library it names is the binary its asset name promises (a PE x86-64
  DLL for Windows, a Mach-O arm64 one for macOS, an ELF of the right class and machine for the rest) and a regular
  entry, not a symlink (Kodi installs a symlink entry as a file holding its link text);
- the six addon zips share one timestamp (one tag, one normalisation), declare the same `kodi.binary.*` imports at
  the same versions (one pinned Kodi tree: a hand-built zip from another tree can import an API version the
  release's Kodi refuses), and import `kodi.binary.instance.pvr` at this branch's major (PVR_API_MAJOR; another
  major is a zip built for the other Kodi line);
- each addon zip's `resources/` files are the gate's own tree's `pvr.dispatcharr-unofficial/resources/`, line
  endings folded (the Windows build checks them out with CRLF), so a zip built from a dirty tree, or with the
  export-the-tag step skipped, does not ship settings the tag does not have;
- each plugin zip holds only its own folder, its `plugin.json` version equals its `Plugin` class version and the
  `plugin.json` of the gate's own tree (`dispatcharr-plugin/` beside this `tools/`, so the gate is run from the
  release's tree), its files are that tree's plugin folder byte for byte (less `tests/` and `__pycache__/`, as CI
  zips it), and its timestamp is no older than the addon zips' (a plugin-only fix may replace it later).

usage: check_release_zip.py [--blocklist FILE] [--require-blocklist] [--expect-release VERSION] <zip> [<zip> ...]
"""

import contextlib
import fnmatch
import hashlib
import importlib.util
import json
import os
import posixpath
import re
import stat
import struct
import sys
import unicodedata
import zipfile
import zlib

ADDON_ID = "pvr.dispatcharr-unofficial"
PREFIX = "addon-" + ADDON_ID + "-"

# The plugin sources a stale plugin zip is caught against: the plugin zips are the only assets whose names carry no
# version, so only their contents can say which release they came from.
PLUGIN_SOURCE = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "dispatcharr-plugin")

# What a release must carry (`{v}` is the version; a name may be a glob), as the names the build harnesses and the CI
# workflow produce. CoreELEC's own packaging names its zip `pvr.dispatcharr-unofficial-<v>.<revision>.zip` (`0.12.0.1`,
# confirmed 2026-10-07 building the real release); it is renamed to the same scheme as the others when collected, since
# the file name is not what Kodi installs by (the zip's own addon.xml is).
RELEASE_ASSETS = (
    PREFIX + "{v}-windows-x86_64.zip",
    PREFIX + "{v}-linux.zip",
    PREFIX + "{v}-osx-arm64.zip",
    PREFIX + "{v}-android-aarch64.zip",
    PREFIX + "{v}-android-armv7.zip",
    PREFIX + "{v}-coreelec-aarch64.zip",  # the CoreELEC package (64-bit userland on Amlogic-no, as CoreELEC 22 builds)
    "timeshift_buffer.zip",
    "recording_edl.zip",
)

# Per addon asset: the addon.xml attribute naming its library, and what that library must be (library_kind()). The
# hand-built and hand-renamed zips (macOS, both Android ABIs, CoreELEC) are where an armv7 library ends up under the
# aarch64 name, and nothing else looks before the release is public.
ADDON_LIBRARIES = {
    "-windows-x86_64.zip": ("library_windows", "PE x86-64"),
    "-linux.zip": ("library_linux", "ELF64 x86-64"),
    "-osx-arm64.zip": ("library_osx", "Mach-O arm64"),
    "-android-aarch64.zip": ("library_android", "ELF64 AArch64"),
    "-android-armv7.zip": ("library_android", "ELF32 ARM"),
    "-coreelec-aarch64.zip": ("library_linux", "ELF64 AArch64"),
}

ELF_MACHINES = {3: "x86", 40: "ARM", 62: "x86-64", 183: "AArch64"}
PE_MACHINES = {0x14C: "x86", 0x8664: "x86-64", 0xAA64: "ARM64"}
MACHO_CPUS = {0x01000007: "x86-64", 0x0100000C: "arm64"}

# Patterns that say a path of the build machine reached the zip. Matched against the bytes decoded as latin-1 (one
# character per byte) and as UTF-16LE at both alignments. The drive-path pattern wants a non-alphanumeric before the
# letter and real path characters after the backslash, because a bare `x:\` turns up by chance in machine code
# (seen 2026-10-07 in the stripped-or-not Android libraries) and a gate that cries wolf gets edited around.
FORBIDDEN_PATTERNS = (
    ("a /home/ path", r"/home/"),
    ("a /Users/ path", r"/Users/"),
    ("a /root/ path", r"/root/"),
    ("a /var/folders/ path", r"/var/folders/"),
    # Removable and mounted volumes name their user or their disk: at the root of a path ("/mnt/media/" is a directory
    # of that name, as in recording_edl's own docstring examples) and with a component after it (timeshift_buffer
    # mentions Dispatcharr's own "/media/" URL route).
    ("a /media/ path", r"(?<![\w.\-/])/media/[^/\s'\"<>\x00.][^/\s'\"<>\x00]*/"),
    ("a /run/media/ path", r"(?<![\w.\-/])/run/media/[^/\s'\"<>\x00.][^/\s'\"<>\x00]*/"),
    ("a /Volumes/ path", r"(?<![\w.\-/])/Volumes/[^/\s'\"<>\x00.][^/\s'\"<>\x00]*/"),
    ("a CI runner work directory", r"/actions-runner|/__w/|/runner/work|/runners?/_work"),
    # After the first character the separator counts as a path character: a GitHub Windows runner works in
    # `D:\a\<repo>`, whose first component is one letter. Never a separator first, so a `p://` cut from an inlined
    # "http://" in machine code is not a path.
    ("a Windows drive path", r"(?<![A-Za-z0-9])[A-Za-z]:\\[A-Za-z0-9_$. \-][A-Za-z0-9_$. \-\\]+"),
    ("a Windows drive path", r"(?<![A-Za-z0-9])[A-Za-z]:/[A-Za-z0-9_$.\-][A-Za-z0-9_$.\-/]+"),
    # Exactly two backslashes: Kodi's prebuilt libcurl.dll has a long run of them in front of an OpenSSL source path.
    ("a UNC path", r"(?<!\\)\\\\[A-Za-z0-9][A-Za-z0-9_.$\-]+\\[A-Za-z0-9_.$ \-]+"),
    ("a Windows user directory", r"\\Users\\"),
)

# Strings that match a pattern above but are upstream defaults baked into a library the zip bundles, not paths of
# the machine that built it. (member-name regex, matched-text regex, why it is safe)
ALLOWED_PATH_STRINGS = (
    (
        r"(^|/)(libcrypto|libssl|libcurl)[^/]*\.dll$",
        r"C:\\Program Files(?: \(x86\))?\\Common Files\\SSL|C:\\Program Files(?: \(x86\))?\\OpenSSL[^\x00]*",
        "OpenSSL's compiled-in default configuration directory, the same in every build of it",
    ),
    (
        r"(^|/)(libcurl|zlib)\.dll$",
        r"[Cc]:\\code\\kodi-deps\\(?:[Bb]uild|package)\\x64",
        "the build and install paths of Kodi's own dependency build (its `Build\\x64` and `package\\x64` trees), baked "
        "into the prebuilt DLLs fetched from Kodi's mirror (confirmed 2026-10-07 in the 0.12.0 Windows zip, OpenSSL's "
        "engines directory and the sources curl, nghttp2 and zlib were built from): identical in every copy of them, "
        "not this project's machine",
    ),
)

BAD_MEMBER_SUFFIXES = (".pdb", ".debug", ".map", ".log", ".dsym")

# What a desktop leaves beside the files it showed: Finder's `.DS_Store` (which lists the folder's names, deleted ones
# too) and its AppleDouble `._*` and `__MACOSX/` companions, Explorer's `Thumbs.db` and `desktop.ini`. Never part of a
# release, so their arrival means the zip was made from a folder somebody browsed.
DESKTOP_METADATA = (".ds_store", "thumbs.db", "desktop.ini")


def _load_sibling(name):
    """A module of this tools/ folder, by path: the gate runs from an exported tag's tools/, and the tests load this
    file by path too, so neither has it on sys.path."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), name + ".py")
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# What a plugin zip holds is defined once, by the tool that builds it (tools/zip_plugins.py, which CI and the
# by-hand rebuild both run).
ZIP_PLUGINS = _load_sibling("zip_plugins")

# What reading a member can raise for a damaged or unusual zip; RuntimeError is zipfile's for an encrypted entry.
READ_ERRORS = (zipfile.BadZipFile, zlib.error, NotImplementedError, RuntimeError, OSError)

# An archive inside a release zip is never scanned, so nothing may hide in one. By name, and by its first bytes for a
# member named otherwise (zip, gzip, bzip2, xz, 7z; tar has its mark at offset 257).
ARCHIVE_SUFFIXES = (".zip", ".jar", ".apk", ".whl", ".tar", ".gz", ".tgz", ".bz2", ".xz", ".7z", ".zst")
ARCHIVE_MAGIC = (b"PK\x03\x04", b"\x1f\x8b", b"BZh", b"\xfd7zXZ\x00", b"7z\xbc\xaf\x27\x1c", b"\x28\xb5\x2f\xfd")

# The compression methods Kodi's zip reader opens: stored and deflated (xbmc/filesystem/ZipFile.cpp; Python's zipfile
# also reads bzip2 and LZMA, so without this a zip Kodi cannot install passed).
KODI_COMPRESS_TYPES = (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED)

# The kodi.binary.instance.pvr major this branch's builds import: 9 for Kodi 22 (Piers), 8 for Kodi 21 (Omega), as in
# tools/build_kodi_repo.py's KODI_LINES (docs/BRANCHES.md). A zip with another major was built for the other Kodi line.
PVR_API_MAJOR = 9
ADDON_XML_IMPORT = re.compile(rb"<import\b[^>]*>")
KODI_BINARY_PREFIX = "kodi.binary."

# Files an addon zip may carry under resources/ beyond the tree's: CoreELEC's addon packaging adds the distribution's
# default fanart (seen in the 0.14.5 zip; package.mk does not name it).
EXTRA_RESOURCES = {"-coreelec-": {"resources/fanart.png"}}

# What --expect-release takes: the plain version, as addon.xml carries it, not the tag (`0.14.0`, not `0.14.0-Piers`).
RELEASE_VERSION = re.compile(r"\d+\.\d+\.\d+")

ADDON_XML_VERSION = re.compile(rb"<addon\b[^>]*?\sversion=\"([^\"]+)\"")
ADDON_XML_ID = re.compile(rb"<addon\b[^>]*?\sid=\"([^\"]+)\"")
# The Plugin class attribute, not the HTTP handler's server_version string (read as tools/tests/test_version_sync.py
# reads it).
PLUGIN_CLASS_VERSION = re.compile(r"^class Plugin:\n(?:.*\n)*?\s+version = \"([^\"]+)\"", re.MULTILINE)


class BlocklistError(Exception):
    pass


def load_blocklist(path):
    """The terms of a blocklist file: one per line, `#` comments and blank lines skipped. UTF-8 (a byte-order mark is
    dropped, not kept on the first term); a file with NUL bytes (UTF-16, or not text at all) is refused, since its
    terms would never match anything."""
    with open(path, "rb") as handle:
        raw = handle.read()
    if b"\x00" in raw:
        raise BlocklistError("%s has NUL bytes (UTF-16, or not a text file); save it as UTF-8" % path)
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeDecodeError as error:
        raise BlocklistError("%s is not UTF-8 (%s)" % (path, error)) from None
    terms = []
    for line in text.splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            terms.append(line)
    return terms


def find_blocklist(explicit):
    """The blocklist to use. An explicit path must exist: a mistyped one falling back to another list would pass a
    release against a list nobody chose."""
    # `is not None`: an empty --blocklist is what `--blocklist "$UNSET"` expands to, and it once counted as not given
    if explicit is not None:
        if not explicit:
            raise BlocklistError("--blocklist was given an empty path")
        if not os.path.isfile(explicit):
            raise BlocklistError("--blocklist %s: no such file" % explicit)
        return explicit
    # A set $PRIVACY_BLOCKLIST is a choice as much as --blocklist is, and the release recipe sets it rather than pass
    # the flag, so a missing file there is an error too, not a fall back to the home list.
    environment = os.environ.get("PRIVACY_BLOCKLIST")
    if environment:
        if not os.path.isfile(environment):
            raise BlocklistError("$PRIVACY_BLOCKLIST %s: no such file" % environment)
        return environment
    home = os.path.expanduser("~/.privacy-blocklist.txt")
    return home if os.path.isfile(home) else None


def _nfc(text):
    return unicodedata.normalize("NFC", text)


def _views(data, unicode_terms=False):
    """The text views a string can hide in: one character per byte, and UTF-16LE at both alignments. With a blocklist
    term beyond ASCII also UTF-8, and every view but the first normalised to NFC: the byte view folds the case of
    ASCII letters only, and a name written by macOS (NFD, `e` plus a combining accent) never matched a term typed as
    one character."""
    yield "text", data.decode("latin-1")
    for kind, text in (
        ("UTF-16", data.decode("utf-16-le", errors="ignore")),
        ("UTF-16", data[1:].decode("utf-16-le", errors="ignore")),
    ):
        yield kind, _nfc(text) if unicode_terms else text
    if unicode_terms:
        # errors="replace", not "ignore": dropping a stray byte would join the text on either side of it
        yield "UTF-8", _nfc(data.decode("utf-8", errors="replace"))


def _byte_forms(term):
    """A term's byte encodings, each as one character per byte: UTF-8, and where the term encodes in them the two
    8-bit code pages a string can be stored in (an MSVC narrow literal or `__FILE__` in the Windows code page, a text
    file saved as cp1252 or latin-1), which neither the UTF-8 nor the UTF-16 views decode. The 8-bit forms come in the
    term's lower and upper case too, since the byte view folds ASCII letters only and an accented letter is one byte
    there."""
    forms = [term.encode("utf-8").decode("latin-1")]
    if not term.isascii():
        for encoding in ("cp1252", "latin-1"):
            for variant in (term, term.lower(), term.upper()):
                with contextlib.suppress(UnicodeEncodeError):  # a term the code page cannot hold has no such form
                    forms.append(_nfc(variant).encode(encoding).decode("latin-1"))
    return list(dict.fromkeys(forms))


def _term_regexes(blocklist_terms):
    """Each term twice: as characters (NFC, case folded by re) for the decoded views, and as its byte encodings
    (_byte_forms()) for the one-character-per-byte view, where a non-ASCII term written as characters never matched
    UTF-8 content. Case folds only ASCII letters there, since the other "characters" are pieces of multi-byte
    sequences."""
    wide = [re.compile(re.escape(_nfc(term)), re.IGNORECASE) for term in blocklist_terms]
    byte = [
        re.compile("|".join(re.escape(form) for form in _byte_forms(term)), re.IGNORECASE | re.ASCII)
        for term in blocklist_terms
    ]
    return byte, wide


def _context(text, start, end):
    snippet = text[max(0, start - 12) : end + 24]
    return "".join(c if 32 <= ord(c) < 127 else "." for c in snippet)


LC_CODE_SIGNATURE = 0x1D
CS_SUPERBLOB = 0xFADE0CC0
CS_CODE_DIRECTORY = 0xFADE0C02
CS_HASH_SHA256 = 2
SHA256_SIZE = 32


def verified_code_hashes(data):
    """The offsets of the SHA-256 page checksums in a thin 64-bit Mach-O image's code signature that match the page they
    cover; [] for anything else.

    A signature holds one checksum per page of code, a few hundred random-looking runs of 32 bytes, and in 0.14.11's
    macOS library one of them read as a drive path. The build is reproducible, so building again could not help. Only a
    checksum recomputed here is returned: it is a function of bytes that are scanned themselves, so nothing can be
    hidden in it. Everything else in the signature (identifier, requirements, a checksum that does not match), and a
    signature this cannot read, stays in the scan, so a damaged one can only make the gate stricter."""
    if data[:4] != b"\xcf\xfa\xed\xfe":
        return []
    found = []
    try:
        (commands,) = struct.unpack_from("<I", data, 16)
        at = 32
        for _ in range(commands):
            command, size = struct.unpack_from("<II", data, at)
            if command == LC_CODE_SIGNATURE:
                (blob,) = struct.unpack_from("<I", data, at + 8)
                magic, _, count = struct.unpack_from(">III", data, blob)
                if magic != CS_SUPERBLOB:
                    return []
                for index in range(count):
                    _, offset = struct.unpack_from(">II", data, blob + 12 + 8 * index)
                    found += _verified_slots(data, blob + offset)
                return found
            if size < 8:  # no command is shorter than its own header, and a zero would never advance
                return []
            at += size
    except struct.error:  # it points outside the file: what was verified up to there still is
        pass
    return found


def _verified_slots(data, directory):
    """verified_code_hashes() for one blob of the signature: [] unless it is a SHA-256 code directory."""
    magic, _, _, _, hashes, _, _, slots, limit = struct.unpack_from(">9I", data, directory)
    if magic != CS_CODE_DIRECTORY:
        return []
    hash_size, hash_type, _, page_bits = struct.unpack_from(">4B", data, directory + 36)
    if (hash_size, hash_type) != (SHA256_SIZE, CS_HASH_SHA256):
        return []
    limit = min(limit, len(data))
    found = []
    # the page size is a power of two; Apple's are 4096 and 16384 (12 and 14), and a tiny one is only a slow scan
    for index in range(slots if 12 <= page_bits <= 16 else 0):
        start = index << page_bits
        if start >= limit:
            break
        slot = directory + hashes + index * SHA256_SIZE
        page = data[start : min(start + (1 << page_bits), limit)]
        if data[slot : slot + SHA256_SIZE] == hashlib.sha256(page).digest():
            found.append(slot)
    return found


def _without_code_hashes(data):
    """`data` with its verified page checksums zeroed, the same length."""
    slots = verified_code_hashes(data)
    if not slots:
        return data
    blanked = bytearray(data)
    for slot in slots:
        blanked[slot : slot + SHA256_SIZE] = bytes(SHA256_SIZE)
    return bytes(blanked)


def scan_member(name, data, blocklist_terms):
    """Problems found in one member's bytes (a list of strings)."""
    data = _without_code_hashes(data)
    problems = []
    allowed = [re.compile(match) for pattern, match, _ in ALLOWED_PATH_STRINGS if re.search(pattern, name)]
    patterns = [(label, re.compile(regex)) for label, regex in FORBIDDEN_PATTERNS]
    byte_terms, wide_terms = _term_regexes(blocklist_terms)
    seen = set()
    for kind, text in _views(data, not all(term.isascii() for term in blocklist_terms)):
        terms = byte_terms if kind == "text" else wide_terms
        # the paths are ASCII, so the byte view has them all; the UTF-8 view is there for the terms
        for label, regex in patterns if kind != "UTF-8" else ():
            for match in regex.finditer(text):
                if any(a.match(text, match.start()) for a in allowed):
                    continue
                key = (label, text[match.start() : match.end() + 60])
                if key in seen:
                    continue
                seen.add(key)
                problems.append("%s: %s (%s) near %r" % (name, label, kind, _context(text, match.start(), match.end())))
        for index, regex in enumerate(terms):
            match = regex.search(text)
            if match and ("term", index) not in seen:
                seen.add(("term", index))
                near = _context(text, match.start(), match.end())
                problems.append("%s: a blocklist term (%s) near %r" % (name, kind, near))
    return problems


def _stored_name(info):
    """An entry's name as the bytes the zip stores (zipfile decodes them as UTF-8 under flag 0x800, else as cp437)."""
    return info.orig_filename.encode("utf-8" if info.flag_bits & 0x800 else "cp437")


def scan_name(base, info, blocklist_terms):
    """Build-machine paths and blocklist terms in an entry's name. A CMake `install()` with an absolute destination
    puts `.../home/<user>/build/...` in a name, which the member scan never reads. Read three ways: the stored bytes
    (one character per byte, with a `/` in front so a path at the top of the zip still starts with one), as UTF-8 (what
    unzip and Kodi show for a UTF-8 name stored without the UTF-8 flag, as Info-ZIP's zip writes one on Linux), and as
    zipfile reads it (cp437 for that same name)."""
    raw = _stored_name(info)
    byte_terms, wide_terms = _term_regexes(blocklist_terms)
    views = (
        ("stored bytes", "/" + raw.decode("latin-1"), byte_terms),
        ("UTF-8", _nfc("/" + raw.decode("utf-8", errors="replace")), wide_terms),
        ("as zipfile reads it", _nfc("/" + info.orig_filename), wide_terms),
    )
    problems = []
    for label, regex in FORBIDDEN_PATTERNS:
        if re.search(regex, views[0][1]):
            problems.append("%s: entry name %r holds %s" % (base, info.orig_filename, label))
    for index in range(len(blocklist_terms)):
        kinds = [kind for kind, text, terms in views if terms[index].search(text)]
        if kinds:
            problems.append(
                "%s: entry name %r contains a blocklist term (%s)" % (base, info.orig_filename, ", ".join(kinds))
            )
    return problems


def _elf_sections(data):
    """Every section of an ELF image as (name, type, offset, size, link, info); [] for anything that is not an ELF or
    has no section table. Raises struct.error or IndexError on a damaged one."""
    if data[:4] != b"\x7fELF" or len(data) < 64:
        return []
    is64 = data[4] == 2
    order = "<" if data[5] != 2 else ">"
    if is64:
        (shoff,) = struct.unpack_from(order + "Q", data, 0x28)
        shentsize, shnum, shstrndx = struct.unpack_from(order + "HHH", data, 0x3A)
    else:
        (shoff,) = struct.unpack_from(order + "I", data, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from(order + "HHH", data, 0x2E)
    if shoff == 0 or shnum == 0:
        return []
    layout = order + ("IIQQQQII" if is64 else "IIIIIIII")
    headers = []
    for index in range(shnum):
        name, kind, _, _, offset, size, link, info = struct.unpack_from(layout, data, shoff + index * shentsize)
        headers.append((name, kind, offset, size, link, info))
    _, _, str_offset, str_size, _, _ = headers[shstrndx]
    table = data[str_offset : str_offset + str_size]
    sections = []
    for name_offset, kind, offset, size, link, info in headers:
        end = table.find(b"\x00", name_offset)
        if end < 0:
            raise IndexError("section name runs off its string table")
        sections.append((table[name_offset:end].decode("latin-1"), kind, offset, size, link, info))
    return sections


def elf_debug_sections(data):
    """The names of the `.debug_*`/`.zdebug_*`/`.symtab` sections of an ELF image (empty for anything else or a
    stripped one)."""
    try:
        sections = _elf_sections(data)
    except (struct.error, IndexError):
        return ["<unreadable ELF section table>"]
    return [s[0] for s in sections if s[0].startswith((".debug_", ".zdebug_")) or s[0] == ".symtab"]


SHT_GNU_VERNEED = 0x6FFFFFFE


def elf_version_needs(data):
    """{library: [symbol versions]} from an ELF image's `.gnu.version_r` (what `readelf -V` lists under "Version
    needs"); {} for anything that is not an ELF or needs no versions. Raises ValueError on a damaged table."""
    try:
        sections = _elf_sections(data)
        if not sections:
            return {}
        order = "<" if data[5] != 2 else ">"
        needs = {}
        for _, kind, offset, size, link, count in sections:
            if kind != SHT_GNU_VERNEED:
                continue
            _, _, str_offset, str_size, _, _ = sections[link]
            strings = data[str_offset : str_offset + str_size]

            def string(at, strings=strings):
                end = strings.find(b"\x00", at)
                if at >= len(strings) or end < 0:
                    raise IndexError("string offset outside .dynstr")
                return strings[at:end].decode("latin-1")

            entry = offset
            for _ in range(count):  # sh_info entries, each linked to the next by vn_next (0 ends it, as in ld.so)
                if entry + 16 > offset + size:
                    raise IndexError("version need entry outside its section")
                _, aux_count, file_name, aux, following = struct.unpack_from(order + "HHIII", data, entry)
                versions = needs.setdefault(string(file_name), [])
                at = entry + aux
                for _ in range(aux_count):
                    _, _, _, version, next_aux = struct.unpack_from(order + "IHHII", data, at)
                    versions.append(string(version))
                    if not next_aux:
                        break
                    at += next_aux
                if not following:
                    break
                entry += following
        return needs
    except (struct.error, IndexError) as error:
        raise ValueError("unreadable version needs (%s)" % error) from error


def curl_version_needs(data):
    """The symbol versions an ELF image needs from libcurl (empty means it loads against any `libcurl.so.4`).

    Linked against Debian's or Ubuntu's libcurl, a library needs `CURL_OPENSSL_4`, which LibreELEC 13's libcurl does not
    define (CoreELEC 22's, built from the same recipe, defines only its base version), so Kodi there refuses to load it
    (GitHub issue #4; tools/make_curl_link_stub.py is the fix)."""
    return [
        "%s %s" % (library, version)
        for library, versions in sorted(elf_version_needs(data).items())
        if library.startswith("libcurl")
        for version in versions
    ]


def _local_header_extra_length(handle, info):
    """The extra-field length in an entry's own local header, which a zip may fill while leaving the central
    directory's copy (what zipfile reports as `info.extra`) empty. None when the header cannot be read."""
    handle.seek(info.header_offset)
    header = handle.read(30)
    if len(header) < 30 or header[:4] != b"PK\x03\x04":
        return None
    return struct.unpack_from("<H", header, 28)[0]


def _dos_time_and_date(date_time):
    """`info.date_time` back in the two 16-bit DOS fields it was read from (exact: zipfile's reading loses nothing)."""
    year, month, day, hour, minute, second = date_time
    return (hour << 11) | (minute << 5) | (second // 2), ((year - 1980) << 9) | (month << 5) | day


# Where a local header keeps each field the central directory also has (offset, length, what it is), after the
# signature; the name and extra-field lengths are checked on their own.
LOCAL_FIELDS = ((4, 2, "version"), (6, 2, "flags"), (8, 2, "method"), (10, 4, "time"), (14, 12, "CRC or sizes"))

# What the central directory's attribute bits may hold: the MS-DOS attribute byte, and 0x8000, which the CoreELEC
# packager's zip sets on every entry (seen in every CoreELEC release zip). Anything else is bytes nothing reads.
EXTERNAL_LOW_BITS = 0x80FF


def _local_field_problems(base, info, header):
    """Local-header fields that differ from the central directory's copy. zipfile reads only the central directory's,
    and only the name, so the other fields could carry what no check reads (the CRC and sizes, twelve bytes) or what
    unzip shows instead (the time: the build machine's clock). Under flag 0x08 the CRC and sizes may be zero, with
    the real ones in the data descriptor."""
    dos_time, dos_date = _dos_time_and_date(info.date_time)
    expected = struct.pack(
        "<BBHHHHIII",
        info.extract_version,
        info.reserved,
        info.flag_bits,
        info.compress_type,
        dos_time,
        dos_date,
        info.CRC,
        info.compress_size,
        info.file_size,
    )
    problems = []
    for offset, length, label in LOCAL_FIELDS:
        found, wanted = header[offset : offset + length], expected[offset - 4 : offset - 4 + length]
        if found == wanted or (label == "CRC or sizes" and info.flag_bits & 0x08 and found == bytes(length)):
            continue
        problems.append(
            "%s: entry %s has a different %s in its local header than in the central directory"
            % (base, info.filename, label)
        )
    return problems


def _central_field_problems(base, info):
    """Central-directory fields no reader uses, which could hold a few bytes of anything: the disk number (one disk),
    the internal attributes (bit 0, "text", only) and the low half of the external attributes."""
    if info.volume or info.internal_attr & ~1 or info.external_attr & 0xFFFF & ~EXTERNAL_LOW_BITS:
        return [
            "%s: entry %s carries unexpected bits in its central directory's disk number or attributes"
            % (base, info.filename)
        ]
    return []


def _layout_problems(base, data, archive):
    """Bytes of the file that belong to no entry, the central directory or its end record (prepended data, a gap
    between entries or before the directory, all of which zipfile, Kodi and unzip skip over, so a scan of the entries
    alone never reads them), and local headers or data descriptors that differ from the central directory."""
    end_record = len(data) - 22 - len(archive.comment)
    if data[end_record : end_record + 4] != b"PK\x05\x06" or data[end_record - 20 : end_record - 16] == b"PK\x06\x07":
        # zip64 only appears past 65535 entries or 2 GiB, which no release zip comes near
        return ["%s: has no plain end-of-directory record at its end (zip64, trailing data or damaged)" % base]
    (directory_size,) = struct.unpack_from("<I", data, end_record + 12)
    spans = [(archive.start_dir, archive.start_dir + directory_size), (end_record, len(data))]
    problems, listed = [], 0
    for info in archive.infolist():
        name = _stored_name(info)
        listed += 46 + len(name) + len(info.extra) + len(info.comment)
        problems += _central_field_problems(base, info)
        start = info.header_offset
        header = data[start : start + 30]
        if len(header) < 30 or header[:4] != b"PK\x03\x04":
            continue  # check_zip reports it
        name_length, extra_length = struct.unpack_from("<HH", header, 26)
        if data[start + 30 : start + 30 + name_length] != name:
            problems.append("%s: entry %s has a different name in its local header" % (base, info.filename))
        problems += _local_field_problems(base, info, header)
        end = start + 30 + name_length + extra_length + info.compress_size
        if info.flag_bits & 0x08:
            # A data descriptor follows, with or without its optional signature: twelve bytes zipfile never reads,
            # so they must be the central directory's CRC and sizes.
            fields = struct.pack("<III", info.CRC, info.compress_size, info.file_size)
            if data[end : end + 16] == b"PK\x07\x08" + fields:
                end += 16
            elif data[end : end + 12] == fields:
                end += 12
            else:
                problems.append(
                    "%s: entry %s has a data descriptor that differs from the central directory" % (base, info.filename)
                )
                end += 16 if data[end : end + 4] == b"PK\x07\x08" else 12
        spans.append((start, end))
    if listed != directory_size:
        problems.append(
            "%s: its central directory is %d byte(s) longer than its entries" % (base, directory_size - listed)
        )
    position = 0
    for start, end in sorted(spans):
        if start > position:
            problems.append("%s: %d byte(s) at offset %d belong to no entry" % (base, start - position, position))
        position = max(position, end)
    return problems


def _name_problems(base, archive):
    """Entry names the checks and the installer could read differently. zipfile answers the last entry of a repeated
    name (getinfo, and a dict keyed by name) while Kodi's zip reader answers the first, so the gate could check one
    copy and Kodi install another; names differing only in case are one file on a case-insensitive file system; and
    zipfile cuts `filename` at a NUL byte, so the name checks never read what followed it."""
    problems, seen = [], set()
    for info in archive.infolist():
        name = info.orig_filename
        if any(ord(c) < 32 or ord(c) == 127 for c in name):
            problems.append("%s: entry name %r holds a control character" % (base, name))
        elif name != info.filename:
            problems.append("%s: entry name %r is read as %r" % (base, name, info.filename))
        key = name.rstrip("/").casefold()
        if key in seen:
            problems.append("%s: entry name %r is repeated (compared without case)" % (base, name))
        seen.add(key)
    return problems


def _data_span_problem(data, info):
    """Why an entry's stored data holds bytes its decompressed contents do not (None when it does not). The scan reads
    what decompression returns and the layout check accounts for `compress_size` bytes, so anything in between --
    after a deflate stream's end, a stream running on past `file_size` (where zipfile stops), a stored entry longer
    than its file -- was read by neither."""
    start = info.header_offset
    header = data[start : start + 30]
    if len(header) < 30 or header[:4] != b"PK\x03\x04":
        return None  # check_zip reports it
    name_length, extra_length = struct.unpack_from("<HH", header, 26)
    offset = start + 30 + name_length + extra_length
    span = data[offset : offset + info.compress_size]
    if info.compress_type == zipfile.ZIP_STORED:
        if info.compress_size != info.file_size:
            return "stores %d byte(s) of data for a %d-byte file" % (info.compress_size, info.file_size)
        return None
    if info.compress_type != zipfile.ZIP_DEFLATED:
        return None  # check_zip reports the method
    inflater = zlib.decompressobj(-15)
    try:
        inflated = len(inflater.decompress(span, info.file_size + 1))
    except zlib.error as error:
        return "cannot be inflated (%s)" % error
    if inflated > info.file_size:
        return "inflates to more than its %d-byte size" % info.file_size
    if not inflater.eof:
        return "has a deflate stream that does not end within its data"
    if inflater.unused_data:
        return "has %d byte(s) after its deflate stream ends" % len(inflater.unused_data)
    if inflated != info.file_size:
        return "inflates to %d byte(s), not its %d-byte size" % (inflated, info.file_size)
    return None


def _is_symlink(info):
    return info.create_system == 3 and stat.S_ISLNK(info.external_attr >> 16)


def _escapes(target):
    """Whether a symlink target leaves the zip: absolute, a drive or backslash path, or climbing with `..`."""
    return target.startswith("/") or "\\" in target or re.match(r"[A-Za-z]:", target) or ".." in target.split("/")


def _is_archive(name, data):
    lowered = name.lower()
    return lowered.endswith(ARCHIVE_SUFFIXES) or data.startswith(ARCHIVE_MAGIC) or data[257:262] == b"ustar"


# A repository addon's addon.xml (the Kodi repository's zip, tools/build_kodi_repo.py): every URL must be https.
REPOSITORY_EXTENSION = re.compile(rb"<extension\b[^>]*\bpoint=\"xbmc\.addon\.repository\"")
PLAIN_HTTP_URL = re.compile(rb"http://[^\s<\"']*")


def plain_http_urls(name, data):
    """The http:// URLs a repository addon's addon.xml names (empty for any other member)."""
    if posixpath.basename(name) != "addon.xml" or not REPOSITORY_EXTENSION.search(data):
        return []
    without_comments = re.sub(rb"<!--.*?-->", b"", data, flags=re.S)
    return [m.decode("utf-8", errors="replace") for m in PLAIN_HTTP_URL.findall(without_comments)]


def check_zip(path, blocklist_terms):
    """All the problems found in one zip (a list of strings; empty means it passes)."""
    base = os.path.basename(path)
    problems = []
    try:
        archive = zipfile.ZipFile(path)
    except (zipfile.BadZipFile, OSError) as error:
        return ["%s: cannot be read as a zip (%s)" % (base, error)]
    with archive, open(path, "rb") as raw:
        if archive.comment:
            problems.append("%s: has a zip comment" % base)
        blob = raw.read()
        problems += _layout_problems(base, blob, archive)
        problems += _name_problems(base, archive)
        stamps = {info.date_time for info in archive.infolist()}
        if len(stamps) > 1:
            problems.append(
                "%s: its entries carry %d different timestamps (not normalised; run tools/normalize_zip.py)"
                % (base, len(stamps))
            )
        for info in archive.infolist():
            name = info.filename
            if info.extra:
                problems.append("%s: entry %s carries an extra field (timezone or uid/gid)" % (base, name))
            local_extra = _local_header_extra_length(raw, info)
            if local_extra is None:
                problems.append("%s: entry %s has no readable local header" % (base, name))
            elif local_extra and not info.extra:
                problems.append("%s: entry %s carries an extra field in its local header only" % (base, name))
            if name.startswith("/") or ".." in name.split("/") or "\\" in name or re.match(r"[A-Za-z]:", name):
                problems.append(
                    "%s: entry name %r is absolute, climbs out, names a drive or uses a backslash" % (base, name)
                )
            lowered = name.lower().rstrip("/")
            if lowered.endswith(BAD_MEMBER_SUFFIXES) or any(p.endswith(".dsym") for p in lowered.split("/")):
                problems.append("%s: entry %s is a debug or log file" % (base, name))
            parts = lowered.split("/")
            if parts[-1] in DESKTOP_METADATA or parts[-1].startswith("._") or "__macosx" in parts:
                problems.append("%s: entry %s is a desktop's folder metadata (Finder or Explorer)" % (base, name))
            problems += scan_name(base, info, blocklist_terms)
            if info.comment:
                problems.append("%s: entry %s has a comment" % (base, name))
            if info.compress_type not in KODI_COMPRESS_TYPES:
                problems.append(
                    "%s: entry %s is compressed with method %d, which Kodi does not read (stored or deflated only)"
                    % (base, name, info.compress_type)
                )
            if info.is_dir():
                if info.file_size or info.compress_size:
                    problems.append("%s: directory entry %s carries data" % (base, name))
                continue
            if info.flag_bits & 0x1:
                # zipfile raises RuntimeError for it, which once ended the run with a traceback and the rest unchecked
                problems.append("%s: entry %s is encrypted, so it cannot be checked" % (base, name))
                continue
            try:
                data = archive.read(info)
            except READ_ERRORS as error:
                problems.append("%s: entry %s cannot be read (%s)" % (base, name, error))
                continue
            span = _data_span_problem(blob, info)
            if span:
                problems.append("%s: entry %s %s, bytes the scan never reads" % (base, name, span))
            if _is_symlink(info) and _escapes(data.decode("utf-8", errors="replace")):
                problems.append("%s: entry %s is a symlink out of the zip (to %r)" % (base, name, data[:80]))
            if _is_archive(name, data):
                problems.append("%s: entry %s is an archive, whose contents this does not check" % (base, name))
            for line in scan_member(name, data, blocklist_terms):
                problems.append("%s: %s" % (base, line))
            plain = plain_http_urls(name, data)
            if plain:
                problems.append(
                    "%s: %s is a repository addon naming %d plain-HTTP URL(s) (%s); Kodi reads its index with hashes "
                    "off, so every URL must be https" % (base, name, len(plain), plain[0])
                )
            sections = elf_debug_sections(data)
            if sections:
                problems.append("%s: %s is not stripped (%s)" % (base, name, ", ".join(sorted(set(sections))[:4])))
            try:
                curl_needs = curl_version_needs(data) if base.endswith("-linux.zip") else []
            except ValueError as error:
                curl_needs = [str(error)]
            if curl_needs:
                problems.append(
                    "%s: %s needs a libcurl symbol version (%s), so it will not load against a libcurl that does not "
                    "define it (LibreELEC 13); link it against tools/make_curl_link_stub.py's stand-in"
                    % (base, name, ", ".join(curl_needs))
                )
    return problems


def check_release_set(paths, version):
    """Problems with the set of zips as a release's assets (missing or unexpected files)."""
    names = [os.path.basename(p) for p in paths]
    patterns = [pattern.format(v=version) for pattern in RELEASE_ASSETS]
    problems = []
    for pattern in patterns:
        matches = [n for n in names if fnmatch.fnmatchcase(n, pattern)]
        if not matches:
            problems.append("release asset missing: %s" % pattern)
        elif len(matches) > 1:
            problems.append("release asset given twice: %s (%s)" % (pattern, ", ".join(matches)))
    problems += [
        "unexpected release asset: %s" % n for n in names if not any(fnmatch.fnmatchcase(n, pat) for pat in patterns)
    ]
    return problems


def library_kind(data):
    """What binary `data` is, as ADDON_LIBRARIES spells it ("ELF64 AArch64", "PE x86-64", "Mach-O arm64")."""
    if data[:4] == b"\x7fELF" and len(data) >= 20:
        (machine,) = struct.unpack_from(">H" if data[5] == 2 else "<H", data, 18)
        return "ELF%d %s" % (64 if data[4] == 2 else 32, ELF_MACHINES.get(machine, "machine %d" % machine))
    if data[:2] == b"MZ" and len(data) >= 0x40:
        (offset,) = struct.unpack_from("<I", data, 0x3C)
        if data[offset : offset + 4] == b"PE\x00\x00" and len(data) >= offset + 6:
            (machine,) = struct.unpack_from("<H", data, offset + 4)
            return "PE %s" % PE_MACHINES.get(machine, "machine 0x%x" % machine)
    if data[:4] == b"\xcf\xfa\xed\xfe" and len(data) >= 8:
        (cpu,) = struct.unpack_from("<I", data, 4)
        return "Mach-O %s" % MACHO_CPUS.get(cpu, "cpu 0x%x" % cpu)
    return "neither an ELF, a PE nor a 64-bit Mach-O library"


def _read(archive, name):
    """A member's bytes, following symlinks within the zip (the Linux and macOS zips carry a version chain of them),
    or None when it is missing or unreadable."""
    for _ in range(8):
        try:
            info = archive.getinfo(name)
            data = archive.read(info)
        except (KeyError,) + READ_ERRORS:
            return None
        if not _is_symlink(info):
            return data
        name = posixpath.normpath(posixpath.join(posixpath.dirname(name), data.decode("utf-8", errors="replace")))
    return None


def _outside(base, archive, folder):
    strays = [n for n in archive.namelist() if not n.startswith(folder + "/")]
    if not strays:
        return []
    return [
        "%s: holds %s outside its %s/ folder" % (base, ", ".join(strays[:3]) + (" ..." if strays[3:] else ""), folder)
    ]


def _xml_attribute(xml, regex):
    match = regex.search(xml)
    return match.group(1).decode("utf-8", errors="replace") if match else None


def kodi_binary_imports(xml):
    """{addon: version} of the kodi.binary.* imports an addon.xml declares."""
    imports = {}
    for element in ADDON_XML_IMPORT.findall(re.sub(rb"<!--.*?-->", b"", xml, flags=re.S)):
        addon = _xml_attribute(element, re.compile(rb"\saddon=\"([^\"]+)\""))
        if addon and addon.startswith(KODI_BINARY_PREFIX):
            imports[addon] = _xml_attribute(element, re.compile(rb"\sversion=\"([^\"]+)\""))
    return imports


def _import_problems(addon_imports):
    """The addon zips' kodi.binary.* imports against each other and this branch's PVR API major."""
    problems = []
    for base, imports in sorted(addon_imports.items()):
        pvr = imports.get("kodi.binary.instance.pvr")
        if pvr is None:
            problems.append("%s: addon.xml imports no kodi.binary.instance.pvr" % base)
        elif pvr.split(".")[0] != str(PVR_API_MAJOR):
            problems.append(
                "%s: imports kodi.binary.instance.pvr %s, not %d.x (built against the other Kodi line?)"
                % (base, pvr, PVR_API_MAJOR)
            )
    by_set = {}
    for base, imports in addon_imports.items():
        by_set.setdefault(tuple(sorted(imports.items())), []).append(base)
    if len(by_set) > 1:
        # Name only the imports the sets disagree on, so the odd zip out stands out.
        names = sorted({name for imports in addon_imports.values() for name in imports})
        varying = [n for n in names if len({dict(key).get(n) for key in by_set}) > 1]
        details = "; ".join(
            "%s in %s"
            % (", ".join("%s %s" % (n, dict(key).get(n) or "absent") for n in varying), ", ".join(sorted(bases)))
            for key, bases in sorted(by_set.items(), key=lambda item: sorted(item[1]))
        )
        problems.append(
            "the addon zips declare %d different sets of kodi.binary.* imports (built against different Kodi trees?): "
            "%s" % (len(by_set), details)
        )
    return problems


def _fold_line_endings(data):
    return data.replace(b"\r\n", b"\n")


def _resource_differences(base, archive, tree):
    """An addon zip's resources/ against the gate's own tree's, line endings folded. Only the plugin zips were held to
    the tag's tree, so an addon zip built from a dirty tree, or with the export-the-tag step skipped, shipped a
    settings.xml or strings.po the tag does not have."""
    source = os.path.join(tree, ADDON_ID, "resources")
    if not os.path.isdir(source):
        return ["%s: no %s to compare its resources/ with (run the gate from the release's own tree)" % (base, source)]
    expected = {}
    for folder, _dirs, files in os.walk(source):
        for name in files:
            path = os.path.join(folder, name)
            member = ADDON_ID + "/" + os.path.relpath(path, os.path.dirname(source)).replace(os.sep, "/")
            with open(path, "rb") as handle:
                expected[member] = handle.read()
    prefix = ADDON_ID + "/resources/"
    found = {
        info.filename: info for info in archive.infolist() if info.filename.startswith(prefix) and not info.is_dir()
    }
    allowed = set()
    for marker, extras in EXTRA_RESOURCES.items():
        if marker in base:
            allowed |= {ADDON_ID + "/" + extra for extra in extras}
    problems = []
    extra, missing = set(found) - set(expected) - allowed, set(expected) - set(found)
    if extra:
        problems.append("%s: holds %s, which this tree's resources/ does not" % (base, _names(extra)))
    if missing:
        problems.append("%s: lacks %s, which this tree's resources/ has" % (base, _names(missing)))
    differing = []
    for name in set(found) & set(expected):
        try:
            same = _fold_line_endings(archive.read(found[name])) == _fold_line_endings(expected[name])
        except READ_ERRORS:
            same = False  # check_zip reports why
        if not same:
            differing.append(name)
    if differing:
        problems.append(
            "%s: %s differ(s) from this tree's resources/ (built from an uncommitted or other tree?)"
            % (base, _names(differing))
        )
    return problems


def _addon_contents(base, archive, version):
    problems = _outside(base, archive, ADDON_ID)
    xml = _read(archive, ADDON_ID + "/addon.xml")
    if xml is None:
        return problems + ["%s: no %s/addon.xml" % (base, ADDON_ID)]
    found_id, found = _xml_attribute(xml, ADDON_XML_ID), _xml_attribute(xml, ADDON_XML_VERSION)
    if found_id != ADDON_ID:
        problems.append("%s: addon.xml is addon %s, not %s" % (base, found_id, ADDON_ID))
    # CoreELEC's package appends its revision to the addon version (0.14.0.1 in 0.14.0's zip)
    wanted = re.escape(version) + (r"\.\d+" if "-coreelec-" in base else "")
    if found is None:
        problems.append("%s: no addon.xml with a version in it" % base)
    elif not re.fullmatch(wanted, found):
        problems.append("%s: addon.xml says version %s, not %s" % (base, found, version))
    suffix = next((s for s in ADDON_LIBRARIES if base.endswith(s)), None)
    if suffix is None:
        return problems  # check_release_set reports an asset it does not know
    attribute, wanted_kind = ADDON_LIBRARIES[suffix]
    library = _xml_attribute(xml, re.compile(rb"\s" + attribute.encode() + rb"=\"([^\"]+)\""))
    data = _read(archive, ADDON_ID + "/" + library) if library else None
    if library is None:
        problems.append("%s: addon.xml names no %s" % (base, attribute))
    elif data is None:
        problems.append("%s: the library its addon.xml names (%s) is not in the zip" % (base, library))
    elif _is_symlink(archive.getinfo(ADDON_ID + "/" + library)):
        # Kodi's zip reader has no symlink handling and its installer copies each entry's bytes as they are, so a
        # symlink entry would be installed as a file holding the link text, which no loader opens. The chain's other
        # links may stay symlinks: only the entry addon.xml names is the one Kodi loads.
        problems.append(
            "%s: the library its addon.xml names (%s) is a symlink in the zip, not the file" % (base, library)
        )
    elif library_kind(data) != wanted_kind:
        problems.append("%s: %s is %s, not the %s its name promises" % (base, library, library_kind(data), wanted_kind))
    return problems


def _manifest_version(manifest):
    try:
        return json.loads(manifest)["version"] if manifest else None
    except (ValueError, KeyError, TypeError):
        return None


def _plugin_contents(base, archive, plugin_source):
    plugin = base[: -len(".zip")]
    problems = _outside(base, archive, plugin)
    manifest, code = _read(archive, plugin + "/plugin.json"), _read(archive, plugin + "/plugin.py")
    declared = _manifest_version(manifest)
    match = PLUGIN_CLASS_VERSION.search(code.decode("utf-8", errors="replace")) if code else None
    running = match.group(1) if match else None
    if declared is None or running is None:
        return problems + ["%s: no plugin.json version or Plugin class version found" % base]
    if declared != running:
        problems.append(
            "%s: plugin.json says %s but the Plugin class says %s (the class is what Dispatcharr runs)"
            % (base, declared, running)
        )
    source = os.path.join(plugin_source, plugin, "plugin.json")
    try:
        with open(source, "rb") as handle:
            expected = _manifest_version(handle.read())
    except OSError:
        expected = None
    if expected is None:
        problems.append(
            "%s: no version in %s to compare it with (run the gate from the release's own tree, with "
            "dispatcharr-plugin/ beside tools/)" % (base, source)
        )
    elif declared != expected:
        problems.append(
            "%s: is version %s, but this tree's dispatcharr-plugin/%s/plugin.json says %s (a zip left over from "
            "another release?)" % (base, declared, plugin, expected)
        )
    else:
        problems += _plugin_differences(base, archive, plugin_source, plugin)
    return problems


def _plugin_source_files(plugin_source, plugin):
    """{member name: bytes} of the files a zip of the plugin's source folder holds (tools/zip_plugins.py)."""
    files = {}
    for name, path in ZIP_PLUGINS.plugin_members(plugin_source, plugin):
        if path is not None:
            with open(path, "rb") as handle:
                files[name] = handle.read()
    return files


def _names(names):
    names = sorted(names)
    return ", ".join(names[:3]) + (" ..." if names[3:] else "")


def _plugin_differences(base, archive, plugin_source, plugin):
    """A plugin zip's files against the gate's own tree, byte for byte. The version alone let a working tree's
    uncommitted edit, or a file lying beside the plugin, ship under the release's name (the refresh recipe zipped a
    working tree); the gate's tree is exported from the tag, so it holds exactly what was committed."""
    expected = _plugin_source_files(plugin_source, plugin)
    found = {info.filename: info for info in archive.infolist() if not info.is_dir()}
    problems = []
    extra, missing = set(found) - set(expected), set(expected) - set(found)
    if extra:
        problems.append("%s: holds %s, which this tree's dispatcharr-plugin/ does not" % (base, _names(extra)))
    if missing:
        problems.append("%s: lacks %s, which this tree's dispatcharr-plugin/ has" % (base, _names(missing)))
    differing = []
    for name in set(found) & set(expected):
        try:
            same = archive.read(found[name]) == expected[name]
        except READ_ERRORS:
            same = False  # check_zip reports why
        if not same:
            differing.append(name)
    if differing:
        problems.append(
            "%s: %s differ(s) from this tree's dispatcharr-plugin/ (built from an uncommitted or other tree?)"
            % (base, _names(differing))
        )
    return problems


def _stamp(date_time):
    return "%04d-%02d-%02d %02d:%02d:%02d" % date_time


def check_release_contents(paths, version, plugin_source=None):
    """Problems with what the release's zips say about themselves (the module docstring lists them). The addon zips'
    resources/ are compared with the tree `plugin_source` sits in."""
    plugin_source = plugin_source or PLUGIN_SOURCE
    tree = os.path.dirname(os.path.abspath(plugin_source))
    problems = []
    addon_stamps, plugin_stamps, addon_imports = {}, {}, {}
    for path in paths:
        base = os.path.basename(path)
        try:
            archive = zipfile.ZipFile(path)
        except (zipfile.BadZipFile, OSError):
            continue  # check_zip reports it
        with archive:
            stamps = {info.date_time for info in archive.infolist()}
            if base.startswith(PREFIX):
                addon_stamps[base] = stamps
                problems += _addon_contents(base, archive, version)
                xml = _read(archive, ADDON_ID + "/addon.xml")
                if xml is not None:
                    addon_imports[base] = kodi_binary_imports(xml)
                problems += _resource_differences(base, archive, tree)
            elif base.endswith(".zip"):
                plugin_stamps[base] = stamps
                problems += _plugin_contents(base, archive, plugin_source)
    problems += _import_problems(addon_imports)
    shared = set().union(*addon_stamps.values()) if addon_stamps else set()
    if len(shared) > 1:
        problems.append(
            "the addon zips carry %d different timestamps; they are built from one tag and normalised to its time"
            % len(shared)
        )
    elif shared:
        (built,) = shared
        for base, stamps in sorted(plugin_stamps.items()):
            if stamps and min(stamps) < built:
                problems.append(
                    "%s: dated %s, before the addon zips' %s (a zip left over from an earlier release?)"
                    % (base, _stamp(min(stamps)), _stamp(built))
                )
    return problems


def main(argv):
    args = argv[1:]
    blocklist_file, require, version, paths = None, False, None, []
    while args:
        arg = args.pop(0)
        if arg == "--blocklist" and args:
            blocklist_file = args.pop(0)
        elif arg == "--require-blocklist":
            require = True
        elif arg == "--expect-release" and args:
            version = args.pop(0)
        elif arg.startswith("--"):
            print("unknown option %s" % arg, file=sys.stderr)
            return 2
        else:
            paths.append(arg)
    if not paths:
        print(__doc__, file=sys.stderr)
        return 2
    # An empty version (`--expect-release "$VERSION"` with the variable unset) once skipped the release checks and
    # passed seven of the eight zips as clean.
    if version is not None and not RELEASE_VERSION.fullmatch(version):
        print("--expect-release wants a version such as 0.14.1, got %r" % version, file=sys.stderr)
        return 2
    try:
        found = find_blocklist(blocklist_file)
        terms = load_blocklist(found) if found else []
    except (BlocklistError, OSError) as error:
        print(error, file=sys.stderr)
        return 2
    if found is None and require:
        print(
            "no privacy blocklist (--blocklist FILE, $PRIVACY_BLOCKLIST or ~/.privacy-blocklist.txt)", file=sys.stderr
        )
        return 2
    if found and not terms and require:
        print("the privacy blocklist %s has no terms, so it blocks nothing" % found, file=sys.stderr)
        return 2
    problems = check_release_set(paths, version) + check_release_contents(paths, version) if version is not None else []
    for path in paths:
        problems += check_zip(path, terms)
    for line in problems:
        print(line, file=sys.stderr)
    if problems:
        print("FAILED: %d problem(s) in %d zip(s)" % (len(problems), len(paths)), file=sys.stderr)
        return 1
    print(
        "%d zip(s) clean (%s)"
        % (len(paths), "patterns and %d blocklist terms" % len(terms) if found else "patterns only, no blocklist")
    )
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
