"""The live count on every teleport button, read by the button itself.

THE DESIGN, AND WHY IT IS NOT A PUSHED VALUE
--------------------------------------------
The first version let a card call `row->set_button_count(n)` once per frame.
That put the number one draw-order mistake away from being wrong or absent,
and the value a card pushed was a copy: the button could not tell a stale
count from a live one. It also shipped a real defect -- the count was appended
to `get_imgui_title()`, which ends in "##module", and `label_text()` truncates
at "##", so the number was discarded before it was ever drawn. Nothing
reported it; the buttons just kept their old labels.

So the count is now a SOURCE that the button owns:

  * `ActionRowValue` localizes and strips the ID suffix in one place --
    `displayed_label()` -- and `draw()` submits that string. The base class
    knows nothing about counts.
  * `CountedActionRowValue` takes `const std::function<std::optional<int>()>&`
    in its constructor, calls the base `displayed_label()` (localized,
    `##`-stripped) and appends " (N)" to the result. The counter is read at
    draw time, so what the label shows is what the counter says at that
    moment. `nullopt` means "no number to show" (the label stays bare) and is
    distinct from a real zero.

The cards therefore wire each button ONCE, in its constructor, and bind it to
the counter for the filter that button presses. There is no per-frame
set_button_count call to forget, and no window in which the label shows a
number from a previous frame.

WHAT IS CHECKED
---------------
  * the base stays count-free and submits `displayed_label()` under the stable
    title ID;
  * the derived class appends AFTER the base localized/stripped the label
    (appending to the title puts the number behind "##" and loses it);
  * each loot button is constructed with the filter it presses AND the count
    for that same filter -- a number borrowed from a neighbouring line is
    worse than none, because it is a number the player will believe;
  * the bot teleporter's Teleport All is bound to `get_teleportable_bot_count`,
    which applies the same local-player / BTR / role-check refusals
    `tp_all_players` does;
  * every role checkbox on WorldModule is hidden on the owner card and drawn
    on Bot Controls -- `tp_infected` was missing from both lists, so it
    rendered on the Bot Spawner card instead of with the other role filters.

NEGATIVE CONTROLS: each one restores a specific broken shape and asserts that
the corresponding check notices and names it.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ACTION_H = ROOT / "TarkovAddons" / "config" / "ActionRowValue.h"
ACTION_CPP = ROOT / "TarkovAddons" / "config" / "ActionRowValue.cpp"
COUNTED_H = ROOT / "TarkovAddons" / "config" / "CountedActionRowValue.h"
COUNTED_CPP = ROOT / "TarkovAddons" / "config" / "CountedActionRowValue.cpp"
LOOT_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "LootTeleportModule.cpp"
WORLD_CPP = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.cpp"
WORLD_H = ROOT / "TarkovAddons" / "module" / "impl" / "WorldModule.h"

_BLOCK = re.compile(r"/\*.*?\*/", re.S)
_LINE = re.compile(r"//[^\n]*")


def strip_comments(src):
    """Source with both comment forms removed."""
    return _LINE.sub("", _BLOCK.sub("", src))


def normalise(src):
    """Whitespace collapsed, so an assertion does not pin the indentation."""
    return re.sub(r"\s+", " ", src)


def body_of(src, needle):
    """The brace-matched body of the function named by `needle`."""
    at = src.index(needle)
    open_brace = src.index("{", at)
    depth = 0
    for i in range(open_brace, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[open_brace:i + 1]
    raise AssertionError(f"unbalanced braces after {needle!r}")


# (button member, config key, the filter that button presses, what it is called)
LOOT_BUTTONS = (
    ("teleport_quest_loot_", "loot_tp_quest_btn", 1, "Quest Items"),
    ("teleport_selected_loot_", "loot_tp_selected_btn", 3, "Selected Item"),
    ("teleport_category_loot_", "loot_tp_category_btn", 4, "Selected Category"),
    ("teleport_wishlist_loot_", "loot_tp_wishlist_btn", 5, "Wishlist"),
    ("teleport_hbcat_loot_", "loot_tp_hbcat_btn", 6, "Handbook Category"),
    ("teleport_sidequest_loot_", "loot_tp_sidequest_btn", 7, "Sidequest"),
)


def check_base_row(header, source):
    """The base button draws a localized, ID-stripped label and no count."""
    problems = []
    if "button_count" in header or "set_button_count" in header:
        problems.append(
            "ActionRowValue carries count state, so a card has to push a "
            "number every frame again -- the count belongs to the button.")
    if "virtual std::string displayed_label() const" not in header:
        problems.append(
            "ActionRowValue does not expose displayed_label(), so a counted "
            "button has nothing to override between localization and draw.")

    body = normalise(body_of(strip_comments(source), "void ActionRowValue::draw()"))
    if "this->displayed_label()" not in body:
        problems.append(
            "ActionRowValue::draw does not submit displayed_label(), so the "
            "drawn text and the ID suffix are composed in different places.")
    if 'wrapped_button("##action", shown.c_str())' not in body:
        problems.append(
            "ActionRowValue::draw is not drawing the composed `shown` string; "
            "an extra label_text() pass after a subclass appended to it would "
            "truncate the addition.")
    push_id = re.search(r"ImGui::PushID\(([^;]*)\);", body)
    if not push_id:
        problems.append("ActionRowValue::draw has no ImGui::PushID call.")
    elif push_id.group(1).strip() != "title.c_str()":
        problems.append(
            "the button's ImGui ID is built from `%s`, not from the stable "
            "title -- a live count in the ID makes the button a different "
            "widget every time the number changes." % push_id.group(1).strip())

    label = normalise(body_of(strip_comments(source),
        "std::string ActionRowValue::displayed_label() const"))
    if "imgui_addons::label_text(" not in label:
        problems.append(
            "ActionRowValue::displayed_label() never strips the `##module` "
            "suffix, so the button's label carries the raw key suffix.")
    return problems


def check_counted_row(header, source):
    """The counted button owns a live source and appends after localization."""
    problems = []
    header = strip_comments(header)
    if "class CountedActionRowValue : public ActionRowValue" not in header:
        problems.append(
            "there is no CountedActionRowValue derived from ActionRowValue.")
    if "const std::function<std::optional<int>()>& count" not in header:
        problems.append(
            "CountedActionRowValue does not take a live counter source in its "
            "constructor, so the count would have to be pushed in by a card.")
    if "std::function<std::optional<int>()> count_" not in header:
        problems.append("CountedActionRowValue does not store the counter.")
    if "displayed_label() const override" not in header:
        problems.append(
            "CountedActionRowValue does not override displayed_label(), so it "
            "has no point between localization and draw to append the count.")

    body = normalise(body_of(strip_comments(source),
        "std::string CountedActionRowValue::displayed_label() const"))
    base_at = body.find("ActionRowValue::displayed_label()")
    append_at = body.find("std::to_string(*count)")
    if base_at == -1:
        problems.append(
            "CountedActionRowValue::displayed_label() does not build on "
            "ActionRowValue::displayed_label(), so the count is not appended "
            "to the LOCALIZED label.")
    if append_at == -1:
        problems.append(
            "CountedActionRowValue::displayed_label() never appends the "
            "counter value.")
    if "if (count)" not in body:
        problems.append(
            "CountedActionRowValue::displayed_label() appends the count "
            "unconditionally, so a button with no number to show prints a "
            "bare `()` instead of its label alone.")
    if base_at != -1 and append_at != -1 and base_at > append_at:
        problems.append(
            "the count is appended BEFORE the base label is composed, so it "
            "is not attached to the localized, `##`-stripped text.")
    if "get_imgui_title" in body:
        problems.append(
            "CountedActionRowValue::displayed_label() reads get_imgui_title() "
            "directly -- that string ends in `##module`, so the count lands "
            "behind the suffix and label_text() truncates it away.")
    return problems


def _loot_pattern(key, filter_id):
    return re.compile(
        r'CountedActionRowValue\(\[this\] \{ if \(world_\) world_->loot_to_me_impl\('
        + re.escape(str(filter_id))
        + r'[^;]*; \}, "'
        + re.escape(key)
        + r'", \[this\] \{ return world_->get_loot_teleport_preview_count\('
        + re.escape(str(filter_id))
        # ctor, conf(), and the member itself all close: a missing paren here
        # still matches a pattern that stops at the constructor and only fails
        # at compile time.
        + r'\); \}\)\)\)')


def check_loot_buttons(source, world_source):
    """Each loot button is built with its filter AND that filter's counter."""
    src = normalise(strip_comments(source))
    world = normalise(strip_comments(world_source))
    problems = []
    for button, key, filter_id, name in LOOT_BUTTONS:
        if not _loot_pattern(key, filter_id).search(src):
            problems.append(
                f"the {name} button is not constructed as a "
                f"CountedActionRowValue bound to preview filter {filter_id} "
                f"(key {key}); a button pressing one filter and showing "
                f"another's count is worse than no count.")
    # `loot_to_me` is WorldModule's own row, drawn by the loot card: filter 0.
    if not re.search(
        r'loot_to_me\(conf\(new CountedActionRowValue\(\[&\] \{ loot_to_me_impl\(\); \}, '
        r'"loot_to_me_btn", \[this\] \{ return get_loot_teleport_preview_count\(0\); \}\)\)\)',
        world):
        problems.append(
            "the All-loot button is not a CountedActionRowValue bound to "
            "preview filter 0.")
    for label, text in (("LootTeleportModule.cpp", src), ("WorldModule.cpp", world)):
        if "set_button_count" in text:
            problems.append(
                f"{label} still pushes a count into a button; the button owns "
                f"the binding now.")
    return problems


