"""tools/check_release_zip.py: the privacy gate every release zip passes, CI-built or hand-built."""

import hashlib
import importlib.util
import json
import struct
import unicodedata
import warnings
import zipfile
import zlib
from pathlib import Path

import pytest

_PATH = Path(__file__).parent.parent / "check_release_zip.py"
_spec = importlib.util.spec_from_file_location("check_release_zip", _PATH)
gate = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gate)

_STAMP = (2026, 10, 7, 4, 40, 50)


def _zip(path, members, comment=b"", extra=b""):
    """A zip of {name: bytes}; `extra` is attached to every entry's extra field."""
    with zipfile.ZipFile(path, "w") as z:
        for name, data in members.items():
            info = zipfile.ZipInfo(name, date_time=_STAMP)
            info.extra = extra
            z.writestr(info, data)
        z.comment = comment
    return str(path)


def _elf(sections):
    """A minimal little-endian ELF64 image whose section header names are `sections` (after the null section and a
    string table), enough for the check's section-name walk."""
    names = [""] + list(sections) + [".shstrtab"]
    table, offsets = b"\x00", {}
    for name in names[1:]:
        offsets[name] = len(table)
        table += name.encode() + b"\x00"
    shoff = 64 + len(table)
    header = bytearray(64)
    header[:4] = b"\x7fELF"
    header[4], header[5] = 2, 1
    struct.pack_into("<Q", header, 0x28, shoff)
    struct.pack_into("<HHH", header, 0x3A, 64, len(names), len(names) - 1)
    out = bytes(header) + table
    for index, name in enumerate(names):
        if index == 0:
            out += bytes(64)
        elif name == ".shstrtab":
            out += struct.pack("<IIQQQQIIQQ", offsets[name], 3, 0, 0, 64, len(table), 0, 0, 1, 0)
        else:
            out += struct.pack("<IIQQQQIIQQ", offsets[name], 1, 0, 0, 64, 0, 0, 0, 1, 0)
    return out


def test_a_clean_zip_passes(tmp_path):
    path = _zip(tmp_path / "a.zip", {"addon/readme.txt": b"nothing to see", "addon/lib.so": _elf([".text", ".dynsym"])})
    assert gate.check_zip(path, []) == []


def _unix_path(top):
    """A build-machine-shaped path assembled at run time, so no literal one sits in this file."""
    return b"/" + top + b"/someone/build/x.cpp"


@pytest.mark.parametrize(
    "text",
    [
        _unix_path(b"home"),
        _unix_path(b"Users"),
        _unix_path(b"root"),
        _unix_path(b"var/folders"),
        b"/actions-runner/_work/x",
        b"/home/x/runner/_work/repo",
        b"/opt/runners/_work/repo",
        b"/__w/repo/repo",
        b"C:\\build\\obj\\x.pdb",
        b"c:\\anything",
        b"D:\\work",
        b"..\\Users\\x",
        b"C:/" + b"Users" + b"/someone/x.pdb",  # a drive path written with forward slashes (MinGW, CMake)
        b"D:/a/_temp/build/x.obj",
        b"D:\\a\\repo\\repo\\build\\x.obj",  # a GitHub Windows runner's workspace
        b"\\\\fileserver\\share\\build",  # a UNC path
        b"/media/someone/disk/x.c",
        b"/run/media/someone/disk/x.c",
        b"/Volumes/Disk/build/x.c",
    ],
)
def test_a_build_machine_path_fails(tmp_path, text):
    path = _zip(tmp_path / "a.zip", {"addon/lib.dll": b"\x00\x01" + text + b"\x00"})
    problems = gate.check_zip(path, [])
    assert problems, text


@pytest.mark.parametrize(
    "noise",
    [
        b"9%.@9.......S:\\@9..A.T..*1",  # seen in a real Android library: a drive-shaped pair of bytes in code
        b"Wj...u..K_.nq:\\_Wc4.. j",  # a letter before the drive letter: part of a word
        b"x:\\",  # nothing after the backslash
        b"a1:\\b",  # one character is not a path
        b"\\\\\\\\\\\\ssl\\record\\ssl3_record.c",  # a run of backslashes, as in Kodi's prebuilt libcurl.dll
        b"http://host:8000/media/x",  # a URL, not a drive path, and /media/ not at the root of a path
        b'e.g. "/mnt/media/TV/{show}/..."',  # a directory named media (recording_edl's docstring)
        b"for every /media/... request",  # Dispatcharr's /media/ route (timeshift_buffer's docstring)
        b"\x00httpA.D$.p://L.l$@H",  # an inlined "http://" in the 0.14.0 Linux library's machine code
    ],
)
def test_drive_shaped_noise_in_machine_code_is_not_a_path(tmp_path, noise):
    path = _zip(tmp_path / "a.zip", {"addon/lib.so": b"\x7fgarbage" + noise + b"\x00"})
    assert gate.check_zip(path, []) == []


@pytest.mark.parametrize("shift", [0, 1])
def test_a_utf16_path_fails_at_either_alignment(tmp_path, shift):
    wide = "C:\\Users\\someone\\x.pdb".encode("utf-16-le")
    path = _zip(tmp_path / "a.zip", {"addon/lib.dll": b"\xff" * shift + wide})
    assert any("UTF-16" in p for p in gate.check_zip(path, []))


def test_a_blocklist_term_fails_case_insensitively_in_text_and_utf16(tmp_path):
    for payload in (b"xx SecretHost yy", "xx secrethost yy".encode("utf-16-le")):
        path = _zip(tmp_path / "a.zip", {"addon/lib.so": payload})
        assert any("blocklist" in p for p in gate.check_zip(path, ["SECRETHOST"]))
    assert gate.check_zip(path, ["something else"]) == []


def test_a_non_ascii_blocklist_term_matches_utf8_content(tmp_path):
    # the one-byte-per-character view once compared the term's characters with UTF-8 bytes, which never matched
    path = _zip(tmp_path / "a.zip", {"addon/strings.po": 'msgid "Z\u00fcrich-Box"'.encode("utf-8")})
    assert any("blocklist" in p for p in gate.check_zip(path, ["z\u00fcrich-box"]))
    assert any("blocklist" in p for p in gate.check_zip(path, ["Z\u00fcrich"]))
    assert gate.check_zip(path, ["Zurich"]) == []


@pytest.mark.parametrize("term", ["first.last+tag", "name(1)", "a[b"])
def test_a_blocklist_term_with_regex_metacharacters_matches_literally(term):
    # An e-mail sub-address or a bracketed name is a plain string to block, never a pattern.
    data = b"... " + term.encode() + b"@example.invalid ..."
    assert len(gate.scan_member("addon/f.txt", data, [term])) == 1
    assert gate.scan_member("addon/f.txt", b"nothing here", [term]) == []


def test_a_blocklist_term_with_regex_metacharacters_matches_an_entry_name_literally(tmp_path):
    path = _zip(tmp_path / "a.zip", {"addon/first.last+tag.txt": b"x"})
    assert any("entry name" in p for p in gate.check_zip(path, ["first.last+tag"]))


def test_a_non_ascii_term_beyond_cp1252_is_found_in_utf16_content(tmp_path):
    # Only the UTF-16 views can see it: no 8-bit code page holds the term, so the byte view has no form of it.
    path = _zip(
        tmp_path / "a.zip",
        {"addon/lib.dll": b"\x00" + "xx \u043f\u0440\u0438\u043c\u0435\u0440 yy".encode("utf-16-le")},
    )
    assert any("blocklist" in p for p in gate.check_zip(path, ["\u041f\u0420\u0418\u041c\u0415\u0420"]))


def test_a_term_in_utf16_text_written_decomposed_is_found(tmp_path):
    # macOS writes "u" plus a combining diaeresis (NFD); the term is typed as one character (NFC).
    path = _zip(tmp_path / "a.zip", {"addon/lib.dll": "xx Zu\u0308rich-Box yy".encode("utf-16-le")})
    assert any("blocklist" in p for p in gate.check_zip(path, ["Z\u00fcrich-Box"]))


def test_an_entry_name_stored_as_utf8_without_the_flag_is_read_as_utf8(tmp_path):
    # Info-ZIP's zip on Linux writes a UTF-8 name without flag 0x800; unzip and Kodi show it as UTF-8. The case differs
    # from the term, which only the character views fold beyond ASCII.
    name = "addon/\u043f\u0440\u0438\u043c\u0435\u0440.txt".encode("utf-8")
    path = _raw_zip(tmp_path / "a.zip", name, b"x", b"")
    problems = gate.check_zip(path, ["\u041f\u0420\u0418\u041c\u0415\u0420"])
    assert any("entry name" in p and "UTF-8" in p for p in problems), problems


def test_an_entry_name_stored_in_cp1252_is_read_as_its_bytes(tmp_path):
    # A Windows tool stores the name in its code page; 0x9C is cp1252's "oe" ligature, a control character elsewhere.
    path = _raw_zip(tmp_path / "a.zip", b"addon/c\x9cur.txt", b"x", b"")
    problems = gate.check_zip(path, ["c\u0153ur"])
    assert any("entry name" in p and "stored bytes" in p for p in problems), problems


def test_an_entry_name_stored_in_cp437_is_read_as_zipfile_reads_it(tmp_path):
    # Without the UTF-8 flag zipfile decodes a name as cp437, where 0xE2 0xE0 0xE3 are three Greek letters no 8-bit
    # code page of the byte view holds.
    path = _raw_zip(tmp_path / "a.zip", b"addon/\xe2\xe0\xe3.txt", b"x", b"")
    problems = gate.check_zip(path, ["\u0393\u03b1\u03c0"])
    assert any("entry name" in p and "as zipfile reads it" in p for p in problems), problems


def test_an_allowed_upstream_string_is_allowed_only_in_a_member_named_exactly_like_its_library(tmp_path):
    kodi_path = b"C:\\code\\kodi-deps\\Build\\x64"
    openssl = b"C:\\Program Files\\Common Files\\SSL"
    for member in ("addon/notlibcurl.dll.txt", "addon/libcurl.dll.txt", "addon/xzlib.dll", "addon/notlibssl.dll.txt"):
        for allowed in (kodi_path, openssl):  # one at a time: each has its own member-name rule
            path = _zip(tmp_path / "a.zip", {member: allowed})
            assert gate.check_zip(path, []), (member, allowed)


def test_a_single_stray_byte_between_entries_fails(tmp_path):
    problems = gate.check_zip(_two_entry_zip(tmp_path / "a.zip", between=b"x"), [])
    assert any("1 byte(s)" in p and "belong to no entry" in p for p in problems), problems


def test_a_deflated_directory_entry_fails(tmp_path):
    # Deflating nothing still stores two bytes: data, though its uncompressed size is 0.
    path = tmp_path / "a.zip"
    with zipfile.ZipFile(path, "w") as z:
        z.writestr(zipfile.ZipInfo("addon/", date_time=_STAMP), b"", compress_type=zipfile.ZIP_DEFLATED)
    assert any("directory entry addon/ carries data" in p for p in gate.check_zip(str(path), []))


