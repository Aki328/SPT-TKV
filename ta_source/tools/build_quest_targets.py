"""Bake the quest TARGET table out of the SPT quest dump.

WHAT THIS IS FOR
----------------
The mod learns a quest's item targets by walking the LIVE quest book: it
reads each quest's conditions and takes the strings that name an item. That
works for the conditions of the phase the quest is in, and it works for the
quests whose status the walk visits.

It does NOT work for the other phases. A quest's conditions are stored per
phase -- the Fuel Shortage quest's handover targets are in its
"AvailableForFinish" collection, not in the one it starts in -- so a quest
the player has but has not yet handed in can have its handover targets
invisible to the live walk, and the items the sidequest wants never enter
the set. Then the teleporter cannot move them and the ESP cannot mark them.

The dump is the authoritative map of that: it has every quest, every phase,
every target. This script distils the part the mod needs into a table it
can carry.

WHAT IT KEEPS
-------------
  * the quests that NAME ITEMS -- the condition types whose `target` is an
    item template id (or a handbook category, which the runtime's item
    dictionary rejects the same way it rejects any other non-item string).
  * for each of those quests, the DISTINCT item ids it names, as INDICES
    into one shared id table.

The id table is shared because the same item is named by many quests: 10,192
per-quest entries are 4,611 distinct ids, and the table stores the latter.

THE CONDITION TYPES, and why each is in or out:

  HandoverItem        IN  -- "hand these in". This is the sidequest shape.
  FindItem            IN  -- "find these". Also names items.
  CompletableItem     IN  -- "hand this one in". Also names items.
  Item                IN  -- the base of the first two.
  SellItemToTrader    OUT -- "sell N of ANYTHING to this trader", measured:
                           all five SellItemToTrader conditions in the dump
                           carry a 106..4172-entry target list with a value of
                           50..250 -- the "sell N items" collector shape, not
                           a specific item list. Keeping them put 4,215 ids
                           into the active-quest set, i.e. almost every item
                           in the game (kItemCount is 4,611), and the quest
                           marker then painted all loot. A quest that names
                           specific items to sell can be added back only with
                           evidence that such a condition exists.
  Quest               OUT -- names a QUEST, not an item.
  GlobalVariableValue OUT -- names a variable.
  TraderLoyalty       OUT -- names a trader.
  Kills               OUT -- names an enemy archetype.
  VisitPlace          OUT -- names a place.
  LeaveItemAtLocation OUT -- names a place.
  PlaceBeacon         OUT -- names a zone.
  LocationTrigger     OUT -- names a place.
  CounterCreator      OUT -- a wrapper; the dump's nested conditions are
                           already inside the quest's own list.
  WeaponAssembly      OUT -- a weapon build. Its 1..2 `target` entries ARE item
                           template ids (the base weapon the build starts from),
                           not a list of items to bring. The live walk collects
                           this class since 2026-10-28, when its `string[]`
                           target became readable.
  Level/Skill/HideoutArea/TraderStanding -- OUT -- no items.

HOW TO RUN IT
-------------
    python tools\\build_quest_targets.py

It reads `quests.json` (the SPT dump, which is GITIGNORED -- it is a local
reference, not a repo artefact) and writes
`TarkovAddons/module/quest_targets_data.h`, which IS committed: the mod
needs the table at runtime, and a 32 MB JSON cannot be a build input.

The generated header says so, and says which dump it came from, so the
provenance is in the file that carries the data rather than in a note
somewhere else.
"""

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DUMP = ROOT / "quests.json"
OUT = ROOT / "TarkovAddons" / "module" / "quest_targets_data.h"

# The condition types whose `target` names an item.
#
# SellItemToTrader is deliberately absent: in the dump every one of its five
# conditions is the "sell N items of anything to this trader" collector shape
# (106..4172 targets against a value of 50..250), so it names a CATEGORY of
# acceptable items rather than the items a quest wants. Including it added
# 4,215 ids -- nearly the whole 4,611-id item table -- to the active-quest set.
ITEM_CONDITIONS = (
    "HandoverItem",
    "FindItem",
    "CompletableItem",
    "Item",
)


def is_item_id(value):
    """A Mongo id: twenty-four lowercase hex characters.

    The dump's targets are either item template ids, handbook category ids
    (a different range, and rejected by the runtime's item dictionary), quest
    ids, or free text. The item dictionary at runtime makes the final call;
    this only keeps the table free of the obviously-not-an-id strings.
    """
    return (
        isinstance(value, str)
        and len(value) == 24
        and all(c in "0123456789abcdef" for c in value)
    )


