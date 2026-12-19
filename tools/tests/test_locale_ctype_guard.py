"""Tripwire for locale-dependent character functions in src/ (docs/CLOSED_ITEMS.md, "std::tolower and std::isalnum
followed Kodi's character locale", and "SanitizeRecordingDirectory trims with std::isspace").

Kodi sets `LC_CTYPE` to the user's region. Under a Turkish locale `tolower('I')` is not `'i'`, and in a single-byte
locale the case and class functions can change or match the bytes of a UTF-8 sequence. `StringUtil.h`'s
`AsciiToLower()`/`IsAsciiAlnum()` replaced them, and `UnicodeText` does Unicode whitespace and case folding without a
locale. The Catch2 test that would catch a regression needs a Turkish locale, which no CI job installs, so it warns and
passes on the C locale: putting `std::tolower` and `std::isalnum` back passed the whole suite (2026-12-19
test-robustness sweep, ROB-2). This reads the sources instead.

`isdigit()` and `isxdigit()` are allowed: the C standard makes them the same in every locale.
"""

import re
from pathlib import Path

SRC = Path(__file__).resolve().parents[2] / "src"

# The narrow and wide character functions whose answer depends on LC_CTYPE.
LOCALE_DEPENDENT = (
    "tolower",
    "toupper",
    "isalnum",
    "isalpha",
    "isupper",
    "islower",
    "isspace",
    "isblank",
    "ispunct",
    "iscntrl",
    "isprint",
    "isgraph",
    "towlower",
    "towupper",
    "iswalnum",
    "iswalpha",
    "iswspace",
    "iswupper",
    "iswlower",
)

# Where one of them is still called today, and how many times, each on input that is plain ASCII by contract. A new
# use is a decision made on purpose (add it here with a reason), not a copy of the nearest example.
# ApiKeyRecovery.cpp: whether a stored API key is blank (the key itself is ASCII; a locale's extra space byte could
# only make a non-ASCII key read as blank, which is then replaced). DateTimeFormat.cpp: the spaces between an ISO date's
# fields, from the server's own serializer.
ALLOWED = {"ApiKeyRecovery.cpp": {"isspace": 1}, "DateTimeFormat.cpp": {"isspace": 1}}

# Where the ASCII replacements are defined.
DEFINITIONS = "StringUtil.h"


def _code(path: Path) -> str:
    """The file's text with // and /* */ comments and string literals blanked out, so a mention is not a call."""
    text = path.read_text(encoding="utf-8")
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r'"(?:\\.|[^"\\\n])*"', '""', text)


def _calls(code: str, name: str) -> int:
    return len(re.findall(r"(?<![A-Za-z0-9_])" + re.escape(name) + r"\s*\(", code))


def _sources():
    return sorted(p for p in SRC.iterdir() if p.suffix in (".cpp", ".h", ".inc") and p.name != DEFINITIONS)


def test_the_sources_were_found():
    assert len(_sources()) > 50, "src/ was not found -- the checks below would pass vacuously"


def test_no_locale_dependent_character_function_outside_the_allowed_uses():
    found = []
    for path in _sources():
        code = _code(path)
        allowed = ALLOWED.get(path.name, {})
        for name in LOCALE_DEPENDENT:
            count = _calls(code, name)
            if count != allowed.get(name, 0):
                found.append(f"{path.name}: {name}() called {count} time(s), allowed {allowed.get(name, 0)}")
    assert not found, (
        "a locale-dependent character function in src/ (use AsciiToLower()/IsAsciiAlnum() from StringUtil.h, or "
        "UnicodeText for Unicode; if the input is ASCII by contract, add the use to ALLOWED with the reason):\n"
        + "\n".join(found)
    )


def test_the_ascii_replacements_do_not_call_the_locale_functions():
    code = _code(SRC / DEFINITIONS)
    for name in ("AsciiToLower", "IsAsciiAlnum"):
        match = re.search(r"inline[^\n]*\b" + name + r"\s*\(.*?\n}\n", code, flags=re.S)
        assert match, f"{name}() is no longer defined in {DEFINITIONS}"
        for locale_name in LOCALE_DEPENDENT:
            assert not _calls(match.group(0), locale_name), f"{name}() calls {locale_name}()"


def test_the_guard_sees_a_call_but_not_a_mention(tmp_path):
    sample = tmp_path / "Sample.cpp"
    sample.write_text(
        '// std::tolower() would be wrong here\nconst char* k = "isalnum(";\nchar c = std::tolower(x);\n',
        encoding="utf-8",
    )
    code = _code(sample)
    assert _calls(code, "tolower") == 1
    assert _calls(code, "isalnum") == 0
