// Coverage for TarkovAddons/module/item_contents.h -- does a created item
// arrive with an empty stack slot?
//
// WHY THIS CASE EXISTS
// --------------------
// The spawner builds items with ItemFactory.GetPresetItem, which returns a bare
// CreateItem for any template with no stored preset; the bare item's stack slots
// start at zero, while the game's own loot path carries the contents in its flat
// item list. So an ammo box spawned from the menu arrives 0/120 and the same box
// found in a raid arrives full. The check that reports this is three comparisons,
// and a comparison is exactly the thing a harness case can hold and a log line
// cannot: a wrong one either fires on every ordinary item or -- worse -- never
// fires, and "the ammo boxes are still empty" looks the same as "the spawner is
// fine" in a raid.
//
// The boundary that matters most is the FAIL-CLOSED one. The reader returns -1
// for a count it could not read and for a capacity that did not resolve, so a
// broken read must not be reported as an empty container; otherwise a game
// update that moves a field turns this warning into noise on every spawn.
//
// item_contents.h is header-only with no IL2CPP, no ImGui and no Win32 -- it
// needs only <string> and <vector> -- so this case is PORTABLE.

#include <iostream>
#include <string>
#include <vector>

#include "../../TarkovAddons/module/item_contents.h"

static int g_pass = 0;
static int g_fail = 0;

static void check(const bool condition, const char* what) {
    if (condition) ++g_pass;
    else {
        ++g_fail;
        std::cout << "  FAIL: " << what << "\n";
    }
}

static item_contents::stack_slot slot(const char* id, const int count, const int capacity) {
    return item_contents::stack_slot{id, count, capacity};
}

int main() {
    // ---- 1. The shape the report is for -----------------------------------
    // Real numbers: an ammo box template declares 120 rounds, a magazine 30.
    check(item_contents::came_empty(slot("cartridges", 0, 120)),
          "ammo box with no rounds is empty");
    check(item_contents::came_empty(slot("cartridges", 0, 30)),
          "magazine with no cartridges is empty");

    // ---- 2. Partly and fully filled are NOT empty -------------------------
    check(!item_contents::came_empty(slot("cartridges", 60, 120)),
          "half-full box is not empty");
    check(!item_contents::came_empty(slot("cartridges", 120, 120)),
          "full box is not empty");
    check(!item_contents::came_empty(slot("cartridges", 1, 1)),
          "a one-round container holding one round is not empty");

    // ---- 3. The fail-closed boundaries -----------------------------------
    // A capacity of 0 or -1 is "no declared capacity": the template never said
    // this container holds anything, so nothing was left out.
    check(!item_contents::came_empty(slot("cartridges", 0, 0)),
          "zero capacity is not an empty container");
    check(!item_contents::came_empty(slot("cartridges", 0, -1)),
          "unresolved MaxCount is not an empty container");
    // A count of -1 is "the read failed", not "nothing there". This is the one
    // that keeps a moved field from turning the warning into a false alarm.
    check(!item_contents::came_empty(slot("cartridges", -1, 120)),
          "unresolved Count is not an empty container");

    // ---- 4. Negative control: the same record flips -----------------------
    // If the predicate ignored either half, one of these two would still pass.
    item_contents::stack_slot control = slot("cartridges", 0, 120);
    check(item_contents::came_empty(control), "control starts empty");
    control.count = 1;
    check(!item_contents::came_empty(control), "filling the control makes it non-empty");
    control = slot("cartridges", 0, 120);
    control.capacity = 0;
    check(!item_contents::came_empty(control), "removing the capacity makes it non-empty");

    // ---- 5. any_came_empty ------------------------------------------------
    check(!item_contents::any_came_empty({}), "no containers means nothing is empty");
    check(!item_contents::any_came_empty({slot("cartridges", 30, 30)}),
          "one full container is not empty");
    check(item_contents::any_came_empty({slot("cartridges", 30, 30), slot("camoras", 0, 6)}),
          "one empty container among full ones IS empty");

    // ---- 6. The summary names the empty ones only -------------------------
    check(item_contents::empty_summary({slot("cartridges", 0, 120)}) == "cartridges 0/120",
          "single empty slot renders as id count/capacity");
    check(item_contents::empty_summary({slot("cartridges", 0, 120), slot("camoras", 0, 6)})
              == "cartridges 0/120, camoras 0/6",
          "two empty slots are comma-separated");
    // A full slot is omitted: a list that named it would bury the empty one.
    check(item_contents::empty_summary({slot("cartridges", 30, 30), slot("camoras", 0, 6)})
              == "camoras 0/6",
          "a full slot is not named");
    check(item_contents::empty_summary({slot("", 0, 30)}) == "stack slot 0/30",
          "an unresolved id falls back to a readable name");
    check(item_contents::empty_summary({slot("cartridges", 60, 120)}).empty(),
          "no empty slot renders as the empty string");
    // -1 count is not summarised, for the same reason it is not "empty".
    check(item_contents::empty_summary({slot("cartridges", -1, 120)}).empty(),
          "an unresolved count is not summarised");

    std::cout << "item_contents: " << g_pass << " passed, " << g_fail << " failed\n";
    return g_fail == 0 ? 0 : 1;
}
