"""fill_empty_stack_slots: the spawned ammo box's cartridges, done the repo's way.

What this checks
----------------
`fill_empty_stack_slots` (TarkovAddons/module/impl/ItemModule.cpp) fills the
empty Cartridges StackSlot of a bare-CreateItem spawn (an AmmoBox or Magazine)
from the slot's own Filters. Three properties matter and each was a finding:

1. ARRAY ACCESS. The Filters array and each filter's Filter array are IL2CPP
   arrays, and docs/ARRAY_ACCESS.md is a declaration, not a suggestion: elements are
   reached through eft_api::il2cpp_array_elements / il2cpp_array_range, never
   by spelling `&arr->data`. The first cut spelled `&filters->data` and
   `&filter_array->data` directly, skipping the accessor's user-space and
   readability checks -- in a file that uses the accessor seventy lines up.

2. CYLINDER MAGAZINES. CylinderMagazine (and SpringDrivenCylinder, which
   derives from it) counts camoras, not cartridges: its Count/MaxCount are
   overridden to describe the camora set, and the cartridges belong in the
   camora Slots, which this fill does not know how to reach. Filling the
   inherited Cartridges stack slot would produce a cylinder whose stack slot
   holds rounds while every camora is empty. The first cut's comment SAID these
   were skipped ("so skip those here"); the code skipped nothing.

3. THE EMPTY ID IS THE GAME'S OWN SPELLING. GetPresetItem's miss arm calls
   CreateItem("", templateId, null) (item_contents.h, quoting ISIL
   ItemFactory.txt:7640) and every bare-pathed spawned item has always come
   through exactly that call, so CreateItem evidently resolves an empty itemId
   itself (get_NextId exists for it). The fill passes the same "" -- pinning
   that, so a "helpful" id generator here shows up as a test failure and has to
   be argued for.

4. AN UNKNOWN COUNT PROCEEDS, IT DOES NOT SKIP. On the 2026-11-03 box
   templates StackSlot.get_Count THROWS (measured: NRE inside the slot's item
   enumeration), which managed_call reports as its fail-closed -1. The first
   cut bailed on `count != 0`, so -1 ("unknown") silently abandoned the fill
   on exactly the boxes it was written for -- and note_empty_contents was
   blind the same way (came_empty() requires count == 0), so the box spawned
   empty with no fill line, no gate line, no menu note. Only count > 0 may
   skip: the ammo is built from the slot's own Filters and Add runs its own
   compatibility check, so proceeding is still fail-closed.

5. ADD'S THROW FALLS BACK TO A DIRECT INSERT. The same measurement has
   StackSlot.Add -> GetMaxAddCount throwing on those templates (the game's
   own asset-pool build hits it too), so proceeding past the count check
   alone cannot fill them. AddAtPosition was tried first and is a DEAD END,
   measured 2026-11-03: it returned clean while the slot still read 0/20,
   because it stages into StackSlot._deserializationList (StackSlot.cs:14,
   field 0x20) -- which only FinalizeDeserialization drains, through the
   SAME checked Add that throws -- and Count reads _items (field 0x18). So
   the fallback performs the two effects a successful Add leaves behind: it
   appends the ammo to the slot's own _items list and points the ammo's
   CurrentAddress at the slot. Gated on Add's failure: a clean Add refusal
   must NOT be overridden.

   The insert MUST pass List<T>.Add its MethodInfo (the hidden trailing
   argument). List<Item> is a generic instance class, so IL2CPP's shared
   generic code reads that slot; a bare methodPointer call leaves it as
   whatever was on the stack (Il2CppObjectInstance.h:83-88, the 2026-10-08
   Dictionary<object,object>::Add AV). The first direct insert called it
   bare and threw every time (2026-11-03 21:31 log), while the game's own
   Add reaches the same method through `methodof(List<Item>::Add)`.

Why a source test
-----------------
ItemModule.cpp cannot be compiled standalone by the harness: it reaches the
live game through eft_api/unity and has no stub. Everything checked here is
structural and present in the source, with comments stripped first -- a
checker that can pass on a comment is not a checker, and the cylinder skip
existed ONLY in a comment in the first cut.

The negative controls
---------------------
Every check is also run against a mutated copy of the real source in-process:
the old `&arr->data` spellings planted back, the cylinder comparison pointed at
a class that never matches, the empty id replaced by a generated one. A check
that cannot fail is worse than no check.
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


def _fill_body(source: str) -> str:
    """The body of fill_empty_stack_slots, or "" when it is gone."""
    at = source.find("void fill_empty_stack_slots(")
    if at < 0:
        return ""
    return _block_after(source, source.find("{", at))


def _source() -> str:
    return _strip_comments(ITEM_MODULE.read_text(encoding="utf-8", errors="replace"))


def _arrays_go_through_the_accessor(body: str) -> bool:
    """Both IL2CPP arrays are read through eft_api::il2cpp_array_elements."""
    return (
        "eft_api::il2cpp_array_elements<Il2CppObject*>(filters" in body
        and "eft_api::il2cpp_array_elements<mongo_id>(filter_array" in body
        and "&filters->data" not in body
        and "&filter_array->data" not in body
    )


def _cylinders_are_refused(body: str) -> bool:
    """The klass ancestry is walked and CylinderMagazine returns before the fill.

    SpringDrivenCylinder derives from CylinderMagazine, so the one comparison
    covers both -- which is why the check looks for the walk and the name, not
    for a list of two names.
    """
    walk = re.search(
        r"for \(const Il2CppClass\*\s*\w+ = item->klass; \w+; \w+ = \w+->parent\)",
        body,
    )
    return (
        bool(walk)
        and '"CylinderMagazine"' in body
        and bool(re.search(r'"CylinderMagazine"\)\s*==\s*0\)\s*return', body))
    )


def _the_empty_id_is_the_games_spelling(body: str) -> bool:
    """CreateItem's itemId is "" -- GetPresetItem's own miss-arm spelling.

    The call rides through managed_call since 2026-11-03 (a game-side throw
    must not unwind through the spawn block); the pinned fact is the argument
    order and the empty string, not the spelling of the call site.
    """
    call = re.search(
        r"managed_call\(\"ItemFactory\.CreateItem\", create_item,\s*"
        r"\(Il2CppObject\*\)nullptr, item_factory\.get\(\),\s*"
        r"eft_api::cached_string\((\"[^\"]*\")\),\s*"
        r"il2cpp::il2cpp_string_new\(ammo_template_id\.c_str\(\)\)",
        body,
    )
    return bool(call) and call.group(1) == '""'


def test_the_function_exists():
    body = _fill_body(_source())
    assert body, (
        "fill_empty_stack_slots() is gone from ItemModule.cpp. If the fill "
        "moved, re-point this test; do not delete it -- the properties it pins "
        "were each a real finding."
    )


def test_the_arrays_are_read_through_the_shared_accessor():
    body = _fill_body(_source())
    assert _arrays_go_through_the_accessor(body), (
        "fill_empty_stack_slots reads an IL2CPP array without "
        "eft_api::il2cpp_array_elements. docs/ARRAY_ACCESS.md: never spell "
        "&arr->data; the accessor is where the user-space and readability "
        "checks live."
    )
    planted = body.replace(
        "eft_api::il2cpp_array_elements<Il2CppObject*>(filters, 1)",
        "reinterpret_cast<Il2CppObject**>(&filters->data)",
        1,
    )
    assert not _arrays_go_through_the_accessor(planted), (
        "the raw &filters->data spelling still satisfied the check"
    )
    planted = body.replace(
        "eft_api::il2cpp_array_elements<mongo_id>(filter_array, 1)",
        "reinterpret_cast<const mongo_id*>(&filter_array->data)",
        1,
    )
    assert not _arrays_go_through_the_accessor(planted), (
        "the raw &filter_array->data spelling still satisfied the check"
    )


def test_cylinder_magazines_are_refused_before_the_fill():
    body = _fill_body(_source())
    assert _cylinders_are_refused(body), (
        "a CylinderMagazine's Cartridges are camoras, not cartridges, and "
        "nothing refuses it now: the fill would load the stack slot while "
        "every camora stays empty. The skip must be a klass-ancestry walk "
        "(SpringDrivenCylinder derives from CylinderMagazine), not a comment."
    )
    planted = body.replace('"CylinderMagazine"', '"NoSuchClass"', 1)
    assert not _cylinders_are_refused(planted), (
        "a comparison that can never match still satisfied the check"
    )


def test_the_item_id_is_the_empty_string_the_game_itself_passes():
    body = _fill_body(_source())
    assert _the_empty_id_is_the_games_spelling(body), (
        "CreateItem's itemId is no longer the empty string GetPresetItem's own "
        "miss arm passes (item_contents.h, ISIL ItemFactory.txt:7640). If this "
        "was changed on purpose -- measured evidence that an empty id breaks "
        "something -- update this check WITH the measurement."
    )
    planted = body.replace('eft_api::cached_string("")', 'eft_api::cached_string("ammo")', 1)
    assert not _the_empty_id_is_the_games_spelling(planted), (
        "a non-empty itemId still satisfied the check"
    )


def _unknown_count_proceeds(body: str) -> bool:
    """The fill skips only on count > 0; -1 (thrown) must not bail."""
    return "if (count > 0) return;" in body and "if (count != 0) return;" not in body


def test_unknown_count_proceeds_to_fill():
    """Only count > 0 skips the fill; the throw value -1 must proceed.

    The 2026-11-03 box templates throw inside StackSlot.get_Count, which
    managed_call reports as -1. Bailing on `count != 0` conflated "unknown"
    with "filled" and silently abandoned the fill on exactly those boxes --
    this is why the ammo pack still spawned empty after the guard landed.
    """
    body = _fill_body(_source())
    assert _unknown_count_proceeds(body), (
        "fill_empty_stack_slots must skip only on count > 0. -1 is the "
        "fail-closed answer of a THROWN get_Count (managed_call's on_throw), "
        "i.e. 'unknown', and unknown must proceed: the ammo comes from the "
        "slot's own Filters and Add checks compatibility itself. Bailing on "
        "-1 is the silent empty-box bug this file exists to pin."
    )
    planted = body.replace("if (count > 0) return;", "if (count != 0) return;", 1)
    assert planted != body, "the planted mutation did not take"
    assert not _unknown_count_proceeds(planted), (
        "the old `count != 0` bail still satisfied the check"
    )


def _direct_insert_fallback_present(body: str) -> bool:
    """The fallback behind Add's failure: _items insert + the item's address.

    AddAtPosition is NOT the route: it stages into _deserializationList, which
    Count (over _items) never reads and only the throwing checked Add drains.
    The List<T>.Add call carries its hidden MethodInfo; a bare methodPointer
    call to a generic-instance method throws (see the module docstring, item 5).
    """
    return (
        re.search(r"if \(!added\)\s*\{[^}]*\"List<Item>\.Add\"", body, flags=re.S)
        is not None
        and '"StackSlot.CreateItemAddress"' in body
        and '"Item.set_CurrentAddress"' in body
        and "il2utils::with_methodinfo_t<void (*)(Il2CppObject*, Il2CppObject*)>" in body
        and "&list_add_mi" in body
        and re.search(
            r"\"List<Item>\.Add\",\s*list_add,\s*items_list,\s*ammo,\s*list_add_mi",
            body,
        )
        is not None
        and "AddAtPosition" not in body
    )


def test_adds_throw_falls_back_to_a_direct_insert():
    """The fallback for a thrown/unresolvable Add is a direct _items insert.

    Three properties, all measured. It must be gated on Add's failure -- running
    it after a CLEAN Add refusal would override the game's own compatibility
    answer. It must act on _items, not AddAtPosition: the 2026-11-03 log shows
    AddAtPosition returning clean while the slot still read 0/20, because it
    stages into _deserializationList and nothing here ever drains that list.
    And the List<T>.Add call must pass its MethodInfo -- called bare it threw
    (2026-11-03 21:31), because List<Item> is a generic instance class.
    """
    body = _fill_body(_source())
    assert _direct_insert_fallback_present(body), (
        "fill_empty_stack_slots has no direct-insert fallback behind Add's "
        "failure (List<Item>.Add on the slot's _items + set_CurrentAddress), or "
        "it is not gated on `!added`, or the AddAtPosition dead end is back, or "
        "the List<T>.Add call omits its MethodInfo. The 2026-11-03 measurements: "
        "AddAtPosition returned clean and the slot still read 0/20, and a bare "
        "List<Item>.Add call threw."
    )
    planted = body.replace("if (!added)", "if (true)", 1)
    assert planted != body, "the planted mutation did not take"
    assert not _direct_insert_fallback_present(planted), (
        "an ungated fallback still satisfied the check"
    )
    planted = body.replace('"Item.set_CurrentAddress"', '"Item.set_Nothing"', 1)
    assert not _direct_insert_fallback_present(planted), (
        "a fallback that inserts the ammo but never gives it the slot's "
        "address still satisfied the check"
    )
    planted = body.replace(
        '"List<Item>.Add", list_add, items_list, ammo, list_add_mi',
        '"List<Item>.Add", list_add, items_list, ammo',
        1,
    )
    assert planted != body, "the planted mutation did not take"
    assert not _direct_insert_fallback_present(planted), (
        "a List<T>.Add called without its MethodInfo still satisfied the check"
    )
    planted = body.replace(
        "il2utils::with_methodinfo_t<void (*)(Il2CppObject*, Il2CppObject*)>",
        "void (*)(Il2CppObject*, Il2CppObject*)",
        1,
    )
    assert planted != body, "the planted mutation did not take"
    assert not _direct_insert_fallback_present(planted), (
        "a bare function-pointer type with no hidden MethodInfo still "
        "satisfied the check"
    )


def _diagnostic_block(body: str) -> str:
    """The `if (count < 0)` block, where the throw is classified."""
    at = body.find("if (count < 0)")
    if at < 0:
        return ""
    return _block_after(body, body.find("{", at))


def _slot_diagnostic_uses_the_resolver(body: str) -> bool:
    """The one-shot throw diagnostic reads StackSlot._items via the resolver."""
    return 'eft_api::try_get_field_object(cartridges, "_items")' in _diagnostic_block(body)


def test_the_slot_diagnostic_reads__items_through_the_field_resolver():
    """The diagnostic classifying the get_Count throw reads _items safely.

    The diagnostic exists to classify the throw: a NULL _items List is a slot
    broken game-side (no fill route works), a live List means the checked Add
    path just cannot read it (a direct insert can). A raw-offset read would
    skip the resolver's checks and can crash on a hostile slot -- the very
    thing managed_call was added to prevent.

    Scoped to the `count < 0` block: the fill's own fallback reads _items too,
    and a body-wide check would pass on the fallback's read after the
    diagnostic's was mutated away.
    """
    body = _fill_body(_source())
    assert _slot_diagnostic_uses_the_resolver(body), (
        "the slot-state diagnostic is gone or reads StackSlot._items without "
        "the field resolver. On a slot whose enumeration just threw, an "
        "unchecked read is how the diagnostic becomes the crash."
    )
    block = _diagnostic_block(body)
    planted_block = block.replace(
        'eft_api::try_get_field_object(cartridges, "_items")',
        '*reinterpret_cast<Il2CppObject**>(reinterpret_cast<uintptr_t>(cartridges) + 0x18)',
        1,
    )
    assert planted_block != block, "the planted mutation did not take"
    planted = body.replace(block, planted_block, 1)
    assert not _slot_diagnostic_uses_the_resolver(planted), (
        "a raw-offset read of _items inside the diagnostic still satisfied the check"
    )


def test_the_fill_runs_on_both_spawn_paths():
    """The call sites the commit added: the main spawn and the world-drop retry."""
    source = _source()
    count = source.count("fill_empty_stack_slots(")
    # One definition plus two call sites; a dropped call site is a spawn path
    # that reports empty contents again without filling them.
    assert count >= 3, (
        f"fill_empty_stack_slots has {count - 1} call site(s), expected 2: "
        "the main spawn path and the world-drop retry"
    )
    planted = source.replace("fill_empty_stack_slots(retry_item);", "", 1)
    assert _fill_body(planted) and planted.count("fill_empty_stack_slots(") < 3
