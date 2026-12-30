// Coverage for TarkovAddons/module/quest_place_spots.h -- the two dedupe
// questions a place objective asks: is this the same spot, and is this the same
// marker.
//
// WHY THIS EXISTS
//
// "Place the item in one of the locations" drew ONE location. A place condition
// names a zone id and the level can carry several PlaceItemTriggers under that
// id, but the trigger cache was an id->trigger map and kept the first one. The
// fix emits one POI per distinct spot, and the two rules that make that safe --
// a 10 cm tolerance and an origin rejection -- are arithmetic, not game state,
// so they are checked here instead of being trusted.
//
// The second half closes the opposite failure: four `quest_terminal_bitcoin`
// conditions name the same zone (measured in the 2026-10-31 raid log), so four
// identical POIs were published. On screen that is indistinguishable from one;
// in the click path it is four overlapping teleport targets.
//
// WHAT THE ASSERTIONS ARE PROTECTING
//
//   - A failed transform read (0,0,0) is never a location. Every marker at the
//     origin on every map is the same wrong marker.
//   - Triggers of ONE zone that sit on the same spot collapse to one, and two
//     triggers a few metres apart do not: that is the whole difference between
//     the bug and the fix.
//   - `keep_first` groups on OBJECTIVE, name, kind and spot. Two quests that
//     share a spot are two markers (different labels); one quest with a visit
//     and a place objective at one spot keeps both kinds; one condition
//     reached twice at one spot is one marker.
//   - The OBJECTIVE is what keeps several conditions apart at one spot. "Place
//     the ComTacs and the 6B47 in one place" is two conditions on one zone, and
//     keying on (quest, kind, spot) alone published one of them -- the "only
//     one objective showed" report.
//   - The cap is a refusal, not a truncation of an already-built list: an
//     oversized spot set must stop growing, not wrap or resize.
//
// NEGATIVE-CONTROLLED 2026-10-31, four mutations of quest_place_spots.h, each
// failing by name:
//   - same_spot: compare with `< 0.f` (never true, every spot is distinct)
//   - is_origin: return false (the origin is accepted as a location)
//   - same_marker: drop the `kind` comparison (visit and place collapse)
//   - add_spot: drop the `cap` check (the set grows past its bound)
// NEGATIVE-CONTROLLED 2026-11-07: drop the `owner` comparison from
// same_marker -- objectives of two conditions at one spot collapse to one,
// which is case 5's first assertion.

#include <iostream>
#include <string>
#include <vector>

#include "../../TarkovAddons/module/quest_place_spots.h"

namespace qps = quest_place_spots;

static int g_pass = 0;
static int g_fail = 0;

static void check(const bool condition, const char* what) {
    if (condition) ++g_pass;
    else {
        ++g_fail;
        std::cout << "  FAIL: " << what << "\n";
    }
}

static qps::point spot(const float x, const float y, const float z) {
    qps::point p;
    p.x = x;
    p.y = y;
    p.z = z;
    return p;
}

