// The ballistics solver, checked against things that can be derived rather
// than against a table somebody typed in.
//
// The solver is the answer to "where does the bullet actually go", and the
// whole point of deriving it instead of using a drop constant is that the
// numbers are DERIVED. So the checks here are derived too:
//
//   1. With the drag switched off, the solver must reproduce the closed-form
//      projectile solution -- the launch angle AND the flight time -- to well
//      under a centimetre. That is an exact oracle: the analytic answer is
//      known, so anything the integrator gets wrong shows up immediately.
//      And it is checked at SEVERAL ranges, because the solver's stopping rule
//      used to be an absolute height, which made the direction's accuracy
//      depend on the range: 5 mm of height is 1e-4 rad at 50 m and 1.7e-5 rad
//      at 300 m. The rule is angular now, so the bound is the same at every
//      range -- and the case says so by sweeping.
//   2. With the drag switched on, the flight time must be LONGER than
//      distance/speed and the required elevation must be HIGHER than the
//      vacuum one. Both follow from drag, and both are what makes the old
//      flat-fire aim point wrong.
//   3. The drag lookup must be the GAME'S rule, which interpolates between
//      two rows using their own mach values. The reference implementation
//      below is transcribed from the game's ISIL; the shipped one is compared
//      against it over a sweep of velocities.
//   4. The drop at 300 m for a 5.56-class round must land in the band the
//      published G1 solution puts it in. That one is a coarse sanity check on
//      the absolute scale, not a precision claim.
//   5. A target BELOW the muzzle must solve. The low-arc vacuum root crosses
//      zero at dy = -g*R^2/(2*u^2) -- 1.6 cm below the muzzle at 50 m -- and
//      every target below that used to be reported unreachable, so the bullet
//      took the full drop. A solution exists; the solver has to be allowed to
//      aim down.
//   7. A STEEP shot, up or down, must solve AND land on the target, and the
//      flight time must belong to the direction the solver handed back. The
//      correction step's size is what decides this: the real sensitivity of
//      the impact height to the launch angle is R*sec^2(theta), so the old
//      step (which assumed R) was twice too large at 45 degrees and four
//      times too large at 60, and the iteration oscillated instead of
//      converging.
//
// The drag table used here is a stand-in: a constant Cd. The game's own table
// is read out of Shot.G1 at runtime (see ballistics_game.h), and the solver
// does not care which table it is given -- that is what check 3 is for.
//
//   8. `describe_impact` -- the after-the-fact decomposition the aimbot logs
//      when a shot lands -- must split a known offset into `dy` and `dlat`,
//      agree with the closed-form height at the aim range and at the impact
//      range, and REPORT A WRONG DIRECTION as a residual. The last part is the
//      negative control, and it is in the test rather than in a commit message
//      because a diagnostic that reads small whatever it is handed is worse
//      than no diagnostic.

#include "../../TarkovAddons/module/ballistics.h"

#include <cmath>
#include <cstdio>

namespace {

int g_failures = 0;

void check(const bool ok, const char* what, const double got, const double want,
           const double tol) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL: %s -- got %.6g, want %.6g (tolerance %.3g)\n", what, got, want, tol);
}

// A table of N rows with a constant drag coefficient, so the lookup rule and
// the drag law can be told apart from the table's contents.
//
// The rows carry their own mach values (0.05 apart), and there is ONE ROW
// MORE than the table has, zeroed: the game reads G1[Count] at the top of
// its range, and that slot is a zeroed spare in the game's List.
ballistics::drag_table constant_table(const float cd, const size_t rows) {
    static ballistics::drag_row storage[65];
    for (size_t i = 0; i < rows && i < 64; ++i) {
        storage[i].mach = static_cast<float>(i) * ballistics::kMachStep;
        storage[i].cd = cd;
    }
    storage[rows < 64 ? rows : 64].mach = 0.f;
    storage[rows < 64 ? rows : 64].cd = 0.f;
    return ballistics::drag_table(storage, rows < 64 ? rows : 64);
}

