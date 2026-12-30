"""A corpse is labelled with its OWNER's name, not its container's.

THE REPORT
----------
Dead enemies showed as "Default Inventory" in the corpse loot ESP.

A body carries no name: `EFT.Interactive.Corpse` has only `PlayerProfileID`
(dump.cs), and its inventory root is the generic compound item
`55d7217a4bdc2d86028b456d`, whose locale entry is "Default Inventory"
("Стандартный инвентарь"). The item-cache filler named its entry after the
ROOT item -- correct for a crate, where the root IS the crate -- so the
body's label was replaced by the container's name and every corpse read
"Default Inventory" regardless of who died.

Two halves, and both are checked here:

  * `refresh_corpse_item_cache` asks the filler NOT to take the root name,
    so the label the registry put on the entry survives the refresh;
  * `scan_corpse_registry` takes that label from the Player the world still
    remembers for the corpse's profile id -- `Player.Profile.Info.Nickname`.

Both of those live behind `corpse_show_loot`. With that OFF and plain loot
ESP on, the body is drawn by the GROUND-LOOT scan instead, as an ordinary
loot row named from `Corpse._item` -- the same "Default Inventory" root -- so
the fix above changed nothing the player could see. That is the second
report, and it is why `try_get_corpse_label` exists: one rule, applied by
both the loot-row scan and the container scan (a body also carries a
`LootableContainer` whose `ItemOwner` is the `CorpseItemController`), with
`Corpse` as the fallback when the owner has left the world's player map.

The rule is a TEXT check, so it runs against COMMENT-STRIPPED source: a
checker that can pass on a comment is not a checker. `function_body`
brace-matches, because a header's functions close at four spaces and an
end-of-line search would run to the namespace's `}` at the end of the file,
letting an assertion pass on a line the function does not contain. The
negative controls put each old shape back and the case has to notice.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ESP_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
EFT_H = ROOT / "TarkovAddons" / "module" / "eft_api.h"

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


def function_body(src, signature):
    """The body of a function, brace-matched from its signature.

    A header function closes with an indented `}`, so searching for a line
    that closes at column 0 takes everything to the end of the namespace --
    an assertion would then pass on text the function never contained.
    """
    i = src.find(signature)
    assert i >= 0, f"{signature} not found"
    start = src.index("{", i)
    depth = 0
    in_string = in_char = False
    j = start
    while j < len(src):
        c = src[j]
        if in_string or in_char:
            if c == "\\":
                j += 2
                continue
            if in_string and c == '"':
                in_string = False
            elif in_char and c == "'":
                in_char = False
        elif c == '"':
            in_string = True
        elif c == "'":
            # A digit separator (100'000LL), not the start of a char literal.
            in_char = not (j and src[j - 1].isdigit() and src[j + 1:j + 2].isdigit())
        elif c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return src[i:j + 1]
        j += 1
    raise AssertionError(f"unbalanced braces after {signature}")


class TestCorpseNaming(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.esp_raw = ESP_CPP.read_text(encoding="utf-8-sig")
        cls.eft_raw = EFT_H.read_text(encoding="utf-8-sig")
        cls.esp = strip_comments(cls.esp_raw)
        cls.eft = strip_comments(cls.eft_raw)

    # -- the rule ---------------------------------------------------------------

    def test_the_corpse_cache_does_not_take_the_root_item_name(self):
        body = function_body(self.esp, "void EspModule::refresh_corpse_item_cache(")
        self.assertRegex(
            body,
            r"fill_item_cache_entries\((?s:.*?)\bfalse\s*\)",
            "the corpse cache lets the filler take the ROOT item's name, which "
            "relabels every body with its generic 'Default Inventory' container "
            "instead of the name the registry put on it.")

    def test_the_filler_takes_the_root_name_only_when_asked(self):
        body = function_body(self.esp, "void EspModule::fill_item_cache_entries(")
        self.assertIn(
            "use_root_item_name ?", body,
            "the root item's name is no longer gated, so every caller -- including "
            "the corpse refresh -- gets the container's name again.")

    def test_a_new_corpse_is_named_from_its_owner(self):
        body = function_body(self.esp, "void EspModule::scan_corpse_registry(")
        self.assertIn(
            "eft_api::try_get_corpse_owner_nickname", body,
            "a new corpse is registered without asking who it used to be, so its "
            "label falls back to the generic 'Corpse'.")
        self.assertNotIn(
            '"Default Inventory"', body,
            "a literal container name is being used as the corpse label.")

    def test_the_owner_name_comes_from_the_profile_nickname(self):
        body = function_body(self.eft, "inline std::string try_get_corpse_owner_nickname(")
        self.assertIn(
            '"PlayerProfileID"', body,
            "the owner is not looked up by the id the corpse actually carries.")
        self.assertIn(
            "try_nickname_for_profile_id", body,
            "the corpse's profile id is not resolved to a name.")
        body = function_body(self.eft, "inline std::string try_nickname_for_profile_id(")
        self.assertIn(
            "get_info_nickname", body,
            "the owner's name is not read from the profile's Info.Nickname.")

    # -- the rule that is visible with the corpse list OFF ------------------------

    def test_a_body_drawn_as_ground_loot_is_named_from_its_owner(self):
        body = function_body(self.esp, "void EspModule::gameworld_update(")
        self.assertRegex(
            body,
            r"if \(node\.is_corpse\)\s*\{[^}]*node\.corpse_name\s*=\s*"
            r"eft_api::try_get_corpse_label\(\s*loot_obj,",
            "a corpse found by the ground-loot scan keeps the name resolved from "
            "its own items, which is the generic 'Default Inventory' inventory "
            "root -- so with the corpse loot list off every body reads that.")

    def test_a_body_container_is_named_from_its_owner(self):
        body = function_body(self.esp, "void EspModule::gameworld_update(")
        self.assertGreaterEqual(
            len(re.findall(r"eft_api::try_get_corpse_label\(\s*obj,", body)), 2,
            "the container scan names a body's LOOTABLE from the container's own "
            "root item ('Default Inventory') instead of from who died.")

    def test_the_label_covers_both_body_shapes(self):
        body = function_body(self.eft, "inline std::string try_get_corpse_label(")
        self.assertIn(
            '"PlayerProfileID"', body,
            "the Corpse component's own profile id is no longer read.")
        self.assertIn(
            '"KilledProfileID"', body,
            "the profile id on the CorpseItemController behind a body's "
            "LootableContainer is no longer read, so that body keeps the "
            "container's name.")
        self.assertIn(
            '"CorpseItemController"', body,
            "nothing distinguishes a body's LOOTABLE from a real crate, so the "
            "owner rule would either miss bodies or rename every container.")

    def test_an_unknown_owner_still_reads_corpse(self):
        body = function_body(self.eft, "inline std::string try_get_corpse_label(")
        self.assertRegex(
            body,
            r'nickname\.empty\(\)\s*\?\s*std::string\("Corpse"\)',
            "a body whose owner has left the player map must not fall through to "
            "the container's name.")


class NegativeControl(unittest.TestCase):
    """Each control restores one old shape and the matching check must fail."""

    @classmethod
    def setUpClass(cls):
        cls.esp_raw = ESP_CPP.read_text(encoding="utf-8-sig")
        cls.eft_raw = EFT_H.read_text(encoding="utf-8-sig")

    def test_control_a_root_name_for_corpses_is_caught(self):
        broken = self.esp_raw.replace(", /*use_root_item_name=*/false);", ");")
        self.assertNotEqual(broken, self.esp_raw, "the negative control did not change the source.")
        body = function_body(strip_comments(broken), "void EspModule::refresh_corpse_item_cache(")
        self.assertNotRegex(body, r"fill_item_cache_entries\((?s:.*?)\bfalse\s*\)")

    def test_control_b_an_ungated_root_name_is_caught(self):
        broken = self.esp_raw.replace(
            "const std::string root_name = use_root_item_name ? resolve_localized_item_name(root_item) : std::string();",
            "const std::string root_name = resolve_localized_item_name(root_item);")
        self.assertNotEqual(broken, self.esp_raw, "the negative control did not change the source.")
        body = function_body(strip_comments(broken), "void EspModule::fill_item_cache_entries(")
        self.assertNotIn("use_root_item_name ?", body)

    def test_control_c_an_unnamed_corpse_is_caught(self):
        broken = self.esp_raw.replace(
            "std::string corpse_name = eft_api::try_get_corpse_owner_nickname(\n"
            "            loot_obj, game_world_instance.get_instance());",
            "std::string corpse_name;")
        self.assertNotEqual(broken, self.esp_raw, "the negative control did not change the source.")
        body = function_body(strip_comments(broken), "void EspModule::scan_corpse_registry(")
        self.assertNotIn("eft_api::try_get_corpse_owner_nickname", body)

    def test_control_d_a_wrong_profile_field_is_caught(self):
        broken = self.eft_raw.replace('try_read_string_field(corpse_obj, "PlayerProfileID")',
                                      'try_read_string_field(corpse_obj, "ProfileId")')
        self.assertNotEqual(broken, self.eft_raw, "the negative control did not change the source.")
        body = function_body(strip_comments(broken), "inline std::string try_get_corpse_owner_nickname(")
        self.assertNotIn('"PlayerProfileID"', body)

    def test_control_e_a_ground_loot_row_keeping_the_root_name_is_caught(self):
        broken = self.esp_raw.replace("if (node.is_corpse)\n", "if (false)\n", 1)
        self.assertNotEqual(broken, self.esp_raw, "the negative control did not change the source.")
        body = function_body(strip_comments(broken), "void EspModule::gameworld_update(")
        self.assertNotRegex(
            body,
            r"if \(node\.is_corpse\)\s*\{[^}]*node\.corpse_name\s*=\s*"
            r"eft_api::try_get_corpse_label\(\s*loot_obj,")

    def test_control_f_a_container_keeping_the_root_name_is_caught(self):
        broken = re.sub(r"eft_api::try_get_corpse_label\(\s*obj,",
                        "eft_api::try_get_lootable_container_display_name(obj,",
                        self.esp_raw)
        self.assertNotEqual(broken, self.esp_raw, "the negative control did not change the source.")
        body = function_body(strip_comments(broken), "void EspModule::gameworld_update(")
        self.assertLess(
            len(re.findall(r"eft_api::try_get_corpse_label\(\s*obj,", body)), 2)

    def test_control_g_a_missing_controller_id_is_caught(self):
        broken = self.eft_raw.replace('try_read_string_field(item_owner, "KilledProfileID")',
                                      'try_read_string_field(item_owner, "ProfileId")')
        self.assertNotEqual(broken, self.eft_raw, "the negative control did not change the source.")
        body = function_body(strip_comments(broken), "inline std::string try_get_corpse_label(")
        self.assertNotIn('"KilledProfileID"', body)

    def test_control_h_no_fallback_label_is_caught(self):
        broken = self.eft_raw.replace(
            'return nickname.empty() ? std::string("Corpse") : nickname;',
            "return nickname;")
        self.assertNotEqual(broken, self.eft_raw, "the negative control did not change the source.")
        body = function_body(strip_comments(broken), "inline std::string try_get_corpse_label(")
        self.assertNotRegex(body, r'nickname\.empty\(\)\s*\?\s*std::string\("Corpse"\)')


if __name__ == "__main__":
    unittest.main()
