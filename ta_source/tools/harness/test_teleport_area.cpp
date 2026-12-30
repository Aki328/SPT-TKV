// Coverage for TarkovAddons/module/teleport_area.h -- the pure half of the
// exfil/transit landing fix.
//
// WHY THIS EXISTS
//
// Teleporting to an extract or transit used to place the player at the trigger's
// transform origin -- the "centre" of the zone, which can sit outside the
// playable bounds, in the air or underground. The fix lands on a random point
// inside the trigger's footprint and snaps it onto the navmesh. The pure half is
// a rectangle plus a uniform random point in it and a candidate loop that falls
// back to the centre; this case checks it with no game, no ImGui and no Win32.
//
// WHAT THE ASSERTIONS ARE PROTECTING
//
//   - random_point maps the unit square onto the rectangle's corners, and clamps
//     an out-of-range roll rather than letting a bad RNG escape the zone.
//   - a degenerate zone (zero extents) collapses every point to its centre.
//   - try_random_grounded stops at the first snap that accepts a candidate,
//     writes the accepted point through the snap, and when every random
//     candidate misses it snaps the centre itself as the fallback.
//   - every random candidate stays inside the rectangle.

#include <cmath>
#include <cstdio>

#include "../../TarkovAddons/module/teleport_area.h"

namespace ta = teleport_area;

static int g_pass = 0;
static int g_fail = 0;

static void check(const bool ok, const char *what) {
    if (ok) ++g_pass;
    else {
        ++g_fail;
        std::printf("  FAIL: %s\n", what);
    }
}

int main() {
    // ---- 1. the unit square maps onto the rectangle's corners ---------------
    {
        ta::area a;
        a.valid = true;
        a.center_x = 10.f;
        a.center_z = -5.f;
        a.extents_x = 4.f;
        a.extents_z = 6.f;

        float x = 0.f, z = 0.f;
        ta::random_point(a, 0.f, 0.f, x, z);
        check(std::fabs(x - 6.f) < 1e-6f && std::fabs(z - (-11.f)) < 1e-6f, "roll (0,0) is the min corner");

        ta::random_point(a, 1.f, 1.f, x, z);
        check(std::fabs(x - 14.f) < 1e-6f && std::fabs(z - 1.f) < 1e-6f, "roll (1,1) is the max corner");

        ta::random_point(a, 0.5f, 0.5f, x, z);
        check(std::fabs(x - 10.f) < 1e-6f && std::fabs(z - (-5.f)) < 1e-6f, "roll (0.5,0.5) is the centre");
    }

    // ---- 2. out-of-range rolls are clamped, not trusted ----------------------
    {
        ta::area a;
        a.valid = true;
        a.extents_x = 1.f;
        a.extents_z = 1.f;

        float x = 0.f, z = 0.f;
        ta::random_point(a, -0.5f, 1.5f, x, z);
        check(x == -1.f && z == 1.f, "a roll outside [0,1] is clamped into the zone");
    }

    // ---- 3. a degenerate zone collapses to its centre ------------------------
    {
        ta::area a;
        a.valid = true;
        a.center_x = 3.f;
        a.center_z = 4.f;
        a.extents_x = 0.f;
        a.extents_z = 0.f;

        float x = 0.f, z = 0.f;
        ta::random_point(a, 0.2f, 0.8f, x, z);
        check(x == 3.f && z == 4.f, "zero extents make every point the centre");
    }

    // ---- 4. a candidate loop that never snaps fails and falls through --------
    {
        ta::area a;
        a.valid = true;
        a.extents_x = 5.f;
        a.extents_z = 5.f;
        a.ref_y = 7.f;

        int calls = 0;
        const auto snap = [&](float, float, float, float &, float &, float &) {
            ++calls;
            return false;
        };
        const auto roll = []() { return 0.5f; };

        float ox = 0.f, oy = 0.f, oz = 0.f;
        const bool r = ta::try_random_grounded(a, 3, snap, roll, ox, oy, oz);
        check(!r, "every candidate missing returns false");
        check(calls == 4, "three random attempts plus one centre fallback");
    }

    // ---- 5. the first accepted candidate wins and is written through ---------
    {
        ta::area a;
        a.valid = true;
        a.center_x = 2.f;
        a.center_z = 3.f;
        a.extents_x = 1.f;
        a.extents_z = 1.f;
        a.ref_y = 9.f;

        int calls = 0;
        const auto snap = [&](float x, float y, float z, float &ox, float &oy, float &oz) {
            ++calls;
            ox = x;
            oy = y + 0.05f; // the lift the navmesh snap applies
            oz = z;
            return true;
        };
        const auto roll = []() { return 1.f; }; // (1,1) -> max corner

        float ox = 0.f, oy = 0.f, oz = 0.f;
        const bool r = ta::try_random_grounded(a, 3, snap, roll, ox, oy, oz);
        check(r, "first-candidate success returns true");
        check(calls == 1, "the loop stops at the first accepted candidate");
        check(std::fabs(ox - 3.f) < 1e-6f && std::fabs(oz - 4.f) < 1e-6f, "the accepted XZ is written out");
        check(std::fabs(oy - 9.05f) < 1e-6f, "the accepted Y is written out through the snap");
    }

    // ---- 6. every random candidate lies inside the rectangle -----------------
    {
        ta::area a;
        a.valid = true;
        a.center_x = 1.f;
        a.center_z = 2.f;
        a.extents_x = 3.f;
        a.extents_z = 4.f;

        bool inside = true;
        int attempts = 0;
        const auto snap = [&](float x, float, float z, float &, float &, float &) {
            ++attempts;
            if (x < -2.f || x > 4.f || z < -2.f || z > 6.f)
                inside = false;
            return false;
        };
        const auto roll = []() {
            static float v = 0.f;
            v += 0.173f; // an irrational-ish walk over [0,1)
            if (v >= 1.f) v -= 1.f;
            return v;
        };

        float ox = 0.f, oy = 0.f, oz = 0.f;
        ta::try_random_grounded(a, 20, snap, roll, ox, oy, oz);
        check(inside, "every random candidate stays inside the zone");
        check(attempts == 21, "twenty random attempts plus the fallback");
    }

    // ---- 7. the centre fallback is used when only the centre stands ----------
    {
        ta::area a;
        a.valid = true;
        a.center_x = 2.f;
        a.center_z = -3.f;
        a.extents_x = 5.f;
        a.extents_z = 5.f;
        a.ref_y = 4.f;

        int calls = 0;
        const auto snap = [&](float x, float y, float z, float &ox, float &oy, float &oz) {
            ++calls;
            if (x == 2.f && z == -3.f) { // only the centre is standable
                ox = x;
                oy = y;
                oz = z;
                return true;
            }
            return false;
        };
        const auto roll = []() { return 0.f; }; // the min corner, never the centre

        float ox = 0.f, oy = 0.f, oz = 0.f;
        const bool r = ta::try_random_grounded(a, 3, snap, roll, ox, oy, oz);
        check(r, "the centre fallback succeeds");
        check(calls == 4, "three random candidates then the centre");
        check(std::fabs(ox - 2.f) < 1e-6f && std::fabs(oz - (-3.f)) < 1e-6f, "the fallback lands on the centre");
        check(std::fabs(oy - 4.f) < 1e-6f, "the fallback passes the zone's ref_y to the snap");
    }

    std::printf("%d assertions, %d failed\n", g_pass + g_fail, g_fail);
    return g_fail ? 1 : 0;
}
