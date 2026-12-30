#pragma once
// G1 external ballistics: the trajectory the game's bullet actually flies.
//
// WHY THIS EXISTS
// ---------------
// The aimbot aims a shot by redirecting the game's shot DIRECTION. The game's
// bullet is a projectile: it leaves the muzzle along that direction and then
// falls, because EFT.Ballistics.Shot applies Physics.gravity to it and models
// drag on top. The launch direction is therefore NOT the direction the bullet
// travels -- the bullet arrives BELOW the aim point, by the drop.
//
// The drop is not a constant. It depends on the round (its mass, diameter and
// shape), on the weapon (its velocity modifier), on the range, and on the drag,
// which is a function of the Mach number. A constant would be wrong by a
// different amount at every range and for every round.
//
// WHAT THE GAME DOES, READ OUT OF THE GAME'S OWN CODE
// ---------------------------------------------------
//  * EFT.Ballistics.Shot.CalculateG1DragCoefficient(velocity) looks a drag
//    coefficient up in a Mach-indexed table:
//        index = (velocity / 343) / 0.05
//    and falls back to the LAST row when the index runs past the end. The table
//    is Shot.G1, a List<BallisticCoefficientValues>, one row per entry, each
//    row {float mach; float ballist;} -- `ballist` is a plain dimensionless
//    drag coefficient (the G1 family: 0.2032 and up at the low end).
//
//  * EFT.Ballistics.TrajectoryCalculator.NextForPlayer is the integrator, and
//    its arithmetic was read out of the game's own code rather than guessed:
//
//        Initialize(zeroPosition, zeroVelocity, bulletMassGram,
//                   bulletDiameterMilimeters, ballisticCoefficient, isBotShot)
//          m_kg     = massGram / 1000
//          d_m      = diameterMM / 1000
//          massX2   = 2 * m_kg
//          k_bc     = (m_kg * 0.0014223) / (d_m^2 * BC)
//          area     = d_m^2 * (pi/4)
//          slowdown = area * 1.2
//
//        every step, with dt = 0.01 s:
//          |v|   = length(v)
//          Cd    = table[|v|]
//          a     = gravity + (v/|v|) * ( -Cd * k_bc * slowdown * |v|^2 / massX2 )
//          p    += v * dt + 0.5 * a * dt^2
//          v    += a * dt
//
//    The mass and the diameter CANCEL: k_bc * slowdown / massX2 is
//    0.0014223 * (pi/4) * 1.2 / (2 * BC), so the drag depends on the round's
//    ballistic coefficient and nothing else. The air density is not a
//    separate constant either -- it is folded into the 0.0014223 the game uses
//    to convert a G1 coefficient.
//
//    The update is the exact solution for a constant acceleration, so with the
//    drag switched off this integrator reproduces the closed-form projectile
//    solution exactly, and with it on it reproduces the game's own bullet path.
//
//  * The shot's launch velocity is `direction * speed`, where speed is
//    `Ammo.InitialSpeed * Weapon.get_SpeedFactor()`.
//
// The game's own trajectory BUILDER is not callable from here:
// EFT.Ballistics.BallisticsCalculator.FormTrajectory needs a live GameWorld and
// a pooled calculator. So the integration lives here, and every INPUT to it --
// the drag table, the ballistic coefficient, the speed, the gravity -- comes
// out of the running game.
//
// WHAT IS NOT HERE
// ----------------
// The fragmentation, the ricochet, the deviation cone and the wind. This is the
// trajectory of one bullet from the muzzle to the first thing it hits, and
// nothing else.

#include <cmath>
#include <cstddef>

