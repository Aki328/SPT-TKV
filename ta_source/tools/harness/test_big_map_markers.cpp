// Coverage for TarkovAddons/module/big_map_markers.h -- what a marker on the big
// map means, and which of them a click can teleport to.
//
// WHY THIS EXISTS
//
// The map drew eleven kinds of marker and named none of them. The three static
// categories were coloured dots whose meaning lived only in the map JSON, and
// nothing on screen said that a marker could be clicked at all. The answer is a
// legend plus a ring, and both have to agree with the draw pass and with the
// click path -- so the agreement is a small pure table, and this case checks it
// without ImGui, Win32 or the game.
//
// WHAT THE ASSERTIONS ARE PROTECTING
//
//   - Every kind has its own non-empty label key. A new kind that forgets one
//     reaches the screen as an empty legend row, which reads as a rendering bug
//     rather than a missing translation.
//   - is_teleportable is exhaustive, not a default. The nine teleportable kinds
//     are listed by name in the case, so widening the predicate by accident
//     (making the local player or a place name clickable) fails here.
//   - A legend row exists exactly while the map can carry that kind, and keeps
//     its place while its layer is off. The legend rows ARE the layer switches,
//     so a row that vanished when switched off could never be switched back on.
//     A disabled row must also drop `teleportable`, or it promises a ring around
//     a marker that is not on the map.
//   - Every row's `teleportable` is the same predicate the click path uses,
//     combined with the user's switch. The legend cannot promise a ring the
//     click refuses.
//
// NEGATIVE-CONTROLLED 2026-10-30, four mutations of big_map_markers.h, each
// failing by name:
//   - is_teleportable: `case kind::place_name: return true;`
//   - is_teleportable: `case kind::you: return true;`
//   - legend_rows: ignore the `enabled` argument (always push enabled = true)
//   - label_key: return the `quest_visit` key for `quest_find` (a duplicate)

#include <iostream>
#include <string>
#include <vector>

#include "../../TarkovAddons/module/big_map_markers.h"

namespace bm = big_map_markers;

static int g_pass = 0;
static int g_fail = 0;

static void check(const bool condition, const char* what) {
    if (condition) ++g_pass;
    else {
        ++g_fail;
        std::cout << "  FAIL: " << what << "\n";
    }
}

// Every kind, listed once. A kind added to the enum and not to this array makes
// the counts below fail, which is the point: an enum that grew without its
// legend growing is the defect, not a test that needs updating.
static constexpr bm::kind kAllKinds[] = {
    bm::kind::you,
    bm::kind::entity,
    bm::kind::quest_visit,
    bm::kind::quest_find,
    bm::kind::quest_place,
    bm::kind::exfil,
    bm::kind::transit,
    bm::kind::locked_door,
    bm::kind::switch_marker,
    bm::kind::secret,
    bm::kind::other_static,
    bm::kind::place_name,
};
static constexpr size_t kKindCount = sizeof(kAllKinds) / sizeof(kAllKinds[0]);

static bool rows_contain(const std::vector<bm::row>& rows, const bm::kind what) {
    for (const bm::row& row : rows)
        if (row.what == what)
            return true;
    return false;
}

static size_t count_of(const std::vector<bm::row>& rows, const bm::kind what) {
    size_t n = 0;
    for (const bm::row& row : rows)
        if (row.what == what)
            ++n;
    return n;
}

// Every layer on and every static category present -- the fullest legend a map
// can produce, twelve rows.
static bm::layers everything() {
    bm::layers in;
    in.click_teleport = true;
    in.show_players = true;
    in.show_quest = true;
    in.show_extracts = true;
    in.show_transits = true;
    in.show_switches = true;
    in.show_static = true;
    in.show_place_names = true;
    in.has_locked_door = true;
    in.has_switch = true;
    in.has_live_switch = true;
    in.has_secret = true;
    in.has_other_static = true;
    in.has_place_names = true;
    return in;
}