def check_bot_button(source, world_source, world_header):
    """Teleport All is bound to the count its role filters actually select."""
    problems = []
    world = normalise(strip_comments(world_source))
    if not re.search(
        r'tp_all\(conf\(new CountedActionRowValue\(\[&\] \{ tp_all_impl\(\); \}, '
        r'"tp_all_btn", \[this\] \{ return get_teleportable_bot_count\(\); \}\)\)\)',
        world):
        problems.append(
            "the bot teleporter's Teleport All is not a CountedActionRowValue "
            "bound to get_teleportable_bot_count, so the label does not show "
            "the bots its role filters select.")
    if "CountedActionRowValue* tp_all;" not in world_header:
        problems.append(
            "WorldModule.h does not declare tp_all as a CountedActionRowValue.")

    header = strip_comments(world_header)
    if "get_teleportable_bot_count" not in header:
        problems.append(
            "WorldModule.h does not declare get_teleportable_bot_count.")
    if "teleportable_bot_count_" not in header:
        problems.append(
            "WorldModule.h carries no teleportable_bot_count_ member.")

    world_src = strip_comments(world_source)
    refresh = normalise(body_of(world_src, "WorldModule::refresh_teleportable_bot_count"))
    if "maybe_heal(" not in refresh or "for_each_live(" not in refresh:
        problems.append(
            "the bot count no longer re-syncs and walks the event-driven "
            "alive-players store (maybe_heal + for_each_live), so it counts "
            "something other than the live players.")
    if "is_local_player(" not in refresh:
        problems.append(
            "the bot count does not skip the local player, so it promises to "
            "teleport the player too.")
    if "tp_role_allowed(" not in refresh:
        problems.append(
            "the bot count does not apply tp_role_allowed, so it ignores the "
            "role checkboxes it is meant to reflect.")

    update = normalise(body_of(world_src, "void WorldModule::gameworld_update"))
    if "refresh_teleportable_bot_count(game_world_instance)" not in update:
        problems.append(
            "gameworld_update never refreshes the bot count, so the label "
            "shows whatever the last raid left there.")
    return problems


