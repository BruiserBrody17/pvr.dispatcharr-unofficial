"""tools/make_curl_link_stub.py: the unversioned stand-in libcurl the Linux release build links against, so the addon
loads on a system whose libcurl does not define Debian's `CURL_OPENSSL_4` (LibreELEC 13, GitHub issue #4)."""

import importlib.util
import shutil
import subprocess
from pathlib import Path

import pytest

_TOOLS = Path(__file__).parent.parent


def _load(name):
    spec = importlib.util.spec_from_file_location(name, _TOOLS / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


stub = _load("make_curl_link_stub")
gate = _load("check_release_zip")

# The shape of `nm -D --defined-only --format=posix` on Ubuntu 24.04's libcurl.so.4.8.0: the version names themselves
# are absolute symbols, every function carries its version.
_NM_DEBIAN = """CURL_OPENSSL_4 A 0
HIDDEN A 0
curl_easy_cleanup@@CURL_OPENSSL_4 T 2c400 9b
curl_easy_init@@CURL_OPENSSL_4 T 2c4a0 4c
curl_global_init_mem@@CURL_OPENSSL_4 T 2c200 1d0
curl_weak_one@@CURL_OPENSSL_4 W 2c900 10
curl_some_table@@CURL_OPENSSL_4 D 90000 40
curl_ifunc_one i 2ca00 10
"""


def test_the_function_names_come_without_their_versions_and_data_is_left_out():
    assert stub.exported_functions(_NM_DEBIAN) == [
        "curl_easy_cleanup",
        "curl_easy_init",
        "curl_global_init_mem",
        "curl_ifunc_one",
        "curl_weak_one",
    ]


def test_an_unversioned_library_reads_the_same():
    assert stub.exported_functions("curl_easy_init T 10 4\ncurl_easy_perform T 20 4\n") == [
        "curl_easy_init",
        "curl_easy_perform",
    ]


@pytest.mark.parametrize("output", ["", "HIDDEN A 0\n", "SSL_new T 10 4\nSSL_free T 20 4\n"])
def test_something_that_is_not_libcurl_is_refused(output):
    with pytest.raises(ValueError, match="not a libcurl"):
        stub.exported_functions(output)


def test_the_source_defines_each_name_once_as_an_empty_function():
    source = stub.stub_source(["curl_easy_init", "curl_easy_perform"])
    assert "void curl_easy_init(void) {}\n" in source
    assert "void curl_easy_perform(void) {}\n" in source
    assert source.count("void ") == 2


def test_the_usage_is_printed_for_the_wrong_number_of_arguments(capsys):
    assert stub.main(["make_curl_link_stub.py"]) == 64
    assert "usage" in capsys.readouterr().err


_TOOLCHAIN = all(shutil.which(tool) for tool in ("cc", "nm"))


def _shared(tmp_path, name, source, *flags):
    c_file = tmp_path / (name + ".c")
    c_file.write_text(source)
    target = tmp_path / name
    subprocess.run(["cc", "-shared", "-fPIC", "-o", str(target), str(c_file), *flags], check=True)
    return target


@pytest.mark.skipif(not _TOOLCHAIN, reason="needs a C compiler and nm")
def test_an_addon_linked_against_the_stand_in_needs_no_curl_version(tmp_path):
    """The whole mechanism on real linker output: a libcurl versioned the way Debian's is, an addon-shaped library
    linked against it (which the gate fails) and the same library linked against the stand-in (which it passes)."""
    debian = tmp_path / "debian"
    debian.mkdir()
    (tmp_path / "curl.map").write_text("CURL_OPENSSL_4 { global: curl_*; local: *; };\n")
    _shared(
        debian,
        "libcurl.so",
        "void *curl_easy_init(void) { return 0; }\nint curl_easy_perform(void *h) { return 0; }\n",
        "-Wl,-soname,libcurl.so.4",
        "-Wl,--version-script=" + str(tmp_path / "curl.map"),
    )
    assert stub.main(["make_curl_link_stub.py", str(debian / "libcurl.so"), str(tmp_path / "stub")]) == 0
    built = tmp_path / "stub" / "libcurl.so"
    assert gate.elf_version_needs(built.read_bytes()) == {}
    readelf = shutil.which("readelf")
    if readelf:
        dynamic = subprocess.run([readelf, "-d", str(built)], capture_output=True, text=True, check=True).stdout
        assert "Library soname: [libcurl.so.4]" in dynamic

    addon = (
        "#include <stdio.h>\nvoid *curl_easy_init(void);\nint curl_easy_perform(void *);\n"
        'int go(void) { puts("x"); return curl_easy_perform(curl_easy_init()); }\n'
    )
    versioned = _shared(tmp_path, "addon_debian.so", addon, "-L" + str(debian), "-lcurl")
    plain = _shared(tmp_path, "addon_stub.so", addon, "-L" + str(tmp_path / "stub"), "-lcurl")
    assert gate.curl_version_needs(versioned.read_bytes()) == ["libcurl.so.4 CURL_OPENSSL_4"]
    assert gate.curl_version_needs(plain.read_bytes()) == []
    assert "libc.so.6" in gate.elf_version_needs(plain.read_bytes())  # glibc's versions are still needed and read
