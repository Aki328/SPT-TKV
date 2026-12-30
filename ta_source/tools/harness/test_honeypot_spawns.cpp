// Coverage for TarkovAddons/module/honeypot_spawns.h -- the authored loot
// positions that exist to catch a reach cheat.
//
// WHY THIS CASE EXISTS
// --------------------
// Two features act on the answer: the loot ESP refuses to draw the bait, and the
// Loot Teleporter refuses to move it. Both are protecting the player from the
// one act the trap is authored to detect -- taking an item no player could
// legitimately reach. So a wrong answer has two shapes and both matter:
//
//   * a miss leaves the bait on the ESP and movable, which is the failure the
//     table exists to prevent, and
//   * a false positive hides REAL loot, which is a silent feature loss noticed
//     only as "the ESP is broken".
//
// The false-positive half is the one worth spending assertions on. The trap is
// a LEDX, and LEDX is a real item that spawns legitimately on the same map -- so
// "is this a LEDX" is NOT the question, and a matcher that answered it would
// hide every genuine LEDX on Labs while looking correct. The five real shelf
// coordinates below are the other positions in the very same authored group
// that carries the trap, read from the same file. They are the nearest thing to
// a hard negative that exists.
//
// honeypot_spawns.h is header-only with no IL2CPP, no ImGui and no Win32 -- it
// needs only <string> -- so this case is PORTABLE and needs neither the shim
// nor the i18n stub.

#include <cmath>
#include <iostream>
#include <string>

#include "../../TarkovAddons/module/honeypot_spawns.h"

static int g_pass = 0;
static int g_fail = 0;

static void check(const bool condition, const char* what) {
    if (condition) ++g_pass;
    else {
        ++g_fail;
        std::cout << "  FAIL: " << what << "\n";
    }
}

// The trap, from locations/laboratory/looseLoot.json: 15 of the 20 weighted
// group positions in all six loot_LEDx_5vs25 spawn points.
static constexpr float kVoidX = -164.019f;
static constexpr float kVoidY = -27.768002f;
static constexpr float kVoidZ = -342.966f;
static const char* kLedx = "5c0530ee86f774697952d952";

static void is_trap(const float x, const float y, const float z, const char* what) {
    check(honeypot_spawns::at(x, y, z), what);
}

static void is_not_trap(const float x, const float y, const float z, const char* what) {
    check(!honeypot_spawns::at(x, y, z), what);
}

int main() {
    // ---- 1. The trap itself ------------------------------------------------
    is_trap(kVoidX, kVoidY, kVoidZ, "the exact authored void coordinate");

    // ---- 2. The tolerance is a radius, not a per-axis box ------------------
    // 0.4 m along each axis is 0.69 m in 3D -- OUTSIDE a 0.5 m radius. A
    // per-axis comparison would pass all three of these and call it a sphere.
    is_not_trap(kVoidX + 0.4f, kVoidY + 0.4f, kVoidZ + 0.4f,
                "0.4 m on every axis is 0.69 m away, outside the radius");
    // And the same offset along ONE axis is inside, so the radius is not
    // accidentally zero.
    is_trap(kVoidX + 0.4f, kVoidY, kVoidZ, "0.4 m along one axis is inside");
    is_trap(kVoidX, kVoidY - 0.4f, kVoidZ, "0.4 m down is inside");
    is_trap(kVoidX, kVoidY, kVoidZ + 0.4f, "0.4 m along z is inside");

    // ---- 3. The boundary is inclusive, and just past it is not -------------
    is_trap(kVoidX + honeypot_spawns::k_tolerance_m, kVoidY, kVoidZ,
            "exactly the tolerance is inside (<=, not <)");
    is_not_trap(kVoidX + honeypot_spawns::k_tolerance_m + 0.1f, kVoidY, kVoidZ,
                "0.1 m past the tolerance is outside");

    // ---- 4. THE FALSE POSITIVES THAT MATTER --------------------------------
    // The five OTHER positions in the same authored 20-entry group. These are
    // real LEDX spawns on the same map, a few metres from the trap in XZ -- the
    // trap is only 0.74 m horizontally from ordinary loot -- and every one of
    // them must stay visible and movable. What separates them is the 24 m of
    // depth, so a matcher that compared only X and Z would hide all five.
    is_not_trap(-174.65918f, 0.0178f, -369.5565f, "real LEDX shelf spot 1");
    is_not_trap(-174.59142f, 1.262f, -373.9775f, "real LEDX shelf spot 2");
    is_not_trap(-173.22647f, 1.35f, -369.13046f, "real LEDX shelf spot 3");
    is_not_trap(-171.96068f, 0.012f, -370.09216f, "real LEDX shelf spot 4");
    is_not_trap(-169.58139f, 0.83400005f, -372.31238f, "real LEDX shelf spot 5");

    // The XZ-only trap, spelled out: the void's own X and Z at a playable height
    // is NOT the trap. This is the assertion that fails if depth is ever dropped
    // from the comparison.
    is_not_trap(kVoidX, 1.0f, kVoidZ, "the void's XZ at floor height is not the trap");

    // ---- 5. Positions that are not the trap --------------------------------
    is_not_trap(0.f, 0.f, 0.f, "the origin is not the trap");
    is_not_trap(-164.019f, -27.768002f, 342.966f, "a mirrored z is not the trap");
    is_not_trap(164.019f, 27.768002f, 342.966f, "the negated coordinate is not the trap");

    // ---- 6. is_candidate is a PRE-FILTER, not the verdict ------------------
    check(honeypot_spawns::is_candidate(kLedx), "the bait template is a candidate");
    check(!honeypot_spawns::is_candidate("5d1b2fa286f77425227d1674"),
          "an electric motor is not a candidate");
    check(!honeypot_spawns::is_candidate({}), "an empty id is not a candidate");
    check(!honeypot_spawns::is_candidate("5c0530ee86f774697952d95"),
          "a truncated id is not a candidate");

    // THE COMPOSITION, which is the whole design: a candidate template at a
    // legitimate position is ordinary loot. The teleport gate asks
    // is_candidate() only to avoid a transform read per item -- if it ever
    // became the refusal itself, every real LEDX on Labs would stop moving.
    check(honeypot_spawns::is_candidate(kLedx)
              && !honeypot_spawns::at(-174.65918f, 0.0178f, -369.5565f),
          "a real LEDX is a candidate but is NOT refused");
    check(honeypot_spawns::is_candidate(kLedx)
              && honeypot_spawns::at(kVoidX, kVoidY, kVoidZ),
          "the bait LEDX is a candidate and IS refused");

    // ---- 7. The table is not empty -----------------------------------------
    // A table that lost its only row would make every assertion above pass
    // except the positives -- but this names the intent directly, so a future
    // edit that empties it fails here rather than looking like a clean sweep.
    check(sizeof(honeypot_spawns::k_traps) / sizeof(honeypot_spawns::k_traps[0]) >= 1,
          "the table carries at least one proved trap");
    check(honeypot_spawns::k_tolerance_m > 0.f, "the tolerance is positive");
    check(honeypot_spawns::k_tolerance_m <= 1.0f,
          "the tolerance stays inside the measured 1.0 m empty margin");

    std::cout << "honeypot_spawns: " << g_pass << " passed, " << g_fail << " failed\n";
    return g_fail == 0 ? 0 : 1;
}