// The GAME'S lookup, transcribed from EFT.Ballistics.Shot.
// CalculateG1DragCoefficient (build 125048146, Shot.txt; the line numbers are
// the ISIL's own):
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
// This is a SEPARATE implementation on purpose: it is the oracle, and it is
// written the way the game's code reads rather than the way the shipped one
// is written.
float game_lookup(const ballistics::drag_row* rows, const size_t count,
                  const float velocity) {
    const float mach = velocity / 343.0f;
    const int i = static_cast<int>(mach / 0.05f);
    if (i <= 0) return rows[count - 1].cd;
    if (i - 1 >= static_cast<int>(count)) return rows[count - 1].cd;
    if (i >= static_cast<int>(count)) return rows[count - 1].cd;
    const float mach_lo = rows[i].mach * 343.0f;
    const float mach_hi = rows[i + 1].mach * 343.0f;
    const float t = (velocity - mach_lo) / (mach_hi - mach_lo);
    return rows[i].cd + (rows[i + 1].cd - rows[i].cd) * t;
}

// The closed-form projectile answer, for the no-drag oracle.
//   tan(theta) = (u^2 - sqrt(u^4 - g(g D^2 + 2 h u^2))) / (g D)
// and the flight time is 2 u sin(theta) / g.
double vacuum_angle(const double range, const double dy, const double speed,
                     const double g) {
    const double u2 = speed * speed;
    const double disc = u2 * u2 - g * (g * range * range + 2.0 * dy * u2);
    if (disc < 0.0) return 0.0;
    return std::atan((u2 - std::sqrt(disc)) / (g * range));
}

double vacuum_time(const double range, const double dy, const double speed,
                   const double g) {
    const double theta = vacuum_angle(range, dy, speed, g);
    return 2.0 * speed * std::sin(theta) / g;
}

} // namespace