def test_a_zip64_end_record_fails(tmp_path, monkeypatch):
    # zipfile writes the zip64 end record and its locator once there are more entries than ZIP_FILECOUNT_LIMIT; a
    # release zip never comes near 65535, so a smaller limit stands in for it.
    monkeypatch.setattr(zipfile, "ZIP_FILECOUNT_LIMIT", 1)
    path = _zip(tmp_path / "a.zip", {"addon/a.txt": b"a", "addon/b.txt": b"b"})
    monkeypatch.undo()
    assert any("no plain end-of-directory record" in p for p in gate.check_zip(path, []))


def test_a_blocklist_term_in_an_entry_name_fails(tmp_path):
    path = _zip(tmp_path / "a.zip", {"addon/secrethost.txt": b"x"})
    assert any("entry name" in p for p in gate.check_zip(path, ["secrethost"]))


def test_the_known_upstream_strings_are_allowed_only_in_their_own_members(tmp_path):
    kodi_path = b"C:\\code\\kodi-deps\\Build\\x64"
    kodi_package = b'ENGINESDIR: "C:\\code\\kodi-deps\\package\\x64\\openssl\\lib\\engines-1_1"'
    ok = _zip(
        tmp_path / "ok.zip",
        {"addon/libcurl.dll": kodi_path + b"\x00" + kodi_package, "addon/zlib.dll": kodi_path.lower()},
    )
    assert gate.check_zip(ok, []) == []
    # the same text in the addon's own binary is not excused
    bad = _zip(tmp_path / "bad.zip", {"addon/pvr.dispatcharr-unofficial.dll": kodi_path})
    assert gate.check_zip(bad, [])
    # and an allowed string does not excuse a different path next to it in the same member
    mixed = _zip(tmp_path / "mixed.zip", {"addon/libcurl.dll": kodi_path + b"\x00C:\\Users\\x"})
    assert gate.check_zip(mixed, [])


def _raw_zip(path, name, data, local_extra, local_time=None):
    """A one-entry stored zip, written byte by byte, whose local header carries `local_extra` while the central
    directory carries none (zipfile writes the same extra field to both), and `local_time` (DOS time and date) in
    place of the central directory's when given."""
    encoded = name if isinstance(name, bytes) else name.encode()  # stored as given, without the UTF-8 flag
    crc, dos_time, dos_date = zlib.crc32(data), 0, (46 << 9) | (10 << 5) | 7
    local_dos_time, local_dos_date = local_time or (dos_time, dos_date)
    local = struct.pack(
        "<4sHHHHHIIIHH",
        b"PK\x03\x04",
        20,
        0,
        0,
        local_dos_time,
        local_dos_date,
        crc,
        len(data),
        len(data),
        len(encoded),
        len(local_extra),
    )
    local += encoded + local_extra + data
    central = struct.pack(
        "<4sHHHHHHIIIHHHHHII",
        b"PK\x01\x02",
        20,
        20,
        0,
        0,
        dos_time,
        dos_date,
        crc,
        len(data),
        len(data),
        len(encoded),
        0,
        0,
        0,
        0,
        0,
        0,
    )
    central += encoded
    end = struct.pack("<4sHHHHIIH", b"PK\x05\x06", 0, 0, 1, 1, len(central), len(local), 0)
    path.write_bytes(local + central + end)
    return str(path)


def test_an_extra_field_only_in_the_local_header_fails(tmp_path):
    ut = struct.pack("<HHB", 0x5455, 5, 1) + struct.pack("<I", 1792201330)
    bad = _raw_zip(tmp_path / "bad.zip", "addon/x.txt", b"x", ut)
    assert any("local header" in p for p in gate.check_zip(bad, []))
    assert gate.check_zip(_raw_zip(tmp_path / "ok.zip", "addon/x.txt", b"x", b""), []) == []


def test_a_local_header_carrying_another_time_fails(tmp_path):
    # the 2026-10-31 sweep's finding: the one-timestamp rule read the central directory's copy only
    central = gate._dos_time_and_date((2026, 10, 7, 0, 0, 0))
    for local in ((central[0] + (3 << 11), central[1]), (central[0], central[1] + 1)):  # three hours on; a day on
        bad = _raw_zip(tmp_path / "bad.zip", "addon/x.txt", b"x", b"", local_time=local)
        with zipfile.ZipFile(bad) as z:
            assert z.read("addon/x.txt") == b"x"  # still a zip every unzipper accepts
        assert any("different time in its local header" in p for p in gate.check_zip(bad, [])), local
    # and zipfile's own zips, at a time with odd seconds (DOS keeps two-second steps)
    path = tmp_path / "ok.zip"
    with zipfile.ZipFile(path, "w") as z:
        z.writestr(zipfile.ZipInfo("addon/a.txt", date_time=(2026, 12, 31, 23, 59, 59)), b"a")
    assert gate.check_zip(str(path), []) == []


def _encrypted_flag(path, name):
    """Set general-purpose flag bit 0 (encrypted) on `name` in both of its headers."""
    data = bytearray(Path(path).read_bytes())
    encoded = name.encode()
    for signature, flag_offset, name_offset in ((b"PK\x03\x04", 6, 30), (b"PK\x01\x02", 8, 46)):
        start = data.find(signature)
        while data[start + name_offset : start + name_offset + len(encoded)] != encoded:
            start = data.find(signature, start + 1)
        data[start + flag_offset] |= 0x01
    Path(path).write_bytes(bytes(data))


def test_an_encrypted_entry_is_reported_rather_than_crashing_the_run(tmp_path):
    # zipfile raises RuntimeError for it, which neither read caught: a traceback, and the rest of the set unchecked
    path = _zip(tmp_path / "a.zip", {"addon/a.txt": b"a", "addon/b.txt": _unix_path(b"home")})
    _encrypted_flag(path, "addon/a.txt")
    problems = gate.check_zip(path, [])
    assert any("addon/a.txt is encrypted" in p for p in problems)
    assert any("/home/" in p for p in problems)  # the next entry is still scanned
    # and in the --expect-release reads (_read), on a plugin zip's plugin.json
    paths = _release(tmp_path, "9.9.9")
    _encrypted_flag(next(p for p in paths if p.endswith("recording_edl.zip")), "recording_edl/plugin.json")
    problems = _contents(tmp_path, paths, "9.9.9")
    assert any(p.startswith("recording_edl.zip") and "no plugin.json version" in p for p in problems)


def _two_entry_zip(path, before=b"", between=b"", after=b""):
    """A zip whose file carries `before` ahead of its first local header, `between` its two entries and `after` its
    last entry and the central directory: bytes zipfile, Kodi and unzip all read past."""
    with open(path, "wb") as handle:
        handle.write(before)
        with zipfile.ZipFile(handle, "w") as z:
            z.writestr(zipfile.ZipInfo("addon/a.txt", date_time=_STAMP), b"a")
            # zipfile seeks back to where it thinks the next record goes before each write
            handle.write(between)
            z.start_dir = handle.tell()
            z.writestr(zipfile.ZipInfo("addon/b.txt", date_time=_STAMP), b"b")
            handle.write(after)
            z.start_dir = handle.tell()
    return str(path)


@pytest.mark.parametrize("where", ["before", "between", "after"])
def test_bytes_outside_every_entry_fail(tmp_path, where):
    # the 2026-10-23 sweep's finding: a blocklist term hidden here passed as clean, since only entries were read
    path = _two_entry_zip(tmp_path / "a.zip", **{where: b"hidden-term"})
    with zipfile.ZipFile(path) as z:
        assert z.read("addon/b.txt") == b"b"  # still a zip every unzipper accepts
    problems = gate.check_zip(path, ["hidden-term"])
    assert any("11 byte(s)" in p and "belong to no entry" in p for p in problems), problems
    assert gate.check_zip(_two_entry_zip(tmp_path / "ok.zip"), ["hidden-term"]) == []


def test_an_entry_comment_fails(tmp_path):
    path = tmp_path / "a.zip"
    with zipfile.ZipFile(path, "w") as z:
        info = zipfile.ZipInfo("addon/a.txt", date_time=_STAMP)
        info.comment = b"built by someone"
        z.writestr(info, b"a")
    assert any("entry addon/a.txt has a comment" in p for p in gate.check_zip(str(path), []))


def test_a_directory_entry_carrying_data_fails(tmp_path):
    # check_zip skipped directory entries before reading them, so their data was never scanned
    path = _zip(tmp_path / "a.zip", {"addon/": b"hidden-term"})
    assert any("directory entry addon/ carries data" in p for p in gate.check_zip(path, ["hidden-term"]))
    assert gate.check_zip(_zip(tmp_path / "ok.zip", {"addon/": b"", "addon/a.txt": b"a"}), []) == []


def test_a_local_header_naming_its_entry_differently_fails_rather_than_crashing(tmp_path):
    path = tmp_path / "a.zip"
    _zip(path, {"addon/aaaa.txt": b"a"})
    data = path.read_bytes()
    path.write_bytes(data.replace(b"addon/aaaa.txt", b"addon/bbbb.txt", 1))  # the local header comes first
    problems = gate.check_zip(str(path), [])
    assert any("different name in its local header" in p for p in problems)
    assert any("cannot be read" in p for p in problems)


def test_entries_with_different_timestamps_fail(tmp_path):
    # what a zip made without tools/normalize_zip.py looks like: each entry at the build machine's local clock
    path = tmp_path / "a.zip"
    with zipfile.ZipFile(path, "w") as z:
        z.writestr(zipfile.ZipInfo("addon/a.txt", date_time=_STAMP), b"a")
        z.writestr(zipfile.ZipInfo("addon/b.txt", date_time=(2026, 10, 7, 4, 41, 2)), b"b")
    assert any("different timestamps" in p for p in gate.check_zip(str(path), []))


def _symlink_zip(path, target):
    with zipfile.ZipFile(path, "w") as z:
        info = zipfile.ZipInfo("addon/lib.so", date_time=_STAMP)
        info.create_system = 3
        info.external_attr = 0o120777 << 16
        z.writestr(info, target)
    return str(path)


@pytest.mark.parametrize("target", [b"/etc/passwd", b"../../outside", b"a/../../b", b"C:x", b"..\\x"])
def test_a_symlink_out_of_the_zip_fails(tmp_path, target):
    assert any("symlink" in p for p in gate.check_zip(_symlink_zip(tmp_path / "a.zip", target), []))


def test_a_symlink_within_the_zip_passes(tmp_path):
    # the Linux and macOS zips carry the library's version chain as symlinks
    assert gate.check_zip(_symlink_zip(tmp_path / "a.zip", b"libpvr.so.0.14.0"), []) == []


@pytest.mark.parametrize(
    "name,data",
    [
        ("addon/inner.zip", b"anything"),
        ("addon/data.tar.gz", b"anything"),
        ("addon/payload.bin", b"PK\x03\x04rest"),
        ("addon/payload.bin", b"\x1f\x8b\x08rest"),
        ("addon/payload.bin", b"\x00" * 257 + b"ustar\x0000"),
        *[("addon/inner" + suffix, b"anything") for suffix in (".jar", ".apk", ".whl", ".tar", ".tgz", ".bz2")],
        *[("addon/inner" + suffix, b"anything") for suffix in (".xz", ".7z", ".zst")],
        ("addon/payload.bin", b"BZh91AY&SY"),
        ("addon/payload.bin", b"\xfd7zXZ\x00rest"),
        ("addon/payload.bin", b"7z\xbc\xaf\x27\x1crest"),
        ("addon/payload.bin", b"\x28\xb5\x2f\xfdrest"),  # zstd
    ],
)
def test_an_archive_inside_the_zip_fails(tmp_path, name, data):
    path = _zip(tmp_path / "a.zip", {name: data})
    assert any("archive" in p for p in gate.check_zip(path, []))