def collect(dump):
    """(quest ids, id table, per-quest index ranges), all sorted."""
    per_quest = {}
    for quest_id, quest in dump.items():
        found = set()
        for conditions in (quest.get("conditions") or {}).values():
            for condition in conditions or ():
                if condition.get("conditionType") not in ITEM_CONDITIONS:
                    continue
                target = condition.get("target")
                if not target:
                    continue
                entries = [target] if isinstance(target, str) else list(target)
                for entry in entries:
                    if is_item_id(entry):
                        found.add(entry)
        if found:
            per_quest[quest_id] = sorted(found)

    quest_ids = sorted(per_quest)
    id_table = sorted({i for ids in per_quest.values() for i in ids})
    index = {value: i for i, value in enumerate(id_table)}
    return quest_ids, id_table, per_quest, index


def emit(quest_ids, id_table, per_quest, index):
    lines = []
    add = lines.append
    add("#pragma once")
    add("// GENERATED FILE -- do not edit. See tools/build_quest_targets.py.")
    add("//")
    add("// The quest TARGET table: which item template ids each quest names.")
    add("//")
    add("// Baked from the SPT quest dump (quests.json, the 808-quest import), which is")
    add("// GITIGNORED -- it is a local reference and 32 MB. This table is the committed")
    add("// artefact, because the mod needs the map at runtime.")
    add("//")
    add('// WHY IT EXISTS, and it is not "the quest walk could not do this": the live walk')
    add('// reads a quest\'s conditions from the LIVE quest book, and a quest\'s conditions')
    add('// are stored PER PHASE. The sidequest that wants "hand over these five things"')
    add('// keeps them in its AvailableForFinish collection -- the phase it has not')
    add('// reached yet -- so a quest the player has but has not handed in can have its')
    add('// handover targets invisible to the live walk. The items then never enter the')
    add('// set, the teleporter cannot move them, and the ESP cannot mark them.')
    add("//")
    add("// The dump is the authoritative map of that, because it has every quest, every")
    add("// phase and every target.")
    add("//")
    add(f"// {len(quest_ids)} quest(s), {len(id_table)} distinct item id(s).")
    add("")
    add("#include <cstddef>")
    add("#include <cstdint>")
    add("")
    add("namespace quest_targets {")
    add("")
    add(f"inline constexpr size_t kQuestCount = {len(quest_ids)};")
    add(f"inline constexpr size_t kItemCount = {len(id_table)};")
    add("")
    add("// The quests, sorted, so a lookup is a binary search.")
    add("inline constexpr const char* kQuestIds[] = {")
    for quest_id in quest_ids:
        add(f'    "{quest_id}",')
    add("};")
    add("")
    add("// The item ids, sorted and SHARED between the quests.")
    add("inline constexpr const char* kItemIds[] = {")
    for item_id in id_table:
        add(f'    "{item_id}",')
    add("};")
    add("")
    add("// For each quest: where its ids sit in the INDEX list, and how many.")
    add("//")
    add("// AN OFFSET AND A COUNT, and not a RANGE into the shared id table, because one")
    add("// quest's ids are NOT contiguous there: the ids are shared, so quest A's")
    add("// second id can sit between quest B's first and last. A range hands a quest")
    add("// the items of its neighbour -- and the first version of this generator did")
    add("// exactly that, and the harness caught it as a stack-buffer overrun.")
    add("inline constexpr uint32_t kQuestItemOffset[] = {")
    offset = 0
    for quest_id in quest_ids:
        add(f"    {offset},")
        offset += len(per_quest[quest_id])
    add("};")
    add("")
    add("inline constexpr uint32_t kQuestItemCount[] = {")
    for quest_id in quest_ids:
        add(f"    {len(per_quest[quest_id])},")
    add("};")
    add("")
    add("// The index list: the shared-table indices of each quest's ids, in order,")
    add("// one quest after another, at the offset the quest's own pair names.")
    add("inline constexpr uint16_t kQuestItemIndex[] = {")
    for quest_id in quest_ids:
        entries = ", ".join(str(index[i]) for i in per_quest[quest_id])
        add(f"    {entries},")
    add("};")
    add("")
    add(f"inline constexpr size_t kQuestIndexCount = {offset};")
    add("")
    add("} // namespace quest_targets")
    add("")
    return "\n".join(lines)


def main():
    if not DUMP.exists():
        print(f"missing {DUMP} -- the SPT quest dump is not in the repo "
              "(it is gitignored) and this script needs it")
        return 1
    with DUMP.open(encoding="utf-8") as handle:
        dump = json.load(handle)
    quest_ids, id_table, per_quest, index = collect(dump)
    OUT.write_text(emit(quest_ids, id_table, per_quest, index), encoding="utf-8")
    print(f"wrote {OUT.relative_to(ROOT)}: {len(quest_ids)} quest(s), "
          f"{len(id_table)} distinct item id(s), "
          f"{sum(len(v) for v in per_quest.values())} per-quest entr(ies)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
