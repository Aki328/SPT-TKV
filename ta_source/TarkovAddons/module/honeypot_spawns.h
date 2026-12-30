#pragma once
//
// honeypot_spawns -- authored loot positions that exist to catch a reach cheat.
//
// WHY A TABLE AND NOT A PROBE. module/playable_bounds.h answers "could a player
// reach this position" from the scene: outside the map's bounds box, or buried
// inside solid geometry. Both are geometric, and both can be silent on the one
// trap we have actually proved:
//
//   * the bounds box needs GlobalColliderBoundsZone to resolve and its
//     BoxCollider to be readable;
//   * the inside test needs a collider AT the point. A trap placed in empty
//     space below the map has nothing to overlap, so OverlapSphere returns
//     nothing and the probe answers "reachable".
//
// The coordinate below is known from the game's own authored data, so it needs
// neither. It is the same shape as module/dev_items.h: a refusal backed by
// evidence, asked before the filter rather than after it.
//
// THE EVIDENCE (SPT authored server data, locations/laboratory/looseLoot.json)
// --------------------------------------------------------------------------
// All six `loot_LEDx_5vs25` spawn points carry IsGroupPosition=true with a
// 20-entry GroupPositions list, every Weight=1, in which FIFTEEN entries are
// this exact coordinate. The item therefore lands in the void 75% of the time.
// Independently corroborated by the collapsed itemDistribution weight:
// 345/447 = 77.2%.
//
// The position itself, measured against the map's other 1429 spawn points:
//   * the global minimum, and the only point below y = -5;
//   * a 23.3 m discontinuity to the next point above it (-11.2 sigma);
//   * the most isolated point on the map (nearest neighbour 25.88 m) while
//     sitting only 0.74 m horizontally from ordinary loot;
//   * useGravity=false, so it never falls out of the void on its own.
// The item is the LEDX Skin Transilluminator, at the 99.55th percentile of
// loose-loot value -- the bait a reach cheat would go for.
//
// IT IS THE ONLY ONE. tools/loot_outliers.py censuses every location for the
// shape that speaks to authorial intent (a group position repeated >= 3 times,
// which is probability weighting done by hand). Over 36,454 spawn points in 19
// locations that signal fires on 18 entries -- six each in laboratory,
// laboratory_dark and laboratory_event -- and all 18 repeat THIS coordinate.
// Re-derive with:
//   python tools/loot_outliers.py <SPT_Data/database>
//
// THE TOLERANCE IS MEASURED, NOT TUNED. Every authored position within 1.0 m of
// this coordinate -- all 273 of them, across every location -- is exactly this
// coordinate, on a LEDX spawn point, in a Labs variant. Nothing legitimate is
// anywhere near it, so 0.5 m cannot hide real loot. It is generous against
// float drift and still half the measured empty margin.
//
// NO MAP KEY, for the same measurement: the coordinate occurs only in the three
// Labs variants, so a position match cannot fire on another map's loot.
//
// WHAT THIS DOES NOT CLAIM. The table is the traps we have PROVED from authored
// data. It is not a general honeypot detector -- a future trap at a new
// coordinate needs a new row, and the geometric probe in playable_bounds.h
// remains the thing that finds one we have not seen.

#include <string>

namespace honeypot_spawns {

    // See the tolerance note above: measured empty margin is 1.0 m.
    inline constexpr float k_tolerance_m = 0.5f;

    struct trap {
        const char* template_id = nullptr;
        float x = 0.0f, y = 0.0f, z = 0.0f;
    };

    inline constexpr trap k_traps[] = {
        // LEDX Skin Transilluminator, 15 of 20 group positions, Labs void.
        {"5c0530ee86f774697952d952", -164.019f, -27.768002f, -342.966f},
    };

    // The cheap pre-filter. The teleport path has to read a LootItem's transform
    // to learn its position, and it walks every loot object on every world
    // update; asking this first means only the bait template pays that read.
    // It is NOT the verdict -- an ordinary LEDX on a shelf is legitimate loot,
    // and only at() separates the two.
    inline bool is_candidate(const std::string& template_id) {
        for (const trap& t : k_traps)
            if (template_id == t.template_id) return true;
        return false;
    }

    // The verdict on a world position. Pure arithmetic: no managed call, no
    // allocation, no per-raid state, so it answers in the default build and
    // before any probe has armed.
    inline bool at(const float x, const float y, const float z) {
        constexpr float r2 = k_tolerance_m * k_tolerance_m;
        for (const trap& t : k_traps) {
            const float dx = x - t.x;
            const float dy = y - t.y;
            const float dz = z - t.z;
            if (dx * dx + dy * dy + dz * dz <= r2) return true;
        }
        return false;
    }

} // namespace honeypot_spawns