def test_an_extra_field_fails(tmp_path):
    # 0x5455 "UT" and 0x7875 "ux" (uid/gid), each a timezone or identity leak
    for header_id in (0x5455, 0x7875):
        extra = struct.pack("<HH", header_id, 5) + b"\x01\x02\x03\x04\x05"
        path = _zip(tmp_path / "a.zip", {"addon/x.txt": b"x"}, extra=extra)
        assert any("extra field" in p for p in gate.check_zip(path, []))


def test_a_zip_comment_fails(tmp_path):
    path = _zip(tmp_path / "a.zip", {"addon/x.txt": b"x"}, comment=b"built by someone")
    assert any("comment" in p for p in gate.check_zip(path, []))


@pytest.mark.parametrize("name", ["/etc/passwd", "../up.txt", "a/../../b", "dir\\file", "C:x.txt", "c:/x.txt"])
def test_an_unsafe_entry_name_fails(tmp_path, name):
    path = _zip(tmp_path / "a.zip", {name: b"x"})
    assert any("entry name" in p for p in gate.check_zip(path, []))


@pytest.mark.parametrize(
    "name",
    [
        "x.pdb",
        "Lib.PDB",
        "a/lib.so.debug",
        "a/b.map",
        "a/build.log",
        "x.dSYM",
        "a/lib.dylib.dSYM/Contents/Resources/DWARF/lib.dylib",  # a member inside the bundle, not the bundle itself
    ],
)
def test_a_debug_or_log_member_fails(tmp_path, name):
    path = _zip(tmp_path / "a.zip", {name: b"x"})
    assert any("debug or log" in p for p in gate.check_zip(path, []))


@pytest.mark.parametrize(
    "name",
    [
        "addon/.DS_Store",
        "addon/resources/.ds_store",
        "addon/._plugin.py",
        "__MACOSX/addon/._addon.xml",
        "__MACOSX/addon/addon.xml",  # the folder alone, without an AppleDouble name in it
        "addon/Thumbs.db",
        "addon/desktop.ini",
    ],
)
def test_a_desktops_folder_metadata_fails(tmp_path, name):
    path = _zip(tmp_path / "a.zip", {"addon/addon.xml": b"x", name: b"x"})
    assert any("folder metadata" in p for p in gate.check_zip(path, []))


def test_an_unstripped_elf_fails_and_a_stripped_one_passes(tmp_path):
    assert gate.elf_debug_sections(_elf([".text", ".dynsym"])) == []
    assert gate.elf_debug_sections(_elf([".text", ".debug_info", ".symtab"])) == [".debug_info", ".symtab"]
    assert gate.elf_debug_sections(_elf([".text", ".zdebug_info"])) == [".zdebug_info"]  # compressed debug info
    bad = _zip(tmp_path / "bad.zip", {"addon/lib.so": _elf([".text", ".debug_line"])})
    assert any("not stripped" in p for p in gate.check_zip(bad, []))
    assert gate.elf_debug_sections(b"not an elf at all") == []
    assert gate.elf_debug_sections(b"\x7fELF" + b"\x02\x01" + bytes(100)) == []  # no section table


def _elf_with_needs(needs, bad_name=False):
    """A minimal little-endian ELF64 image with a `.gnu.version_r` section recording `needs` ({library: [versions]}),
    laid out the way a linker writes it (each entry followed by its aux records); `bad_name` points the first entry's
    library name past the end of `.dynstr`."""
    dynstr, at = b"\x00", {}
    for name in list(needs) + [v for versions in needs.values() for v in versions]:
        if name not in at:
            at[name] = len(dynstr)
            dynstr += name.encode() + b"\x00"
    verneed = b""
    for index, (library, versions) in enumerate(needs.items()):
        size = 16 + 16 * len(versions)
        following = size if index < len(needs) - 1 else 0
        name = 0x7FFF if bad_name and index == 0 else at[library]
        verneed += struct.pack("<HHIII", 1, len(versions), name, 16, following)
        for position, version in enumerate(versions):
            next_aux = 16 if position < len(versions) - 1 else 0
            verneed += struct.pack("<IHHII", 0, 0, 2 + position, at[version], next_aux)
    shstrtab = b"\x00.dynstr\x00.gnu.version_r\x00.shstrtab\x00"
    dynstr_offset = 64
    verneed_offset = dynstr_offset + len(dynstr)
    shstrtab_offset = verneed_offset + len(verneed)
    shoff = shstrtab_offset + len(shstrtab)
    header = bytearray(64)
    header[:4] = b"\x7fELF"
    header[4], header[5] = 2, 1
    struct.pack_into("<Q", header, 0x28, shoff)
    struct.pack_into("<HHH", header, 0x3A, 64, 4, 3)
    out = bytes(header) + dynstr + verneed + shstrtab + bytes(64)
    out += struct.pack("<IIQQQQIIQQ", 1, 3, 0, 0, dynstr_offset, len(dynstr), 0, 0, 1, 0)
    out += struct.pack("<IIQQQQIIQQ", 9, 0x6FFFFFFE, 0, 0, verneed_offset, len(verneed), 1, len(needs), 4, 0)
    out += struct.pack("<IIQQQQIIQQ", 24, 3, 0, 0, shstrtab_offset, len(shstrtab), 0, 0, 1, 0)
    return out


_DEBIAN_NEEDS = {
    "libcurl.so.4": ["CURL_OPENSSL_4"],
    "libc.so.6": ["GLIBC_2.38", "GLIBC_2.34"],
    "libstdc++.so.6": ["GLIBCXX_3.4.31"],
}


def test_the_version_needs_are_read_per_library():
    assert gate.elf_version_needs(_elf_with_needs(_DEBIAN_NEEDS)) == _DEBIAN_NEEDS
    assert gate.curl_version_needs(_elf_with_needs(_DEBIAN_NEEDS)) == ["libcurl.so.4 CURL_OPENSSL_4"]
    assert gate.elf_version_needs(_elf([".text", ".dynsym"])) == {}  # no .gnu.version_r at all
    assert gate.elf_version_needs(b"not an elf at all") == {}


def test_a_linux_library_needing_a_libcurl_version_fails(tmp_path):
    # GitHub issue #4: linked against Ubuntu's libcurl, the library needs CURL_OPENSSL_4 and LibreELEC 13 refuses it
    bad = _zip(tmp_path / "addon-x-1.0.0-linux.zip", {"addon/lib.so": _elf_with_needs(_DEBIAN_NEEDS)})
    assert any("libcurl.so.4 CURL_OPENSSL_4" in p and "LibreELEC" in p for p in gate.check_zip(bad, []))
    unversioned = dict(_DEBIAN_NEEDS)
    del unversioned["libcurl.so.4"]
    good = _zip(tmp_path / "addon-x-1.0.1-linux.zip", {"addon/lib.so": _elf_with_needs(unversioned)})
    assert gate.check_zip(good, []) == []


def test_a_coreelec_library_may_need_its_own_systems_libcurl_version(tmp_path):
    # CoreELEC 21 builds curl with --enable-versioned-symbols, and its zip is built against that very library
    path = _zip(tmp_path / "addon-x-1.0.0-coreelec-armv7.zip", {"addon/lib.so": _elf_with_needs(_DEBIAN_NEEDS)})
    assert gate.check_zip(path, []) == []


def test_a_damaged_version_need_table_fails_rather_than_passes(tmp_path):
    damaged = _elf_with_needs(_DEBIAN_NEEDS, bad_name=True)
    with pytest.raises(ValueError, match="unreadable version needs"):
        gate.elf_version_needs(damaged)
    path = _zip(tmp_path / "addon-x-1.0.0-linux.zip", {"addon/lib.so": damaged})
    assert any("unreadable version needs" in p for p in gate.check_zip(path, []))


def test_a_damaged_elf_section_table_fails_rather_than_passes(tmp_path):
    truncated = _elf([".text"])[:-40]
    assert gate.elf_debug_sections(truncated) == ["<unreadable ELF section table>"]


def test_not_a_zip_fails(tmp_path):
    path = tmp_path / "a.zip"
    path.write_bytes(b"this is not a zip")
    assert any("cannot be read" in p for p in gate.check_zip(str(path), []))


def _concrete(version):
    """The RELEASE_ASSETS patterns as real file names."""
    return [p.format(v=version) for p in gate.RELEASE_ASSETS]


def test_the_release_set_must_be_exactly_the_assets():
    version = "9.9.9"
    full = _concrete(version)
    assert gate.check_release_set(["/x/" + n for n in full], version) == []
    for index, missing in enumerate(full):
        rest = full[:index] + full[index + 1 :]
        assert any("missing" in p for p in gate.check_release_set(rest, version)), missing
    assert any("unexpected" in p for p in gate.check_release_set(full + ["stray.zip"], version))
    assert any("twice" in p for p in gate.check_release_set(full + [full[0]], version))
    # an old release's zip is not this release's
    assert gate.check_release_set([n.replace(version, "9.9.8") for n in full], version)


def test_the_coreelec_zip_is_named_like_the_other_platforms_and_the_harness_name_is_refused():
    version = "0.12.0"
    others = [n for n in _concrete(version) if "coreelec" not in n]
    assert (
        gate.check_release_set(others + ["addon-pvr.dispatcharr-unofficial-0.12.0-coreelec-aarch64.zip"], version) == []
    )
    # CoreELEC's own file name (with its revision suffix) must be renamed before the release, not shipped as built
    for bad in (
        "pvr.dispatcharr-unofficial-0.12.0.1.zip",
        "addon-pvr.dispatcharr-unofficial-0.12.1-coreelec-aarch64.zip",
        # Kodi 21's 32-bit CoreELEC package: not what a Piers release ships
        "addon-pvr.dispatcharr-unofficial-0.12.0-coreelec-armv7.zip",
    ):
        assert any("missing" in p for p in gate.check_release_set(others + [bad], version)), bad


def test_every_platform_ships_with_every_release():
    names = " ".join(gate.RELEASE_ASSETS)
    for platform in (
        "windows",
        "linux",
        "osx",
        "android-aarch64",
        "android-armv7",
        "coreelec-aarch64",
        "timeshift_buffer",
    ):
        assert platform in names
    assert "recording_edl" in names


def test_the_blocklist_file_is_read_without_comments_and_blanks(tmp_path):
    path = tmp_path / "bl.txt"
    path.write_text("# a comment\n\nalpha\n  beta  \n", encoding="utf-8")
    assert gate.load_blocklist(str(path)) == ["alpha", "beta"]


def test_a_byte_order_mark_does_not_stick_to_the_first_term(tmp_path):
    path = tmp_path / "bl.txt"
    path.write_bytes("\ufeffalpha\r\nbeta\r\n".encode("utf-8"))  # as Notepad saves it
    assert gate.load_blocklist(str(path)) == ["alpha", "beta"]