# A role checkbox on WorldModule: `CheckboxValue* tp_scav;` and friends.
_ROLE_ROW = re.compile(r"CheckboxValue\s*\*\s*(tp_\w+)\s*;")


def check_role_rows(world_header, source):
    """Every role row the teleport reads is ON the Bot Controls card."""
    rows = sorted(set(_ROLE_ROW.findall(strip_comments(world_header))))
    problems = []
    if not rows:
        problems.append(
            "no `CheckboxValue* tp_*` role rows found in WorldModule.h, so "
            "this checker compared nothing.")

    src = strip_comments(source)
    ctor = normalise(body_of(src, "BotControlModule::BotControlModule(WorldModule* world)"))
    drawn = normalise(body_of(src, "void BotControlModule::draw_menu_extra()"))
    for row in rows:
        token = f"world_->{row},"
        if token not in ctor:
            problems.append(
                f"{row} is not hidden on WorldModule's own card, so the role "
                f"checkbox renders on the Bot Spawner card instead.")
        if token not in drawn:
            problems.append(
                f"{row} is not drawn by the Bot Controls card, so its "
                f"checkbox has no home on the card that owns the role filter.")
    return problems


class TestBaseRow(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.header = strip_comments(ACTION_H.read_text(encoding="utf-8-sig"))
        cls.source = ACTION_CPP.read_text(encoding="utf-8-sig")

    def test_the_base_draws_a_localized_label_under_a_stable_id(self):
        self.assertEqual(check_base_row(self.header, self.source), [])

    def test_a_count_in_the_id_is_caught(self):
        broken = self.source.replace(
            "ImGui::PushID(title.c_str());", "ImGui::PushID(shown.c_str());")
        self.assertIn("ImGui::PushID(shown.c_str());", broken,
            "the control did not rewrite the PushID line, so it proves nothing.")
        problems = check_base_row(self.header, broken)
        self.assertTrue(any("ImGui ID" in p for p in problems), problems)


class TestCountedRow(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.header = COUNTED_H.read_text(encoding="utf-8-sig")
        cls.source = COUNTED_CPP.read_text(encoding="utf-8-sig")

    def test_the_counted_button_reads_its_source_after_localization(self):
        self.assertEqual(check_counted_row(self.header, self.source), [])

    def test_appending_to_the_unlocalized_title_is_caught(self):
        broken = self.source.replace(
            "std::string label = ActionRowValue::displayed_label();",
            "std::string label = this->get_imgui_title();")
        self.assertNotEqual(broken, self.source,
            "the control did not reach for the unstripped title, so it proves nothing.")
        problems = check_counted_row(self.header, broken)
        self.assertTrue(problems)
        self.assertTrue(any("suffix" in p for p in problems), problems)

    def test_appending_before_the_base_label_is_caught(self):
        broken = self.source.replace(
            "std::string label = ActionRowValue::displayed_label();",
            'std::string label = "(" + std::to_string(*count) + ") " '
            "+ ActionRowValue::displayed_label();")
        self.assertNotEqual(broken, self.source,
            "the control did not reorder the append, so it proves nothing.")
        problems = check_counted_row(self.header, broken)
        self.assertTrue(any("BEFORE the base label" in p for p in problems), problems)


class TestLootButtonCounts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = LOOT_CPP.read_text(encoding="utf-8-sig")
        cls.world = WORLD_CPP.read_text(encoding="utf-8-sig")

    def test_every_loot_button_is_bound_to_its_own_filter(self):
        self.assertEqual(check_loot_buttons(self.source, self.world), [])

    def test_a_button_pressing_one_filter_and_counting_another_is_caught(self):
        broken = self.source.replace(
            "world_->loot_to_me_impl(1);", "world_->loot_to_me_impl(5);")
        self.assertNotEqual(broken, self.source,
            "the control did not swap a filter number, so it proves nothing.")
        problems = check_loot_buttons(broken, self.world)
        self.assertTrue(problems)
        self.assertTrue(any("teleport_quest_loot_" in p or "Quest Items" in p
                            for p in problems), problems)

    def test_a_pushed_count_is_caught(self):
        broken = self.source.replace(
            "teleport_quest_loot_->draw();",
            "teleport_quest_loot_->set_button_count(1);\n\t"
            "teleport_quest_loot_->draw();")
        self.assertNotEqual(broken, self.source,
            "the control did not reintroduce a pushed count, so it proves nothing.")
        problems = check_loot_buttons(broken, self.world)
        self.assertTrue(any("pushes a count" in p for p in problems), problems)


class TestBotButtonCount(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.loot = LOOT_CPP.read_text(encoding="utf-8-sig")
        cls.world = WORLD_CPP.read_text(encoding="utf-8-sig")
        cls.world_h = WORLD_H.read_text(encoding="utf-8-sig")

    def test_teleport_all_is_bound_to_the_role_filtered_count(self):
        self.assertEqual(check_bot_button(self.loot, self.world, self.world_h), [])

    def test_a_count_that_bypasses_the_accessor_is_caught(self):
        broken = self.world.replace(
            "return get_teleportable_bot_count();",
            "return teleportable_bot_count_;")
        self.assertNotEqual(broken, self.world,
            "the control did not bypass the accessor, so it proves nothing.")
        problems = check_bot_button(self.loot, broken, self.world_h)
        self.assertTrue(problems)
        self.assertTrue(any("get_teleportable_bot_count" in p for p in problems), problems)

    def test_a_count_that_ignores_the_role_filters_is_caught(self):
        broken = self.world.replace(
            "if (!tp_role_allowed(eft_api::classify_player_kind(player_object))) return;", "")
        self.assertNotEqual(broken, self.world,
            "the control did not remove the role check, so it proves nothing.")
        problems = check_bot_button(self.loot, broken, self.world_h)
        self.assertTrue(any("tp_role_allowed" in p for p in problems), problems)


class TestRoleRows(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.loot = LOOT_CPP.read_text(encoding="utf-8-sig")
        cls.world_h = WORLD_H.read_text(encoding="utf-8-sig")

    def test_every_role_row_is_on_the_bot_controls_card(self):
        self.assertEqual(check_role_rows(self.world_h, self.loot), [])

    def test_a_role_row_left_on_the_owner_card_is_caught(self):
        broken = self.loot.replace("\t\tworld_->tp_infected,\n", "")
        self.assertNotEqual(broken, self.loot,
            "the control did not remove a role row, so it proves nothing.")
        problems = check_role_rows(self.world_h, broken)
        self.assertTrue(problems)
        self.assertTrue(any("tp_infected" in p for p in problems), problems)


if __name__ == "__main__":
    unittest.main()