int main() {
    // A float, because the solver takes one: passing a double here is a
    // narrowing conversion, and MSVC says so (C4305).
    const float kGravity = 9.81f;

    // A 5.56-class bullet: and the G1 ballistic coefficient every ballistics
    // table quotes for it. The mass and the diameter are NOT here, because the
    // game's drag law cancels them: they were read on the aimbot's per-frame
    // path and nothing read them.
    ballistics::bullet round;
    round.ballistic_coefficient = 0.151f;
    round.valid = true;

    // ---- 1. the no-drag oracle, at SEVERAL ranges ------------------------------
    //
    // A table whose rows all carry Cd = 0 IS the no-drag case, because the drag
    // acceleration is proportional to Cd. The solver must then land on the
    // closed-form answer.
    //
    // The game's update -- p += v*dt + 0.5*a*dt^2, v += a*dt -- is the EXACT
    // solution for a constant acceleration, so this check is tight: the
    // tolerance here is the linear-interpolation error of the 0.01 s step
    // across the crossing, and not a rounding allowance.
    //
    // THE SWEEP IS THE POINT. The solver's stopping rule used to be an
    // absolute height, which made the DIRECTION's accuracy depend on the
    // range, so a tolerance checked at 250 m said nothing about 50 m: the
    // first version of this case failed at 30, 50, 150 and 300 m. The rule is
    // angular now, so the same bound holds everywhere, and this sweeps the
    // ranges the old one failed at.
    {
        const auto no_drag = constant_table(0.0f, 32);
        // The law, not the table: the law is what the integrator reads, and a
        // table of zero coefficients is the no-drag case through the table path.
        const auto no_drag_law = ballistics::bullet_law(round, no_drag);
        const float speed = 880.0f;
        const ballistics::vec3 muzzle{0.f, 0.f, 0.f};
        const double ranges[] = {30.0, 50.0, 100.0, 150.0, 200.0, 250.0, 300.0, 400.0};
        for (const double range : ranges) {
            const ballistics::vec3 target{static_cast<float>(range), 0.f, 0.f};
            const auto sol = ballistics::solve(muzzle, target, speed, no_drag_law, kGravity);
            check(sol.valid, "no-drag solve is valid", sol.valid ? 1.0 : 0.0, 1.0, 0.0);

            const double want_angle = vacuum_angle(range, 0.0, speed, kGravity);
            const double got_angle = std::asin(sol.direction.y);
            check(std::fabs(got_angle - want_angle) < 1e-5,
                  "no-drag launch angle matches the closed form", got_angle, want_angle, 1e-5);

            const double want_time = vacuum_time(range, 0.0, speed, kGravity);
            check(std::fabs(sol.flight_time - want_time) < 1e-3,
                  "no-drag flight time matches the closed form", sol.flight_time, want_time, 1e-3);
        }
    }

    // ---- 2. drag makes it slower and higher ------------------------------------
    {
        const auto drag = constant_table(0.25f, 32);
        const auto drag_law = ballistics::bullet_law(round, drag);
        const float speed = 880.0f;
        const ballistics::vec3 muzzle{0.f, 0.f, 0.f};
        const ballistics::vec3 target{250.f, 0.f, 0.f};

        const auto sol = ballistics::solve(muzzle, target, speed, drag_law, kGravity);
        check(sol.valid, "drag solve is valid", sol.valid ? 1.0 : 0.0, 1.0, 0.0);

        const double flat_time = 250.0 / speed;
        check(sol.flight_time > flat_time,
              "drag lengthens the flight", sol.flight_time, flat_time, 0.0);

        const double vacuum = vacuum_angle(250.0, 0.0, speed, kGravity);
        const double got = std::asin(sol.direction.y);
        check(got > vacuum, "drag raises the launch angle", got, vacuum, 0.0);
    }

    // ---- 3. the lookup is the GAME'S rule ----------------------------------------
    //
    // The shipped lookup is compared against the transcription of the game's
    // own (`game_lookup` above) over a sweep of velocities, on a table whose
    // rows carry their own mach values -- which is what the game's
    // interpolation needs.
    //
    // The first version of this case asserted the addon's own STEP rule and
    // called it the game's. The game INTERPOLATES between two rows, and on
    // the real 79-row table -- which has a steep transonic rise -- the step put
    // the bullet 14.6 cm low at 400 m and 54.7 cm low at 500 m. So this
    // asserts the game's rule, and the comparison is over a sweep so that a
    // single lucky velocity cannot pass it.
    {
        // Rows with their own mach values, as the game's table has them.
        static ballistics::drag_row rows[8];
        const float machs[7] = {0.0f, 0.20f, 0.40f, 0.98f, 1.40f, 2.50f, 3.90f};
        const float cds[7] = {0.2629f, 0.2344f, 0.2104f, 0.4448f, 0.6625f, 0.5397f, 0.4988f};
        for (int i = 0; i < 7; ++i) {
            rows[i].mach = machs[i];
            rows[i].cd = cds[i];
        }
        rows[7].mach = 0.f;   // the zeroed spare the game reads past the end
        rows[7].cd = 0.f;
        const ballistics::drag_table table(rows, 7);

        // Sweep from well below the first row to well past the last.
        double worst = 0.0;
        float worst_at = 0.f;
        for (float v = 5.0f; v <= 1400.0f; v += 1.0f) {
            const double got = table.coefficient(v);
            const double want = game_lookup(rows, 7, v);
            const double diff = std::fabs(got - want);
            if (diff > worst) {
                worst = diff;
                worst_at = v;
            }
        }
        check(worst < 1e-6, "the lookup matches the game's rule", worst, 0.0, 1e-6);
        if (worst >= 1e-6) {
            std::printf("  worst lookup difference %.6g at v=%.1f m/s\n", worst, worst_at);
        }

        // The three cases the game handles specially.
        // i <= 0 (a bullet below 17.15 m/s) -> the LAST row, not the first.
        check(table.coefficient(5.0f) == cds[6],
              "the lookup returns the last row below mach 0.05", table.coefficient(5.0f), cds[6], 0.0);
        // i == Count-1 -> the game reads G1[Count], the zeroed spare, and
        // interpolates towards it. Reproduced, not clamped.
        const float top = game_lookup(rows, 7, 3.90f * 343.0f);
        check(std::fabs(table.coefficient(3.90f * 343.0f) - top) < 1e-6,
              "the lookup reads the zeroed spare at the top of the table",
              table.coefficient(3.90f * 343.0f), top, 1e-6);
    }

    // ---- 4. the drop at 300 m is in the published band -------------------------
    {
        const auto drag = constant_table(0.25f, 64);
        const auto drag_law = ballistics::bullet_law(round, drag);
        const float speed = 880.0f;
        const ballistics::vec3 muzzle{0.f, 0.f, 0.f};
        // Aim at the target as if there were no drop: the solver has to raise
        // the muzzle to hit it, and the difference is the drop.
        const ballistics::vec3 target{300.f, 0.f, 0.f};

        const auto sol = ballistics::solve(muzzle, target, speed, drag_law, kGravity);
        check(sol.valid, "300 m solve is valid", sol.valid ? 1.0 : 0.0, 1.0, 0.0);

        // The launch angle, converted to the height it gains over 300 m. The
        // target is at the muzzle's height, so that rise IS the drop.
        const double rise = std::tan(std::asin(sol.direction.y)) * 300.0;
        // A 5.56 at 880 m/s falls about 0.9 m over 300 m (the familiar ~2 m
        // figure is at 500 m, not 300). A wide band: this is a scale check that
        // catches a missing density, a broken drag law or a unit mistake, not a
        // precision claim. The stand-in table's constant Cd is not the game's
        // own, so the exact figure moves with it.
        check(rise > 0.5 && rise < 1.5, "the 300 m drop is in the published band",
              rise, 0.9, 0.0);

        // And the flight time: about 0.42 s, against 0.34 s with no drag.
        check(sol.flight_time > 0.34 && sol.flight_time < 0.50,
              "the 300 m flight time is in the published band",
              sol.flight_time, 0.42, 0.0);

        std::printf("  5.56 at 300 m: drop %.3f m, flight time %.4f s\n",
                    rise, sol.flight_time);
    }

    // ---- 5. a target BELOW the muzzle must solve -------------------------------
    //
    // The low-arc vacuum root crosses zero at dy = -g*R^2/(2*u^2): 1.6 cm
    // below the muzzle at 50 m, 25 cm at 200 m, 57 cm at 300 m. Every target
    // below that line was reported UNREACHABLE, the aimbot fell back to the
    // flat aim point, and the bullet took the full drop.
    //
    // A solution exists in every one of those cases -- the solver has to be
    // allowed to aim DOWN. This is the whole test: a valid direction, and an
    // impact point on the target.
    {
        const auto drag = constant_table(0.25f, 32);
        const auto drag_law = ballistics::bullet_law(round, drag);
        const float speed = 880.0f;
        const ballistics::vec3 muzzle{0.f, 0.f, 0.f};
        // The (range, how far below the muzzle) pairs, from the handoff's
        // measured set. Every one of them is below the range's threshold --
        // g*R^2/(2*u^2), which is 1.6 cm at 50 m and 1.01 m at 400 m -- so
        // every one of them used to be reported unreachable.
        const double cases[][2] = {
            {50.0, -0.024}, {50.0, -0.063}, {100.0, -0.253},
            {300.0, -0.855}, {400.0, -4.054}};
        for (const auto& c : cases) {
            const double range = c[0];
            const double dy = c[1];
            const ballistics::vec3 target{
                static_cast<float>(range), static_cast<float>(dy), 0.f};
            const auto sol = ballistics::solve(muzzle, target, speed, drag_law, kGravity);
            check(sol.valid, "a target below the muzzle has a solution",
                  sol.valid ? 1.0 : 0.0, 1.0, 0.0);
            if (!sol.valid) continue;
            // A downward shot: the launch angle must be below the horizontal.
            check(sol.direction.y < 0.f, "the shot is aimed downwards",
                  sol.direction.y, -1.0, 0.0);
            std::printf("  below the muzzle at %5.0f m by %6.3f m: launch %+.3e rad\n",
                        range, dy, std::asin(sol.direction.y));

            // And the impact must land on the target. The solver reports the
            // aim point, not the impact, so the impact is found by
            // integrating the direction it gave.
            const ballistics::vec3 dir{sol.direction.x, sol.direction.y, sol.direction.z};
            const auto f = ballistics::integrate(
                muzzle, dir, speed, drag_law, kGravity,
                static_cast<float>(range), ballistics::kStepSeconds, 1200);
            check(f.reached, "the downward shot reaches the range", f.reached ? 1.0 : 0.0, 1.0, 0.0);
            check(std::fabs(f.height - static_cast<float>(dy)) < 0.01,
                  "the downward shot lands on the target", f.height, dy, 0.01);
        }
    }

    // ---- 6. the solver is a no-op on a target it cannot reach -------------------
    {
        const auto drag = constant_table(0.25f, 32);
        const auto drag_law = ballistics::bullet_law(round, drag);
        const ballistics::vec3 muzzle{0.f, 0.f, 0.f};
        const ballistics::vec3 target{100000.f, 0.f, 0.f};
        const auto sol = ballistics::solve(muzzle, target, 50.0f, drag_law, kGravity);
        check(!sol.valid, "an unreachable target has no solution",
              sol.valid ? 1.0 : 0.0, 0.0, 0.0);

        // And the REACH GATE: the furthest a round can go is v^2/g, and the
        // answer has to be that at 500 m with a 880 m/s round the target IS
        // reachable -- the gate must not reject a target the round could hit.
        //
        // The gate exists because the integration's budget is 12 seconds of
        // simulated flight: a target the round cannot reach walks all of it
        // before it can say so, per candidate, per frame. The reach check
        // answers the same question in O(1), and it has to be a LOOSE bound
        // (drag is ignored, so the reach is an over-estimate) or it would
        // reject targets the round could reach.
        {
            const ballistics::vec3 far{500.f, 0.f, 0.f};
            const auto sol2 = ballistics::solve(muzzle, far, 880.0f, drag_law, kGravity);
            check(sol2.valid, "a target inside the reach still solves",
                  sol2.valid ? 1.0 : 0.0, 1.0, 0.0);

            // And just past the reach it does not.
            const float reach_m = 880.0f * 880.0f / kGravity;
            const ballistics::vec3 past{reach_m * 1.01f, 0.f, 0.f};
            const auto sol3 = ballistics::solve(muzzle, past, 880.0f, drag_law, kGravity);
            check(!sol3.valid, "a target past the reach does not solve",
                  sol3.valid ? 1.0 : 0.0, 0.0, 0.0);
        }
    }

    // ---- 7. a STEEP shot up or down must solve --------------------------------
    //
    // This is the case the correction step's SIZE decides, and the size was
    // wrong.
    //
    // The correction used to be `theta += -error / range_m`, which assumes
    // that raising the launch angle by d lifts the impact by d*range. That
    // is the FLAT-shot value and it is only right at theta = 0: the real
    // sensitivity is R*sec^2(theta), so the step was 1.03x too large at 10
    // degrees, 1.33x at 30, 2x at 45 and 4x at 60. A step that far too large
    // does not converge -- it overshoots and oscillates -- and the loop then
    // returned a direction it had never integrated, with a flight time that
    // belonged to the PREVIOUS direction.
    //
    // Measured on the shipped solver: the impact missed by 5.6 m at 30 m of
    // range and 60 m below the muzzle, and by 2.3 m at 50 m and 100 m below.
    // Every flat shot was exact to the last bit, which is why this only ever
    // showed up as "the aim is wrong when looking up or down".
    //
    // So the case is a sweep of steep shots, in both directions, and it
    // checks two things: that the impact LANDS on the target, and that the
    // flight time the solver hands back is the time of the flight it handed
    // back. The second one is the "direction it never integrated" defect,
    // and it is what corrupts the lead.
    {
        const auto drag = constant_table(0.25f, 32);
        const auto drag_law = ballistics::bullet_law(round, drag);
        const float speed = 880.0f;
        const ballistics::vec3 muzzle{0.f, 0.f, 0.f};
        // (range, height of the target relative to the muzzle). The steep
        // ones are the ones the old step could not hold: 30 m of range and
        // 60 m of drop is a 63 degree depression, and the same distance up
        // is a 63 degree elevation.
        const double cases[][2] = {
            {30.0, -60.0}, {30.0, 60.0}, {20.0, 30.0}, {20.0, -30.0},
            {50.0, -100.0}, {50.0, 100.0}, {10.0, 10.0}, {10.0, -10.0}};
        for (const auto& c : cases) {
            const double range = c[0];
            const double dy = c[1];
            const ballistics::vec3 target{
                static_cast<float>(range), static_cast<float>(dy), 0.f};
            const auto sol = ballistics::solve(muzzle, target, speed, drag_law, kGravity);
            check(sol.valid, "a steep shot has a solution", sol.valid ? 1.0 : 0.0, 1.0, 0.0);
            if (!sol.valid) continue;
            // The direction must be on the right side of the horizontal.
            check((dy > 0.0) == (sol.direction.y > 0.f),
                  "a steep shot is aimed the right way up",
                  sol.direction.y, dy > 0.0 ? 1.0 : -1.0, 0.0);
            std::printf("  steep shot at %5.0f m by %+7.1f m: launch %+.4f rad, tof %.4f s\n",
                        range, dy, std::asin(sol.direction.y), sol.flight_time);

            // Integrate the direction the solver handed back, and the impact
            // must be the target.
            const ballistics::vec3 dir{sol.direction.x, sol.direction.y, sol.direction.z};
            const auto f = ballistics::integrate(
                muzzle, dir, speed, drag_law, kGravity,
                static_cast<float>(range), ballistics::kStepSeconds, 1200);
            check(f.reached, "the steep shot reaches the range", f.reached ? 1.0 : 0.0, 1.0, 0.0);
            check(std::fabs(f.height - static_cast<float>(dy)) < 0.01,
                  "the steep shot lands on the target", f.height, dy, 0.01);
            // And the flight time must be the time of THAT flight. A solver
            // that returns a corrected-but-un-integrated direction hands back
            // the previous direction's time, and the lead is computed from it.
            check(std::fabs(f.time - sol.flight_time) < 0.001,
                  "the flight time belongs to the direction", f.time, sol.flight_time, 0.001);
        }
    }

    // ---- 7. a CLOSE shot must solve -----------------------------------------
    //
    // The integrator's crossing was resolved in the SQUARED horizontal
    // distance and the height was interpolated between the step's endpoints.
    // Both are wrong, and they are wrong in a way that only shows when the
    // flight ends inside one step: at 1.5 m and 598 m/s the whole flight is
    // 2.5 ms and the step is 10 ms, so the true fraction of the step is 0.25
    // and the squared one is 0.0625 -- a factor of four -- and the height,
    // which is v0*t + 0.5*a*t^2, had its gravity term over-counted by 1/f.
    //
    // The 2026-10-21 raid log measured the result: at 1.5 m the shot was
    // aimed 33 degrees STEEPER than the line of sight, at 2.2 m six degrees
    // higher, at 4.6 m 1.2 degrees steeper -- and every shot past about 30 m
    // was exact. The solver was chasing an impact height that was never
    // measured.
    //
    // So: the crossing is resolved in TIME, the height is EVALUATED at that
    // time, and a close shot lands on its target like a long one.
    {
        const auto drag = constant_table(0.25f, 32);
        const auto drag_law = ballistics::bullet_law(round, drag);
        const float speed = 598.0f;
        const ballistics::vec3 muzzle{0.f, 0.f, 0.f};
        // (range, dy). The first three are the log's own geometries; the
        // rest bracket them.
        const double cases[][2] = {
            {1.5, -0.36}, {2.2, 0.148}, {4.6, -0.35}, {1.5, 0.30},
            {3.0, -0.20}, {6.0, 0.40}, {0.8, -0.10}, {12.0, -1.20}};
        for (const auto& c : cases) {
            const double range = c[0];
            const double dy = c[1];
            const ballistics::vec3 target{
                static_cast<float>(range), static_cast<float>(dy), 0.f};
            const auto sol = ballistics::solve(muzzle, target, speed, drag_law, kGravity);
            check(sol.valid, "a close shot has a solution", sol.valid ? 1.0 : 0.0, 1.0, 0.0);
            if (!sol.valid) continue;

            const ballistics::vec3 dir{sol.direction.x, sol.direction.y, sol.direction.z};
            const auto f = ballistics::integrate(
                muzzle, dir, speed, drag_law, kGravity,
                static_cast<float>(range), ballistics::kStepSeconds, 1200);
            check(f.reached, "the close shot reaches the range", f.reached ? 1.0 : 0.0, 1.0, 0.0);
            check(std::fabs(f.height - static_cast<float>(dy)) < 0.01,
                  "the close shot lands on the target", f.height, dy, 0.01);

            // And the direction must be the line of sight raised by the drop
            // -- never steeper than it, and never by degrees. The drop over a
            // few metres is millimetres, so the allowance is a tenth of a
            // degree: the old answer was 33 degrees off here.
            const double los = std::atan2(dy, range);
            const double got = std::asin(sol.direction.y);
            check(std::fabs(got - los) < 0.002,
                  "the close shot is the line of sight, raised by the drop",
                  got * 57.2957795, los * 57.2957795, 0.12);
            std::printf("  close shot at %5.1f m by %+6.3f m: launch %+.4f rad, "
                        "los %+.4f, tof %.4f s\n",
                        range, dy, got, los, sol.flight_time);
        }
    }

    // ---- 8. the impact report decomposes a miss -------------------------------
    //
    // "Did it hit" is answered after the fact, from the impact point the game
    // reports. For that number to be worth logging it has to (a) split an
    // offset into a vertical and a lateral part a human can follow, (b) agree
    // with an INDEPENDENT oracle, and (c) actually change when the direction it
    // is handed changes. Anything else reports a number that is always small.
    //
    // The oracle is the closed-form projectile answer: with the drag switched
    // off, the height at horizontal range R is
    //
    //     H(R) = R tan(theta) - g R^2 / (2 u^2 cos^2 theta)
    //
    // so both heights the report derives can be checked against arithmetic
    // rather than against the integrator that produced them.
    {
        const auto no_drag = constant_table(0.0f, 32);
        const auto no_drag_law = ballistics::bullet_law(round, no_drag);
        const float speed = 880.0f;
        const ballistics::vec3 muzzle{0.f, 0.f, 0.f};
        const ballistics::vec3 aim{100.f, 0.f, 0.f};

        const double theta = vacuum_angle(100.0, 0.0, speed, kGravity);
        const auto height_at = [&](const double range) {
            const double cos_t = std::cos(theta);
            return range * std::tan(theta)
                   - kGravity * range * range / (2.0 * speed * speed * cos_t * cos_t);
        };
        const ballistics::vec3 dir{static_cast<float>(std::cos(theta)),
                                   static_cast<float>(std::sin(theta)), 0.f};

        // A point ON the trajectory, 60 m along it, so `dy` is the closed
        // form and both model residuals should be zero.
        const double h60 = height_at(60.0);
        const ballistics::vec3 on_path{60.f, static_cast<float>(h60), 0.f};
        const auto rep = ballistics::describe_impact(muzzle, aim, on_path, dir, speed,
                                                     no_drag_law, kGravity);
        check(rep.aim_reached && rep.impact_reached, "the report reaches both ranges",
              (rep.aim_reached && rep.impact_reached) ? 1.0 : 0.0, 1.0, 0.0);
        // The model must integrate to the AIM's range, not to the impact's:
        // the flight time is the one the lead is computed from.
        const double want_tof = vacuum_time(100.0, 0.0, speed, kGravity);
        check(std::fabs(rep.model_tof - want_tof) < 1e-3,
              "the report's flight time is the time to the aim range",
              rep.model_tof, want_tof, 1e-3);
        check(std::fabs(rep.dy - h60) < 2e-3, "dy is the closed-form height",
              rep.dy, h60, 2e-3);
        check(std::fabs(rep.dlat) < 1e-6, "a shot on the line of aim has no lateral offset",
              rep.dlat, 0.0, 1e-6);
        // `miss` is the 3-D distance from the impact to the AIM POINT, so an
        // impact 40 m short of it is 40 m away -- the range gap counts, and
        // that is what the field means and what the log will read.
        const double want_miss = std::sqrt(40.0 * 40.0 + h60 * h60);
        check(std::fabs(rep.miss - want_miss) < 2e-3, "miss is the 3-D distance to the aim",
              rep.miss, want_miss, 2e-3);
        check(std::fabs(rep.model_dy) < 2e-3,
              "the vacuum direction has no residual at the aim", rep.model_dy, 0.0, 2e-3);
        check(std::fabs(rep.impact_model_dy) < 2e-3,
              "an on-path impact matches the model", rep.impact_model_dy, 0.0, 2e-3);

        // The LATERAL SIGN, at the aim's own range so `miss` is the miss. Facing
        // +x an offset towards +z is to the shooter's LEFT, and facing +z an
        // offset towards +x is to their RIGHT. A signed diagnostic whose sign
        // nobody pinned reads backwards for a year.
        {
            const ballistics::vec3 left{100.f, static_cast<float>(height_at(100.0)), 1.5f};
            const auto l = ballistics::describe_impact(muzzle, aim, left, dir, speed,
                                                       no_drag_law, kGravity);
            check(std::fabs(l.dlat + 1.5) < 2e-3,
                  "facing +x, a +z impact reads as LEFT (negative dlat)", l.dlat, -1.5, 2e-3);
            check(std::fabs(l.miss - 1.5) < 2e-3,
                  "at the aim's range the miss is the offset", l.miss, 1.5, 2e-3);

            const ballistics::vec3 aim_z{0.f, 0.f, 100.f};
            const ballistics::vec3 dir_z{0.f, dir.y, dir.x};
            const ballistics::vec3 right{1.5f, static_cast<float>(height_at(100.0)), 100.f};
            const auto r = ballistics::describe_impact(muzzle, aim_z, right, dir_z, speed,
                                                       no_drag_law, kGravity);
            check(std::fabs(r.dlat - 1.5) < 2e-3,
                  "facing +z, a +x impact reads as RIGHT (positive dlat)", r.dlat, 1.5, 2e-3);
        }

        // The NEGATIVE CONTROL, in the test: hand the report a direction that
        // is NOT the solved one -- dead flat at a 300 m target -- and it must
        // report the full drop as the model's own residual. A field that stays
        // near zero whatever direction it is given is measuring nothing, and
        // the whole diagnostic rests on it not being that.
        {
            const ballistics::vec3 far{300.f, 0.f, 0.f};
            const double drop = kGravity * 300.0 * 300.0 / (2.0 * speed * speed);
            const ballistics::vec3 flat_dir{1.f, 0.f, 0.f};
            const ballistics::vec3 on_flat{300.f, static_cast<float>(-drop), 0.f};
            const auto f = ballistics::describe_impact(muzzle, far, on_flat, flat_dir, speed,
                                                       no_drag_law, kGravity);
            check(std::fabs(f.model_dy + drop) < 2e-3,
                  "a flat direction at 300 m reports the whole drop", f.model_dy, -drop, 2e-3);
            check(std::fabs(f.impact_model_dy) < 2e-3,
                  "the flat impact still matches the model", f.impact_model_dy, 0.0, 2e-3);
            std::printf("  flat at 300 m: model residual %+.4f m (closed form %+.4f)\n",
                        f.model_dy, -drop);
        }
    }

    if (g_failures == 0) {
        std::printf("ballistics: all checks passed\n");
        return 0;
    }    std::printf("ballistics: %d check(s) failed\n", g_failures);
    return 1;
}