@pytest.mark.parametrize("encoding", ["utf-16", "utf-16-le"])
def test_a_utf16_blocklist_is_refused(tmp_path, encoding):
    path = tmp_path / "bl.txt"
    path.write_bytes("alpha\nbeta\n".encode(encoding))
    with pytest.raises(gate.BlocklistError):
        gate.load_blocklist(str(path))


def test_a_blocklist_that_blocks_nothing_or_does_not_exist_fails_the_release_run(tmp_path, monkeypatch):
    monkeypatch.setenv("HOME", str(tmp_path))
    clean = _zip(tmp_path / "clean.zip", {"a/x.txt": b"hello"})
    real = tmp_path / "real.txt"
    real.write_text("hello\n", encoding="utf-8")
    monkeypatch.setenv("PRIVACY_BLOCKLIST", str(real))
    # a mistyped explicit path is an error, not a quiet fallback to $PRIVACY_BLOCKLIST
    assert gate.main(["prog", "--blocklist", str(tmp_path / "typo.txt"), clean]) == 2
    # and a mistyped $PRIVACY_BLOCKLIST, not a quiet fallback to the home list (the release recipe sets it rather than
    # pass --blocklist; the 2026-10-31 sweep's finding)
    (tmp_path / ".privacy-blocklist.txt").write_text("other\n", encoding="utf-8")
    monkeypatch.setenv("PRIVACY_BLOCKLIST", str(tmp_path / "typo.txt"))
    with pytest.raises(gate.BlocklistError, match="PRIVACY_BLOCKLIST"):
        gate.find_blocklist(None)
    assert gate.main(["prog", "--require-blocklist", clean]) == 2
    monkeypatch.setenv("PRIVACY_BLOCKLIST", "")  # set but empty is unset
    assert gate.find_blocklist(None) == str(tmp_path / ".privacy-blocklist.txt")
    monkeypatch.setenv("PRIVACY_BLOCKLIST", str(real))
    empty = tmp_path / "empty.txt"
    for content in ("", "# only a comment\n\n"):
        empty.write_text(content, encoding="utf-8")
        assert gate.main(["prog", "--blocklist", str(empty), "--require-blocklist", clean]) == 2
    utf16 = tmp_path / "wide.txt"
    utf16.write_bytes("hello\n".encode("utf-16"))
    assert gate.main(["prog", "--blocklist", str(utf16), clean]) == 2


def _elf_header(elf_class, machine):
    header = bytearray(64)
    header[:4], header[4], header[5] = b"\x7fELF", elf_class, 1
    struct.pack_into("<H", header, 18, machine)
    return bytes(header)


def _pe(machine):
    image = bytearray(0x80)
    image[:2] = b"MZ"
    struct.pack_into("<I", image, 0x3C, 0x40)
    image[0x40:0x44] = b"PE\x00\x00"
    struct.pack_into("<H", image, 0x44, machine)
    return bytes(image)


def _macho(cpu):
    return b"\xcf\xfa\xed\xfe" + struct.pack("<I", cpu) + bytes(24)


# Each addon asset's library attribute, file name and a minimal image of the right kind, as the real 0.14.1 zips have
# them (Linux and macOS through their symlink chain: library_linux names the versioned file).
_LIBRARIES = {
    "-windows-x86_64.zip": ("library_windows", "pvr.dispatcharr-unofficial.dll", _pe(0x8664)),
    "-linux.zip": ("library_linux", "pvr.dispatcharr-unofficial.so.9.9.9", _elf_header(2, 62)),
    "-osx-arm64.zip": ("library_osx", "pvr.dispatcharr-unofficial.9.9.9.dylib", _macho(0x0100000C)),
    "-android-aarch64.zip": ("library_android", "libpvr.dispatcharr-unofficial.so", _elf_header(2, 183)),
    "-android-armv7.zip": ("library_android", "libpvr.dispatcharr-unofficial.so", _elf_header(1, 40)),
    "-coreelec-aarch64.zip": ("library_linux", "pvr.dispatcharr-unofficial.so.9.9.9", _elf_header(2, 183)),
}


def _plugin_files(plugin, declared, running):
    """A plugin's files with `plugin.json` at version `declared` and the Plugin class at `running`."""
    return {
        plugin + "/plugin.json": json.dumps({"name": plugin, "version": declared}).encode(),
        plugin + "/plugin.py": (
            'class Handler:\n    server_version = "x/9"\n\n\nclass Plugin:\n    name = "P"\n    version = "%s"\n'
            % running
        ).encode(),
        plugin + "/README.md": b"# readme\n",
    }


# The four kodi.binary.* imports every 0.14.5 addon zip declares, with this branch's PVR major, and an optional
# dependency that is not a kodi.binary.* one (the gate leaves it alone).
_IMPORTS = {
    "kodi.binary.global.main": "2.0.3",
    "kodi.binary.global.general": "1.0.5",
    "kodi.binary.global.filesystem": "1.1.11",
    "kodi.binary.instance.pvr": "%d.2.0" % gate.PVR_API_MAJOR,
}

# The addon's resources/ as the tree and every zip hold them (the Windows zip with CRLF line endings, as it ships).
_RESOURCES = {
    "resources/settings.xml": b'<?xml version="1.0"?>\n<settings version="1">\n</settings>\n',
    "resources/language/resource.language.en_gb/strings.po": b'msgctxt "#30000"\nmsgid "General"\nmsgstr ""\n',
}


def _addon_xml(version, attribute, library, imports):
    requires = "".join('<import addon="%s" version="%s"/>\n' % kv for kv in imports.items())
    return (
        '<?xml version="1.0"?>\n<addon id="pvr.dispatcharr-unofficial" version="%s" name="x">\n<requires>\n%s'
        '<import addon="inputstream.ffmpegdirect" version="3.0.0" optional="true"/>\n</requires>\n'
        '<extension point="kodi.pvrclient" %s="%s"/>\n</addon>' % (version, requires, attribute, library)
    ).encode()


def _release(
    tmp_path,
    version,
    addon_versions=None,
    plugin_versions=None,
    stamps=None,
    libraries=None,
    members=None,
    source_versions=None,
    imports=None,
):
    """A full release set of small zips, each addon zip with its addon.xml (its kodi.binary.* imports `imports` gives,
    else _IMPORTS), library and resources/, each plugin zip with its two versions, plus the tree the gate compares them
    with (`tmp_path/dispatcharr-plugin`, the same files at `source_versions`, with a tests/ and __pycache__/ the zips
    leave out; `tmp_path/pvr.dispatcharr-unofficial/resources`). `libraries` swaps an addon zip's library image,
    `members` adds or replaces members of any zip ({zip: {member: bytes}}), not of the sources."""
    for member, data in _RESOURCES.items():
        source = tmp_path / "pvr.dispatcharr-unofficial" / member
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_bytes(data)
    paths = []
    for name in _concrete(version):
        contents, stamp = {}, (stamps or {}).get(name, _STAMP)
        if name.startswith(gate.PREFIX):
            default = version + ".1" if "-coreelec-" in name else version
            found = (addon_versions or {}).get(name, default)
            attribute, library, image = next(v for s, v in _LIBRARIES.items() if name.endswith(s))
            declared = (imports or {}).get(name, _IMPORTS)
            contents["pvr.dispatcharr-unofficial/addon.xml"] = _addon_xml(found, attribute, library, declared)
            contents["pvr.dispatcharr-unofficial/" + library] = (libraries or {}).get(name, image)
            for member, data in _RESOURCES.items():
                crlf = name.endswith("-windows-x86_64.zip")
                contents["pvr.dispatcharr-unofficial/" + member] = data.replace(b"\n", b"\r\n") if crlf else data
        else:
            plugin = name[: -len(".zip")]
            declared, running = (plugin_versions or {}).get(name, ("1.2.3", "1.2.3"))
            contents.update(_plugin_files(plugin, declared, running))
            # the zip's files as committed, plus what the gate's tree has and a zip leaves out
            source = tmp_path / "dispatcharr-plugin"
            version = (source_versions or {}).get(name, "1.2.3")
            for member, data in _plugin_files(plugin, version, version).items():
                (source / member).parent.mkdir(parents=True, exist_ok=True)
                (source / member).write_bytes(data)
            for left_out in ("tests/test_plugin.py", "tests/__pycache__/t.pyc", "__pycache__/plugin.pyc"):
                (source / plugin / left_out).parent.mkdir(parents=True, exist_ok=True)
                (source / plugin / left_out).write_bytes(b"not shipped")
        contents.update((members or {}).get(name, {}))
        path = tmp_path / name
        with zipfile.ZipFile(path, "w") as z:
            for member, data in contents.items():
                z.writestr(zipfile.ZipInfo(member, date_time=stamp), data)
        paths.append(str(path))
    return paths


def _contents(tmp_path, paths, version):
    return gate.check_release_contents(paths, version, str(tmp_path / "dispatcharr-plugin"))


def test_a_release_whose_zips_say_the_right_versions_passes(tmp_path):
    assert _contents(tmp_path, _release(tmp_path, "9.9.9"), "9.9.9") == []


def test_a_stale_zip_renamed_to_the_new_version_fails(tmp_path):
    linux = gate.PREFIX + "9.9.9-linux.zip"
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", {linux: "9.9.8"}), "9.9.9")
    assert any("9.9.8" in p and "linux" in p for p in problems)


@pytest.mark.parametrize("found", ["9.9.10", "9.9.9.1", "9.9.91", "9.9.9-1"])
def test_an_addon_xml_version_that_only_starts_with_the_release_fails(tmp_path, found):
    linux = gate.PREFIX + "9.9.9-linux.zip"
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", {linux: found}), "9.9.9")
    assert any("linux" in p and "addon.xml says version" in p for p in problems), problems


@pytest.mark.parametrize("found", ["9.9.9", "9.9.8.1", "9.9.9.x", "9.9.9.1.2"])
def test_the_coreelec_zip_must_carry_the_version_plus_its_revision(tmp_path, found):
    coreelec = next(n for n in _concrete("9.9.9") if "-coreelec-" in n)
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", {coreelec: found}), "9.9.9")
    assert any("coreelec" in p for p in problems)


@pytest.mark.parametrize("stray", ["pvr.dispatcharr-unofficial.bak/addon.xml", "pvr.dispatcharr-unofficial-extra/x"])
def test_an_addon_zip_with_a_sibling_folder_named_like_its_own_fails(tmp_path, stray):
    linux = gate.PREFIX + "9.9.9-linux.zip"
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", members={linux: {stray: b"x"}}), "9.9.9")
    assert any("linux" in p and "outside its" in p for p in problems), problems


def test_a_plugin_zip_whose_two_versions_disagree_fails(tmp_path):
    paths = _release(tmp_path, "9.9.9", plugin_versions={"timeshift_buffer.zip": ("1.2.4", "1.2.3")})
    problems = _contents(tmp_path, paths, "9.9.9")
    assert any("timeshift_buffer.zip" in p and "Plugin class" in p for p in problems)


