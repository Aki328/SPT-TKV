"""Quest items are listed by the Item Spawner, but only ever land in the quest inventory.

What this checks
----------------
`ItemModule` (TarkovAddons/module/impl/ItemModule.cpp) spawns the item the player
picked in its search box. Quest-item templates used to be hidden from that box
(`hide_quest_items=true`), and when the game's transition removed some quest items
from the player's inventory there was no way to get them back through the spawner.

The fix has two halves, and both are pinned here as structure, not prose:

1. THE SEARCH LISTS QUEST ITEMS AGAIN. The spawn picker's ItemSearchValue is
   built with `hide_quest_items=false`. With `true` the whole class of templates
   is unselectable; the ctor's third argument is the one switch that decides it.

2. A QUEST ITEM ROUTES TO THE QUEST INVENTORY, NOT THE GEAR. Before the
   world-drop pre-check, the Create path asks `game_items::is_quest_item_id` --
   the same per-template flag the filter used to consult -- and re-routes the
   request by clearing `queue_create_item` and setting `queue_create_quest_item`.
   The quest-inventory branch below places into `QuestRaidItems`. Routing BEFORE
   the pre-check matters: a quest item must never arm a pending world drop or
   build its world prefab pool, and "into gear" must never put one in the
   backpack.

Why a source test
-----------------
ItemModule.cpp cannot be compiled standalone by the harness (it reaches the live
game through eft_api/unity). Everything checked here is structural, with comments
stripped first -- a checker that can pass on a comment is not a checker.

The negative controls
---------------------
Each check is run against a mutated copy of the real source in-process: the
search flag flipped back to `true`, the re-route mutated to leave the create
flag armed, and the routing block removed entirely. A check that cannot fail is
worse than no check.
"""

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ITEM_MODULE = REPO / "TarkovAddons" / "module" / "impl" / "ItemModule.cpp"


def _strip_comments(source: str) -> str:
    source = re.sub(r"/\*.*?\*/", "", source, flags=re.S)
    source = re.sub(r"//[^\n]*", "", source)
    return source


def _block_after(source: str, open_brace: int) -> str:
    """The braced block starting at `open_brace`, to its matching close."""
    depth = 0
    i = open_brace
    while i < len(source):
        ch = source[i]
        if ch in "\"'":
            quote = ch
            i += 1
            while i < len(source) and source[i] != quote:
                i += 2 if source[i] == "\\" else 1
        elif ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return source[open_brace:i + 1]
        i += 1
    return ""


def _source() -> str:
    return _strip_comments(ITEM_MODULE.read_text(encoding="utf-8", errors="replace"))


_SPAWN_SEARCH_FALSE = re.compile(
    r'new ItemSearchValue\("search_item_txt",\s*'
    r'\[this\]\(const std::string& id\)\s*\{\s*item_id->set\(id\);\s*\},\s*false\)'
)

_ROUTING_IF = "if (queue_create_item && game_items::is_quest_item_id(item_id->get()))"

_PRE_CHECK = "const bool world_drop = queue_create_item && queue_drop_mode != 0;"


def _spawn_search_lists_quest_items(source: str) -> bool:
    """The spawn picker's ItemSearchValue is built with hide_quest_items=false."""
    return bool(_SPAWN_SEARCH_FALSE.search(source))


def _quest_routing_statement(source: str) -> str:
    """The full `if (...) { ... }` re-route statement, or "" when absent."""
    at = source.find(_ROUTING_IF)
    if at < 0:
        return ""
    open_brace = source.find("{", at)
    body = _block_after(source, open_brace)
    if not body:
        return ""
    return source[at:open_brace + len(body)]


def _routes_quest_items(source: str) -> bool:
    """The statement clears create and sets the quest-inventory flag."""
    stmt = _quest_routing_statement(source)
    if not stmt:
        return False
    return (
        "queue_create_item = false;" in stmt
        and "queue_create_quest_item = true;" in stmt
    )


def _routing_before_precheck(source: str) -> bool:
    at = source.find(_ROUTING_IF)
    precheck = source.find(_PRE_CHECK)
    return at >= 0 and precheck >= 0 and at < precheck


def test_spawn_search_lists_quest_items():
    source = _source()
    assert _spawn_search_lists_quest_items(source), (
        "the Item Spawner search box no longer passes hide_quest_items=false. "
        "Quest items are filtered out of the search and cannot be selected, "
        "which is the regression this file pins."
    )
    planted = source.replace(
        'new ItemSearchValue("search_item_txt", [this](const std::string& id) '
        '{ item_id->set(id); }, false)',
        'new ItemSearchValue("search_item_txt", [this](const std::string& id) '
        '{ item_id->set(id); }, true)',
        1,
    )
    assert planted != source, "the planted search mutation did not take"
    assert not _spawn_search_lists_quest_items(planted), (
        "a picker still built with hide_quest_items=true satisfied the check"
    )


def test_quest_items_route_to_quest_inventory():
    """A Create request for a quest template re-routes to the quest-inventory branch."""
    source = _source()
    assert _routes_quest_items(source), (
        "the Create path no longer re-routes a quest item (game_items::"
        "is_quest_item_id) into the quest inventory. Without it a quest item "
        "would land in the backpack -- exactly what this fix must prevent."
    )
    block = _quest_routing_statement(source)
    assert block, "the re-route block is gone"
    planted_block = block.replace(
        "queue_create_quest_item = true;", "queue_create_quest_item = false;", 1
    )
    assert planted_block != block, "the planted routing mutation did not take"
    planted = source.replace(block, planted_block, 1)
    assert not _routes_quest_items(planted), (
        "a re-route that leaves the create flag armed still satisfied the check"
    )


def test_routing_is_before_the_world_drop_precheck():
    """The re-route runs before the world-drop pre-check arms a pending drop."""
    source = _source()
    assert _routing_before_precheck(source), (
        "the quest-item re-route is missing or sits after the world-drop "
        "pre-check. It must run first so a quest item never arms a pending "
        "world drop or builds its world prefab pool."
    )
    statement = _quest_routing_statement(source)
    assert statement, "the re-route statement is gone"
    planted = source.replace(statement, "", 1)
    assert planted != source, "the planted statement removal did not take"
    assert not _routing_before_precheck(planted), (
        "a missing re-route statement still satisfied the ordering check"
    )