namespace ballistics {

// A three-component vector, and nothing else.
//
// Deliberately NOT unity::vector3: unity.h includes <Windows.h>, which would
// make this header Windows-only and put the solver out of reach of the
// portable harness case that checks the maths. The aimbot converts at the
// boundary -- three lines, in the one place that needs it.
struct vec3 {
    float x = 0.f;
    float y = 0.f;
    float z = 0.f;
};

inline vec3 add(const vec3& a, const vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline vec3 sub(const vec3& a, const vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline vec3 scale(const vec3& a, const float k) { return {a.x * k, a.y * k, a.z * k}; }
inline float length(const vec3& a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }

// One row of the drag table: the Mach number it stands for, and the drag
// coefficient there.
//
// The layout is the GAME's: EFT.Ballistics.BallisticCoefficientValues is
// {float mach; float ballist;}, and the table is read as an array of these,
// so the two have to be the same size and the same order.
struct drag_row {
    float mach;
    float cd;
};

static_assert(sizeof(drag_row) == 8,
              "drag_row must match the game's BallisticCoefficientValues exactly: "
              "the table is read as an array of these");

// The speed of sound at sea level, m/s. The game divides the velocity by this
// to get the Mach number (Shot.CalculateG1DragCoefficient).
inline constexpr float kSpeedOfSound = 343.0f;

// The table's index step in Mach. The game's lookup is
// (velocity / 343) / 0.05, truncated to an int.
inline constexpr float kMachStep = 0.05f;

// The game's integration step, seconds. TrajectoryCalculator.NextForPlayer
// uses 0.01 -- read out of the game's own code.
inline constexpr float kStepSeconds = 0.01f;

// The drag constant, from the game's own code.
//
// The game builds the drag acceleration as
//     Cd * (m_kg * 0.0014223) / (d_m^2 * BC) * (d_m^2 * (pi/4) * 1.2) * v^2
//         / (2 * m_kg)
// and the mass and the diameter cancel, leaving
//     Cd * 0.0014223 * (pi/4) * 1.2 / (2 * BC) * v^2
// which is what this constant is. It carries the air density (folded into
// 0.0014223, the G1 coefficient conversion) and the game's 1.2 slowdown
// factor.
inline constexpr float kDragPerBc = 0.0014223f * (3.14159265f / 4.0f) * 1.2f / 2.0f;

// The solve's stopping rule, in radians: the impact point is accepted once it
// is this close to the target, measured as an ANGLE at the target's range.
//
// It is an angle because the answer is a direction. An absolute height
// tolerance makes the direction's accuracy depend on the range -- 5 mm of
// height is 1e-4 rad at 50 m and 1.7e-5 rad at 300 m -- so a tolerance
// checked at one range says nothing about another.
inline constexpr float kAngleTolerance = 1e-5f;

// How far the launch angle may be pushed from the horizontal, in radians.
// A safety net for a correction that has gone wrong, NOT the fix for a
// target below the muzzle: a shot at such a target is fired downwards, and
// the drag correction only makes that steeper.
inline constexpr float kMaxDownwardAngle = 1.2217305f;  // 70 degrees
inline constexpr float kMaxUpwardAngle = 1.2217305f;    // 70 degrees

// A drag table: the game's own, read out of Shot.G1 at runtime.
//
// The rows are the game's List<BallisticCoefficientValues> IN THE GAME'S OWN
// ORDER, and each row carries the mach value the game stores beside the
// coefficient -- which is what makes the lookup below reproducible without
// knowing anything about the table's contents.
class drag_table {
public:
    drag_table() = default;

    // `rows` must have `count` real rows PLUS one zeroed row after them: the
    // game reads G1[Count] at the top of the table (see coefficient()), and
    // that slot is a zeroed spare in the game's List.
    drag_table(const drag_row* rows, const size_t count) : rows_(rows), count_(count) {}

    bool empty() const { return rows_ == nullptr || count_ == 0; }

    // The game's lookup, exactly.
    //
    // EFT.Ballistics.Shot.CalculateG1DragCoefficient, read out of the game's
    // own ISIL (build 125048146, Shot.txt; the line numbers are the ISIL's own):
    //
    //     i = (int)((v/343)/0.05)                ; 31, 32, 33 + cvttss2si
    //     if (i <= 0)         -> Last().ballist  ; 47
    //     if (i-1 >= Count)   -> Last().ballist  ; 131
    //     if (i   >= Count)   -> Last().ballist  ; 173
    //     mach_lo = G1[i].mach   * 343            ; 161
    //     mach_hi = G1[i+1].mach * 343            ; 245
    //     t  = (v - mach_lo) / (mach_hi - mach_lo); 246, 248, 251
    //     Cd = G1[i].ballist + (G1[i+1].ballist - G1[i].ballist) * t  ; 250, 252, 253
    //
    // It INTERPOLATES between the rows. The first version of this stepped to
    // row i and stopped, and the table has a steep transonic rise -- Cd 0.44 at
    // mach 0.98 and 0.66 at mach 1.40 -- so the step put the bullet 14.6 cm
    // low at 400 m and 54.7 cm low at 500 m, and the flight time drifted with
    // it, which is what the aimbot's lead uses.
    //
    // The two remaining differences from a naive reading are reproduced on
    // purpose: at i <= 0 the game returns the LAST row (a bullet that has
    // decayed below 17.15 m/s), not the first; and at i == Count-1 the game
    // reads G1[Count], which is a zeroed spare slot, and interpolates towards
    // it. The zeroed row after the real ones is what makes that happen.
    float coefficient(const float velocity) const {
        if (empty()) return 0.f;
        const float mach = velocity / kSpeedOfSound;
        // cvttss2si: truncation towards zero, which for a positive velocity is
        // a floor.
        const int i = static_cast<int>(mach / kMachStep);
        if (i <= 0) return rows_[count_ - 1].cd;                     // Last()
        if (i - 1 >= static_cast<int>(count_)) return rows_[count_ - 1].cd;  // Last()
        if (i >= static_cast<int>(count_)) return rows_[count_ - 1].cd;      // Last()

        const float mach_lo = rows_[i].mach * kSpeedOfSound;
        const float mach_hi = rows_[i + 1].mach * kSpeedOfSound;
        const float t = (velocity - mach_lo) / (mach_hi - mach_lo);
        return rows_[i].cd + (rows_[i + 1].cd - rows_[i].cd) * t;
    }

private:
    const drag_row* rows_ = nullptr;
    size_t count_ = 0;
};

// The bullet's own numbers, in SI. Read off the Ammo item in the game.
//
// ONLY the ballistic coefficient is here, because it is the only one of the
// three that the drag law uses: the game's own acceleration is
//
//     Cd * (m_kg * 0.0014223) / (d_m^2 * BC) * (d_m^2 * (pi/4) * 1.2) * v^2
//         / (2 * m_kg)
//
// and the mass and the diameter cancel against each other. Reading them was
// on the aimbot's per-frame path -- twice per ammo source, up to three
// sources -- and produced a number nothing read.
struct bullet {
    float ballistic_coefficient = 0.f;  // Ammo.get_BallisticCoeficient()
    bool valid = false;
};

// HOW THE DRAG DECELERATES A ROUND.
//
//   a = k * Cd(v) * v^2
//
// The law is a PARAMETER and not a hard-wired bullet, because the integrator
// is not the bullet's: a grenade is a sphere with a constant drag
// coefficient and no G1 table, and it flies through the same physics. The
// bullet's law is the G1 one -- k is the game's own constant divided by the
// round's ballistic coefficient, and Cd(v) is the G1 table's value at the
// current Mach number.
//
// A law with k == 0 is the no-drag case, which is what a thrown grenade
// wants: the drag on a 0.3 kg sphere at 12 m/s is about 0.6 m/s^2, against
// 9.81 of gravity, so over a throw it moves the landing point by a few per
// cent -- and a few per cent is the honest answer for a diagnostic.
struct drag_law {
    float k = 0.f;                        // the constant, per unit of coefficient
    float coefficient = 0.f;              // a constant-coefficient law
    const drag_table* table = nullptr;     // ... or the G1 table

    float at(const float velocity) const {
        return table ? table->coefficient(velocity) : coefficient;
    }
};

// The bullet's law: the game's own constant over the round's BC, with the
// G1 table for the coefficient.
inline drag_law bullet_law(const bullet& round, const drag_table& table) {
    drag_law law;
    if (round.valid && round.ballistic_coefficient > 0.f) {
        law.k = kDragPerBc / round.ballistic_coefficient;
        law.table = &table;
    }
    return law;
}

// The no-drag law: a vacuum, which is what a thrown grenade is close enough
// to for a diagnostic.
inline drag_law vacuum_law() {
    return drag_law{};
}

// One integration: from `muzzle` along `direction` at `speed`, until the
// horizontal range `range_m` is covered. Reports the height there and the
// time it took.
struct flight {
    float height = 0.f;   // world Y where the path crosses the range
    float time = 0.f;     // seconds to the range
    bool reached = false; // false: fell short, or ran out of steps
};

// Integrate one trajectory.
//
// The update is the game's own: TrajectoryCalculator.NextForPlayer advances
// the position with the constant-acceleration form
//
//     p += v * dt + 0.5 * a * dt^2
//     v += a * dt
//
// with dt = 0.01 s and the acceleration evaluated at the start of the step.
// For a constant acceleration that update is EXACT, which is why the no-drag
// case reproduces the closed-form projectile solution to the last bit -- and
// with the drag on, it is the same path the game's own bullet takes.
inline flight integrate(const vec3& muzzle,
                        const vec3& direction,
                        const float speed,
                        const drag_law& law,
                        const float gravity,
                        const float range_m,
                        const float dt = kStepSeconds,
                        const int max_steps = 1200) {
    flight out;
    // NO GUARD ON THE LAW. A no-drag law (k == 0) is a legal law: the
    // integration is then a plain parabola, which is exactly what a thrown
    // grenade is close enough to for a diagnostic.
    if (range_m <= 0.f)
        return out;

    vec3 position = muzzle;
    vec3 velocity = scale(direction, speed);
    float t = 0.f;
    float prev_d2 = 0.f;
    float prev_height = muzzle.y;
    float prev_vy = velocity.y;

    for (int i = 0; i < max_steps; ++i) {
        const float v = length(velocity);
        vec3 acceleration{0.f, -gravity, 0.f};
        if (v > 1.f && law.k > 0.f) {
            // a_drag = -k * Cd * v^2, along -v/|v|.
            const float cd = law.at(v);
            if (cd > 0.f) {
                const float magnitude = law.k * cd * v * v;
                acceleration = sub(acceleration, scale(velocity, magnitude / v));
            }
        }
        // p += v * dt + 0.5 * a * dt^2
        position = add(position, add(scale(velocity, dt), scale(acceleration, 0.5f * dt * dt)));
        // v += a * dt
        velocity = add(velocity, scale(acceleration, dt));
        t += dt;

        const float dx = position.x - muzzle.x;
        const float dz = position.z - muzzle.z;
        const float d2 = dx * dx + dz * dz;
        if (d2 >= range_m * range_m) {
            // The crossing is resolved in TIME, and the height is EVALUATED at
            // that time -- not interpolated between the step's endpoints.
            //
            // WHY, and it is the whole close-range bug.
            //
            // The old code took the fraction of the step from d2 -- the
            // SQUARED horizontal distance -- and then interpolated the height
            // linearly between the step's endpoints. Both are wrong, and they
            // are wrong in a way that only shows up when the flight is short
            // enough to end inside one step.
            //
            // The horizontal distance is LINEAR in time, so the fraction of
            // the step that reaches the target is
            //
            //     (range - dist0) / (dist1 - dist0)
            //
            // and NOT (range^2 - dist0^2) / (dist1^2 - dist0^2), which is
            // the SQUARE of it. At 100 m the flight is many steps and the
            // fraction inside the crossing step is near 1, so the two agree
            // closely enough. At 1.5 m and 598 m/s the whole flight is 2.5 ms
            // and the step is 10 ms, so the true fraction is 0.25 and the
            // squared one is 0.0625 -- a factor of four.
            //
            // And the height cannot be interpolated between the endpoints
            // either: the height is v0*t + 0.5*a*t^2, and the linear part
            // (v0*t) is the dominant one for a shot that is nearly flat.
            // Interpolating the endpoints weights the QUADRATIC part by f
            // instead of f^2, so the gravity term is over-counted by 1/f --
            // twelve centimetres at f = 0.25.
            //
            // Measured, at 1.5 m and 598 m/s with the target 0.36 m below:
            // the integration used to report the bullet at 0.094 m below when
            // the target was 0.36 m below, and the solver -- believing the
            // bullet was 0.27 m HIGH -- corrected downwards by nine and a half
            // degrees, and then diverged: the shot went 31 degrees off the
            // line of sight. The 2026-10-21 raid log shows exactly that: at
            // 1.5 m the aim was 33 degrees steeper than the line of sight, at
            // 2.2 m six degrees higher, and at 4.6 m 1.2 degrees steeper --
            // and every shot past about 30 m was exact.
            //
            // So: the fraction in time, and the height evaluated at that
            // time. The step is still the game's own 0.01 s, and the cost is
            // unchanged.
            const float dist0 = std::sqrt(prev_d2);
            const float dist1 = std::sqrt(d2);
            const float span = dist1 - dist0;
            const float f = span > 0.f ? (range_m - dist0) / span : 0.f;
            const float tau = f * dt;   // the time into this step
            out.height = prev_height + prev_vy * tau
                         + 0.5f * acceleration.y * tau * tau;
            out.time = (t - dt) + tau;
            out.reached = true;
            return out;
        }
        prev_d2 = d2;
        prev_height = position.y;
        prev_vy = velocity.y;
    }
    return out;
}

// The launch elevation for a shot that hits a target at horizontal range
// `range_m` and height difference `dy`, with NO drag. The standard closed
// form: with launch speed u and gravity g, the low-arc solution is
//
//     tan(theta) = (u^2 - sqrt(u^4 - g (g D^2 + 2 h u^2))) / (g D)
//
// This is the STARTING POINT for the drag-aware solve, not the answer: drag
// makes the bullet fall further and fly longer, so the vacuum solution always
// aims low.
//
// The angle can be NEGATIVE, and that is not an error: a target below the
// muzzle is shot downward. The low-arc root crosses zero at
// dy = -g*R^2/(2*u^2) -- 1.6 cm below the muzzle at 50 m, 25 cm at 200 m --
// and every target below that line used to be reported unreachable, so the
// aimbot fell back to the flat aim point and the bullet took the FULL drop.
// A solution exists there; the solver simply has to be allowed to aim down.
//
// `reachable` is false only when there is no solution at all: the
// discriminant is negative, which happens when the target is so far above
// (or so far below) that even the high-arc solution cannot reach it.
inline bool vacuum_elevation(const float range_m,
                              const float dy,
                              const float speed,
                              const float gravity,
                              float& out_theta) {
    out_theta = 0.f;
    if (range_m <= 0.f || speed <= 0.f || gravity <= 0.f) return false;
    const float u2 = speed * speed;
    const float disc = u2 * u2 - gravity * (gravity * range_m * range_m + 2.0f * dy * u2);
    if (disc < 0.f) return false;   // out of range even with no drag
    const float root = std::sqrt(disc);
    const float tan_theta = (u2 - root) / (gravity * range_m);
    out_theta = std::atan(tan_theta);
    return true;
}

// The answer: where to point the shot, and how long it takes to get there.
struct solution {
    vec3 direction;           // the launch direction, unit length
    float flight_time = 0.f;   // seconds to the target's range
    bool valid = false;
};

// How fast the impact height moves with the launch angle, for the NO-DRAG
// trajectory.
//
// The vacuum's impact height at horizontal range R is
//
//     H(theta) = R tan(theta) - g R^2 (1 + tan^2 theta) / (2 u^2)
//
// and its derivative is
//
//     dH/dtheta = R sec^2(theta) (1 - g R tan(theta) / u^2)
//
// WHY THIS IS A FUNCTION AND NOT THE CONSTANT `range_m`
// ====================================================
//
// The correction step used to be `theta += -error / range_m`, which assumes
// dH/dTheta == range_m. That is the FLAT-shot value and it is only right at
// theta = 0. Measured (see the table in the commit message):
//
//     theta   dH/dTheta   the shipped step is
//      0 deg     100.0     1.00x too large
//     10 deg     103.1     1.03x too large
//     30 deg     133.2     1.33x too large
//     45 deg     199.7     2.00x too large
//     60 deg     399.1     3.99x too large
//
// A step that is 5x too large does not converge -- it overshoots and
// oscillates -- and the loop then returns a direction it never integrated.
// Measured on the shipped solver: at 30 m range and 60 m below the muzzle the
// impact missed by 5.6 m, and at 50 m / 100 m below by 2.3 m. The flat-shot
// cases were exact to the last bit, which is why this only showed up as "the
// aimbot is wrong when looking up or down".
//
// The derivative is a NEWTON step, and the drag makes the true sensitivity a
// little different again -- so the correction is a secant step on the real
// function once two points exist, and the vacuum derivative seeds the first
// one.
inline float vacuum_height_sensitivity(const float range_m,
                                       const float theta,
                                       const float speed,
                                       const float gravity) {
    const float tan_theta = std::tan(theta);
    const float sec2 = 1.0f + tan_theta * tan_theta;
    const float u2 = speed * speed;
    if (u2 <= 0.f) return range_m;
    return range_m * sec2 * (1.0f - (gravity * range_m * tan_theta) / u2);
}

// Solve for the launch direction that puts the bullet on `target`.
//
// `muzzle` is where the bullet leaves, `target` is the point it has to hit.
// The horizontal range is measured in the XZ plane and the elevation is solved
// in the vertical plane containing the muzzle-to-target line, so the answer is
// a direction in 3D, not an angle.
//
// The solve is: start from the no-drag closed form, integrate, and correct by
// the height error.
//
// The correction's SIZE is the part that was wrong. Raising the launch angle
// by d lifts the impact by d*dHeight/dTheta, and dHeight/dTheta is `range_m`
// only for a flat shot -- it is twice that at 45 degrees and four times that
// at 60 (see `vacuum_height_sensitivity`). A step that is 4x too large does
// not converge; it overshoots and oscillates. Measured on the shipped solver:
// the impact missed by 5.6 m at 30 m range and 60 m below the muzzle, and by
// 2.3 m at 50 m and 100 m below, while every flat shot was exact to the last
// bit. That is why it only ever showed up as "the aim is wrong when looking up
// or down".
//
// So the correction is a Newton step with the vacuum's own sensitivity, and
// then a secant step on the REAL function, which measures the sensitivity
// instead of assuming it. The number of integrations is unchanged.
//
// The answer is the flight that was INTEGRATED. The loop's last act is a
// correction, and a direction that was never integrated has no measured
// impact point and no flight time -- the shipped code returned one, and the
// flight time belonged to the PREVIOUS direction. The lead is computed from
// that time, so a shot at a steep angle was led by a time that belonged to a
// different shot.
//
// The launch angle may be NEGATIVE -- a target below the muzzle is shot
// downward. The correction is allowed to go below the horizontal too, and the
// only thing that stops it is the angle bound, which is a safety net rather
// than the fix: a clamp at zero would put the solver back where it started,
// reporting a solvable target as unreachable.
//
// The stopping rule is ANGULAR, not a height. The answer this function
// exists to produce is a direction, and an absolute height tolerance makes
// the direction's accuracy depend on the range: 5 mm of height is 1e-4 rad
// at 50 m and 1.7e-5 rad at 300 m. The rule below is "the impact point is
// within `kAngleTolerance` radians of the target", which is the same
// accuracy at every range.
inline solution solve(const vec3& muzzle,
                      const vec3& target,
                      const float speed,
                      const drag_law& law,
                      const float gravity,
                      const float dt = kStepSeconds,
                      const int max_steps = 1200,
                      const int max_corrections = 3) {
    solution out;
    if (speed <= 0.f || gravity <= 0.f) return out;

    const float dx = target.x - muzzle.x;
    const float dy = target.y - muzzle.y;
    const float dz = target.z - muzzle.z;
    const float range_m = std::sqrt(dx * dx + dz * dz);
    if (range_m <= 0.1f) return out;

    // THE REACH, BEFORE ANY INTEGRATION.
    //
    // The furthest a round can go is v^2/g -- the 45-degree optimum, and drag
    // only ever makes it shorter. A target beyond that cannot be reached by ANY
    // launch angle, so the honest answer is "unreachable" NOW, not after the
    // integration has spent its whole step budget discovering it.
    //
    // That is the difference between an O(1) answer and 1200 steps of
    // integration per candidate, per frame: the integration's budget is 12
    // seconds of simulated flight, and a target that the round cannot reach
    // walks all of it before it can say so. The check is conservative -- it
    // never rejects a target the round COULD reach, because drag is ignored
    // here and so the reach is an over-estimate.
    const float reach_m = speed * speed / gravity;
    if (range_m > reach_m) return out;

    // The horizontal bearing from the muzzle to the target.
    const float bearing = std::atan2(dz, dx);

    float theta = 0.f;
    if (!vacuum_elevation(range_m, dy, speed, gravity, theta)) return out;   // unreachable

    flight f;
    // The last TWO (theta, error) pairs, for the secant step.
    //
    // The correction is a NEWTON step on the vacuum's sensitivity (above),
    // and a SECANT step on the real function once two points exist -- the
    // drag moves the true sensitivity away from the vacuum's, and the secant
    // measures the real one instead of assuming it.
    float theta_prev = 0.f;
    float error_prev = 0.f;
    bool have_prev = false;
    // The direction the flight ACTUALLY came from. The loop's last act is a
    // correction, and the direction that correction produces has never been
    // integrated -- so the flight time and the direction would disagree.
    // These two are the same shot, and the shot is what the answer is.
    float theta_integrated = theta;
    float time_integrated = 0.f;

    for (int i = 0; i < max_corrections; ++i) {
        const float cos_theta = std::cos(theta);
        const float sin_theta = std::sin(theta);
        const vec3 dir{
            std::cos(bearing) * cos_theta,
            sin_theta,
            std::sin(bearing) * cos_theta};

        f = integrate(muzzle, dir, speed, law, gravity, range_m, dt, max_steps);
        if (!f.reached) return out;   // fell short: no solution to report

        const float error = f.height - target.y;
        // The angular stopping rule: the impact is within kAngleTolerance
        // radians of the target, which is what the direction needs.
        if (std::fabs(error) / range_m < kAngleTolerance) {
            theta_integrated = theta;
            time_integrated = f.time;
            break;
        }
        // The LAST correction would produce a direction that was never
        // integrated, so it is not taken: the answer stays the flight that
        // exists, and the direction and the time agree with each other.
        if (i + 1 == max_corrections) {
            theta_integrated = theta;
            time_integrated = f.time;
            break;
        }

        // The step. Newton first, with the vacuum's own sensitivity, then a
        // secant on the real function.
        float step = 0.f;
        if (have_prev) {
            const float dtheta = theta - theta_prev;
            const float derr = error - error_prev;
            // A secant needs two DISTINCT points; if the error did not move
            // the secant is undefined and the Newton step is the fallback.
            step = (std::fabs(derr) > 1e-9f)
                       ? (-error * dtheta / derr)
                       : (-error / vacuum_height_sensitivity(range_m, theta, speed, gravity));
        } else {
            const float sensitivity =
                vacuum_height_sensitivity(range_m, theta, speed, gravity);
            step = (std::fabs(sensitivity) > 1e-6f)
                       ? (-error / sensitivity)
                       : (-error / range_m);
        }

        theta_prev = theta;
        error_prev = error;
        have_prev = true;

        theta += step;
        // A safety net, not a clamp at the horizontal: the solver has to be
        // able to aim DOWN. Without drag, a shot at a target below the muzzle
        // is fired downwards, and the drag correction only makes that
        // steeper.
        if (theta < -kMaxDownwardAngle) theta = -kMaxDownwardAngle;
        if (theta > kMaxUpwardAngle) theta = kMaxUpwardAngle;
    }

    // The answer is the flight that was integrated, so the direction and the
    // time are the same shot. `f` is that flight, unless the loop never ran
    // (max_corrections == 0), in which case the vacuum answer stands.
    const float cos_theta = std::cos(theta_integrated);
    const float sin_theta = std::sin(theta_integrated);
    out.direction = vec3{
        std::cos(bearing) * cos_theta,
        sin_theta,
        std::sin(bearing) * cos_theta};
    out.flight_time = time_integrated;
    // The direction is the answer the caller writes straight into Shot.Init's
    // velocity (`_velocity = direction * speed`), so a NaN/Inf component is a
    // vanished bullet rather than a miss. Fail the solve instead of reporting
    // valid, so every caller's existing `if (sol.valid)` fallback keeps the
    // previous direction and a bad input can never produce a vanished shot.
    out.valid = std::isfinite(out.direction.x)
        && std::isfinite(out.direction.y)
        && std::isfinite(out.direction.z)
        && std::isfinite(out.flight_time);
    return out;
}

// What a shot ACTUALLY did, measured against the aim point it was given.
//
// "The shots miss at long range" is not something to argue with until a shot
// reports where it went. Every input the aimbot feeds the game is known
// (muzzle, direction, speed, BC) and both the impact point and the time of
// flight can be read back, so the miss decomposes into numbers rather than a
// feeling.
//
// The split that matters is between the two ways a shot can miss:
//
//   * `model_dy` -- our own flight, along the direction we HANDED the game,
//     does not arrive at the aim point's height. That is the solver or an
//     input being wrong: bad BC, a speed that is not the one we read, a
//     correction that did not converge.
//   * `impact_model_dy` -- the game's bullet did not follow our model. The
//     direction we chose is not the direction the bullet took: the game
//     applied its own dispersion after the hook returned, or gravity is not
//     what we think it is.
//
// A shot with a large `dy` and BOTH of those near zero was aimed correctly and
// went somewhere else. That is the dispersion cone, and it is the one cause
// that no amount of solver work fixes -- which is exactly why it has to be
// separable from the others before anything is tuned.
//
// `right` is (f.z, -f.x), the horizontal axis 90 degrees clockwise from the
// line of aim seen from above with +x east and +z north, so `dlat` is positive
// to the shooter's RIGHT when facing the aim point. The convention is asserted
// by check 8 of tools/harness/test_ballistics.cpp, because a signed number
// whose sign nobody checked reads backwards for a year.
struct impact_report {
    float aim_range_m = 0.f;      // horizontal muzzle -> aim point
    float range_m = 0.f;          // horizontal muzzle -> impact
    float dy = 0.f;               // impact.y - aim.y        (+ = the bullet went HIGH)
    float dlat = 0.f;             // impact - aim, along `right`
    float miss = 0.f;             // |impact - aim|
    float model_dy = 0.f;         // our flight at aim_range_m, height minus aim.y
    float model_tof = 0.f;        // ... and its time of flight
    float impact_model_dy = 0.f;  // impact.y - our flight's height at range_m
    bool aim_reached = false;
    bool impact_reached = false;
};

// `launch_direction` is the direction the shot was FIRED along -- the one the
// solver produced, not the line of sight. `impact` is where the bullet ended
// up, which is what the game reports and what this function is for.
inline impact_report describe_impact(const vec3& muzzle,
                                     const vec3& aim,
                                     const vec3& impact,
                                     const vec3& launch_direction,
                                     const float speed,
                                     const drag_law& law,
                                     const float gravity,
                                     const float dt = kStepSeconds,
                                     const int max_steps = 1200) {
    impact_report out;

    const float ax = aim.x - muzzle.x;
    const float az = aim.z - muzzle.z;
    out.aim_range_m = std::sqrt(ax * ax + az * az);

    const float ix = impact.x - muzzle.x;
    const float iz = impact.z - muzzle.z;
    out.range_m = std::sqrt(ix * ix + iz * iz);

    out.dy = impact.y - aim.y;
    out.miss = length(sub(impact, aim));

    // The line of aim in the horizontal plane. A shot taken almost straight up
    // or down has no such line -- the aim point is centimetres from the muzzle
    // and every offset there is noise -- so the launch direction's own
    // horizontal part stands in for it.
    float fx = ax;
    float fz = az;
    float flen = out.aim_range_m;
    if (flen <= 1e-3f) {
        fx = launch_direction.x;
        fz = launch_direction.z;
        flen = std::sqrt(fx * fx + fz * fz);
    }
    if (flen > 1e-6f) {
        fx /= flen;
        fz /= flen;
        out.dlat = (impact.x - aim.x) * fz - (impact.z - aim.z) * fx;
    }

    // Two integrations, because they answer two different questions: what our
    // model says the flight to the AIM should have done, and what it says the
    // flight to the IMPACT's range should have done. One shot, once, on
    // impact -- not a per-frame cost.
    const flight at_aim =
        integrate(muzzle, launch_direction, speed, law, gravity, out.aim_range_m, dt, max_steps);
    out.aim_reached = at_aim.reached;
    if (at_aim.reached) {
        out.model_dy = at_aim.height - aim.y;
        out.model_tof = at_aim.time;
    }

    const flight at_impact =
        integrate(muzzle, launch_direction, speed, law, gravity, out.range_m, dt, max_steps);
    out.impact_reached = at_impact.reached;
    if (at_impact.reached) out.impact_model_dy = impact.y - at_impact.height;

    return out;
}

} // namespace ballistics