def test_addon_zips_from_different_builds_fail(tmp_path):
    windows = gate.PREFIX + "9.9.9-windows-x86_64.zip"
    paths = _release(tmp_path, "9.9.9", stamps={windows: (2026, 10, 7, 9, 0, 0)})
    assert any("different timestamps" in p for p in _contents(tmp_path, paths, "9.9.9"))
    # the plugin zips may be newer (a plugin-only fix replaces its zip in a shipped release)
    later = _release(tmp_path, "9.9.9", stamps={"recording_edl.zip": (2026, 10, 8, 0, 0, 0)})
    assert _contents(tmp_path, later, "9.9.9") == []


def test_a_plugin_zip_left_over_from_the_previous_release_fails(tmp_path):
    # the 2026-10-24 sweep's finding: both of the old zip's versions agree with each other, as in every zip ever
    # shipped, so only the release's own plugin sources and the addon zips' date can tell it is stale
    stale = _release(
        tmp_path,
        "9.9.9",
        plugin_versions={"timeshift_buffer.zip": ("1.2.2", "1.2.2")},
        stamps={"timeshift_buffer.zip": (2026, 9, 30, 0, 0, 0)},
    )
    problems = _contents(tmp_path, stale, "9.9.9")
    assert any("timeshift_buffer.zip" in p and "1.2.2" in p and "plugin.json says 1.2.3" in p for p in problems)
    assert any("timeshift_buffer.zip" in p and "before the addon zips'" in p for p in problems)
    # each half alone: renormalised to the new tag's time, and a zip of the right version built earlier
    renormalised = _release(tmp_path, "9.9.9", plugin_versions={"recording_edl.zip": ("1.2.2", "1.2.2")})
    assert [p for p in _contents(tmp_path, renormalised, "9.9.9") if "recording_edl.zip" in p]
    older = _release(tmp_path, "9.9.9", stamps={"recording_edl.zip": (2026, 10, 6, 0, 0, 0)})
    assert [p for p in _contents(tmp_path, older, "9.9.9") if "before the addon zips'" in p]


def test_a_gate_without_the_plugin_sources_beside_it_fails_rather_than_passes(tmp_path):
    paths = _release(tmp_path, "9.9.9")
    problems = gate.check_release_contents(paths, "9.9.9", str(tmp_path / "nowhere"))
    assert sorted(p.split(":")[0] for p in problems) == ["recording_edl.zip", "timeshift_buffer.zip"]
    assert all("release's own tree" in p for p in problems)


def test_a_plugin_zip_built_from_a_dirty_tree_fails(tmp_path):
    # the 2026-10-31 sweep's finding (MEDIUM): the refresh recipe zipped a working tree, and the gate compared the
    # version only, so an uncommitted edit at the same version and an untracked file beside it shipped as clean
    edited = _plugin_files("recording_edl", "1.2.3", "1.2.3")["recording_edl/plugin.py"] + b"# local edit\n"
    dirty = {"recording_edl/plugin.py": edited, "recording_edl/notes.txt": b"to do"}
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", members={"recording_edl.zip": dirty}), "9.9.9")
    problems = [p for p in problems if p.startswith("recording_edl.zip")]
    assert any("recording_edl/notes.txt" in p and "does not" in p for p in problems), problems
    assert any("recording_edl/plugin.py differ" in p for p in problems), problems
    assert len(problems) == 2, problems


def test_a_plugin_zip_lacking_a_committed_file_fails(tmp_path):
    paths = _release(tmp_path, "9.9.9")
    readme = tmp_path / "dispatcharr-plugin" / "timeshift_buffer" / "docs" / "extra.md"
    readme.parent.mkdir()
    readme.write_bytes(b"committed after the zip was built")
    problems = _contents(tmp_path, paths, "9.9.9")
    assert problems == [
        "timeshift_buffer.zip: lacks timeshift_buffer/docs/extra.md, which this tree's dispatcharr-plugin/ has"
    ]


def test_a_plugin_zip_leaves_out_only_the_top_tests_folder(tmp_path):
    # tools/zip_plugins.py leaves out the plugin's own tests/ only; a deeper one ships, so the zip needs it
    paths = _release(tmp_path, "9.9.9")
    nested = tmp_path / "dispatcharr-plugin" / "recording_edl" / "lib" / "tests" / "x.py"
    nested.parent.mkdir(parents=True)
    nested.write_bytes(b"x")
    assert any("lacks recording_edl/lib/tests/x.py" in p for p in _contents(tmp_path, paths, "9.9.9"))


def test_the_gate_compares_with_the_plugin_sources_of_its_own_tree():
    for name in gate.RELEASE_ASSETS:
        if not name.startswith(gate.PREFIX):
            plugin = Path(gate.PLUGIN_SOURCE) / name[: -len(".zip")]
            assert (plugin / "plugin.json").is_file(), plugin
    assert Path(gate.PLUGIN_SOURCE) == _PATH.parent.parent / "dispatcharr-plugin"


def test_every_addon_asset_has_its_library_kind():
    for name in gate.RELEASE_ASSETS:
        if name.startswith(gate.PREFIX):
            assert sum(name.endswith(suffix) for suffix in gate.ADDON_LIBRARIES) == 1, name
    assert sorted(gate.ADDON_LIBRARIES) == sorted(_LIBRARIES)


def test_library_kind_reads_the_three_formats():
    for suffix, (_, _, image) in _LIBRARIES.items():
        assert gate.library_kind(image) == gate.ADDON_LIBRARIES[suffix][1], suffix
    assert gate.library_kind(_elf_header(2, 99)) == "ELF64 machine 99"
    assert gate.library_kind(b"MZ" + bytes(10)) == gate.library_kind(b"text") != gate.ADDON_LIBRARIES["-linux.zip"][1]


@pytest.mark.parametrize(
    "asset,image",
    [
        # the two Android ABIs swapped, the hand-built zips' likeliest mix-up
        ("-android-aarch64.zip", _elf_header(1, 40)),
        ("-android-armv7.zip", _elf_header(2, 183)),
        ("-windows-x86_64.zip", _elf_header(2, 62)),
        ("-osx-arm64.zip", _elf_header(2, 62)),
        ("-osx-arm64.zip", _macho(0x01000007)),  # an Intel build
        ("-linux.zip", _elf_header(2, 183)),
        ("-coreelec-aarch64.zip", _elf_header(1, 40)),  # Kodi 21's 32-bit CoreELEC build
        ("-windows-x86_64.zip", _pe(0x14C)),
    ],
    ids=["aarch64-armv7", "armv7-aarch64", "windows-elf", "osx-elf", "osx-intel", "linux-arm", "coreelec-32", "win32"],
)
def test_a_library_of_the_wrong_platform_fails(tmp_path, asset, image):
    name = gate.PREFIX + "9.9.9" + asset
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", libraries={name: image}), "9.9.9")
    assert [p for p in problems if p.startswith(name) and "its name promises" in p], problems


def test_a_missing_library_or_another_addon_fails(tmp_path):
    linux = gate.PREFIX + "9.9.9-linux.zip"
    other = '<addon id="pvr.someone-else" version="9.9.9"><extension library_linux="x.so"/></addon>'
    paths = _release(tmp_path, "9.9.9", members={linux: {"pvr.dispatcharr-unofficial/addon.xml": other.encode()}})
    problems = [p for p in _contents(tmp_path, paths, "9.9.9") if p.startswith(linux)]
    assert any("pvr.someone-else" in p for p in problems)
    assert any("x.so" in p and "not in the zip" in p for p in problems)


def test_a_zip_holding_another_folder_fails(tmp_path):
    windows = gate.PREFIX + "9.9.9-windows-x86_64.zip"
    swapped = {
        windows: {"pvr.other/addon.xml": b"<addon/>"},
        # each plugin zip holding the other plugin's folder too
        "timeshift_buffer.zip": {"recording_edl/plugin.py": b"x"},
    }
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", members=swapped), "9.9.9")
    assert any(p.startswith(windows) and "pvr.other/addon.xml" in p for p in problems)
    assert any(p.startswith("timeshift_buffer.zip") and "outside its timeshift_buffer/ folder" in p for p in problems)


def _add_symlink(path, name, target):
    with zipfile.ZipFile(path, "a") as z:
        info = zipfile.ZipInfo("pvr.dispatcharr-unofficial/" + name, date_time=_STAMP)
        info.create_system, info.external_attr = 3, 0o120777 << 16
        z.writestr(info, target)


def test_a_library_named_through_a_symlink_fails(tmp_path):
    # The 2026-11-21 sweep's finding: this passed, the gate following the link to a real ELF. Kodi's zip reader has no
    # symlink handling and installs each entry's bytes as they are, so the library would be the link text.
    linux = gate.PREFIX + "9.9.9-linux.zip"
    xml = '<addon id="pvr.dispatcharr-unofficial" version="9.9.9"><extension library_linux="lib.so"/></addon>'
    paths = _release(tmp_path, "9.9.9", members={linux: {"pvr.dispatcharr-unofficial/addon.xml": xml.encode()}})
    _add_symlink(paths[[Path(p).name for p in paths].index(linux)], "lib.so", b"pvr.dispatcharr-unofficial.so.9.9.9")
    problems = _contents(tmp_path, paths, "9.9.9")
    assert [p for p in problems if p.startswith(linux) and "lib.so" in p and "is a symlink" in p], problems


def test_a_symlink_chain_beside_the_named_library_passes(tmp_path):
    # the real Linux and macOS zips: addon.xml names the versioned file, a regular member, and the bare names beside
    # it are symlinks to it
    linux = gate.PREFIX + "9.9.9-linux.zip"
    paths = _release(tmp_path, "9.9.9")
    zip_path = paths[[Path(p).name for p in paths].index(linux)]
    _add_symlink(zip_path, "pvr.dispatcharr-unofficial.so.22.0", b"pvr.dispatcharr-unofficial.so.9.9.9")
    _add_symlink(zip_path, "pvr.dispatcharr-unofficial.so", b"pvr.dispatcharr-unofficial.so.22.0")
    assert _contents(tmp_path, paths, "9.9.9") == []


# The 2026-11-28 sweep's finding: only the id, version and library kind of an addon zip were checked, so a hand-built
# zip from another Kodi tree (kodi.binary.global.main 2.0.4, which Kodi 22 RC1 refuses), one built for the other Kodi
# line, or one whose resources/ differ from the tag's, passed.


def test_an_addon_zip_built_against_another_kodi_tree_fails(tmp_path):
    macos = gate.PREFIX + "9.9.9-osx-arm64.zip"
    paths = _release(tmp_path, "9.9.9", imports={macos: dict(_IMPORTS, **{"kodi.binary.global.main": "2.0.4"})})
    problems = _contents(tmp_path, paths, "9.9.9")
    assert len(problems) == 1, problems
    assert "2 different sets of kodi.binary.* imports" in problems[0]
    assert "kodi.binary.global.main 2.0.4 in %s" % macos in problems[0]


def test_an_addon_zip_missing_a_kodi_binary_import_fails(tmp_path):
    android = gate.PREFIX + "9.9.9-android-armv7.zip"
    fewer = {k: v for k, v in _IMPORTS.items() if k != "kodi.binary.global.filesystem"}
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", imports={android: fewer}), "9.9.9")
    assert any("different sets of kodi.binary.* imports" in p for p in problems), problems


