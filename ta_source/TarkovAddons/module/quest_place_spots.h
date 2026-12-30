// The arithmetic behind "one marker per place objective, one marker per
// location" -- shared by the collect pass in quest_esp.h and by the harness.
//
// WHY THIS EXISTS AS A HEADER. Two different dedupe questions were being asked
// in the same code and neither was answerable on its own:
//
//   - ONE CONDITION, MANY TRIGGERS. A place condition names a zone id; the level
//     can carry several PlaceItemTriggers under that id, and `place_by_id` used
//     to keep only the first one. "Place the item in one of the locations" then
//     drew a single spot no matter how many the game offered.
//   - MANY CONDITIONS, ONE MARKER. Several conditions can name the same zone
//     (four `quest_terminal_bitcoin` conditions did, measured 2026-10-31), each
//     emitting the same POI. Invisible on screen, but every duplicate becomes a
//     second click target, a second legend entry and a second teleport ring.
//     The marker key therefore includes the OBJECTIVE: two conditions are two
//     objectives even when they sit on one spot, and one condition repeating a
//     spot is still one marker.
//
// Both answers are the same two questions -- "is this the same spot" and "is
// this the same marker" -- so they live here, where a test can drive them with
// no Win32, no ImGui and no game.
#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

namespace quest_place_spots
{
    struct point
    {
        float x = 0.f;
        float y = 0.f;
        float z = 0.f;
    };

    // Two triggers closer than this are the same physical spot. 10 cm is far
    // below the spacing between two real quest locations and far above the
    // float noise of a transform read, which is what this has to separate.
    inline constexpr float tolerance = 0.10f;
    inline constexpr float tolerance_sq = tolerance * tolerance;

    // A transform read that failed returns the origin. That is not a location
    // on any map -- it is "no answer" -- and a marker there would sit at 0,0,0
    // on every map, which is the same wrong marker everywhere.
    inline bool is_origin(const point& p) {
        return p.x == 0.f && p.y == 0.f && p.z == 0.f;
    }

    inline bool same_spot(const point& a, const point& b) {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        const float dz = a.z - b.z;
        return dx * dx + dy * dy + dz * dz <= tolerance_sq;
    }

    // What makes two POIs the same marker: the same OBJECTIVE, the same quest
    // name, the same kind, at the same spot.
    //
    // The OBJECTIVE is load-bearing. "Place these items in one place" is often
    // several conditions -- ComTac headphones and a 6B47 helmet were two -- and
    // they are different objectives with different descriptions. Keying on
    // (quest, kind, spot) alone dropped every one of them but the first, which
    // is exactly the "only one objective showed" report. Two POIs of ONE
    // condition still collapse (the same trigger reached twice), which is the
    // duplicate the key exists for.
    struct key
    {
        point pos{};
        std::string_view name{};
        int kind = 0;
        const void* owner = nullptr;
    };

    inline bool same_marker(const key& a, const key& b) {
        return a.owner == b.owner && a.kind == b.kind && a.name == b.name && same_spot(a.pos, b.pos);
    }

    // keep[i] is false for a key that repeats an EARLIER one. First wins, so the
    // marker that survives is the one whose condition the collect reached first
    // -- the same rule `condition_owners` uses, and the one that keeps the
    // surviving entry's description.
    inline std::vector<bool> keep_first(const std::vector<key>& keys) {
        std::vector<bool> keep(keys.size(), true);
        for (std::size_t i = 1; i < keys.size(); ++i) {
            for (std::size_t j = 0; j < i; ++j) {
                if (keep[j] && same_marker(keys[i], keys[j])) {
                    keep[i] = false;
                    break;
                }
            }
        }
        return keep;
    }

    // Adds one location to a condition's running set. Rejects the origin (no
    // answer), a spot already in the set (the same zone covered by a second
    // trigger), and anything past `cap` (a malformed condition must not emit an
    // unbounded marker set). Returns whether it was added, so the caller can
    // emit exactly one POI per accepted spot.
    inline bool add_spot(std::vector<point>& spots, const point& p, const std::size_t cap) {
        if (is_origin(p)) return false;
        if (spots.size() >= cap) return false;
        for (const point& existing : spots) {
            if (same_spot(existing, p)) return false;
        }
        spots.push_back(p);
        return true;
    }
} // namespace quest_place_spots