int main() {
    // ---- 1. every kind has its own label key ---------------------------------
    //
    // Twelve kinds, twelve distinct keys, all in the big_map_legend_* family.
    // A duplicate key is a legend row that reads as another row's meaning.
    {
        check(kKindCount == 12, "the kind table covers all twelve kinds");
        std::vector<std::string> keys;
        for (const bm::kind what : kAllKinds) {
            const char* key = bm::label_key(what);
            check(key != nullptr && key[0] != '\0', "every kind has a non-empty label key");
            const std::string text = key ? key : "";
            check(text.rfind("big_map_legend_", 0) == 0, "every label key is in the big_map_legend_* family");
            keys.push_back(text);
        }
        bool distinct = true;
        for (size_t i = 0; i < keys.size(); ++i)
            for (size_t j = i + 1; j < keys.size(); ++j)
                if (keys[i] == keys[j])
                    distinct = false;
        check(distinct, "no two kinds share a label key");
    }

    // ---- 2. the teleportable table, by name ----------------------------------
    //
    // Nine markers can be clicked; the local player, another entity and a place
    // name cannot. Named individually rather than counted, so swapping two rows
    // of the table is caught and not just a change in the total.
    {
        size_t movable = 0;
        for (const bm::kind what : kAllKinds)
            if (bm::is_teleportable(what))
                ++movable;
        check(movable == 9, "exactly nine of the twelve kinds are teleport targets");

        for (const bm::kind what : {bm::kind::quest_visit, bm::kind::quest_find, bm::kind::quest_place,
                 bm::kind::exfil, bm::kind::transit, bm::kind::locked_door, bm::kind::switch_marker,
                 bm::kind::secret, bm::kind::other_static})
            check(bm::is_teleportable(what), "a quest/exfil/transit/static marker is a teleport target");

        check(!bm::is_teleportable(bm::kind::you), "the local player's own dot is not a teleport target");
        check(!bm::is_teleportable(bm::kind::entity), "another player or a bot is not a teleport target");
        check(!bm::is_teleportable(bm::kind::place_name), "a place name is not a teleport target");
    }

    // ---- 3. static categories ------------------------------------------------
    {
        check(bm::static_kind("LockedDoor") == bm::kind::locked_door, "LockedDoor is a locked door");
        check(bm::static_kind("Switch") == bm::kind::switch_marker, "Switch is a switch");
        check(bm::static_kind("Secret") == bm::kind::secret, "Secret is a secret stash");

        // Anything else is DRAWN white by the marker pass, so it must be
        // classifiable -- an unknown category that produced no kind would be a
        // white dot with no legend row explaining it.
        check(bm::static_kind("") == bm::kind::other_static, "an empty category is still classified");
        check(bm::static_kind("SomethingNew") == bm::kind::other_static, "an unknown category falls back to other_static");
        check(bm::static_kind("lockeddoor") == bm::kind::other_static,
            "the category spelling is exact; a lower-case variant is NOT silently matched");
    }

    // ---- 4. the legend with the shipped categories ---------------------------
    //
    // Eight rows: you, entity, three quest colours, extract, transit, place
    // name. The static categories are absent because this map carries none.
    {
        bm::layers in = everything();
        in.has_locked_door = false;
        in.has_switch = false;
        in.has_live_switch = false;
        in.has_secret = false;
        in.has_other_static = false;
        const std::vector<bm::row> rows = bm::legend_rows(in);
        check(rows.size() == 8, "a map with no static categories shows eight rows");

        // Order is reading order: the player first, then the map's own markers,
        // then the context layer last.
        check(rows[0].what == bm::kind::you, "the local player is the first row");
        check(rows[1].what == bm::kind::entity, "other entities are the second row");
        check(rows[2].what == bm::kind::quest_visit, "quest rows are grouped together");
        check(rows[3].what == bm::kind::quest_find, "the find colour follows the visit colour");
        check(rows[4].what == bm::kind::quest_place, "the place colour follows the find colour");
        check(rows[5].what == bm::kind::exfil, "extracts follow the quests");
        check(rows[6].what == bm::kind::transit, "transits follow the extracts");
        check(rows[7].what == bm::kind::place_name, "place names come last");
    }

    // ---- 5. the full legend ---------------------------------------------------
    //
    // With every category present, twelve rows and every kind exactly once. A
    // kind that appears twice means one of the `add` calls is duplicated; a kind
    // that is missing means a layer's rows are wired to the wrong flag.
    {
        const std::vector<bm::row> rows = bm::legend_rows(everything());
        check(rows.size() == kKindCount, "a map with every static category shows every kind");
        for (const bm::kind what : kAllKinds)
            check(count_of(rows, what) == 1, "every kind appears exactly once in the full legend");
    }

    // ---- 6. hiding a layer disables its rows but leaves them in place --------
    //
    // The legend is the control surface, so a disabled row must still be there
    // to be clicked back on. Only its enabled/teleportable flags change.
    {
        const auto without = [](auto mutate) {
            bm::layers in = everything();
            mutate(in);
            return bm::legend_rows(in);
        };
        const auto row_for = [](const std::vector<bm::row>& rows, const bm::kind what) {
            for (const bm::row& row : rows)
                if (row.what == what)
                    return &row;
            return static_cast<const bm::row*>(nullptr);
        };

        const std::vector<bm::row> no_players = without([](bm::layers& in) { in.show_players = false; });
        check(no_players.size() == kKindCount, "hiding players keeps every legend row");
        const bm::row* entity = row_for(no_players, bm::kind::entity);
        check(entity && !entity->enabled && !entity->teleportable,
            "the entity row survives disabled, and promises no teleport");

        const std::vector<bm::row> no_quests = without([](bm::layers& in) { in.show_quest = false; });
        check(no_quests.size() == kKindCount, "hiding quests keeps every legend row");
        for (const bm::kind what : {bm::kind::quest_visit, bm::kind::quest_find, bm::kind::quest_place})
        {
            const bm::row* row = row_for(no_quests, what);
            check(row && !row->enabled, "each quest row survives disabled");
        }

        // THE TWO LAYERS ARE INDEPENDENT. This is the regression the split
        // exists for: one `show_exfils` fed both rows and the card's one
        // checkbox, so "hiding extracts" hid the transits too, and the row that
        // was supposed to turn them back on threw the same switch.
        const std::vector<bm::row> no_extracts = without([](bm::layers& in) { in.show_extracts = false; });
        check(no_extracts.size() == kKindCount, "hiding extracts keeps every legend row");
        const bm::row* exfil = row_for(no_extracts, bm::kind::exfil);
        const bm::row* transit_untouched = row_for(no_extracts, bm::kind::transit);
        check(exfil && !exfil->enabled, "the extract row survives disabled on its own");
        check(transit_untouched && transit_untouched->enabled,
            "hiding extracts leaves the transit row enabled -- they are two switches");

        const std::vector<bm::row> no_transits = without([](bm::layers& in) { in.show_transits = false; });
        check(no_transits.size() == kKindCount, "hiding transits keeps every legend row");
        const bm::row* exfil_untouched = row_for(no_transits, bm::kind::exfil);
        const bm::row* transit = row_for(no_transits, bm::kind::transit);
        check(exfil_untouched && exfil_untouched->enabled,
            "hiding transits leaves the extract row enabled");
        check(transit && !transit->enabled, "the transit row survives disabled on its own");

        const std::vector<bm::row> no_both =
            without([](bm::layers& in) { in.show_extracts = false; in.show_transits = false; });
        const bm::row* both_exfil = row_for(no_both, bm::kind::exfil);
        const bm::row* both_transit = row_for(no_both, bm::kind::transit);
        check(no_both.size() == kKindCount && both_exfil && !both_exfil->enabled && both_transit &&
                  !both_transit->enabled,
            "the extract and transit rows survive disabled together");

        const std::vector<bm::row> no_static = without([](bm::layers& in) { in.show_static = false; });
        check(no_static.size() == kKindCount, "hiding static markers keeps every legend row");
        const bm::row* door = row_for(no_static, bm::kind::locked_door);
        const bm::row* secret = row_for(no_static, bm::kind::secret);
        const bm::row* other = row_for(no_static, bm::kind::other_static);
        check(door && !door->enabled && secret && !secret->enabled && other && !other->enabled,
            "the static rows survive disabled");
        // The switch has its OWN layer: turning static off must not disable it.
        const bm::row* switch_row = row_for(no_static, bm::kind::switch_marker);
        check(switch_row && switch_row->enabled,
            "the switch row is governed by its own layer, not by the static one");

        const std::vector<bm::row> no_switches = without([](bm::layers& in) { in.show_switches = false; });
        const bm::row* switch_off = row_for(no_switches, bm::kind::switch_marker);
        check(no_switches.size() == kKindCount && switch_off && !switch_off->enabled,
            "hiding switches keeps the switch row, disabled");

        const std::vector<bm::row> no_places = without([](bm::layers& in) { in.show_place_names = false; });
        const bm::row* place = row_for(no_places, bm::kind::place_name);
        check(no_places.size() == kKindCount && place && !place->enabled,
            "hiding place names keeps the place row, disabled");
    }

    // ---- 7. category flags, and the empty legend ------------------------------
    {
        bm::layers only_door;
        only_door.has_locked_door = true;
        const std::vector<bm::row> rows = bm::legend_rows(only_door);
        check(count_of(rows, bm::kind::locked_door) == 1, "a map with only locked doors shows the locked-door row");
        check(!rows_contain(rows, bm::kind::switch_marker) && !rows_contain(rows, bm::kind::secret),
            "a category the map does not carry has no row");

        // A switch found live in the scene gives the switch row a place even on
        // a map whose static config carries none.
        bm::layers live_switch;
        live_switch.has_live_switch = true;
        const std::vector<bm::row> live_rows = bm::legend_rows(live_switch);
        check(count_of(live_rows, bm::kind::switch_marker) == 1,
            "a live scanned switch guarantees the switch row");

        // The strongest one: every switch off still leaves the player's own dot,
        // because draw_overlay paints it unconditionally. The other rows remain
        // listed -- disabled -- because they are the buttons that switch their
        // layers back on.
        bm::layers nothing;
        nothing.click_teleport = false;
        nothing.show_players = false;
        nothing.show_quest = false;
        nothing.show_extracts = false;
        nothing.show_transits = false;
        nothing.show_static = false;
        nothing.show_place_names = false;
        const std::vector<bm::row> one = bm::legend_rows(nothing);
        check(!one.empty() && one[0].what == bm::kind::you && one[0].enabled,
            "with every layer off the player's own row is still the first, enabled row");
        size_t disabled = 0;
        for (size_t i = 1; i < one.size(); ++i)
            if (!one[i].enabled)
                ++disabled;
        check(disabled == one.size() - 1,
            "every other row stays listed, disabled, so it can be switched back on");
    }

    // ---- 8. teleportable is the SAME predicate, plus the switch --------------
    //
    // This is the half that keeps the legend and the ring honest: a row says
    // "clickable" exactly when the click path would accept the marker.
    {
        const std::vector<bm::row> on = bm::legend_rows(everything());
        for (const bm::row& row : on)
            check(row.teleportable == bm::is_teleportable(row.what),
                "each row is clickable exactly when its kind is a teleport target");

        bm::layers off = everything();
        off.click_teleport = false;
        for (const bm::row& row : bm::legend_rows(off))
            check(!row.teleportable, "with click-to-teleport off, nothing promises a teleport");

        size_t clickable = 0;
        for (const bm::row& row : on)
            if (row.teleportable)
                ++clickable;
        check(clickable == 9, "the full legend marks the nine teleport targets and no more");
    }

    std::cout << (g_fail ? "FAILED " : "ok ") << (g_pass + g_fail)
              << " assertions, " << g_fail << " failed\n";
    return g_fail ? 1 : 0;
}