def test_a_release_built_for_the_other_kodi_line_fails_even_when_consistent(tmp_path):
    other = dict(_IMPORTS, **{"kodi.binary.instance.pvr": "%d.2.0" % (gate.PVR_API_MAJOR - 1)})
    paths = _release(tmp_path, "9.9.9", imports={name: other for name in _concrete("9.9.9")})
    problems = _contents(tmp_path, paths, "9.9.9")
    assert len(problems) == 6, problems  # one per addon zip, and no "different sets"
    assert all("not %d.x (built against the other Kodi line?)" % gate.PVR_API_MAJOR in p for p in problems)


def test_an_addon_zip_importing_no_pvr_api_fails(tmp_path):
    linux = gate.PREFIX + "9.9.9-linux.zip"
    none = {k: v for k, v in _IMPORTS.items() if k != "kodi.binary.instance.pvr"}
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", imports={linux: none}), "9.9.9")
    assert "%s: addon.xml imports no kodi.binary.instance.pvr" % linux in problems


def test_kodi_binary_imports_reads_attributes_in_any_order_and_skips_comments():
    xml = (
        b'<addon><requires><!-- <import addon="kodi.binary.global.gui" version="9.9.9"/> -->'
        b'<import version="2.0.3" addon="kodi.binary.global.main"/>'
        b'<import addon="kodi.binary.instance.pvr" minversion="9.0.0" version="9.2.0"/>'
        b'<import addon="inputstream.ffmpegdirect" version="3.0.0" optional="true"/></requires></addon>'
    )
    assert gate.kodi_binary_imports(xml) == {"kodi.binary.global.main": "2.0.3", "kodi.binary.instance.pvr": "9.2.0"}


_SETTINGS = "pvr.dispatcharr-unofficial/resources/settings.xml"


def test_an_addon_zip_whose_resources_differ_from_the_tree_fails(tmp_path):
    linux = gate.PREFIX + "9.9.9-linux.zip"
    edited = {linux: {_SETTINGS: _RESOURCES["resources/settings.xml"] + b"<!-- uncommitted -->\n"}}
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", members=edited), "9.9.9")
    assert problems == [
        "%s: %s differ(s) from this tree's resources/ (built from an uncommitted or other tree?)" % (linux, _SETTINGS)
    ]


def test_line_endings_alone_do_not_fail_but_any_other_byte_does(tmp_path):
    # the Windows zip in _release already carries CRLF and passes; a CR on its own is a real difference
    windows = gate.PREFIX + "9.9.9-windows-x86_64.zip"
    stray = {windows: {_SETTINGS: _RESOURCES["resources/settings.xml"].replace(b"\n", b"\r")}}
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", members=stray), "9.9.9")
    assert len(problems) == 1 and windows in problems[0] and "differ(s)" in problems[0], problems


def test_an_addon_zip_with_an_extra_or_missing_resource_fails(tmp_path):
    android = gate.PREFIX + "9.9.9-android-aarch64.zip"
    extra = {android: {"pvr.dispatcharr-unofficial/resources/notes.txt": b"left in the tree"}}
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", members=extra), "9.9.9")
    assert problems == [
        "%s: holds pvr.dispatcharr-unofficial/resources/notes.txt, which this tree's resources/ does " "not" % android
    ]
    paths = _release(tmp_path, "9.9.9")
    added = tmp_path / "pvr.dispatcharr-unofficial" / "resources" / "icon.png"
    added.write_bytes(b"PNG")
    problems = _contents(tmp_path, paths, "9.9.9")
    assert len(problems) == 6 and all("lacks pvr.dispatcharr-unofficial/resources/icon.png" in p for p in problems)


def test_only_the_coreelec_zip_may_carry_its_packagings_fanart(tmp_path):
    fanart = {"pvr.dispatcharr-unofficial/resources/fanart.png": b"PNG"}
    coreelec = next(n for n in _concrete("9.9.9") if "-coreelec-" in n)
    linux = gate.PREFIX + "9.9.9-linux.zip"
    assert _contents(tmp_path, _release(tmp_path, "9.9.9", members={coreelec: fanart}), "9.9.9") == []
    problems = _contents(tmp_path, _release(tmp_path, "9.9.9", members={linux: fanart}), "9.9.9")
    assert len(problems) == 1 and linux in problems[0] and "fanart.png" in problems[0], problems


def test_a_gate_without_the_addon_resources_beside_it_fails_rather_than_passes(tmp_path):
    paths = _release(tmp_path, "9.9.9")
    (tmp_path / "pvr.dispatcharr-unofficial").rename(tmp_path / "moved")
    problems = _contents(tmp_path, paths, "9.9.9")
    assert len(problems) == 6 and all("release's own tree" in p for p in problems), problems


def test_the_gate_compares_with_the_addon_resources_of_its_own_tree():
    tree = Path(gate.PLUGIN_SOURCE).parent / "pvr.dispatcharr-unofficial" / "resources"
    assert (tree / "settings.xml").is_file()


def test_the_pvr_api_major_is_the_one_the_repository_index_expects_of_this_branch():
    # Each branch's gate has its own PVR_API_MAJOR; the Kodi repository's line for this branch is the one whose six
    # asset suffixes are this gate's (the two differ only in the CoreELEC one).
    spec = importlib.util.spec_from_file_location("build_kodi_repo", _PATH.parent / "build_kodi_repo.py")
    repo = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(repo)
    ours = set(gate.ADDON_LIBRARIES)
    (line,) = [v for v in repo.KODI_LINES.values() if {"-%s.zip" % s for s in v[3]} == ours]
    assert line[1] == gate.PVR_API_MAJOR


def test_main_checks_the_contents_with_expect_release(tmp_path, monkeypatch):
    monkeypatch.delenv("PRIVACY_BLOCKLIST", raising=False)
    monkeypatch.setenv("HOME", str(tmp_path))
    monkeypatch.setattr(gate, "PLUGIN_SOURCE", str(tmp_path / "dispatcharr-plugin"))
    assert gate.main(["prog", "--expect-release", "9.9.9", *_release(tmp_path, "9.9.9")]) == 0
    paths = _release(tmp_path, "9.9.9", {gate.PREFIX + "9.9.9-osx-arm64.zip": "9.9.8"})
    assert gate.main(["prog", "--expect-release", "9.9.9", *paths]) == 1
    assert gate.main(["prog", *paths]) == 0  # without --expect-release only the privacy checks run


def test_main_exit_codes(tmp_path, capsys, monkeypatch):
    monkeypatch.delenv("PRIVACY_BLOCKLIST", raising=False)
    monkeypatch.setenv("HOME", str(tmp_path))  # no ~/.privacy-blocklist.txt here
    clean = _zip(tmp_path / "clean.zip", {"a/x.txt": b"hello"})
    dirty = _zip(tmp_path / "dirty.zip", {"a/x.txt": _unix_path(b"home")})
    assert gate.main(["prog", clean]) == 0
    assert gate.main(["prog", dirty]) == 1
    assert gate.main(["prog"]) == 2
    assert gate.main(["prog", "--bogus", clean]) == 2
    # fail closed: a release is cut with a blocklist, and not having one is an error, not a pass
    assert gate.main(["prog", "--require-blocklist", clean]) == 2
    blocklist = tmp_path / "bl.txt"
    blocklist.write_text("hello\n", encoding="utf-8")
    assert gate.main(["prog", "--blocklist", str(blocklist), clean]) == 1
    blocklist.write_text("nothing-here\n", encoding="utf-8")
    assert gate.main(["prog", "--blocklist", str(blocklist), "--require-blocklist", clean]) == 0
    monkeypatch.setenv("PRIVACY_BLOCKLIST", str(blocklist))
    assert gate.main(["prog", "--require-blocklist", clean]) == 0
    assert "clean" in capsys.readouterr().out


def test_distinct_paths_sharing_a_prefix_are_each_reported(tmp_path):
    # the duplicate suppression once keyed on the match plus eight characters, which hid every path after the first
    # that began alike (found when the first real Windows gate run reported one of two upstream paths)
    data = b"C:\\code\\kodi-deps\\one\x00C:\\code\\kodi-deps\\two\x00C:\\code\\kodi-deps\\three"
    path = _zip(tmp_path / "a.zip", {"addon/lib.dll": data})
    assert len(gate.check_zip(path, [])) == 3


def test_a_kodi_dependency_path_outside_its_two_trees_is_not_excused(tmp_path):
    other = b"C:\\code\\kodi-deps\\secret\\x64"
    path = _zip(tmp_path / "a.zip", {"addon/libcurl.dll": other})
    assert gate.check_zip(path, [])


def _crafted_zip(path, name, payload, method, file_size, crc):
    """A one-entry zip written byte by byte whose stored data is `payload` exactly, whatever `file_size` and `crc`
    say it decompresses to: what zipfile never writes, so the data span can hold bytes decompression never returns."""
    encoded = name.encode()
    dos_time, dos_date = gate._dos_time_and_date(_STAMP)
    fields = (method, dos_time, dos_date, crc, len(payload), file_size, len(encoded))
    local = struct.pack("<4sHHH", b"PK\x03\x04", 20, 0, fields[0]) + struct.pack("<HHIIIHH", *fields[1:], 0)
    local += encoded + payload
    central = struct.pack("<4sHHHH", b"PK\x01\x02", 20, 20, 0, method)
    central += struct.pack("<HHIIIHHHHHII", *fields[1:], 0, 0, 0, 0, 0, 0) + encoded
    end = struct.pack("<4sHHHHIIH", b"PK\x05\x06", 0, 0, 1, 1, len(central), len(local), 0)
    path.write_bytes(local + central + end)
    return str(path)


def _deflate(data):
    compressor = zlib.compressobj(9, zlib.DEFLATED, -15)
    return compressor.compress(data) + compressor.flush()


_TEXT = b"<addon/>\n" * 20
_HIDDEN = b"hidden-term"


@pytest.mark.parametrize(
    "payload,method,size,crc_of,wanted",
    [
        (_deflate(_TEXT) + _HIDDEN, 8, len(_TEXT), _TEXT, "after its deflate stream ends"),
        # a stream that goes on past file_size, where zipfile stops reading (the CRC is of what it returns)
        (_deflate(_TEXT + _HIDDEN), 8, len(_TEXT), _TEXT, "inflates to more than"),
        (_TEXT + _HIDDEN, 0, len(_TEXT), _TEXT, "stores %d byte(s) of data" % (len(_TEXT) + len(_HIDDEN))),
    ],
    ids=["after-stream-end", "past-file-size", "stored-longer"],
)
def test_bytes_inside_an_entrys_data_that_decompression_never_returns_fail(
    tmp_path, payload, method, size, crc_of, wanted
):
    # the 2026-11-10 sweep's finding: the layout check accounted for compress_size bytes and the scan read what
    # decompression returned, so a blocklist term between the two was read by neither
    path = _crafted_zip(tmp_path / "a.zip", "addon/addon.xml", payload, method, size, zlib.crc32(crc_of))
    with zipfile.ZipFile(path) as z:
        assert z.read("addon/addon.xml") == _TEXT  # every reader returns the clean text
    problems = gate.check_zip(path, [_HIDDEN.decode()])
    assert any(wanted in p and "never reads" in p for p in problems), problems
    assert not any("blocklist term" in p for p in problems)  # the scan alone still misses it: this check is the catch