int main() {
    // ---- 1. The origin is not a location ------------------------------------
    {
        std::vector<qps::point> spots;
        check(!qps::add_spot(spots, spot(0.f, 0.f, 0.f), 16),
            "a failed transform read is refused rather than drawn at 0,0,0");
        check(spots.empty(), "the refusal leaves the spot set untouched");

        check(qps::add_spot(spots, spot(0.f, 0.5f, 0.f), 16),
            "a real position on the x=0 plane is still a location");
    }

    // ---- 2. One zone, several triggers: one spot per distinct position ------
    {
        std::vector<qps::point> spots;
        check(qps::add_spot(spots, spot(120.f, 0.f, -40.f), 16), "the first trigger of a zone is kept");
        check(!qps::add_spot(spots, spot(120.05f, 0.f, -40.f), 16),
            "a second trigger within 10 cm is the same spot");
        check(!qps::add_spot(spots, spot(120.f, 0.08f, -40.f), 16),
            "the tolerance is 3D: same spot a few centimetres up is still the same");
        check(qps::add_spot(spots, spot(124.f, 0.f, -40.f), 16),
            "a second trigger 4 m away is a second location");
        check(spots.size() == 2, "the zone produced exactly two distinct locations");
    }

    // ---- 3. The cap refuses, it does not fold --------------------------------
    {
        std::vector<qps::point> spots;
        for (int i = 1; i <= 3; ++i)
            check(qps::add_spot(spots, spot(static_cast<float>(i) * 10.f, 0.f, 0.f), 3),
                "spots below the cap are accepted");
        check(!qps::add_spot(spots, spot(100.f, 0.f, 0.f), 3),
            "a spot past the cap is refused");
        check(spots.size() == 3, "the cap bounds the set instead of growing it");
    }

    // ---- 4. Duplicate conditions: one marker per objective, kind and spot ----
    {
        // One condition reached four times: four triggers of one zone, one
        // marker -- the 2026-10-31 `quest_terminal_bitcoin` shape.
        static const int condition = 0;
        const qps::key trigger = {spot(10.f, 0.f, 20.f), "quest_terminal_bitcoin", 2, &condition};
        const std::vector<qps::key> four = {trigger, trigger, trigger, trigger};
        const std::vector<bool> keep = qps::keep_first(four);
        size_t kept = 0;
        for (const bool k : keep)
            if (k) ++kept;
        check(kept == 1, "one condition reached four times publishes one marker");
        check(keep[0], "the FIRST trigger is the one that survives");
    }

    // ---- 5. Two OBJECTIVES at one place both survive -------------------------
    {
        // "Place the ComTacs and the 6B47 in one place": two conditions, one
        // quest, one kind, one spot. Both are objectives and both must be
        // published -- this is the "only one objective showed" report. The
        // overlap is a LABEL problem and quest_labels folds it; the marker
        // itself must not be dropped here, or its description goes with it.
        static const int comtac_condition = 0;
        static const int helmet_condition = 0;
        const std::vector<qps::key> keys = {
            {spot(10.f, 0.f, 20.f), "quest_hot_delivery", 2, &comtac_condition},
            {spot(10.f, 0.f, 20.f), "quest_hot_delivery", 2, &helmet_condition},
        };
        const std::vector<bool> keep = qps::keep_first(keys);
        check(keep[0], "the first objective at the place survives");
        check(keep[1], "and so does the second, though it is the same spot");
    }

    // ---- 6. What must NOT collapse ------------------------------------------
    {
        static const int owner = 0;
        static const int other_owner = 0;
        const qps::key a = {spot(10.f, 0.f, 20.f), "quest_a", 2, &owner};
        const qps::key other_quest = {spot(10.f, 0.f, 20.f), "quest_b", 2, &owner};
        const qps::key other_kind = {spot(10.f, 0.f, 20.f), "quest_a", 0, &owner};
        const qps::key other_spot = {spot(40.f, 0.f, 20.f), "quest_a", 2, &owner};
        const qps::key other_objective = {spot(10.f, 0.f, 20.f), "quest_a", 2, &other_owner};
        const std::vector<qps::key> keys = {a, other_quest, other_kind, other_spot, other_objective};
        const std::vector<bool> keep = qps::keep_first(keys);
        for (const bool k : keep)
            check(k, "a different quest, kind, spot or objective is its own marker");
    }

    // ---- 7. One objective, several places: every place is a marker ---------
    {
        static const int condition = 0;
        const std::vector<qps::key> keys = {
            {spot(10.f, 0.f, 20.f), "quest_a", 2, &condition},
            {spot(40.f, 0.f, 20.f), "quest_a", 2, &condition},
            {spot(80.f, 0.f, 20.f), "quest_a", 2, &condition},
        };
        const std::vector<bool> keep = qps::keep_first(keys);
        for (const bool k : keep)
            check(k, "one objective offering three places publishes three markers");
    }

    // ---- 8. Near-miss spots across entries are the same marker --------------
    {
        static const int condition = 0;
        const std::vector<qps::key> keys = {
            {spot(10.f, 0.f, 20.f), "quest_a", 2, &condition},
            {spot(10.04f, 0.03f, 20.f), "quest_a", 2, &condition},
        };
        const std::vector<bool> keep = qps::keep_first(keys);
        check(keep[0] && !keep[1], "two entries a few centimetres apart are one marker");
    }

    std::cout << (g_fail ? "FAILED " : "ok ") << (g_pass + g_fail)
              << " assertions, " << g_fail << " failed\n";
    return g_fail ? 1 : 0;
}
