"""Cross-file consistency checks between the addon's C++ source, its
settings.xml and its strings.po (same family as test_timezone_settings_sync.py,
which covers the one dropdown; this covers the rest).

- Every setting id the C++ reads, writes or reacts to exists in settings.xml:
  Kodi answers a GetSetting*() for an undeclared id with the caller's default
  and drops a SetSetting*() for one, both silently.
- Every setting settings.xml declares is referenced by the C++ (the read-only
  reference settings included: the addon writes them), so a renamed or removed
  setting can't linger in the dialog doing nothing.
- Every label/help id settings.xml uses, on a category, a setting or an option,
  has a strings.po entry, or Kodi shows the bare number; and every strings.po
  entry is one settings.xml uses, so a label left behind by a removed setting
  is found. That direction holds only while src/ shows no localized string
  of its own, which is checked too.
Reads this repo's real files on purpose: the real triple is what is checked.
"""

import re
import xml.etree.ElementTree as ET
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
SRC_DIR = REPO_ROOT / "src"
SETTINGS_XML = REPO_ROOT / "pvr.dispatcharr-unofficial" / "resources" / "settings.xml"
STRINGS_PO = (
    REPO_ROOT / "pvr.dispatcharr-unofficial" / "resources" / "language" / "resource.language.en_gb" / "strings.po"
)

# WriteSettingChecked() is PVRDispatcharr's compare, write and read-back of one setting: its id reaches Kodi's
# GetSetting*()/SetSetting*() through a parameter, so the call site's literal is the reference.
_CPP_SETTING_REF = re.compile(
    r'(?:GetSetting(?:String|Int|Boolean)|SetSetting(?:String|Int|Boolean)|WriteSettingChecked)\(\s*"([a-z_]+)"'
    r'|settingName\s*==\s*"([a-z_]+)"'
)


def _cpp_setting_ids() -> set[str]:
    ids = set()
    for path in sorted(SRC_DIR.glob("*.cpp")) + sorted(SRC_DIR.glob("*.h")):
        for match in _CPP_SETTING_REF.finditer(path.read_text(encoding="utf-8")):
            ids.add(match.group(1) or match.group(2))
    return ids


def _settings_root():
    return ET.parse(SETTINGS_XML).getroot()


def _xml_setting_ids() -> set[str]:
    return {s.get("id") for s in _settings_root().iter("setting") if s.get("id")}


def _xml_label_ids() -> set[str]:
    ids = set()
    for element in _settings_root().iter():
        for attr in ("label", "help"):
            value = element.get(attr)
            if value and value.isdigit():
                ids.add(value)
    return ids


def _po_ids() -> set[str]:
    return set(re.findall(r'^msgctxt "#(\d+)"', STRINGS_PO.read_text(encoding="utf-8"), re.MULTILINE))


def test_extractors_find_a_plausible_number_of_ids():
    # A regex that silently matched nothing would make the comparisons below
    # vacuously pass.
    assert len(_cpp_setting_ids()) >= 15
    assert len(_xml_setting_ids()) >= 15
    assert len(_xml_label_ids()) >= 40
    assert len(_po_ids()) >= 40


def test_every_setting_the_cpp_references_is_declared_in_settings_xml():
    missing = _cpp_setting_ids() - _xml_setting_ids()
    assert not missing, f"referenced by src/ but not declared in settings.xml: {sorted(missing)}"


def test_every_declared_setting_is_referenced_by_the_cpp():
    unused = _xml_setting_ids() - _cpp_setting_ids()
    assert not unused, f"declared in settings.xml but never read, written or handled by src/: {sorted(unused)}"


def test_every_label_and_help_id_has_a_strings_po_entry():
    missing = _xml_label_ids() - _po_ids()
    assert not missing, f"settings.xml label/help ids with no strings.po entry: {sorted(missing)}"


def test_strings_po_ids_are_unique():
    ids = re.findall(r'^msgctxt "#(\d+)"', STRINGS_PO.read_text(encoding="utf-8"), re.MULTILINE)
    assert len(ids) == len(set(ids)), "duplicate msgctxt ids in strings.po"


# The 2026-11-28 refactoring sweep checked the reverse direction by hand (109 defined, 109 used).
def test_every_strings_po_entry_is_used_by_settings_xml():
    unused = _po_ids() - _xml_label_ids()
    assert not unused, f"strings.po entries no settings.xml label/help uses: {sorted(unused)}"


def test_src_shows_no_localized_string_of_its_own():
    # If this fails, src/ has started using strings.po ids itself: add them to the reverse check above rather than
    # deleting the check.
    users = [
        path.name
        for path in sorted(SRC_DIR.glob("*.cpp")) + sorted(SRC_DIR.glob("*.h"))
        if re.search(r"\bGetLocalizedString\s*\(|\bGetLocalizedServerString\s*\(", path.read_text(encoding="utf-8"))
    ]
    assert not users, f"src/ reads localized strings in {users}; extend test_every_strings_po_entry_is_used..."


_CREDENTIAL_ID = re.compile(r"password|api_key|token|secret")


def test_every_visible_credential_setting_is_masked():
    # The API key was an unmasked edit control beside the masked password (the 2026-11-28 security audit): a key that
    # authenticates the whole API and never expires, shown on the settings page and in any screenshot of it. A setting
    # hidden from the dialog altogether (<visible>false</visible>) is not shown, so it is not held to this.
    unmasked = []
    for setting in ET.parse(SETTINGS_XML).getroot().iter("setting"):
        sid = setting.get("id", "")
        if not _CREDENTIAL_ID.search(sid) or (setting.findtext("visible") or "").strip() == "false":
            continue
        control = setting.find("control")
        if control is None or (control.findtext("hidden") or "").strip() != "true":
            unmasked.append(sid)
    assert unmasked == [], f"credential settings shown in clear text: {unmasked}"
    assert {"password", "api_key"} <= {s.get("id") for s in ET.parse(SETTINGS_XML).getroot().iter("setting")}