@pytest.mark.parametrize("method", [0, 8])
def test_an_exact_data_span_passes(tmp_path, method):
    payload = _deflate(_TEXT) if method == 8 else _TEXT
    path = _crafted_zip(tmp_path / "a.zip", "addon/addon.xml", payload, method, len(_TEXT), zlib.crc32(_TEXT))
    assert gate.check_zip(path, [_HIDDEN.decode()]) == []
    # an empty deflated file (normalize_zip.py deflates every file, empty ones too)
    empty = tmp_path / "empty.zip"
    with zipfile.ZipFile(empty, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr(zipfile.ZipInfo("addon/empty.txt", date_time=_STAMP), b"")
    assert gate.check_zip(str(empty), []) == []


@pytest.mark.parametrize("method", [zipfile.ZIP_BZIP2, zipfile.ZIP_LZMA])
def test_an_entry_compressed_with_a_method_kodi_does_not_read_fails(tmp_path, method):
    # the 2026-11-10 sweep's finding: zipfile reads both, Kodi's zip reader opens stored and deflated entries only
    path = tmp_path / "a.zip"
    with zipfile.ZipFile(path, "w") as z:
        info = zipfile.ZipInfo("addon/addon.xml", date_time=_STAMP)
        info.compress_type = method
        z.writestr(info, _TEXT)
    problems = gate.check_zip(str(path), [])
    assert problems == [
        "a.zip: entry addon/addon.xml is compressed with method %d, which Kodi does not read "
        "(stored or deflated only)" % method
    ]


def _repeated(path, names_and_data):
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", UserWarning)  # zipfile warns about a repeated name and writes it anyway
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
            for name, data in names_and_data:
                z.writestr(zipfile.ZipInfo(name, date_time=_STAMP), data)
    return str(path)


@pytest.mark.parametrize(
    "first,second",
    [
        ("addon/addon.xml", "addon/addon.xml"),
        ("addon/ADDON.XML", "addon/addon.xml"),  # one file on a case-insensitive file system
        ("addon/lib", "addon/LIB/"),
    ],
)
def test_a_repeated_entry_name_fails(tmp_path, first, second):
    # the 2026-11-10 sweep's finding: the gate read the last copy (getinfo, a dict by name) and Kodi the first, so a
    # stale addon.xml or another architecture's library ahead of the right one passed
    path = _repeated(tmp_path / "a.zip", [(first, b"stale"), (second, b"" if second.endswith("/") else b"right")])
    assert any("is repeated" in p and repr(second) in p for p in gate.check_zip(path, []))


def test_a_release_zip_with_a_stale_copy_ahead_of_the_right_one_fails_the_whole_run(tmp_path, monkeypatch):
    monkeypatch.delenv("PRIVACY_BLOCKLIST", raising=False)
    monkeypatch.setenv("HOME", str(tmp_path))
    monkeypatch.setattr(gate, "PLUGIN_SOURCE", str(tmp_path / "dispatcharr-plugin"))
    paths = _release(tmp_path, "9.9.9")
    linux = next(p for p in paths if p.endswith("-linux.zip"))
    with zipfile.ZipFile(linux) as z:
        good = [(i.filename, z.read(i)) for i in z.infolist()]
    stale = good[0][1].replace(b'version="9.9.9"', b'version="9.9.8"')
    _repeated(Path(linux), [(good[0][0], stale)] + good)
    assert _contents(tmp_path, paths, "9.9.9") == []  # what the release checks alone see: the last, right copy
    assert gate.main(["prog", "--expect-release", "9.9.9", *paths]) == 1


@pytest.mark.parametrize("hidden", ["\x00hidden-term", "\nFAKE", "\x7f"])
def test_an_entry_name_holding_a_control_character_fails(tmp_path, hidden):
    # zipfile cuts `filename` at a NUL, so a term after one was never seen by the name checks
    path = tmp_path / "a.zip"
    placeholder = "#" * len(hidden)
    with zipfile.ZipFile(path, "w") as z:
        z.writestr(zipfile.ZipInfo("addon/notes.txt" + placeholder, date_time=_STAMP), b"x")
    path.write_bytes(path.read_bytes().replace(placeholder.encode(), hidden.encode()))
    with zipfile.ZipFile(path) as z:
        assert z.read(z.infolist()[0]) == b"x"
    problems = gate.check_zip(str(path), ["hidden-term"])
    assert any("holds a control character" in p for p in problems), problems


@pytest.mark.parametrize("value", ["", "0.14", "0.14.0-Piers", "v0.14.0", "0.14.0 "])
def test_an_empty_or_malformed_expect_release_is_an_error(tmp_path, monkeypatch, value):
    # the 2026-11-10 sweep's finding: `--expect-release "$VERSION"` with the variable unset skipped the release checks,
    # and seven of the eight zips passed as clean
    monkeypatch.delenv("PRIVACY_BLOCKLIST", raising=False)
    monkeypatch.setenv("HOME", str(tmp_path))
    monkeypatch.setattr(gate, "PLUGIN_SOURCE", str(tmp_path / "dispatcharr-plugin"))
    seven = _release(tmp_path, "9.9.9")[:-1]
    assert gate.main(["prog", "--expect-release", "9.9.9", *seven]) == 1
    assert gate.main(["prog", "--expect-release", value, *seven]) == 2


def test_an_empty_blocklist_path_is_an_error_not_a_fallback(tmp_path, monkeypatch):
    monkeypatch.setenv("HOME", str(tmp_path))
    real = tmp_path / "real.txt"
    real.write_text("other\n", encoding="utf-8")
    monkeypatch.setenv("PRIVACY_BLOCKLIST", str(real))
    with pytest.raises(gate.BlocklistError, match="empty"):
        gate.find_blocklist("")
    clean = _zip(tmp_path / "clean.zip", {"a/x.txt": b"hello"})
    assert gate.main(["prog", "--blocklist", "", "--require-blocklist", clean]) == 2


# The 2026-11-14 sweep's three gate findings: entry names, the bytes of a local header and data descriptor nothing
# compared, and blocklist terms beyond ASCII.


@pytest.mark.parametrize(
    "name",
    [
        # assembled at run time, as _unix_path() is, so no literal one sits in this file
        "pvr.dispatcharr-unofficial" + _unix_path(b"home").decode(),  # a CMake install() to an absolute path
        _unix_path(b"home").decode()[1:],  # at the top of the zip, with no slash in front
        "pvr.dispatcharr-unofficial/" + "runner" + "/work/repo/addon.xml",
        "pvr.dispatcharr-unofficial/" + "__w" + "/repo/addon.xml",
        "pvr.dispatcharr-unofficial/C" + _unix_path(b"Users").decode(),
    ],
)
def test_a_build_machine_path_in_an_entry_name_fails(tmp_path, name):
    path = _zip(tmp_path / "a.zip", {name: b"<addon/>"})
    problems = gate.check_zip(path, [])  # CI's gate has no blocklist: the patterns alone must catch it
    assert any(p.startswith("a.zip: entry name %r holds" % name) for p in problems), problems


def test_ordinary_entry_names_pass_the_path_patterns(tmp_path):
    names = [
        "pvr.dispatcharr-unofficial/resources/media/icon.png",
        "pvr.dispatcharr-unofficial/resources/language/resource.language.en_gb/strings.po",
        "timeshift_buffer/plugin.py",
    ]
    assert gate.check_zip(_zip(tmp_path / "a.zip", {n: b"x" for n in names}), []) == []


def _descriptor_zip(path, data, flags=0, local_fields=None, descriptor=b"", central=None):
    """A one-entry deflated zip written byte by byte: `local_fields` (twelve bytes) replace the local header's CRC and
    sizes, `descriptor` follows the data, and `central` overrides the central entry's (volume, internal, external)
    attributes."""
    name, packed = b"addon/readme.txt", _deflate(data)
    crc = zlib.crc32(data)
    dos_time, dos_date = gate._dos_time_and_date(_STAMP)
    fields = local_fields if local_fields is not None else struct.pack("<III", crc, len(packed), len(data))
    local = struct.pack("<4sHHHHH", b"PK\x03\x04", 20, flags, 8, dos_time, dos_date) + fields
    local += struct.pack("<HH", len(name), 0) + name + packed + descriptor
    volume, internal, external = central or (0, 0, 0o100644 << 16)
    entry = struct.pack(
        "<4sHHHHHHIII", b"PK\x01\x02", (3 << 8) | 20, 20, flags, 8, dos_time, dos_date, crc, len(packed), len(data)
    )
    entry += struct.pack("<HHHHHII", len(name), 0, 0, volume, internal, external, 0) + name
    end = struct.pack("<4sHHHHIIH", b"PK\x05\x06", 0, 0, 1, 1, len(entry), len(local), 0)
    path.write_bytes(local + entry + end)
    return str(path)


def _descriptor(data, signed=True):
    fields = struct.pack("<III", zlib.crc32(data), len(_deflate(data)), len(data))
    return (b"PK\x07\x08" if signed else b"") + fields


@pytest.mark.parametrize(
    "flags,local_fields,descriptor,wanted",
    [
        (0, b"hidden-term!", b"", "different CRC or sizes in its local header"),
        # under flag 0x08 the local fields may be zero, never anything else
        (0x08, b"hidden-term!", _descriptor(_TEXT), "different CRC or sizes in its local header"),
        (0x08, bytes(12), b"PK\x07\x08hidden-term!", "data descriptor that differs"),
        (0x08, bytes(12), b"hidden-term!", "data descriptor that differs"),
    ],
    ids=["local-fields", "local-fields-under-0x08", "signed-descriptor", "unsigned-descriptor"],
)
def test_bytes_in_a_local_header_or_data_descriptor_that_nothing_reads_fail(
    tmp_path, flags, local_fields, descriptor, wanted
):
    path = _descriptor_zip(tmp_path / "a.zip", _TEXT, flags, local_fields, descriptor)
    with zipfile.ZipFile(path) as z:
        assert z.read("addon/readme.txt") == _TEXT  # zipfile reads neither place
    problems = gate.check_zip(path, ["hidden-term"])
    assert any(wanted in p for p in problems), problems
    assert not any("blocklist term" in p for p in problems)  # the scan alone misses it: the layout check is the catch


@pytest.mark.parametrize("signed", [True, False])
def test_a_data_descriptor_matching_the_central_directory_passes(tmp_path, signed):
    path = _descriptor_zip(tmp_path / "a.zip", _TEXT, 0x08, bytes(12), _descriptor(_TEXT, signed))
    assert gate.check_zip(path, []) == []
    # and with the local fields filled in as well, as some writers do
    full = _descriptor_zip(tmp_path / "b.zip", _TEXT, 0x08, None, _descriptor(_TEXT, signed))
    assert gate.check_zip(full, []) == []


@pytest.mark.parametrize("offset,label", [(4, "version"), (6, "flags"), (8, "method")])
def test_a_local_header_field_differing_from_the_central_directory_fails(tmp_path, offset, label):
    path = tmp_path / "a.zip"
    _zip(path, {"addon/readme.txt": _TEXT})
    data = bytearray(path.read_bytes())
    data[offset] ^= 0x40  # a flag bit no reader acts on, a version and a method nobody uses
    path.write_bytes(bytes(data))
    problems = gate.check_zip(str(path), [])
    assert any("different %s in its local header" % label in p for p in problems), problems


@pytest.mark.parametrize(
    "central,ok",
    [
        ((0, 0, 0o100644 << 16), True),
        ((0, 1, 0o100644 << 16), True),  # the "text" bit
        ((0, 0, (0o100644 << 16) | 0x8020), True),  # what the CoreELEC packager writes
        ((0, 0, (0o40755 << 16) | 0x10), True),  # a directory's MS-DOS bit
        ((1, 0, 0o100644 << 16), False),
        ((0, 0x6869, 0o100644 << 16), False),
        ((0, 0, (0o100644 << 16) | 0x6900), False),
    ],
)
def test_central_directory_fields_no_reader_uses_are_pinned(tmp_path, central, ok):
    path = _descriptor_zip(tmp_path / "a.zip", _TEXT, central=central)
    problems = gate.check_zip(path, [])
    assert (problems == []) == ok, problems
    if not ok:
        assert any("unexpected bits in its central directory" in p for p in problems), problems


def _one_name_zip(path, raw_name, data, flags=0):
    """A one-entry stored zip whose name is `raw_name` exactly, with or without the UTF-8 flag (0x800)."""
    crc, (dos_time, dos_date) = zlib.crc32(data), gate._dos_time_and_date(_STAMP)
    fields = (dos_time, dos_date, crc, len(data), len(data), len(raw_name))
    local = struct.pack("<4sHHH", b"PK\x03\x04", 20, flags, 0) + struct.pack("<HHIIIHH", *fields, 0) + raw_name + data
    entry = struct.pack("<4sHHHH", b"PK\x01\x02", 20, 20, flags, 0)
    entry += struct.pack("<HHIIIHHHHHII", *fields, 0, 0, 0, 0, 0, 0) + raw_name
    end = struct.pack("<4sHHHHIIH", b"PK\x05\x06", 0, 0, 1, 1, len(entry), len(local), 0)
    path.write_bytes(local + entry + end)
    return str(path)


_TERM = "josé"


def test_a_utf8_entry_name_stored_without_the_utf8_flag_is_checked_as_utf8(tmp_path):
    # Info-ZIP's zip writes one on Linux; zipfile reads it as cp437 (mojibake), unzip and Kodi as UTF-8
    path = _one_name_zip(tmp_path / "a.zip", ("addon/" + _TERM + ".txt").encode(), b"x")
    with zipfile.ZipFile(path) as z:
        assert _TERM not in z.namelist()[0]
    assert any("entry name" in p and "blocklist term" in p for p in gate.check_zip(path, [_TERM]))
    # and flagged as UTF-8 too, in another case
    flagged = _one_name_zip(tmp_path / "b.zip", ("addon/" + _TERM.upper() + ".txt").encode(), b"x", flags=0x800)
    assert any("entry name" in p and "blocklist term" in p for p in gate.check_zip(flagged, [_TERM]))


@pytest.mark.parametrize(
    "text",
    [
        "built by " + unicodedata.normalize("NFD", _TERM),  # how a macOS file path spells it
        "built by " + _TERM.upper(),  # case beyond ASCII
        "built by " + _TERM,
    ],
    ids=["nfd", "upper-case", "as-typed"],
)
def test_a_blocklist_term_beyond_ascii_is_found_in_any_normal_form_or_case(tmp_path, text):
    path = _zip(tmp_path / "a.zip", {"addon/readme.txt": text.encode()})
    assert any("blocklist term" in p for p in gate.check_zip(path, [_TERM])), text
    # a term typed decomposed finds the composed spelling as well
    assert any("blocklist term" in p for p in gate.check_zip(path, [unicodedata.normalize("NFD", _TERM)])), text


@pytest.mark.parametrize(
    "term, payload",
    [
        (_TERM, ("built by " + _TERM).encode("cp1252")),  # an MSVC narrow literal in the Windows code page
        (_TERM, ("built by " + _TERM).encode("latin-1")),
        (_TERM, ("BUILT BY " + _TERM.upper()).encode("cp1252")),  # the accented letter is one byte, folded by no one
        ("Œuvre", "une Œuvre".encode("cp1252")),  # cp1252 only: latin-1 has no Œ
    ],
    ids=["cp1252", "latin-1", "cp1252-upper", "cp1252-only"],
)
def test_a_blocklist_term_beyond_ascii_is_found_in_an_8bit_encoding(tmp_path, term, payload):
    # The 2026-11-21 sweep's finding: the byte view looked only for the UTF-8 bytes, the UTF-8 view turned the byte
    # into U+FFFD and the UTF-16 views never saw it, so this passed.
    path = _zip(tmp_path / "a.zip", {"addon/lib.dll": b"\x00\x01" + payload + b"\x00"})
    assert any("blocklist term" in p for p in gate.check_zip(path, [term])), payload


def test_an_8bit_form_matches_only_its_own_term(tmp_path):
    path = _zip(tmp_path / "a.zip", {"addon/lib.dll": "built by josè".encode("cp1252")})
    assert gate.check_zip(path, [_TERM]) == []
    # a term no 8-bit code page can hold still scans (UTF-8 and UTF-16 only) without failing
    assert gate.check_zip(path, ["東京"]) == []


def test_a_stray_byte_does_not_join_the_text_around_it_into_a_term(tmp_path):
    path = _zip(tmp_path / "a.zip", {"addon/readme.txt": b"jo\xffs\xc3\xa9"})
    assert gate.check_zip(path, [_TERM]) == []


_REPOSITORY_XML = (
    b'<addon id="repository.example" version="1.0.0"><!-- once served from http://example.invalid/ -->'
    b'<extension point="xbmc.addon.repository" name="r"><dir><info>%s</info></dir></extension></addon>'
)


@pytest.mark.parametrize(
    "xml,flagged",
    [
        (_REPOSITORY_XML % b"http://example.invalid/addons.xml", True),
        (_REPOSITORY_XML % b"https://example.invalid/addons.xml", False),  # a URL in a comment is not read by Kodi
        # Only a repository addon's index decides what Kodi installs; another addon's website link is not checked.
        (b'<addon id="x"><extension point="xbmc.pvrclient"/><website>http://example.invalid/</website></addon>', False),
    ],
)
def test_a_repository_addon_naming_a_plain_http_url_fails(tmp_path, xml, flagged):
    path = _zip(tmp_path / "repository.example-1.0.0.zip", {"repository.example/addon.xml": xml})
    problems = gate.check_zip(path, [])
    assert bool(problems) == flagged, problems
    if flagged:
        assert "1 plain-HTTP URL(s) (http://example.invalid/addons.xml)" in problems[0]


# A page whose SHA-256 holds a drive-path shape, found by counting up: 32 random bytes hold one a few times in a
# million, and 0.14.11's macOS library met one.
_UNLUCKY_PAGE = (137418).to_bytes(4, "little") + bytes(4092)


def _signed_macho(code=_UNLUCKY_PAGE, identifier=b"addon.dylib", slots=None, hash_type=2, page_bits=12):
    """A minimal signed Mach-O: a page of header, `code`, then a signature holding one code directory (its identifier
    and a checksum per page). `slots` replaces the checksums."""
    pages = 1 + -(-len(code) // 4096)
    limit = 4096 + len(code)
    hashes = 44 + len(identifier) + 1
    directory_size = hashes + 32 * pages
    header = b"\xcf\xfa\xed\xfe" + struct.pack("<7I", 0x0100000C, 0, 6, 2, 24, 0, 0)
    header += struct.pack("<II", 0x1B, 8)  # another command ahead of the signature's, as in a real library
    header += struct.pack("<IIII", 0x1D, 16, limit, 20 + directory_size)
    image = header.ljust(4096, b"\x00") + code
    if slots is None:
        slots = b"".join(hashlib.sha256(image[at : at + 4096]).digest() for at in range(0, limit, 4096))
    directory = struct.pack(">9I", 0xFADE0C02, directory_size, 0x20400, 2, hashes, 44, 0, pages, limit)
    directory += struct.pack(">4BI", 32, hash_type, 0, page_bits, 0) + identifier + b"\x00" + slots
    return image + struct.pack(">5I", 0xFADE0CC0, 20 + len(directory), 1, 0, 20) + directory


def _library_problems(tmp_path, image, terms=()):
    return gate.check_zip(_zip(tmp_path / "a.zip", {"addon/addon.dylib": image}), list(terms))


def test_a_checksum_in_a_macos_signature_that_reads_as_a_path_passes(tmp_path):
    unlucky = hashlib.sha256(_UNLUCKY_PAGE).digest()
    assert any("drive path" in p for p in gate.scan_member("x", unlucky, []))  # the premise: on its own it fails
    image = _signed_macho()
    assert len(gate.verified_code_hashes(image)) == 2
    assert _library_problems(tmp_path, image) == []


def test_a_blocklist_term_met_by_chance_in_a_verified_checksum_passes(tmp_path):
    assert _library_problems(tmp_path, _signed_macho(), ["n:\\zP"]) == []


def test_a_last_page_shorter_than_the_rest_is_verified_too():
    assert len(gate.verified_code_hashes(_signed_macho(code=_UNLUCKY_PAGE + b"tail"))) == 3


@pytest.mark.parametrize(
    "image",
    [
        _signed_macho(code=_unix_path(b"Users").ljust(4096, b"\x00")),
        _signed_macho(identifier=_unix_path(b"Users")),
        _signed_macho() + _unix_path(b"Users"),
        _signed_macho(slots=(b"\x00" + _unix_path(b"Users")).ljust(64, b"\x00")),
    ],
    ids=["in the code", "in the identifier", "after the signature", "in place of the checksums"],
)
def test_a_path_anywhere_else_in_a_signed_macos_library_fails(tmp_path, image):
    assert any("/Users/" in p for p in _library_problems(tmp_path, image))


def test_a_checksum_that_does_not_match_its_page_is_still_scanned(tmp_path):
    changed = bytearray(_signed_macho())
    changed[4096 + 100] ^= 1  # the page the unlucky checksum covers
    assert len(gate.verified_code_hashes(bytes(changed))) == 1
    assert any("drive path" in p for p in _library_problems(tmp_path, bytes(changed)))


@pytest.mark.parametrize("other", [{"hash_type": 1}, {"page_bits": 0}, {"page_bits": 255}])
def test_a_signature_of_another_kind_is_scanned_whole(tmp_path, other):
    image = _signed_macho(**other)
    assert gate.verified_code_hashes(image) == []
    assert any("drive path" in p for p in _library_problems(tmp_path, image))


def test_a_damaged_macho_is_scanned_rather_than_crashing():
    image = _signed_macho()
    for end in range(0, len(image), 7):
        gate.verified_code_hashes(image[:end])
    for at in [*range(64), *range(8192, len(image))]:
        for value in (0, 0xFF):
            gate.verified_code_hashes(image[:at] + bytes([value]) + image[at + 1 :])


def test_a_load_command_of_no_length_ends_the_reading_at_once():
    """With four billion commands claimed, going on would hang the gate (which is how this test would fail)."""
    image = bytearray(_signed_macho())
    struct.pack_into("<I", image, 16, 0xFFFFFFFF)
    struct.pack_into("<I", image, 36, 0)
    assert gate.verified_code_hashes(bytes(image)) == []
