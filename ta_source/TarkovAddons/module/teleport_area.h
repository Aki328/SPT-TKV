#pragma once

// Exfil/transit teleport landing: the horizontal footprint of a trigger zone,
// captured once on the game thread, plus the pure math that picks a random
// grounded point inside it.
//
// WHY THIS IS ITS OWN HEADER. The old behaviour teleported to the trigger's
// transform origin -- the "centre" of the exfil/transit zone -- which can sit
// outside the playable bounds, in the air or underground. The fix needs two
// halves that do not belong together:
//
//   * the pure half (HERE): an XZ rectangle and a uniform random point in it,
//     checked by tools/harness/test_teleport_area.cpp with no game, no ImGui
//     and no Win32;
//   * the game half (teleport_area_game.h): read a trigger collider's world
//     bounds, and snap a candidate onto the navmesh before the teleport.
//
// `extents_*` are HALF-widths, matching UnityEngine.Bounds.extents.

namespace teleport_area {

    struct area
    {
        bool valid = false;
        float center_x = 0.f;
        float center_z = 0.f;
        float extents_x = 0.f; // half-width
        float extents_z = 0.f; // half-depth
        float ref_y = 0.f;     // vertical reference for the ground probe
    };

    // A uniform horizontal point inside `a`, from two unit-interval rolls
    // (u, v in [0, 1]). The rolls are clamped so a bad RNG cannot produce a point
    // outside the zone.
    inline void random_point(const area &a, float u, float v, float &x, float &z)
    {
        if (u < 0.f) u = 0.f; else if (u > 1.f) u = 1.f;
        if (v < 0.f) v = 0.f; else if (v > 1.f) v = 1.f;
        x = a.center_x + (u * 2.f - 1.f) * a.extents_x;
        z = a.center_z + (v * 2.f - 1.f) * a.extents_z;
    }

    // Try `attempts` random horizontal points inside `a`, snapping each with
    // `snap`; the first one that snaps wins. When none do, snap the centre itself
    // as the fallback. Returns true and writes the accepted ground point to
    // (ox, oy, oz).
    //
    // `snap` is bool(x, ref_y, z, &ox, &oy, &oz): it must write the ground point
    // and return false when the candidate has no standable ground. `roll` returns
    // the next unit-interval float. Keeping both as callables is what lets the
    // harness exercise the candidate loop with a fake snap and a fake roll.
    template <typename Snap, typename Roll>
    bool try_random_grounded(const area &a, int attempts, Snap &&snap, Roll &&roll,
        float &ox, float &oy, float &oz)
    {
        for (int i = 0; i < attempts; ++i)
        {
            float x = 0.f, z = 0.f;
            random_point(a, roll(), roll(), x, z);
            if (snap(x, a.ref_y, z, ox, oy, oz))
                return true;
        }
        return snap(a.center_x, a.ref_y, a.center_z, ox, oy, oz);
    }

} // namespace teleport_area
