#pragma once
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>  // optics_lens_pipeline.h's environment probes
#include <format>
#include <functional>  // unity.h's std::function dependency
#include <initializer_list>
#include <mutex>
#include <string>
#include <string_view>
#include <Windows.h>
#include "../util/thread_local_store.h"

#include "../il2cpp/unity.h"
#include "../il2cpp/il2utils.h"
#include "../il2cpp/Il2CppObjectInstance.h"
#include "../external/imgui/imgui.h"
#include "../gui/menu/menu.h"
#include "game_state.h"
#include "game_structs.h"    // verified 48982 backing-field offsets (pure; no runtime deps)
#include "optics_lens_pipeline.h"
#include "../util/logger.h"
#include "../util/tracy_bridge.h"
#include "../util/debug_gate.h"

namespace eft_api {
    // Eye-path counterpart to optic_proj_stats(): how many points world_to_screen_fps()
    // had to refuse because it could not read a screen size. Exposed so a drain can read
    // it; the log line at the increment site also carries the running total, because a
    // count nobody prints is an assertion.
    inline std::atomic<unsigned long long>& eye_proj_no_screen_size() {
        static std::atomic<unsigned long long> count{0};
        return count;
    }
    // FPS / generic: Camera.WorldToScreenPoint (bottom-left) → ImGui (top-left).
    // Separate X/Y scales so non-16:9 RTs do not shift left.
    /// `pre_cam_w` / `pre_cam_h`, added 2026-10-05: pass the values from
    /// `esp_camera_frame` to take the two `cached_method` lookups off the
    /// per-point path. Default -1 means "resolve them here", which is what all
    /// nine existing call sites do and what this function did unconditionally
    /// before. A supplied 0 is honoured, not retried -- see esp_camera_frame.
    inline unity::vector3 world_to_screen_fps(Il2CppObject* camera, unity::vector3 world_point, float zoom,
        const float pre_cam_w = -1.f, const float pre_cam_h = -1.f) {
        unity::vector3 screen_point = unity::world_to_screen_point(camera, world_point);
        if (!camera)
            return screen_point;

        const float cam_w = pre_cam_w >= 0.f ? pre_cam_w
            : static_cast<float>(unity::camera_pixel_width(camera));
        const float cam_h = pre_cam_h >= 0.f ? pre_cam_h
            : static_cast<float>(unity::camera_pixel_height(camera));
        const float menu_w = menu::get_width();
        const float menu_h = menu::get_height();
        if (cam_w < 1.f || cam_h < 1.f || menu_w < 1.f || menu_h < 1.f)
        {
            // NO SCREEN SIZE, SO DRAW NOTHING. `screen_point` at this point is the raw
            // result of Camera.WorldToScreenPoint -- bottom-left origin, in the render
            // target's own pixels, with neither the flip nor the scale on the lines below
            // applied -- so returning it was the last "draw it anyway, uncorrected" site
            // in the projection code. is_visible() accepts it because z is untouched,
            // and the label lands mirrored vertically (x survives whenever the camera and
            // the menu are the same width).
            //
            // It shows up for ONE frame and for SOME labels because the two camera-size
            // reads are per POINT: `unity::camera_pixel_width/_height` are managed calls
            // that return 0 when their method resolve misses, `cached_method` does not
            // cache a miss, and the key is the class the instance reports -- a transiently
            // wrong klass (unity.h:943 records that exact failure) opens a window that can
            // be entered and left inside one frame. Points projected outside the window
            // are placed correctly, so the badge and its box disagree until the next
            // frame, and nothing is left stale afterwards.
            //
            // The sentinel is the one both optic paths already return for "no honest
            // screen position" (world_to_screen_optic and world_to_screen_optic_scoped):
            // is_visible() rejects z <= 0.01 before it inspects anything else, so labels,
            // loot, switches, containers and aimbot markers all drop out through the one
            // check each of them already performs.
            const unsigned long long n =
                eye_proj_no_screen_size().fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 3 || (n % 256) == 0)
                logger::warn(std::format(
                    "esp: projection has no screen size (camera {}x{}, menu {}x{}, {}) -- nothing "
                    "drawn for this point, total #{} (first 3, then every 256)",
                    static_cast<int>(cam_w), static_cast<int>(cam_h), static_cast<int>(menu_w),
                    static_cast<int>(menu_h),
                    pre_cam_w >= 0.f && pre_cam_h >= 0.f ? "pre-resolved" : "resolved here", n));
            return {0.f, 0.f, -1.f};
        }

        screen_point.x = screen_point.x * (menu_w / cam_w);
        screen_point.y = menu_h - screen_point.y * (menu_h / cam_h);

        // Legacy fake zoom from eye camera (magnified ADS without optic cam).
        if (zoom > 1.f)
        {
            screen_point.x -= menu_w * 0.5f;
            screen_point.y -= menu_h * 0.5f;
            screen_point.x *= zoom;
            screen_point.y *= zoom;
            screen_point.x += menu_w * 0.5f;
            screen_point.y += menu_h * 0.5f;
        }

        return screen_point;
    }

    // Optic RT → screen: center-aligned letterbox + radial scale.
    // Full-screen stretch of the optic RT over-expands off-axis points (lens is PIP / smaller
    // than the whole monitor). radial_scale shrinks offset-from-center to match on-screen lens.
    inline unity::vector3 map_optic_pixels_to_menu(const float px, const float py, const float pz,
        const float cam_w, const float cam_h,
        const float radial_scale) {
        const float menu_w = menu::get_width();
        const float menu_h = menu::get_height();
        unity::vector3 out{px, py, pz};
        if (cam_w < 1.f || cam_h < 1.f || menu_w < 1.f || menu_h < 1.f)
            return out;

        // Unity bottom-left → NDC relative to center (-0.5 .. +0.5).
        const float nx = (px / cam_w) - 0.5f;
        const float ny = (py / cam_h) - 0.5f;

        const float optic_aspect = cam_w / cam_h;
        const float screen_aspect = menu_w / menu_h;
        float fit_w;
        float fit_h;
        if (optic_aspect > screen_aspect)
        {
            fit_w = menu_w;
            fit_h = menu_w / optic_aspect;
        }
        else
        {
            fit_h = menu_h;
            fit_w = menu_h * optic_aspect;
        }

        const float rs = radial_scale > 0.01f ? radial_scale : 1.f;
        fit_w *= rs;
        fit_h *= rs;

        out.x = menu_w * 0.5f + nx * fit_w;
        out.y = menu_h * 0.5f - ny * fit_h; // ImGui y grows downward
        out.z = pz;
        return out;
    }

    inline Il2CppObject* camera_get_transform(Il2CppObject* camera) {
        if (!camera) return nullptr;
        Il2CppObject* go = unity::component_get_game_object(camera);
        return go ? unity::gameobject_get_transform(go) : nullptr;
    }

    // Measure how much the OPTIC camera's narrow FOV magnifies a lateral probe, relative to
    // the eye camera. Probe LEFT and RIGHT of reticle, average k — single-side probe biased
    // scale with strafe.
    //
    // The parameter is named `scope_zoom` and is DELIBERATELY UNUSED. See the probe body and
    // the FOV fallback below: passing the game's magnification in here is what pinned this
    // whole quantity at ~0.73 for the entire session.
    //
    // The returned k is 1/magnification: the spec's own line 40 ("Magnification already comes
    // from the optic projection, so changing from 1x to 5x does not require another
    // multiplication by five") means the caller must NOT fold the scope zoom in a second time.
    //
    // Count of suspicious calibration events, for the rate limiter's summary.
    inline unsigned long long g_kcal_count = 0;

    inline float calibrate_optic_radial_scale_impl(Il2CppObject* optic, Il2CppObject* fps,
        [[maybe_unused]] const float scope_zoom) {
        // Zoned 2026-10-05, and it was invisible until this.
        //
        // Four call sites, and one of them -- world_to_screen_with_frame -- ran it
        // PER PROJECTED POINT. With no zone, that entire cost was
        // `aimbot::project_to_screen` SELF time, which is why a 39.7 ms
        // self-time outlier had no explanation anywhere in the export: the
        // function that caused it was not a row.
        //
        // Placed above the `!optic` early return so the cheap rejection is
        // counted too -- otherwise the row would read as "cost of calibrating"
        // when most calls did not calibrate at all.
        TA_ZONE_N("eft_api::calibrate_optic_radial_scale");
        if (!optic) return 1.f;
        Il2CppObject* otr = camera_get_transform(optic);
        if (!otr) return 1.f;

        Il2CppObjectInstance ti(otr);
        const auto get_fwd = ti.get_method<unity::vector3* (*)(unity::vector3*, Il2CppObject*)>("get_forward", 0, false);
        const auto get_right = ti.get_method<unity::vector3* (*)(unity::vector3*, Il2CppObject*)>("get_right", 0, false);
        if (!get_fwd || !get_right) return 1.f;

        const unity::vector3 pos = unity::transform_get_pos(otr);
        unity::vector3 fwd{};
        unity::vector3 right{};
        get_fwd(&fwd, otr);
        get_right(&right, otr);

        constexpr float k_dist = 45.f;
        constexpr float k_side = 1.25f;
        const float cam_w = static_cast<float>(unity::camera_pixel_width(optic));
        const float cam_h = static_cast<float>(unity::camera_pixel_height(optic));
        const float cx = menu::get_width() * 0.5f;
        const float cy = menu::get_height() * 0.5f;

        // ---- probe diagnostics (2026-09-27) --------------------------------
        // `auto_k` was observed bimodal: an exact 0.200 against 0.76-0.81. The exact
        // 0.200 is NOT a -1 contaminating the average -- the caller already filters
        // those -- it is the `if (k < 0.2f) k = 0.2f;` floor at the end of this
        // function. So the computed ratio was genuinely BELOW 0.2 and the clamp hid
        // it. Every input that could explain that was being discarded, so each probe
        // now records why it failed and what it measured.
        struct probe_rec {
            float ratio = -1.f;
            const char* fail = "ok";
            float raw_o[3]{};
            float p_opt[3]{};
            float p_fps[3]{};
            float lo = 0.f, lf = 0.f;
        } probes[2];

        auto probe_k = [&](const float side_sign, probe_rec& rec) -> float {
            const unity::vector3 probe{
                pos.x + fwd.x * k_dist + right.x * k_side * side_sign,
                pos.y + fwd.y * k_dist + right.y * k_side * side_sign,
                pos.z + fwd.z * k_dist + right.z * k_side * side_sign};

            const unity::vector3 raw_o = unity::world_to_screen_point(optic, probe);
            rec.raw_o[0] = raw_o.x; rec.raw_o[1] = raw_o.y; rec.raw_o[2] = raw_o.z;
            if (raw_o.z < 0.01f) { rec.fail = "optic_z"; return -1.f; }

            const unity::vector3 p_opt = map_optic_pixels_to_menu(
                raw_o.x, raw_o.y, raw_o.z, cam_w, cam_h, 1.f);
            rec.p_opt[0] = p_opt.x; rec.p_opt[1] = p_opt.y; rec.p_opt[2] = p_opt.z;
            if (!fps) { rec.fail = "no_fps"; return -1.f; }

            const unity::vector3 p_fps = world_to_screen_fps(fps, probe, 1.f);
            //                    ^^^^ 1.f, NOT scope_zoom. 2026-09-27, and this was the
            // single worst bug of the session.
            //
            // `lo` is the probe through the OPTIC camera, whose narrow FOV already magnifies
            // it by the scope's magnification. `world_to_screen_fps` applies a legacy fake
            // zoom about the screen centre when `zoom > 1`, so passing scope_zoom multiplied
            // the numerator by the same factor -- and the ratio below, which exists precisely
            // to measure that magnification, divided it straight back out. What survived was
            // the letterbox aspect term, a constant.
            //
            // The log proves it. `optic-fov` over one zoomable-scope run, one sight, FOV
            // 4.42..26.50: k stayed in [0.7322, 0.7508] while the correct 1/mag swept
            // [0.1224, 0.7468] -- 2.5% spread against a factor of 6.1, i.e. 6.0x wrong at
            // maximum zoom. And `k * mag` recovers a MONOTONE 0.997 -> 5.994 ramp across the
            // 14 samples, in run order, with no outliers: that is the scope's own 1x..6x
            // zoom ladder, appearing exactly once, which is the signature of a single
            // multiply by scope_zoom. Removing it makes k equal 1/mag by construction.
            rec.p_fps[0] = p_fps.x; rec.p_fps[1] = p_fps.y; rec.p_fps[2] = p_fps.z;
            if (p_fps.z < 0.01f) { rec.fail = "fps_z"; return -1.f; }

            const float dx_o = p_opt.x - cx;
            const float dy_o = p_opt.y - cy;
            const float dx_f = p_fps.x - cx;
            const float dy_f = p_fps.y - cy;
            rec.lo = std::sqrt(dx_o * dx_o + dy_o * dy_o);
            rec.lf = std::sqrt(dx_f * dx_f + dy_f * dy_f);
            if (rec.lo <= 2.f || rec.lf <= 2.f) { rec.fail = "degenerate"; return -1.f; }
            rec.ratio = rec.lf / rec.lo;
            return rec.ratio;
        };

        // Average left (-right) and right (+right) samples when both valid.
        const float k_r = probe_k(+1.f, probes[0]);
        const float k_l = probe_k(-1.f, probes[1]);
        float k = 1.f;
        int n = 0;
        float sum = 0.f;
        if (k_r > 0.f) { sum += k_r; ++n; }
        if (k_l > 0.f) { sum += k_l; ++n; }
        if (n > 0)
            k = sum / static_cast<float>(n);

        const float k_probe = k;
        const int probes_used = n;

        // FOV fallback if both probes failed or ratio is nonsense.
        //
        // 2026-09-27, first pass: this was `(f_fov / zoom) / o_fov`, which returns the
        // MAGNIFICATION (35/6 = 5.83 in the measured run) where the quantity required is its
        // RECIPROCAL (0.171). Two implementations of `k` disagreed by a factor of ~34, and the
        // clamp below belonged to the magnification convention -- which is why a correct
        // probe reading of 0.165 was clamped UP to 0.2 on 97.5% of frames (4599/4717).
        //
        // The direction is not a guess: `map_optic_pixels_to_menu` computes
        // `out = centre + nx * fit * rs` with `fit` starting at the full menu size, so
        // `rs` must SHRINK the optic frame. And the probe measures the multiplier
        // directly -- `lo` is the same world point projected with rs=1, `lf` the same
        // point through the FPS camera, so `lf/lo` is exactly the factor mapping one to
        // the other. Hence `k` is 1/magnification and belongs in (0, 1].
        //
        // 2026-09-27, second pass: the reciprocal was right but the `* zoom` was the SAME
        // double count as the probe above, in a different disguise -- and it is worse here,
        // because this branch is what runs when the probe has already failed, i.e. exactly
        // when a wrong answer cannot be cross-checked. The two camera FOVs ALREADY ARE the
        // magnification; there is nothing left to multiply by. So the term goes entirely,
        // and the linear o_fov/f_fov ratio becomes the tan ratio that a perspective
        // projection actually implies:
        //
        //     1/mag = tan(o_fov/2) / tan(f_fov/2)
        //
        // At o=4.42, f=35 that is 0.1224 against the measured 1/mag of 0.1224. The old
        // linear form without the zoom term gives 0.1263 -- 3% high, because FOV-to-tan is
        // not linear and the error grows as the scope narrows. (That 3% is the whole reason
        // this is not simply `o_fov / f_fov`.)
        bool used_fov = false;
        if (n == 0 || k < 0.05f || k > 1.2f)
        {
            used_fov = true;
            const float o_fov = unity::camera_fov(optic);
            const float f_fov = fps ? unity::camera_fov(fps) : o_fov;
            if (o_fov > 0.1f && f_fov > 0.1f)
            {
                constexpr float kDeg2Rad = 3.14159265358979f / 180.0f;
                const double o_half = static_cast<double>(o_fov) * 0.5 * kDeg2Rad;
                const double f_half = static_cast<double>(f_fov) * 0.5 * kDeg2Rad;
                const double t_o = std::tan(o_half);
                const double t_f = std::tan(f_half);
                k = (t_o > 1e-9 && t_f > 1e-9)
                    ? static_cast<float>(t_o / t_f)
                    : 1.f;
            }
            else
                k = 1.f;
        }

        const float k_preclamp = k;
        // Bounds for a 1/magnification quantity: 1.0 is a 1x optic (no shrink), 1/16 a
        // 16x scope. The old [0.2, 1.35] was a MAGNIFICATION-shaped window: its 0.2
        // floor doubled the size of everything at 8x or beyond, and its 1.35 ceiling
        // turned the inverted FOV fallback into a 1.35x blow-up. The old `k < 0.15`
        // fallback trigger was the same mistake -- it routed every scope at 8x or beyond
        // straight into that inverted branch.
        if (k < 0.0625f) k = 0.0625f;
        if (k > 1.f) k = 1.f;

        // Emitted only when something is actually suspicious: a probe failed, a clamp
        // fired, or the FOV fallback was taken. A clean two-probe agreement in range
        // stays silent.
        //
        // That condition was not enough on its own. With the OLD clamp, 97.5% of
        // calibrations clamped, so "suspicious" was the normal case and this produced
        // 4,717 lines in one 3-minute session -- the same log-spam failure as the
        // cull_mode banner. Rate-limited as well as filtered: the first few events log
        // in full, then at most one line per 2 s, with a count of what was suppressed.
        // The periodic summary below keeps the steady state visible without the volume.
        const bool clamp_lo = k_preclamp < 0.0625f;
        const bool clamp_hi = k_preclamp > 1.f;
        if (probes_used < 2 || clamp_lo || clamp_hi || used_fov)
        {
            ++g_kcal_count;
            const ULONGLONG now_ms = GetTickCount64();
            static ULONGLONG s_kcal_last_ms = 0;
            static unsigned long long s_kcal_suppressed = 0;
            const bool first = g_kcal_count <= 5;
            const bool due = (now_ms - s_kcal_last_ms) >= 2000;
            if (first || due)
            {
                if (!first && s_kcal_suppressed)
                    logger::info(std::format(
                        "optic-kcal: {} further events suppressed (rate limit 2s)",
                        s_kcal_suppressed));
                s_kcal_suppressed = 0;
                s_kcal_last_ms = now_ms;
                const auto fmt_probe = [](const probe_rec& r) {
                    return std::format(
                        "[{} rawO=({:.1f},{:.1f},{:.3f}) pOpt=({:.1f},{:.1f},{:.3f}) "
                        "pFps=({:.1f},{:.1f},{:.3f}) lo={:.1f} lf={:.1f} ratio={:.3f}]",
                        r.fail, r.raw_o[0], r.raw_o[1], r.raw_o[2],
                        r.p_opt[0], r.p_opt[1], r.p_opt[2],
                        r.p_fps[0], r.p_fps[1], r.p_fps[2], r.lo, r.lf, r.ratio);
                };
                logger::info(std::format(
                    "optic-kcal: source={} probes={} R {} L {} | raw_probe={:.4f} "
                    "preclamp={:.4f} final={:.4f}{}{} dist={:.1f} side={:.2f} zoom={:.2f} "
                    "opticFov={:.2f} fpsFov={:.2f} centre=({:.0f},{:.0f})",
                    used_fov ? "fov_fallback" : "probe", probes_used,
                    fmt_probe(probes[0]), fmt_probe(probes[1]),
                    k_probe, k_preclamp, k,
                    clamp_lo ? " CLAMP_LO[0.0625]" : "", clamp_hi ? " CLAMP_HI[1.0]" : "",
                static_cast<double>(k_dist), static_cast<double>(k_side),
                static_cast<double>(scope_zoom),
                static_cast<double>(unity::camera_fov(optic)),
                static_cast<double>(fps ? unity::camera_fov(fps) : 0.f),
                static_cast<double>(cx), static_cast<double>(cy)));
            }
            else
            {
                ++s_kcal_suppressed;
            }
        }
        return k;
    }

    // ---- Optic lens pipeline (docs/optic_idea.md full reproduction) --------------
    // Exact scope-image placement: world -> optic VP -> mesh UV -> lens local
    // (material _Scales/_Shifts) -> shader-adjusted lens matrix -> main VP.
    // Validated per sample; falls back to the radial-fit path when any check
    // fails. Packet refresh throttled to ~4 ms (effectively per frame).
    //
    // CONCURRENCY. Two threads reach this path -- measured 2026-09-27, optic-kcal
    // firing 3,656x on tid=21080 and 1,061x on tid=21032 in one session -- and the
    // state was a single mutable struct with no synchronisation at all. Both threads
    // passed the 4 ms throttle, both ran acquire_packet into the SAME packet, and
    // each compared its own `sight_seen` against a route the other had just
    // rewritten. That is the mechanism behind the pointer flapping logged as
    // `route sight=0xA709B000 live sight=0xA709B080` and back, every 1-2 s, costing
    // one frame of mis-sized ESP each time (two sight objects 128 bytes apart).
    //
    // Two changes, together implementing the spec's line 576 requirement to
    // "Publish one immutable accepted packet so drawing cannot mix a new camera with
    // an old lens mapping":
    //
    // 1. A 3-slot packet pool with an atomic published index. The refreshing thread
    //    builds into a slot that is not published and then release-stores the index;
    //    readers acquire-load the index. A reader therefore never observes a
    //    half-written packet, and takes no lock -- which matters because
    //    world_to_screen_optic calls this once per PROJECTED POINT (30k+ per drain),
    //    so a mutex on this path would cost more than the pipeline it protects.
    //    3 slots rather than 2 so a reader only has to be preempted across two whole
    //    refreshes to collide, instead of one.
    // 2. A mutex around the refresh itself, so route rebuilds are serialised and only
    //    one thread does the work per tick. The throttle stamp is per-thread so the
    //    common case does not even contend on the mutex.
    inline constexpr int kPacketPoolSize = 3;

    // ---- optics diagnostic cadences (2026-09-27) -------------------------------
    //
    // Two rates, not one, because they answer different questions and have very
    // different costs.
    //
    // `kOpticFovTraceMs` (120 ms) drives the one-line live FOV trace. It is cheap -- two
    // `get_fieldOfView` calls and a format -- and it is the only way to see the scope
    // actually ANIMATE. A Tarkov ADS transition is a few hundred ms, so the previous
    // 2 s cadence could not resolve one; it only ever caught settled endpoints, which is
    // why the FOV looked like a discrete 27.00/6.00 toggle rather than a sweep.
    //
    // `kOpticDumpMs` (600 ms) drives the full descriptive dump (perf / proj / map / mat
    // / cond / vp / corner / cull / pipeline / region / s7 / flap). Lowered from 2000 ms,
    // but deliberately kept well above the trace rate: it is ~12 lines per emission and
    // runs inside the refresh mutex, so matching the trace rate would multiply the whole
    // set for no extra information about the animation.
    //
    // Both are floored well above the ~15.6 ms granularity of GetTickCount64 on this
    // machine -- a sub-16 ms "cadence" is not a cadence, it is a coin toss.
    inline constexpr ULONGLONG kOpticFovTraceMs = 120;
    inline constexpr ULONGLONG kOpticDumpMs = 600;
    inline optics::lens::packet g_pkt_pool[kPacketPoolSize];
    inline std::atomic<int> g_pkt_published{-1};   // -1 = nothing published yet
    inline std::atomic<int> g_pkt_next{0};
    inline std::atomic<bool> g_route_valid{false};
    inline il2cpp::atomic_weak_link g_local_player;
    // Serialises build_route + acquire_packet + publish. Held only for the refresh,
    // never while drawing.
    inline std::mutex g_optic_refresh_mutex;

    inline struct optic_lens_frame_state {
        optics::lens::route route{};   // guarded by g_optic_refresh_mutex

        // ---- sight-interchangeability verdict (2026-09-27) --------------------
        //
        // The route staleness predicate used to be plain pointer inequality, which was
        // WRONG rather than merely racy: the game alternates `CurrentOpticSight` between
        // two adjacent instances about twice a second, and each alternation dropped a
        // perfectly good route and cost up to a second of radial fallback at the 1 Hz
        // rebuild throttle. Previously that was written off as a ~200 ms performance nit.
        // The live log says otherwise -- `auto_k` (1/magnification) flips 0.166 <-> 0.761
        // in lockstep, a 4.6x zoom swing, and the user sees the ESP zoom switch.
        //
        // The verdict is not assumed, it is MEASURED: the first time a rebuild produces a
        // route from the other instance, the two are compared on the quantities a route
        // is actually consumed for (mesh geometry, affine pieces, coverage, lens bounds).
        // See optics::lens::routes_interchangeable for why the instance id and the
        // pointer are excluded, and why the FOV difference is not part of the answer.
        optics::lens::route prev_accepted{};  // last accepted route, for the comparison
        uintptr_t equiv_sight_a = 0;          // the two sights found interchangeable
        uintptr_t equiv_sight_b = 0;
        bool equiv_measured = false;          // has a comparison ever been made?
        bool equiv_same = false;              // and what did it say?

        // The local player the route was built for. A change means a new raid or
        // scene, and everything above is about objects that no longer exist.
        Il2CppObject* local_player_for_route = nullptr;
    } g_optic_lens;

    // The published packet, or nullptr when none has been published. Validity lives in
    // the packet's own `valid` flag, so a reader can never pair a new camera with an
    // old mapping the way a separately-stored bool allowed.
    inline const optics::lens::packet* optic_lens_published() {
        const int s = g_pkt_published.load(std::memory_order_acquire);
        if (s < 0) return nullptr;
        const optics::lens::packet* p = &g_pkt_pool[s];
        return p->valid ? p : nullptr;
    }

    inline void optic_lens_note_local_player(Il2CppObject* player) {
        g_local_player.store(player, std::memory_order_release);
    }

    // The main/FPS camera, published by EspModule each frame. The section 7 main-camera
    // pass needs it and nothing else in this header resolves it: world_to_screen_optic
    // is handed only the OPTIC camera, and the optic camera's own projection is exactly
    // what must not be used outside the mask. Atomic because EspModule's frame thread
    // publishes it and both projection threads read it.
    inline il2cpp::atomic_weak_link g_esp_fps_cam;
    inline void note_esp_fps_camera(Il2CppObject* cam) {
        g_esp_fps_cam.store(cam, std::memory_order_release);
    }

    // Counters for the optic projection path. "No magnification" has two causes that
    // look identical on screen: the scoped matrix in use but wrong, or project_point
    // failing so everything falls through to the legacy radial fit whose scale is
    // CLAMPED to [0.15, 1.5] (4x is unreachable through a 1.5x cap). Counted rather
    // than guessed. Declared here because the drain in optic_lens_ensure_frame reads it.
    struct optic_proj_counters {
        std::atomic<unsigned long long> attempts{0};
    // Split from fell_back, which counted BOTH "no packet" and "project_point refused
    // the point" in one number. That conflation is what made a 56.7% fallback rate read
    // as packet unavailability for two runs, when the packet is available 98.4% of the
    // time and the real cause is individual points failing projection (20.4% of all
    // project_point calls are behind_optic). Same shape as the interval-decline
    // omission: one total covering two different fixes.
    std::atomic<unsigned long long> fell_back_no_packet{0};
    std::atomic<unsigned long long> fell_back_proj_failed{0};
    // The per-point dispatch path (world_to_screen_optic) reaching the fallback, as
    // distinct from the connected-segment path (world_to_screen_optic_scoped). Both
    // share `attempts` and `fell_back`; without this the split covered only one of them
    // and the total did not reconcile. See the increment site.
    std::atomic<unsigned long long> fell_back_pointwise{0};
    // Fallbacks that arrived because the PIPELINE had no packet for this frame, as
    // opposed to a fallback that arrived because the packet was fine and refused this
    // one point (which is the legitimate outside-the-lens case). Before 2026-10-04 the
    // two shared one counter, so the "NO PACKET ... drawn UNCLIPPED" warning counted
    // refusals as packet failures and overstated the damage.
    //
    // Measured 2026-10-04 10:03-10:04, the distinction mattered: of 9,690 fallbacks in
    // one raid, 7,642 were genuine ensure failures -- and every one of them landed in
    // the ~4 s after an ADS transition, where the route had just been accepted and no
    // packet had been published yet. Refusals were 0 in those windows.
    std::atomic<unsigned long long> fell_back_ensure_culled{0};
    // Of the points that reached the fallback, how many came back in front of the camera
    // and therefore get DRAWN, versus behind it and rejected by is_visible(). Without
    // this, "fallback" reads as "misplaced geometry" when it may be almost entirely
    // geometry that is correctly culled a moment later.
    std::atomic<unsigned long long> fallback_drawn{0};
    std::atomic<unsigned long long> fallback_culled{0};
        std::atomic<unsigned long long> scoped_ok{0};
        std::atomic<unsigned long long> fell_back{0};
        std::atomic<unsigned long long> ensure_failed{0};
    };
    inline optic_proj_counters& optic_proj_stats() { static optic_proj_counters c{}; return c; }

    // ---- TEMP KILL SWITCH (2026-11-30) --------------------------------------
    // TA_DISABLE_OPTICS=1 (set before launch) disables the whole optic-lens
    // pipeline. Its purpose is to isolate whether the scope-lens path (route
    // build + packet acquire + scoped projection) is the crash source that
    // always follows "optic-route: idle". With it on, optic_lens_ensure_frame
    // returns false immediately -- the SAME "idle" verdict the pipeline returns
    // when there is no local player or no CurrentOpticSight -- so every consumer
    // (world_to_screen_optic, world_to_screen_optic_scoped, setup_esp_optic_frame)
    // takes its existing idle fallback and none of build_route / acquire_packet /
    // the lens-mask publish / the optic diagnostics ever run. No new code path.
    //
    // Read once and cached (GetEnvironmentVariableA is a syscall; this is
    // consulted per frame). A compile-time flag is deliberately NOT used so the
    // same binary can be A/B'd by relaunching with the env var.
    inline bool optic_lens_pipeline_disabled() {
        static const bool disabled = [] {
            const std::string v = config_get("TA_DISABLE_OPTICS");
            const bool on = !v.empty() && v[0] == '1';
            if (on)
                logger::info("optic kill switch: TA_DISABLE_OPTICS=1 -- "
                             "optic-lens pipeline DISABLED (forced idle)");
            return on;
        }();
        return disabled;
    }

    inline bool optic_lens_ensure_frame() {
        if (optic_lens_pipeline_disabled())
            return false; // kill switch: forced idle -- no route build or acquire
        const ULONGLONG now = GetTickCount64();
        // Throttle BOTH outcomes, not just success. This used to short-circuit only when
        // `packet_valid` was true, so a FAILING pipeline got no throttling at all -- and
        // failing is exactly when it is most expensive. world_to_screen_optic calls this
        // once per PROJECTED POINT, not once per frame, so with the guard bypassed the
        // whole of acquire_packet ran per point: measured 2026-09-26 at 14,144 calls in
        // 2 s (7,072/s) x 107 us = ~76% of a core, which was the 1x-only stutter.
        //
        // Caching a failure for the window also matches the spec (line 576): "Publish
        // one immutable accepted packet so drawing cannot mix a new camera with an old
        // lens mapping." GetTickCount64 only updates every ~15.6 ms, so a 4 ms window
        // behaves as "once per timer tick" (~64 Hz) -- ample, since the inputs it reads
        // are refreshed by the game every frame.
        //
        // The stamp is now PER THREAD. It used to be a field of the shared struct, so
        // two threads racing through here could each see the other's stamp as stale and
        // both proceed -- which is how the same packet got built twice per tick from two
        // threads reading the game at different instants. Per-thread, each thread
        // throttles itself correctly, and the mutex below arbitrates the actual work.
    static ThreadLocalBox<ULONGLONG> s_last_attempt_ms;
        if (now - s_last_attempt_ms < 4)
            return optic_lens_published() != nullptr;
        s_last_attempt_ms = now;

        // Build into a slot that is NOT published, so a concurrent reader keeps using
        // the last good packet for the whole build rather than observing a torn one.
        const int slot = g_pkt_next.fetch_add(1, std::memory_order_relaxed) % kPacketPoolSize;
        optics::lens::packet& out = g_pkt_pool[slot];
        out.valid = false;

        Il2CppObject* const local_player =
            g_local_player.load(std::memory_order_acquire);
        if (!local_player) {
            // Not a rejection: the route needs a local player, and the optic frame is
            // evaluated before one exists (loading, menu, death). Same "idle" class as
            // "no CurrentOpticSight" below. Logged once at DEBUG, and ASCII-only so it
            // never reintroduces a non-ASCII byte into the log.
            static bool s_logged_missing_player = false;
            if (!s_logged_missing_player)
            {
                s_logged_missing_player = true;
                logger::debug("optic-route: idle (no local player yet)");
            }
            return false;
        }
        // Serialise the refresh. Everything from here to the publish is one
        // read-the-game-and-build unit; two threads running it concurrently is what
        // produced the pointer flapping. Held across build_route and acquire_packet
        // only -- never while drawing, and readers take no lock at all.
        std::lock_guard<std::mutex> refresh_lock(g_optic_refresh_mutex);

        // A raid boundary used to be invisible to this state. The route, its cached
        // material/transform pointers and the interchangeability verdict all survived
        // into the next scene, where the objects they name no longer exist -- so the
        // verdict could license suppression, and the cached reads failed, against a
        // lens from a previous raid. Keying the reset on the local player makes the
        // transition explicit, and it is idempotent: the first call sets the field and
        // clears a route that is already empty.
        //
        // Under the refresh mutex because g_optic_lens.route is guarded by it. The
        // setter (optic_lens_note_local_player) runs on the render thread and only
        // stores the pointer. A recycled player address can slip through, which is why
        // this is defence in depth: the pair check and the stage-driven invalidation
        // below are the paths that must catch the rest.
        if (g_optic_lens.local_player_for_route != local_player) {
            g_optic_lens.route = {};
            g_optic_lens.prev_accepted = {};
            g_optic_lens.equiv_sight_a = 0;
            g_optic_lens.equiv_sight_b = 0;
            g_optic_lens.equiv_measured = false;
            g_optic_lens.equiv_same = false;
            g_optic_lens.local_player_for_route = local_player;
            g_route_valid.store(false, std::memory_order_relaxed);
        }

        // Whether the PREVIOUS acquire failed because the optic sight object changed.
        // Hoisted to function scope because the rebuild below needs to READ it and the
        // `route_stale` handling further down needs to WRITE it -- they are the two ends
        // of one decision, and a static declared inside the rebuild block is unreachable
        // from the writer.
        static bool s_fail_was_sight_change = false;

        if (!g_route_valid.load(std::memory_order_relaxed)) {
            // Retry the route and REPORT why it is rejected — the pipeline fell back
            // silently every frame in-game (esp-path log 2026-09-25) and the failing step
            // was invisible. The stamp moved under the refresh mutex (it guards the
            // rebuild), and the "why" string with it -- both were function-local statics
            // shared by two threads, so a thread could suppress another's report.
            static ULONGLONG s_last_route_try_ms = 0;
            static std::string s_last_route_why;
            const ULONGLONG now_route = GetTickCount64();

            // The throttle is NOT one number, and that is the fix for the visible zoom
            // switch (2026-09-27).
            //
            // Measured this run: the two alternating OpticSight instances are the SAME
            // mesh asset (66 verts / 216 indices, extents within 0.00026) but their lens
            // CENTRES sit ~0.041 units -- 4.1 cm -- apart, stably, at the same player
            // position. That is 4x the 1 cm tolerance, so routes_interchangeable
            // correctly says DISTINCT: these are two genuinely different optics (the
            // auto_k bimodality, 0.166 vs 0.761, is the same fact seen from the camera
            // side). Pointer inequality is therefore the RIGHT predicate, and the old
            // "treat the flap as equivalent" fix was standing on a bad measurement.
            //
            // With that settled, the visible switch is simply the 1 s throttle: the game
            // changes optic about twice a second, we waited up to a second to follow, and
            // the ESP spent the gap on the radial fallback, whose `auto_k` is calibrated
            // against whichever optic is current. So a sight change -- and ONLY a sight
            // change -- gets a short retry interval. Cost: build_route measures
            // 1.5-4.6 ms, at ~2 flaps/s that is well under 1% of a second.
            //
            // Every other rejection (mask polygon empty, ellipse gate, no local player)
            // keeps the 1 s interval, because those are not optic changes and hammering
            // the build for them is what the throttle was for.
            const bool sight_change = s_fail_was_sight_change;
            const ULONGLONG interval = sight_change ? 60 : 1000;
            if (now_route - s_last_route_try_ms < interval) {
                g_pkt_published.store(slot, std::memory_order_release);
                return false;
            }
            s_last_route_try_ms = now_route;
            std::string why;
            const bool built =
                optics::lens::build_route(local_player, g_optic_lens.route, why);
            g_route_valid.store(built, std::memory_order_relaxed);
            if (built) {
                s_last_route_why.clear();
                // Only compare routes built from DIFFERENT sights.
                //
                // This is a correction of my own bug, and the log caught it. The first
                // version compared `prev_accepted` against the new route unconditionally,
                // but rebuilds are not only caused by a sight change -- "lens mask polygon
                // empty after clip" and the ellipse gate also drop the route. So two
                // consecutive rebuilds can both come from the SAME sight, and comparing a
                // route with itself is trivially true:
                //
                //   optic-equivalence: sights 0xE85CD200/0xE85CD200 now INTERCHANGEABLE
                //   optic-flap: suppressed=92 rebuilds=0 verdict=interchangeable
                //
                // That verdict was about a pair that was never compared, and it then
                // suppressed 92 real mismatches against a sight it knew nothing about.
                // A self-comparison carries no information, so it must not form a verdict
                // and must not be allowed to stand as the last measurement either.
                const bool had_previous = g_optic_lens.prev_accepted.valid;
                const bool cross_sight = had_previous
                    && g_optic_lens.prev_accepted.optic_sight_managed
                        != g_optic_lens.route.optic_sight_managed;
                if (cross_sight) {
                    const bool same_now = optics::lens::routes_interchangeable(
                        g_optic_lens.prev_accepted, g_optic_lens.route);
                    g_optic_lens.equiv_sight_a = g_optic_lens.prev_accepted.optic_sight_managed;
                    g_optic_lens.equiv_sight_b = g_optic_lens.route.optic_sight_managed;
                    g_optic_lens.equiv_measured = true;
                    if (same_now != g_optic_lens.equiv_same) {
                        g_optic_lens.equiv_same = same_now;
                        logger::info(std::format(
                            "optic-equivalence: sights 0x{:X}/0x{:X} {} "
                            "(dCentre {:.4f} units, tol {:.2f})",
                            static_cast<unsigned>(g_optic_lens.equiv_sight_a),
                            static_cast<unsigned>(g_optic_lens.equiv_sight_b),
                            same_now ? "now INTERCHANGEABLE - rebuild flap suppressed"
                                     : "now DISTINCT - pointer staleness applies again",
                            static_cast<double>(std::sqrt(
                                std::pow(g_optic_lens.prev_accepted.lens_bounds_center[0]
                                         - g_optic_lens.route.lens_bounds_center[0], 2.0f) +
                                std::pow(g_optic_lens.prev_accepted.lens_bounds_center[1]
                                         - g_optic_lens.route.lens_bounds_center[1], 2.0f) +
                                std::pow(g_optic_lens.prev_accepted.lens_bounds_center[2]
                                         - g_optic_lens.route.lens_bounds_center[2], 2.0f))),
                            0.01));
                    }
                }
                g_optic_lens.prev_accepted = g_optic_lens.route;
                ++optics::lens::g_flap.rebuilds;
                logger::info("optic-route: accepted");
            } else {
                if (why != s_last_route_why)
                {
                    s_last_route_why = why;
                    // "Not applicable yet" is not a rejection: there is simply no
                    // optic to build a route for (hipfire, menu, scope not raised).
                    // These were logged at INFO, which made a transient state look
                    // like a failure and buried the reasons that actually matter.
                    const bool not_applicable = why.find("no CurrentOpticSight") != std::string::npos
                        || why.find("no local player") != std::string::npos
                        || why.find("no OpticCameraManager") != std::string::npos
                        || why.find("scoped projection retired") != std::string::npos;
                    if (not_applicable)
                        logger::debug("optic-route: idle ({})", why);
                    else
                        logger::info(std::format("optic-route: rejected ({})", why));
                }
                g_pkt_published.store(slot, std::memory_order_release);
                return false;
            }
        }
        // Timing drain for the FPS regression reported 2026-09-26 (route accepted,
        // pipeline=valid, FPS collapsed to near zero). acquire_packet is the only
        // thing newly on the per-frame path now that the route validates.
        //
        // Replaces a first attempt that timed the call with GetTickCount64 and
        // reported a stable "47 ms" -- which was 3 timer ticks, because
        // GetTickCount64 only updates every ~15.6 ms on this machine. The accumulator
        // in optics::lens uses QueryPerformanceCounter and is drained here.
        const char* acq_stage = "start";
        uintptr_t sight_seen = 0;
        bool route_stale = false;
        // The verdict has to be handed IN, because acquire_packet returns early on a
        // sight mismatch: a mismatch it is told is benign is built through rather than
        // dropped. Passing it as an out-of-band flag to be cleared afterwards was the
        // first attempt and does nothing at all.
        //
        // The two sight pointers go WITH the verdict, not instead of it. A bare bool
        // let a third sight object inherit a verdict about a pair it was never part
        // of; acquire_packet now suppresses only when both the route's sight and the
        // live one are the measured pair.
        const optics::lens::interchangeable_pair sight_verdict{
            g_optic_lens.equiv_measured, g_optic_lens.equiv_same,
            g_optic_lens.equiv_sight_a, g_optic_lens.equiv_sight_b};
        const bool built = optics::lens::acquire_packet(
            g_optic_lens.route, local_player, out, &acq_stage, &sight_seen, &route_stale,
            &sight_verdict);
        // Publish only now. Everything above wrote into `slot`, which no reader could
        // see; this release-store is the single point where the new packet becomes
        // visible, so a reader sees either the whole previous packet or the whole new
        // one. That is the spec's "one immutable accepted packet".
        g_pkt_published.store(slot, std::memory_order_release);
        // ---- the staleness verdict (2026-09-27) --------------------------------
        //
        // The old behaviour dropped the route on any pointer inequality, which was wrong
        // rather than merely racy: the game alternates CurrentOpticSight between two
        // adjacent instances roughly twice a second, so this fired ~2x/s, each time
        // costing up to a second of radial fallback at the 1 Hz rebuild throttle. The
        // live log put a number on what that looked like -- auto_k (1/magnification)
        // flipping 0.166 <-> 0.761 in lockstep, a 4.6x swing, which is the "ESP zoom
        // takes a few ticks to switch" the user reported.
        //
        // It was previously written off as a ~200 ms performance nit. That was an
        // underestimate of the wrong kind: it cost not milliseconds but a visible
        // discontinuity, and the reason was visible in the data all along.
        //
        // The verdict is applied inside acquire_packet (see the call above), because
        // that is where the early return on a mismatch lives. Here it is only
        // reported.
        if (route_stale) {
            // The cached route was built against a different OpticSight object. Drop it
            // so the block above rebuilds on its next pass. Without this the route stays
            // pinned to a stale pointer forever: nothing else set route_valid back to
            // false, so acquire_packet failed every frame against a pointer the game had
            // already moved on from. Observed 2026-09-26 23:25 as route sight 0x94924480
            // vs live 0x94924580, both stable, never reconciling.
            //
            // This is the WRITER half of the throttle decision. A sight change is the one
            // rejection that is not a transient failure but a genuine state change, so it
            // earns the short rebuild interval; every other reason keeps the 1 s one.
            // Recording it here rather than inferring it is what makes the distinction
            // real -- `acq_stage` is the game's own verdict on why the packet failed.
            s_fail_was_sight_change = std::string_view(acq_stage)
                .find("optic sight object changed") != std::string_view::npos;
            //
            // 2026-09-27: this is also where the two-threaded build made things worse.
            // Each thread compared its OWN sight_seen against a route the other may
            // have just rebuilt, so a thread that lost the race saw a "changed" sight
            // that was merely the other thread's fresh route -- dropping a perfectly good
            // route and re-invalidating the packet. Serialising the refresh (above) is
            // what removes that feedback loop; the check itself is unchanged.
            g_route_valid.store(false, std::memory_order_relaxed);
        }
        // NO return here. An earlier revision of the concurrency fix put `return built;`
        // at this point, which silently made the ENTIRE remainder of this function dead
        // code: the `optic-packet: invalid` report, the whole diagnostic drain
        // (optic-perf / -map / -mat / -cond / -vp / -corner / -cull / -pipeline /
        // -region / -s7 / -pose) and -- worst of all -- the lens-mask publish that sets
        // game_state::esp_lens_mask_count. Symptom observed 2026-09-27 15:13-15:15: a log
        // with no optic diagnostics at all and `maskN=0` on every esp-path line despite
        // `pipeline=valid`, because the mask was never published.
        //
        // /W4 did NOT flag it -- C4702 did not fire on this shape, so "0 errors 0
        // warnings" was not evidence. The control flow had to be read.
        //
        // Report WHY the packet is invalid. An accepted route with an invalid packet
        // means the ESP silently runs the legacy radial fit, whose scale is capped at
        // 1.5 -- which looks exactly like "not zoomed enough".
        // Rate-limited as well as on-change: two stages were observed ALTERNATING within
        // a frame, so a pure on-change guard logged ~5 lines/second.
        if (!built)
        {
            // Counted here rather than on the rate-limited log below, because that log
            // fires on CHANGE and at most once per 2 s, so its counts are "how many times
            // did the reason change", not "how long did this reason hold the packet down".
            optics::lens::g_region.rejects.record(acq_stage);

            // `cover` must not outlive the packet that produced it.
            //
            // 2026-10-01. mask_cover_frac is written inside the ellipse block, which runs
            // BEFORE the landing-bound, corner-agreement and lens-size gates. A packet
            // rejected by any of those has already published its area, and nothing cleared
            // it, so `optic-region: cover=` reported a confident number for a mask that
            // was thrown away -- observed as "cover=23.4%" in a window where the packet was
            // invalid and 100% of section 7 calls drew unclipped.
            //
            // Zeroed here so the line reads 0 rather than a stale value. Zero is honest
            // here in a way it is not elsewhere: there is no valid mask, so there is no
            // coverage, and the drain prints the reason alongside it.
            optics::lens::g_region.mask_cover_frac = 0.f;

            static ULONGLONG s_last_stage_log = 0;
            const ULONGLONG now_stage = GetTickCount64();
            if (now_stage - s_last_stage_log >= 2000)
            {
                s_last_stage_log = now_stage;
                if (sight_seen && sight_seen != g_optic_lens.route.optic_sight_managed)
                    logger::info(std::format(
                        "optic-packet: invalid at [{}] | route sight=0x{:X} live sight=0x{:X} "
                        "(rebuilt at most 1x/s) | route[{}]", acq_stage,
                        static_cast<unsigned>(g_optic_lens.route.optic_sight_managed),
                        static_cast<unsigned>(sight_seen),
                        optics::lens::route_signature(g_optic_lens.route)));
                else
                    logger::info(std::format("optic-packet: invalid at [{}] (route accepted, "
                                             "ESP on radial fallback)", acq_stage));
            }
        }
        else
        {
            ++optics::lens::g_region.rejects.packets_built;
            static bool s_reported_valid = false;
            if (!s_reported_valid)
            {
                s_reported_valid = true;
                logger::info("optic-packet: valid (section 7 scoped projection active)");
            }
        }
        {
            // ---- live FOV trace, at a deliberately much higher cadence ----------
            //
            // 2026-09-27, for the zoomable (1x-6x) test. The previous single 2 s gate
            // for the whole optics dump is why the FOV only ever appeared as EXACTLY
            // 27.00 deg or 6.00 deg: at 2 s sampling, a sub-second ADS transition is
            // simply never caught in flight, so "two clusters" looked like a discrete
            // toggle and was read as two different optics. It was the sampling rate
            // hiding the animation, not the absence of one.
            //
            // `mag` is the number the whole calibration should agree with: the game
            // computes it, we recompute it from the two live cameras, and `k` is our
            // radial calibration for the same instant. Printing them together turns
            // "does the zoom look right" into a per-sample numeric check -- and
            // `1/mag` is what `auto_k` is supposed to be, so any disagreement is
            // immediately visible rather than having to be eyeballed.
            static ULONGLONG s_last_fov_log = 0;
            const ULONGLONG now_fov = GetTickCount64();
            if (now_fov - s_last_fov_log >= kOpticFovTraceMs) {
                s_last_fov_log = now_fov;
                // 2026-09-30. This read `game_state::esp_optic_cam` alone, which is
                // structurally null here: optic_lens_ensure_frame() is called from
                // setup_esp_optic_frame() twice, and both calls sit BETWEEN that
                // function's unconditional `esp_optic_cam = nullptr` and its final
                // `esp_optic_cam = cam`. The `if (optic_cam)` gate was therefore false
                // on the hot paths, and the trace printed ZERO lines for an entire raid
                // on 2026-09-30 while the optics pipeline was demonstrably running (369
                // `esp-path` lines, 41 `optic-radial` samples in the same session).
                //
                // That is the failure mode this project keeps hitting: a diagnostic
                // that is silent when it fails, so its absence reads as "nothing to
                // report" rather than "I never ran". Hence the fallback AND the
                // one-shot notice below.
                Il2CppObject* const optic_cam = game_state::esp_optic_cam
                    ? game_state::esp_optic_cam
                    : game_state::esp_optic_cam_cached;
                if (!optic_cam) {
                    // Still nothing. Say so ONCE and loudly enough to find, rather
                    // than staying silent, because silence here is indistinguishable
                    // from "no optic was in use".
                    static bool s_reported_no_cam = false;
                    if (!s_reported_no_cam) {
                        s_reported_no_cam = true;
                        logger::warn("optic-fov: trace suppressed -- neither esp_optic_cam nor "
                            "esp_optic_cam_cached is set, so kerr cannot be measured. The optics "
                            "pipeline may be idle, or the camera cache is not being written.");
                    }
                }
                if (optic_cam) {
                    const float fov_o = unity::camera_fov(optic_cam);
                    Il2CppObject* const eye_cam =
                        g_esp_fps_cam.load(std::memory_order_acquire);
                    const float fov_e = eye_cam ? unity::camera_fov(eye_cam) : 0.f;
                    constexpr float kDeg2Rad = 3.14159265358979f / 180.0f;
                    const double mag =
                        (fov_e > 1.0f && fov_o > 0.01f)
                            ? std::tan(static_cast<double>(fov_e) * 0.5 * kDeg2Rad) /
                                  std::tan(static_cast<double>(fov_o) * 0.5 * kDeg2Rad)
                            : 0.0;
                    const optics::lens::packet* const pk = optic_lens_published();
                    // `kerr` is the acceptance number for the whole calibration: k should
                    // equal 1/mag, so kerr = k*mag should be 1.0. Before the 2026-09-27 fix
                    // it was the scope's zoom ladder instead -- 0.997 at 1x climbing to 5.994
                    // at 6x, monotone across all 14 samples -- which is how the double count
                    // was identified rather than guessed at. If kerr is not ~1.0 across a zoom
                    // sweep, the calibration is wrong again, and this says so per sample.
                    const double k =
                        static_cast<double>(game_state::esp_zoom_final_k);
                    const double kerr = (mag > 0.0) ? k * mag : 0.0;
                    logger::debug(
                        "optic-fov: fov={:.3} eye={:.3} mag={:.3}x | 1/mag={:.4} "
                        "k={:.4} kerr={:.3} user={:.4} | pkt={} cam={} sight=0x{:X}",
                        static_cast<double>(fov_o), static_cast<double>(fov_e), mag,
                        mag > 0.0 ? 1.0 / mag : 0.0,
                        k, kerr,
                        static_cast<double>(game_state::esp_zoom_user_k),
                        pk ? "valid" : "FALLBACK",
                        // Which camera the FOV came from, so a stale cache is visible.
                        // `eye` is the one that can silently zero the whole line: with
                        // no FPS camera, fov_e is 0, mag is 0, and kerr prints 0.000 --
                        // which looks like a calibration failure rather than a missing
                        // reference camera.
                        game_state::esp_optic_cam ? "live" : "cached",
                        static_cast<unsigned>(g_optic_lens.route.optic_sight_managed));
                }
            }
        }
        {
            using namespace optics::lens;
            static ULONGLONG s_last_perf_log = 0;
            const ULONGLONG now_perf = GetTickCount64();
            perf_accum& perf = perf_sections();
            if (now_perf - s_last_perf_log >= kOpticDumpMs && perf.calls) {
                s_last_perf_log = now_perf;
                const double n = static_cast<double>(perf.calls);
                auto& pc = perf_counters();
                const auto vq = pc.virtual_queries.exchange(0, std::memory_order_relaxed);
                const auto rh = pc.range_hits.exchange(0, std::memory_order_relaxed);
                const auto rm = pc.range_misses.exchange(0, std::memory_order_relaxed);
                logger::debug(
                    "optic-perf: {} calls, {:.0f} us/call | meta={:.0f} matrix={:.0f} "
                    "pose={:.0f} chain={:.0f} mask={:.0f} | range hit/miss={}/{} vq={} "
                    "({:.1f}/call) clears={}",
                    perf.calls, perf.total_micros / n,
                    perf.micros[perf_metadata] / n, perf.micros[perf_matrices] / n,
                    perf.micros[perf_pose] / n, perf.micros[perf_lens_chain] / n,
                    perf.micros[perf_mask] / n,
                    rh, rm, vq, static_cast<double>(vq) / n,
                    // Cumulative since process start, NOT per-window: the question is
                    // whether the table is ever dropped mid-raid at all, and a per-window
                    // delta would read 0 in exactly the steady state we care about. A
                    // non-zero total on a line whose miss count is also non-zero means the
                    // misses are refill, not collision -- and resizing the table would make
                    // that worse, because there would be more slots to refill.
                    optics::lens::g_range_clears);
                auto& op = optic_proj_stats();
                const auto att = op.attempts.exchange(0, std::memory_order_relaxed);
                const auto ok = op.scoped_ok.exchange(0, std::memory_order_relaxed);
                const auto fb = op.fell_back.exchange(0, std::memory_order_relaxed);
                const auto ef = op.ensure_failed.exchange(0, std::memory_order_relaxed);
                const optics::lens::packet* const pk_pub = optic_lens_published();
                const optics::lens::packet& pk = pk_pub ? *pk_pub : g_pkt_pool[0];
                const float scr_w = static_cast<float>(menu::get_width());
                const float scr_h = static_cast<float>(menu::get_height());
                const int scr_wi = static_cast<int>(scr_w);
                const int scr_hi = static_cast<int>(scr_h);
                const int land_px = static_cast<int>((pk.centre_landing.x + 1.f) * 0.5f * scr_w);
                const int land_py = static_cast<int>((1.f - pk.centre_landing.y) * 0.5f * scr_h);
                const char* stale = pk.valid ? "" : " [STALE: last packet was REJECTED]";
                // Previous sample of the setup_esp_optic_frame invocation counter, so the
                // radial diagnostic can report how many times the function ran since the
                // last dump. It is reset and re-clamped independently of esp_optic_radial,
                // so the two counters move together ONLY when the calibration path is the
                // one that ran -- which is the whole question.
                static unsigned long long s_radial_calls_last = 0;
                // A counter that jumped backwards would mean the dump and the writer are
                // looking at different processes/threads' copies; assert-by-observation
                // rather than trusting the subtraction.
                const unsigned long long calls_now = game_state::esp_optic_frame_calls;
                const unsigned long long calls_delta =
                    calls_now >= s_radial_calls_last ? calls_now - s_radial_calls_last : 0ull;
                logger::debug(
                    "optic-proj: attempts={} scoped={} fell_back={} ensure_failed={} | "
                    "fell_back no_packet={} proj_failed={} pointwise={} | "
                    "fallback drawn={} culled={} | "
                    "fail_closed={} | "
                    "mask {}x{} of {}x{} | radK_drawn={:.3f} radK_atdump={:.3f}",
                    att, ok, fb, ef,
                    op.fell_back_no_packet.exchange(0, std::memory_order_relaxed),
                    op.fell_back_proj_failed.exchange(0, std::memory_order_relaxed),
                    op.fell_back_pointwise.exchange(0, std::memory_order_relaxed),
                    op.fallback_drawn.exchange(0, std::memory_order_relaxed),
                    op.fallback_culled.exchange(0, std::memory_order_relaxed),
                    // Subset of `drawn + culled` that was refused outright instead of
                    // being drawn from the radial fit. This is the number that should
                    // now carry the ADS-transition cost: `drawn` was 7,342 in the
                    // 2026-10-04 capture and should be 0 across the same windows, with
                    // this taking them instead. If `drawn` is still large while this
                    // stays small, the unclipped draws are coming from somewhere other
                    // than an ensure failure and the guard is in the wrong place.
                    op.fell_back_ensure_culled.exchange(0, std::memory_order_relaxed),
                    pk.valid ? static_cast<int>(pk.mask.size()) : 0,
                    game_state::esp_lens_mask_count, scr_wi, scr_hi,
                    static_cast<double>(game_state::esp_optic_radial_drawn),
                    static_cast<double>(game_state::esp_optic_radial));
                // `radK_drawn` vs `radK_atdump`, and why both are here.
                //
                // This line used to print one field, `radK`, bound to esp_optic_radial. On the
                // 10-03 capture that read `radK=1.000` on every window while the very next
                // line showed `drawn_k=0.1220 final_k=0.1220` for the same window. The
                // conclusion a reader draws from `radK=1.000` -- "the radial fallback draws
                // unzoomed" -- is the opposite of the truth: the fallback draws at k=0.122.
                //
                // The cause is that esp_optic_radial is reset to 1.f UNCONDITIONALLY at the
                // top of setup_esp_optic_frame (game_state.h:33, two writers, one of them the
                // reset) and only then set to k if the optic is actually being used. This
                // 600 ms dump can fire in the window between those two writes, where the
                // value is definitionally the reset and no projection has used it.
                //
                // esp_optic_radial_drawn is the sample taken at the FIRST world_to_screen call
                // of each epoch, which is the value the projection actually consumed. It is
                // sampled once per epoch, not averaged over the window, so treat it as one
                // frame's reading -- but it is the right frame, where esp_optic_radial is not.
                //
                // Both are printed because the pair is what makes the trap checkable. A
                // single field with a plausible name is what let this sit unnoticed.
                //
                // The `optic-radial` line below carries the full writer/consumer cross-check,
                // and it supersedes the `radK`-based reading of the epochs:
                //   ep != set_ep                      -> the unconditional reset was last,
                //                                              so the calibration's k is not
                //                                              what the current frame used
                // and `radK_drawn` is the value that answers it.
                // `calls` is the setup_esp_optic_frame invocation count since the last dump,
                // next to the number of acquire calls -- more calls than overlay frames means
                // a non-ADS pass is resetting the global out from under the consumer.
                logger::debug(
                    "optic-radial: drawn_k={:.4f} drawn_set={:.4f} | atdump_k={:.4f} "
                    "set_k={:.4f} final_k={:.4f} ep={} set_ep={} calls={} calls_since_dump={}",
                    static_cast<double>(game_state::esp_optic_radial_drawn),
                    static_cast<double>(game_state::esp_optic_radial_drawn_set),
                    static_cast<double>(game_state::esp_optic_radial),
                    static_cast<double>(game_state::esp_optic_radial_set),
                    static_cast<double>(game_state::esp_zoom_final_k),
                    game_state::esp_optic_radial_epoch,
                    game_state::esp_optic_radial_set_epoch,
                    game_state::esp_optic_frame_calls,
                    calls_delta);
                s_radial_calls_last = calls_now;
                // NDC spans 2.0 across the screen, so a delta converts with width/2, not
                // width. An earlier version omitted the /2 and reported the lens image
                // as 1316x1316 px on a 1920x1080 screen -- a box taller than the display,
                // which is impossible and briefly read as a real defect.
                logger::debug(
                    "optic-map{}: opticNDC(0,0) lands ndc=({:.4f},{:.4f}) px=({},{} of {}x{}, "
                    "centre {}x{}) | lens image ndc [{:.3f},{:.3f}]..[{:.3f},{:.3f}] "
                    "= {:.0f}x{:.0f} px",
                    stale, static_cast<double>(pk.centre_landing.x),
                    static_cast<double>(pk.centre_landing.y), land_px, land_py, scr_wi, scr_hi,
                    scr_wi / 2, scr_hi / 2,
                    static_cast<double>(pk.quad_lo.x), static_cast<double>(pk.quad_lo.y),
                    static_cast<double>(pk.quad_hi.x), static_cast<double>(pk.quad_hi.y),
                    (pk.quad_hi.x - pk.quad_lo.x) * scr_w * 0.5f,
                    (pk.quad_hi.y - pk.quad_lo.y) * scr_h * 0.5f);
                logger::debug(
                    "optic-mat{}: scales=({:.2f},{:.2f},{:.2f},{:.2f}) shifts=({:.3f},{:.3f},"
                    "{:.3f},{:.3f}) shiftDir=({:.2f},{:.2f},{:.2f},{:.2f})",
                    stale, static_cast<double>(pk.scales.x), static_cast<double>(pk.scales.y),
                    static_cast<double>(pk.scales.z), static_cast<double>(pk.scales.w),
                    static_cast<double>(pk.shifts.x), static_cast<double>(pk.shifts.y),
                    static_cast<double>(pk.shifts.z), static_cast<double>(pk.shifts.w),
                    static_cast<double>(pk.shift_dir.x), static_cast<double>(pk.shift_dir.y),
                    static_cast<double>(pk.shift_dir.z), static_cast<double>(pk.shift_dir.w));
                logger::debug(
                    "optic-cond{}: HC.w={:.5f} |HU.w|={:.5f} |HV.w|={:.5f} gate_margin={:.2e} "
                    "(spec >1e-3) combined.w={:.3e}", stale,
                    static_cast<double>(pk.lens_basis_hc.w),
                    std::fabs(static_cast<double>(pk.lens_basis_hu.w)),
                    std::fabs(static_cast<double>(pk.lens_basis_hv.w)),
                    static_cast<double>(pk.w_gate_margin),
                    static_cast<double>(pk.combined_w));
                // The scene-origin diagnostic: combined.w tracks optic_vp.m15, i.e. the
                // camera's distance from the WORLD ORIGIN. m11 is the sanity check that
                // +0xE8 really holds a projection matrix.
                logger::debug(
                    "optic-vp{}: optic m15={:+.5f} m03={:+.5f} m13={:+.5f} m11={:+.5f} | "
                    "main m15={:+.5f} | combined.w={:+.5f}", stale,
                    static_cast<double>(pk.optic_vp_m15), static_cast<double>(pk.optic_vp_m03),
                    static_cast<double>(pk.optic_vp_m13), static_cast<double>(pk.optic_vp_m11),
                    static_cast<double>(pk.main_vp_m15), static_cast<double>(pk.combined_w));
                // The spec's line-578 corner test, evaluated on the PRIMARY chain.
                logger::debug(
                    "optic-corner{}: agreement={:.2e} ndc (line 578: four optic-NDC corners "
                    "must match imageQuad)", stale,
                    static_cast<double>(pk.corner_agreement_ndc));
                {
                    const auto checks = game_state::esp_mask_cull_checks;
                    const auto rej = game_state::esp_mask_cull_rejected;
                    logger::debug(
                        "optic-cull: mode={} checks={} rejected={} ({:.0f}%) "
                        "fitted_mask_used={} lens_mask_pts={}",
                        game_state::esp_mask_cull_mode_at_count, checks, rej,
                        checks ? 100.0 * static_cast<double>(rej) / static_cast<double>(checks) : 0.0,
                        game_state::esp_mask_cull_fitted_used, game_state::esp_lens_mask_count);
                    game_state::esp_mask_cull_checks = 0;
                    game_state::esp_mask_cull_rejected = 0;
                    game_state::esp_mask_cull_fitted_used = 0;
                }
                // ---- which mask is actually gating the draw ---------------------
                // `esp_ads_mask_allows` short-circuits on esp_ads_mask_mode == 0, and
                // EspModule calls clear_esp_ads_mask() every frame, so mode is 0 and the
                // function is a no-op: the cull counters ABOVE can only ever read zero
                // from is_visible(). The clipping that does happen runs through
                // optic_lens_segment_interval against the FITTED polygon instead.
                //
                // That distinction is the whole reason this line exists. An earlier
                // comment attributed the no-op to esp_ads_mask_half being 0, which is not
                // the gate: half is never read on this path, and a future reader fixing
                // the wrong variable would change nothing while looking busy. The numbers
                // are printed so the claim is checkable rather than believed.
                {
                    const int mode = game_state::esp_ads_mask_mode;
                    const int pts = game_state::esp_lens_mask_count;
                    static int s_last_mode = -1, s_last_pts = -1;
                    static float s_last_half = -1.f;
                    const float half = game_state::esp_ads_mask_half;
                    if (mode != s_last_mode || pts != s_last_pts || half != s_last_half)
                    {
                        s_last_mode = mode;
                        s_last_pts = pts;
                        s_last_half = half;
                        logger::debug(
                            "optic-maskgate: mode={} half={:.2f} fitted_pts={} -> "
                            "esp_ads_mask_allows={} (mode==0 short-circuits), fitted_polygon="
                            "{} is the only live clip",
                            mode, static_cast<double>(half), pts,
                            mode == 0 ? "ALWAYS-TRUE (never culls)" : "active",
                            pts >= 3 ? "present" : "ABSENT (draws unclipped)");
                    }
                }
                // ---- the ONE live clip path, counted --------------------------------
                // Everything above reports on the region GEOMETRY. This reports on whether
                // the geometry is actually being APPLIED, which had never been measured:
                // esp_mask_cull_* is structurally zero, so until this line there was no
                // evidence in any log that section 7 clipping ran at all.
                //
                // `interval_full` and `s7_bare` are the two to watch. A high full-pass
                // count means segments are crossing the glass without being cut, which is
                // the over-coverage symptom arriving by a route that has nothing to do with
                // the ellipse: the mask would be right and the clipping still not happen.
                {
                    const auto& c = game_state::esp_s7;
                    if (c.interval_calls || c.s7_calls) {
                        logger::debug(
                            "optic-s7: interval calls={} ok={} full={} none={} | "
                            "s7 calls={} inside={} outside={} none={} | "
                            "no-complement: fully_inside={} complement_lost={} | "
                            "declined proj={} s7off={} nopacket={} size={} | "
                            "interval declined proj={} nopacket={} size={}",
                            c.interval_calls, c.interval_ok, c.interval_full, c.interval_none,
                            c.s7_calls, c.s7_inside, c.s7_outside, c.s7_none,
                            c.s7_fully_inside, c.s7_complement_lost,
                            c.s7_decl_proj, c.s7_decl_s7, c.s7_decl_nopacket, c.s7_decl_size,
                            c.interval_decl_proj, c.interval_decl_nopacket, c.interval_decl_size);
                        // Only worth saying out loud when it happens. A single lost
                        // complement among thousands is noise; a rising count is a defect
                        // and should not have to be diffed by hand to notice.
                        if (c.s7_complement_lost > 0)
                            logger::warn(std::format(
                                "optic-s7: {} segment(s) CROSSED the lens mask but produced no "
                                "outside piece -- the outside half of that geometry is being "
                                "dropped or resolved from the wrong camera. inside={} "
                                "fully_inside={} complement_lost={}",
                                c.s7_complement_lost, c.s7_inside, c.s7_fully_inside,
                                c.s7_complement_lost));
                        // The no-packet decline, which is a DIFFERENT failure from a lost
                        // complement.
                        //
                        // HISTORY, because the claim this line used to make was true and
                        // then stopped being true:
                        //
                        //   2026-10-01 (four boots): 5198 declines out of 80960 calls,
                        //     6.4%, every other decline cause zero. At that time the
                        //     caller DID draw the segment UNCLIPPED -- the packet absent
                        //     meant no section 7 split, so geometry crossing the glass
                        //     came from one camera. Same visible defect as the
                        //     2026-09-27 tearing bug, reached by a missing mask rather
                        //     than a wrong one.
                        //
                        //   2026-10-04 10:03-10:04: the fallback sites were made
                        //     FAIL-CLOSED. world_to_screen_optic_scoped and
                        //     world_to_screen_optic now return the -1 sentinel when there
                        //     is no packet, and the skeleton path reaches the same
                        //     function through world_to_screen_scoped_only, so
                        //     is_visible rejects it there too. Nothing that could have
                        //     drawn the geometry draws it now.
                        //
                        //   2026-10-04 17:15: checked 27 cases where this warning had
                        //     fired. The geometry was clipped in 27 of 27. The claim was
                        //     false, and it stayed in the log as a standing false alarm
                        //     that a reader would reasonably trust.
                        //
                        // So the counter is still worth printing -- the decline itself is
                        // real, and a 10% window says the packet was not ready -- but the
                        // sentence about UNCLIPPED geometry was a defect claim that has
                        // been measured false, and it was WARN-level. It is DEBUG now.
                        //
                        // It was invisible for a long time: one integer inside a counter
                        // list, and finding it meant aggregating the whole log by hand.
                        //
                        // Threshold, not any. The distribution is bursty, not sustained:
                        // 53 of 66 drain windows had nopacket=0, and the 13 that did ran
                        // 1.7% to 100%. A couple of scattered misses are just the packet not
                        // being ready yet, so warning on every one would train the reader to
                        // ignore the line exactly when a 100% window shows up.
                        if (c.s7_calls > 0)
                        {
                            const double miss_pct = 100.0 * static_cast<double>(c.s7_decl_nopacket)
                                / static_cast<double>(c.s7_calls);
                            if (miss_pct >= 10.0)
                                logger::debug(
                                    "optic-s7: NO PACKET for {}/{} calls ({:.0f}%) -- the section 7 "
                                    "split did not run. The affected geometry was REFUSED, not "
                                    "drawn: every path that could have drawn it fails closed "
                                    "without a packet (world_to_screen_optic_scoped and "
                                    "world_to_screen_optic return the -1 sentinel; the "
                                    "skeleton path goes through world_to_screen_scoped_only -> "
                                    "world_to_screen_optic_scoped, so is_visible rejects it). "
                                    "This was WARN-level and claimed the geometry was 'drawn "
                                    "UNCLIPPED'; that claim was measured false in 27 of 27 "
                                    "cases on 2026-10-04, and this is the same standing false "
                                    "alarm. Demoted to DEBUG.",
                                    c.s7_decl_nopacket, c.s7_calls, miss_pct);
                        }
                        game_state::esp_s7 = {};
                    }
                    // ---- packet rejection duty cycle, per STAGE ------------------
                    // Reported by stage STRING, so there is no classifier to be wrong and
                    // no catch-all bucket to hide 90% of the answer in. The first version
                    // of this classified into four named reasons and the other 18 of the
                    // pipeline's 22 stages landed in `other`, which turned out to be where
                    // the answer was. See region_counters::reject_table.
                    {
                        auto& g = optics::lens::g_region.rejects;
                        const auto total = g.total();
                        const auto built = g.packets_built;
                        if (total > 0 || built > 0)
                        {
                            // Sorted by count, top 6, so the dominant stage is the first
                            // thing on the line rather than whatever happened to be first
                            // in the table.
                            int order[optics::lens::region_counters::reject_table::kSlots];
                            int n = 0;
                            for (int i = 0; i < g.used; ++i) order[n++] = i;
                            for (int a = 0; a < n; ++a)
                                for (int b = a + 1; b < n; ++b)
                                    if (g.count[order[b]] > g.count[order[a]]) {
                                        const int t = order[a]; order[a] = order[b]; order[b] = t;
                                    }
                            std::string top;
                            const int shown = n < 6 ? n : 6;
                            for (int i = 0; i < shown; ++i) {
                                if (i) top += " | ";
                                top += std::format("{}={} ({:.0f}%)", g.name[order[i]],
                                    g.count[order[i]],
                                    100.0 * static_cast<double>(g.count[order[i]])
                                        / static_cast<double>(total));
                            }
                            if (n > shown)
                                top += std::format(" | +{} more stages", n - shown);
                            logger::debug(
                                "optic-rejectcycle: built={} failed={} ({:.0f}% fail) "
                                "stages={}{} :: {}",
                                built, total,
                                100.0 * static_cast<double>(total)
                                    / static_cast<double>(built + total),
                                n, g.overflow ? " OVERFLOW" : "", top);
                            g.reset();
                        }
                    }
                }
                // ---- project_point rejection split (2026-09-27) ---------------
                // behind_optic and behind_main are different failures: the first is a
                // target outside the optic frustum, the second is a lens-local point
                // that ended up behind the MAIN camera. Until now step 4 used fabs(s.w)
                // and silently returned mirrored positions for the latter.
                logger::debug(
                    "optic-pipeline: proj ok={} behind_optic={} behind_main={} "
                    "nonfinite={} bad_packet={}",
                    optics::lens::g_project.ok, optics::lens::g_project.behind_optic,
                    optics::lens::g_project.behind_main, optics::lens::g_project.nonfinite,
                    optics::lens::g_project.bad_packet);
                optics::lens::g_project = {};
                // ---- section 7 region split (2026-09-27) ----------------------
                // How much ESP actually lands OUTSIDE the fitted lens mask. What happens
                // there is a mode choice, not a constant: a magnified scope shows HOUSING
                // outside the glass so that region must be culled, while a 1x optic renders
                // the eye view so the spec's second main-camera pass applies. `periph`
                // echoes which is active, because the two produce completely different
                // correct-looking output and the log has to tell them apart.
                logger::debug(
                    "optic-region: inside={} outside={} no_mask={} cover={:.1f}% "
                    "max_outside={:.0f}px (periphery={})",
                    optics::lens::g_region.inside, optics::lens::g_region.outside,
                    optics::lens::g_region.no_mask,
                    100.0 * static_cast<double>(optics::lens::g_region.mask_cover_frac),
                    static_cast<double>(optics::lens::g_region.max_outside_px),
                    game_state::esp_optic_periphery
                        == game_state::optic_periphery::cull ? "cull" : "main_camera");
                optics::lens::g_region = {};

                // ---- lens image size gate (2026-09-29) -------------------------
                // Reported only on CHANGE, because the baseline drifts by design and
                // printing it every dump would bury the number that matters.
                //
                // `rej` climbing while `rebase` stays 0 is the healthy state: the gate
                // is catching post-rebuild collapses and dropping them. `rebase`
                // climbing would mean it is firing on genuine optic changes and had to
                // re-learn the baseline -- which is the escape hatch doing its job, but
                // loudly enough to notice if it happens every rebuild.
                {
                    const optics::lens::lens_image_size_gate& g = optics::lens::g_lens_size;
                    static unsigned long long s_rej = ~0ull, s_reb = ~0ull, s_deg = ~0ull;
                    static bool s_have = false;
                    // Suppressed until a baseline exists. The first version printed
                    // unconditionally on its first sighting, so on a run where the bbox
                    // was zero every frame the ONLY line this gate ever emitted was
                    // `baseline=0.0000x0.0000 ... rej=0` -- actively misleading, and the
                    // one line that had to be read carefully to notice the gate was
                    // rejecting the bulk of packets while its own counter said zero.
                    if ((g.have || g.degenerate) &&
                        (!s_have || g.rejects != s_rej || g.rebaselines != s_reb ||
                            g.degenerate != s_deg))
                    {
                        s_have = true;
                        s_rej = g.rejects;
                        s_reb = g.rebaselines;
                        s_deg = g.degenerate;
                        logger::debug(
                            "optic-lenssize: baseline={:.4f}x{:.4f} ndc rej={} degen={} "
                            "rebase={} last_bad={:.4f}x{:.4f}",
                            static_cast<double>(g.ref_w), static_cast<double>(g.ref_h),
                            g.rejects, g.degenerate, g.rebaselines,
                            static_cast<double>(g.seen_w), static_cast<double>(g.seen_h));
                    }
                }
                // ---- section 7 dispatch (2026-09-27) ---------------------------
                // `left_scoped` climbing while `main_outside` stays at zero would mean
                // the main camera was never published, so the periphery silently stayed
                // magnified -- the entire point of the pass lost. The toggle is echoed
                // here so a run is attributable.
                //
                // `culled` is the number that says whether the boundary is doing
                // anything. It expresses the check the main-camera-only version could not:
                // routing proves the pass RAN, not that its result is right, which is how
                // a wrong periphery read as success for a day. If `culled` stays at zero
                // while `segs inside` climbs, something is still drawing past the glass.
                logger::debug(
                    "optic-s7: on={} periph={} pts scoped_inside={} culled={}"
                    " main_outside={} left_scoped={} | segs inside={} outside_pieces={}"
                    " nearplane_drop={} | box_culled={} head_culled={} fov_self={}"
                    " fov_corrected={} fov_skipped={} fov_unavailable={}",
                    game_state::esp_optic_s7 ? 1 : 0,
                    game_state::esp_optic_periphery
                        == game_state::optic_periphery::cull ? 0 : 1,
                    optics::lens::g_s7.inside_drawn_scoped,
                    optics::lens::g_s7.outside_culled,
                    optics::lens::g_s7.outside_drawn_main,
                    optics::lens::g_s7.outside_left_scoped,
                    optics::lens::g_s7.seg_inside,
                    optics::lens::g_s7.seg_outside_pieces,
                    optics::lens::g_s7.seg_dropped_nearplane,
                    optics::lens::g_s7.box_culled,
                    optics::lens::g_s7.head_culled,
                    optics::lens::g_s7.fov_self_in_chain,
                    optics::lens::g_s7.fov_self_corrected,
                    optics::lens::g_s7.fov_scale_skipped,
                    optics::lens::g_s7.fov_scale_unavailable);
                optics::lens::g_s7 = {};
                // ---- sight flap (2026-09-27) -----------------------------------
                // The user-visible symptom this retires was "ESP zoom takes a few ticks
                // to switch". `suppressed` is the direct measurement: it counts the
                // pointer mismatches that were NOT treated as staleness because the two
                // sights were measured to produce interchangeable routes. Non-zero while
                // `optic-packet: invalid` is absent means the flap is being absorbed
                // instead of costing a rebuild each time.
                if (optics::lens::g_flap.suppressed || optics::lens::g_flap.rebuilds) {
                    logger::debug(
                        "optic-flap: suppressed={} rebuilds={} verdict={} (a={} b={})",
                        optics::lens::g_flap.suppressed, optics::lens::g_flap.rebuilds,
                        !g_optic_lens.equiv_measured ? "unmeasured"
                            : (g_optic_lens.equiv_same ? "interchangeable" : "distinct"),
                        static_cast<unsigned>(g_optic_lens.equiv_sight_a),
                        static_cast<unsigned>(g_optic_lens.equiv_sight_b));
                    optics::lens::g_flap = {};
                }
                // ---- pose gate detail (2026-09-27) ----------------------------
                // Printed only on frames where the gate actually rejected, and only
                // when the numbers have not simply not changed since the last
                // rejection -- otherwise a persistently failing gate floods the log at
                // the throttle rate with the same two numbers.
                if (optics::lens::g_pose_reject.valid)
                {
                    static float s_last_deg = -1.f, s_last_org = -1.f;
                    const auto& pr = optics::lens::g_pose_reject;
                    if (pr.main_deg != s_last_deg || pr.main_org != s_last_org ||
                        pr.optic_deg != s_last_deg || pr.optic_org != s_last_org)
                    {
                        logger::debug(
                            "optic-pose: REJECT main(deg={:.4f} org={:.5f}) "
                            "optic(deg={:.4f} org={:.5f})  [tol deg={:.2f} org={:.4f}]\n"
                            "  main  pos=({:.3f},{:.3f},{:.3f}) |pos|={:.4f}  view_org=({:.3f},{:.3f},{:.3f}) |vorg|={:.4f}\n"
                            "  optic pos=({:.3f},{:.3f},{:.3f}) |pos|={:.4f}  view_org=({:.3f},{:.3f},{:.3f}) |vorg|={:.4f}\n"
                            "  If org ~= |view_org| then R_view.pos contributed nothing, i.e. pos is (0,0,0):"
                            " the Transform read failed, not the matrix.",
                            static_cast<double>(pr.main_deg),
                            static_cast<double>(pr.main_org),
                            static_cast<double>(pr.optic_deg),
                            static_cast<double>(pr.optic_org),
                            static_cast<double>(optics::lens::kPoseAxisTolDeg),
                            static_cast<double>(optics::lens::kPoseOriginTol),
                            static_cast<double>(pr.main_pos[0]), static_cast<double>(pr.main_pos[1]),
                            static_cast<double>(pr.main_pos[2]),
                            static_cast<double>(std::sqrt(
                                pr.main_pos[0] * pr.main_pos[0] + pr.main_pos[1] * pr.main_pos[1]
                                + pr.main_pos[2] * pr.main_pos[2])),
                            static_cast<double>(pr.main_vorg[0]), static_cast<double>(pr.main_vorg[1]),
                            static_cast<double>(pr.main_vorg[2]),
                            static_cast<double>(std::sqrt(
                                pr.main_vorg[0] * pr.main_vorg[0] + pr.main_vorg[1] * pr.main_vorg[1]
                                + pr.main_vorg[2] * pr.main_vorg[2])),
                            static_cast<double>(pr.optic_pos[0]), static_cast<double>(pr.optic_pos[1]),
                            static_cast<double>(pr.optic_pos[2]),
                            static_cast<double>(std::sqrt(
                                pr.optic_pos[0] * pr.optic_pos[0] + pr.optic_pos[1] * pr.optic_pos[1]
                                + pr.optic_pos[2] * pr.optic_pos[2])),
                            static_cast<double>(pr.optic_vorg[0]), static_cast<double>(pr.optic_vorg[1]),
                            static_cast<double>(pr.optic_vorg[2]),
                            static_cast<double>(std::sqrt(
                                pr.optic_vorg[0] * pr.optic_vorg[0] + pr.optic_vorg[1] * pr.optic_vorg[1]
                                + pr.optic_vorg[2] * pr.optic_vorg[2])));
                        // Per-axis, for whichever camera actually failed.
                        //
                        // 2026-09-29: added because `org` was a bare magnitude, and a
                        // magnitude cannot distinguish the two live hypotheses. Reading
                        // `local` (the error in view space) alongside `pos` (the
                        // Transform's world position) and `view_org` (the origin the
                        // view matrix implies) separates them immediately:
                        //   pos near the player, view_org 59 m away -> the view matrix's
                        //       own translation is stale or belongs to another camera
                        //   pos itself 59 m out -> the Transform read is the liar
                        // A dominant Z component in `local` means the two disagree along
                        // the view axis, which is a different fault from lateral drift.
                        //
                        // The prose interpretation deliberately stays in the code comment
                        // on pose_reject_detail rather than in the log: it was seven
                        // lines of speculation printed on every rejection, and it went
                        // stale the moment a second magnitude appeared.
                        {
                            const char* names[2] = { "main", "optic" };
                            const optics::lens::pose_axis_detail* ax[2] = {
                                &pr.main_axis, &pr.optic_axis };
                            const float orgs[2] = { pr.main_org, pr.optic_org };
                            for (int i = 0; i < 2; ++i)
                            {
                                // Only the camera that failed. A camera that agreed
                                // contributes a row of zeros, which reads as noise.
                                if (orgs[i] <= optics::lens::kPoseOriginTol) continue;
                                const auto& a = *ax[i];
                                logger::debug(
                                    "optic-pose:   {} pos=({:.3f},{:.3f},{:.3f}) "
                                    "view_org=({:.3f},{:.3f},{:.3f}) "
                                    "err=({:.3f},{:.3f},{:.3f})",
                                    names[i],
                                    static_cast<double>(a.world_pos.x),
                                    static_cast<double>(a.world_pos.y),
                                    static_cast<double>(a.world_pos.z),
                                    static_cast<double>(a.view_origin.x),
                                    static_cast<double>(a.view_origin.y),
                                    static_cast<double>(a.view_origin.z),
                                    static_cast<double>(a.local.x),
                                    static_cast<double>(a.local.y),
                                    static_cast<double>(a.local.z));
                            }
                        }
                        s_last_deg = pr.main_deg;
                        s_last_org = pr.main_org;
                    }
                    optics::lens::g_pose_reject.valid = false;
                }

                // ---- pose retry (2026-09-29) --------------------------------------
                // Reported on change. `recovered` climbing is the whole point: it counts
                // frames that used to be rejected outright -- putting ESP on the radial
                // fallback -- and now go through the scoped path.
                //
                // `max_us` is the empirical answer to the 6 ms question that was previously
                // settled by argument. A retry is ~5 native reads; if `max_us` ever
                // approaches 6000 the spec's bound is a real constraint rather than a
                // formality, and the OVER/within tag says so without anyone having to
                // compute it.
                {
                    const optics::lens::pose_retry_note& r = optics::lens::g_pose_retry;
                    static unsigned long long s_att = 0, s_rec = 0;
                    if (r.attempts != s_att || r.recovered != s_rec)
                    {
                        s_att = r.attempts;
                        s_rec = r.recovered;
                        logger::debug(
                            "optic-retry: attempts={} recovered={} last={:.0f}us "
                            "max={:.0f}us (spec {:.0f}us: {})",
                            r.attempts, r.recovered, r.last_us, r.max_us,
                            optics::lens::kPoseRetryBoundUs,
                            r.max_us > optics::lens::kPoseRetryBoundUs ? "OVER" : "within");
                    }
                }

                // ---- root-position filter outcome (2026-09-28) -------------------
                // DELIBERATELY OUTSIDE the `g_pose_reject.valid` branch above.
                //
                // It was originally placed inside, which was wrong in a way that made the
                // instrumentation useless: the note only printed when the pose gate
                // REJECTED, and the filter only ever runs when the packet is CONSISTENT
                // (the spec forbids repairing an inconsistent one). So the two conditions
                // are mutually exclusive and the line could never have fired. First run
                // confirmed it: zero `optic-root` lines in 47109 log lines, on a run where
                // the gate never rejected.
                {
                    const optics::lens::root_filter_note& rf =
                        optics::lens::g_root_filter_note;
                    static bool s_last_applied = false;
                    static float s_last_mm = -1.f;
                    static bool s_last_consistent = false;
                    static const char* s_last_why = nullptr;
                    // Separate flag rather than a sentinel in s_last_consistent.
                    // The int -1 that used to sit there was doing this job: it can
                    // never equal a bool, so the first sample always logged. A bool
                    // cannot hold that state, and quietly dropping the first-run
                    // guarantee would be a worse defect than the warning this
                    // replaces (C4805, 34 instances across the TUs reaching here).
                    static bool s_have_sample = false;
                    if (!s_have_sample ||
                        rf.applied != s_last_applied ||
                        rf.cand_mm != s_last_mm ||
                        rf.packet_consistent != s_last_consistent ||
                        rf.why_not != s_last_why)
                    {
                        s_have_sample = true;
                        s_last_applied = rf.applied;
                        s_last_mm = rf.cand_mm;
                        s_last_consistent = rf.packet_consistent;
                        s_last_why = rf.why_not;
                        // `cand` is the magnitude considered; `applied_mm` is what was
                        // written. They differ on the refusal path, and printing only
                        // the latter made every over-budget rejection read as 0.00 mm.
                        // cand_mm is -1 when no candidate was computed at all.
                        const std::string cand = rf.cand_mm < 0.f
                            ? "n/a"
                            : std::format("{:.2f}mm", static_cast<double>(rf.cand_mm));
                        logger::debug(
                            "optic-root: applied={} cand={} applied_mm={:.2f}mm "
                            "hands_self={} packet_ok={} -- {}",
                            rf.applied ? 1 : 0,
                            cand,
                            static_cast<double>(rf.applied_mm),
                            rf.have_hands_self ? 1 : 0,
                            rf.packet_consistent ? 1 : 0,
                            rf.why_not);
                        // ACTIVE INVESTIGATION: the per-frame series behind the
                        // 600 ms line above. `optic-root:` is sampled on the dump
                        // cadence, so it can only ever show DRIFT; the reported
                        // symptom is per-frame shake, which this is the first
                        // measurement of. See root_frame_summary() for what each
                        // column decides.
                        if (logger::debug_enabled()) {
                            // 1024, not 512: the summary now appends a
                            // suspicious-frame report after the distribution, and with
                            // a worst-frame record present the two together exceed 512.
                            // The function clamps rather than overflowing, but a
                            // truncated diagnostic is worse than none -- the half that
                            // gets cut is the half that answers the question.
                            char buf[1024];
                            optics::lens::root_frame_summary(buf, sizeof(buf));
                            logger::debug(buf);
                            // The lens-size gate's PER-FRAME decisions, on its own
                            // buffer: `reject_run_max` against `kRebaselineMs` is the
                            // finding, and folding it into the root line would bury it
                            // in an unrelated summary.
                            char lbuf[768];
                            optics::lens::lens_size_frame_summary(lbuf, sizeof(lbuf));
                            logger::debug(lbuf);
                        }
                    }
                }
                perf = perf_accum{};   // drain
            }

            // State-change banner: makes a combined multi-experiment run attributable.
            //
            // cull_mode is deliberately NOT part of the dedupe key. In dual mode the two
            // passes alternate mode 1 and 2 on every single frame, so including it made
            // this "on change" banner fire twice per frame -- observed 2026-09-27 as a
            // wall of near-identical lines. The cull counters already report it.
            {
                static std::string s_last_state;
                const std::string state = std::format(
                    "dual={} using_optic={} scope_zoom={:.2f} packet={}",
                    game_state::esp_zoom_dual ? 1 : 0,
                    game_state::esp_zoom_using_optic ? 1 : 0,
                    static_cast<double>(game_state::esp_zoom_scope_zoom),
                    game_state::esp_zoom_packet_valid ? "valid" : "FALLBACK");
                if (state != s_last_state)
                {
                    s_last_state = state;
                    logger::info(std::format(
                        "optic-state: {} cull_mode={} | auto_k={:.3f} user_k={:.3f} "
                        "final_k={:.3f}{}",
                        state, game_state::esp_mask_cull_mode_at_count,
                        static_cast<double>(game_state::esp_zoom_auto_k),
                        static_cast<double>(game_state::esp_zoom_user_k),
                        static_cast<double>(game_state::esp_zoom_final_k),
                        game_state::esp_zoom_k_clamped ? " CLAMPED[0.0625,1.0]" : ""));
                }
            }
        }

        // Publish the real lens opening as the ESP/aim mask (menu pixels, CCW).
        // The NDC polygon is CCW y-up; the pixel conversion flips Y, so the point
        // order is reversed to keep the polygon CCW for game_state's test.
        const optics::lens::packet* const pub = optic_lens_published();
        if (pub) {
            const float w = static_cast<float>(menu::get_width());
            const float h = static_cast<float>(menu::get_height());
            int n = 0;
            const auto& mask = pub->mask;
            for (int i = static_cast<int>(mask.size()) - 1; i >= 0 && n < 64; --i, ++n) {
                game_state::esp_lens_mask_px[n * 2] = (mask[i].x + 1.f) * w * 0.5f;
                game_state::esp_lens_mask_px[n * 2 + 1] = (1.f - mask[i].y) * h * 0.5f;
            }
            game_state::esp_lens_mask_count = n;
        } else {
            game_state::esp_lens_mask_count = 0;
        }
        return pub != nullptr;
    }

    // Expose the visible-region mask (main-screen NDC) for module-side clipping.
    inline const optics::lens::packet* optic_lens_packet() {
        optic_lens_ensure_frame();
        return optic_lens_published();
    }

    // Visible interval [t0, t1] (within [0,1]) of a menu-space segment inside the
    // real lens mask (fitted to the scope opening). Only meaningful while the
    // optic pass is active — returns false otherwise or when the pipeline has no
    // valid packet this frame (caller draws unclipped, legacy behavior).
    inline bool optic_lens_segment_interval(const unity::vector3& a, const unity::vector3& b,
        float& t0, float& t1) {
        ++game_state::esp_s7.interval_calls;
        if (!game_state::esp_optic_proj) { ++game_state::esp_s7.interval_decl_proj; return false; }
        const optics::lens::packet* p = optic_lens_packet();
        if (!p) { ++game_state::esp_s7.interval_decl_nopacket; return false; }
        const float w = static_cast<float>(menu::get_width());
        const float h = static_cast<float>(menu::get_height());
        if (w < 1.f || h < 1.f) { ++game_state::esp_s7.interval_decl_size; return false; }
        const auto to_ndc = [w, h](const unity::vector3& s) {
            return optics::lens::v2{s.x / w * 2.f - 1.f, 1.f - s.y / h * 2.f};
        };
        const bool clipped = optics::lens::clip_segment(*p, to_ndc(a), to_ndc(b), t0, t1);
        if (!clipped) {
            // Returned false means the segment has no inside portion, so the caller draws
            // it unclipped. That is the correct outcome for a segment entirely outside the
            // glass -- but it is indistinguishable from "the mask is wrong" without a count.
            ++game_state::esp_s7.interval_none;
            return false;
        }
        ++game_state::esp_s7.interval_ok;
        // "Nothing was actually cut" is a distinct outcome from "cut down to a sliver",
        // and it is the one that would make an over-coverage report look like a
        // projection problem instead of a mask problem. 1e-3 in t is a fraction of a
        // pixel on any realistic ESP segment, so treat it as a full pass.
        if (t0 <= 1e-3f && t1 >= 1.f - 1e-3f)
            ++game_state::esp_s7.interval_full;
        return true;
    }

    // ---- section 7 segment split (docs/optic_idea.md line 574) --------------------
    //
    //   "For the main-camera pass, remove the interval inside the mask; the remaining
    //    zero, one or two pieces stay visible. A segment crossing a camera's near plane
    //    needs homogeneous near-plane clipping before perspective division. Never
    //    connect a behind-camera endpoint to a projected endpoint."
    //
    // So one segment yields up to THREE screen pieces from two different cameras:
    //   * the INSIDE interval, projected with the optic chain (what
    //     optic_lens_segment_interval already returns);
    //   * the COMPLEMENT -- [0,t0] and [t1,1] -- projected with the MAIN camera, giving
    //     the "zero, one or two pieces".
    //
    // The complement is derived from the SAME parametric interval the inside clip
    // returns, so the pieces meet exactly at the mask boundary with no gap and no
    // overlap. Endpoints behind the main camera are DROPPED, not divided through, per
    // the near-plane rule -- the same class of defect as the `fabs(s.w)` in
    // project_point.
    struct s7_segment {
        bool has_inside = false;
        ImVec2 in_a{}, in_b{};                       // optic chain, menu pixels
        int outside_count = 0;
        ImVec2 out_a[2]{}, out_b[2]{};               // main camera, menu pixels
    };

    // Section 7 dispatch, as a decision the CALLER can decline.
    //
    // 2026-09-27, user report: "if an ESP skeleton goes past the scope it gets stretched
    // and placed in both places". Cause, and it is a design error rather than a tuning
    // one: the per-point dispatch inside world_to_screen_optic fires INDEPENDENTLY for
    // every world point. Any geometry built from more than one point therefore mixes
    // coordinate systems whenever its points straddle the mask --
    //
    //   compute_player_box_layout:  height = |head_screen.y - feet_screen.y|
    //   with head inside  -> optic-chain y
    //        and feet outside -> main-camera y
    //
    // which is a subtraction across two different projections. The box tears, and a
    // skeleton straddling the glass has every bone resolved independently, so the figure
    // appears in both regions and the segments between them stretch across the screen.
    //
    // Per-point dispatch is only meaningful for genuinely INDEPENDENT points -- a text
    // label, a radar symbol -- where there is nothing to be consistent with. For anything
    // connected the two endpoints of a piece must come from the SAME camera, and that is
    // exactly what the spec's two-pass language describes. So connected geometry asks for
    // `world_to_screen_scoped_only` (defined below, next to the scoped projection) and
    // applies the two-pass segment split; standalone points keep the per-point dispatch.
    // Boxes take a middle road -- one camera chosen per box -- which is coherent but not
    // yet the spec's per-segment split; see EspModule::compute_player_box_layout.


    inline bool optic_lens_segment_s7(const unity::vector3& wa, const unity::vector3& wb,
                                      s7_segment& out) {
        out = s7_segment{};
        ++game_state::esp_s7.s7_calls;
        if (!game_state::esp_optic_proj) { ++game_state::esp_s7.s7_decl_proj; return false; }
        if (!game_state::esp_optic_s7) { ++game_state::esp_s7.s7_decl_s7; return false; }
        const optics::lens::packet* p = optic_lens_packet();
        // The one decline cause that silently degrades the picture: no packet means the
        // caller falls back to drawing the whole segment, so the section 7 split does not
        // happen and geometry crosses the glass boundary. Counted on its own because it is
        // the only one of the four that is a data problem rather than a toggle.
        if (!p) { ++game_state::esp_s7.s7_decl_nopacket; return false; }
        const float w = static_cast<float>(menu::get_width());
        const float h = static_cast<float>(menu::get_height());
        if (w < 1.f || h < 1.f) { ++game_state::esp_s7.s7_decl_size; return false; }

        // The mask is defined in the OPTIC projection's screen space, so both ends are
        // projected with the optic chain before the inside test.
        optics::lens::v2 oa{}, ob{};
        if (!optics::lens::project_point(*p, optics::lens::v3{wa.x, wa.y, wa.z}, w, h, oa))
            return false;
        if (!optics::lens::project_point(*p, optics::lens::v3{wb.x, wb.y, wb.z}, w, h, ob))
            return false;
        const auto to_ndc = [w, h](float x, float y) {
            return optics::lens::v2{x / w * 2.f - 1.f, 1.f - y / h * 2.f};
        };

        float t0 = 0.f, t1 = 1.f;
        const bool has_inside =
            optics::lens::clip_segment(*p, to_ndc(oa.x, oa.y), to_ndc(ob.x, ob.y), t0, t1)
            && t1 > t0;
        if (has_inside) {
            out.has_inside = true;
            out.in_a = {oa.x + (ob.x - oa.x) * t0, oa.y + (ob.y - oa.y) * t0};
            out.in_b = {oa.x + (ob.x - oa.x) * t1, oa.y + (ob.y - oa.y) * t1};
            ++optics::lens::g_s7.seg_inside;
        }

        // Main camera, needed for the complement. Without it there is no second pass.
        Il2CppObject* const fps = g_esp_fps_cam.load(std::memory_order_acquire);
        if (!fps) return has_inside;

        // The complement of [t0,t1] within [0,1]: the two outside intervals.
        const float a_lo[2] = {0.f, has_inside ? t1 : 0.f};
        const float a_hi[2] = {has_inside ? t0 : 0.f, 1.f};
        for (int piece = 0; piece < 2; ++piece) {
            const float a = a_lo[piece], b = a_hi[piece];
            if (!(b > a)) continue;
            // Lerp in WORLD space, then project each end with the main camera. Lerping
            // world endpoints rather than screen pixels is what makes these pieces
            // correct: the two projections do not agree off-mask, so interpolating in
            // one projection's screen space and re-projecting would be wrong.
            unity::vector3 p0{wa.x + (wb.x - wa.x) * a, wa.y + (wb.y - wa.y) * a,
                                     wa.z + (wb.z - wa.z) * a};
            unity::vector3 p1{wa.x + (wb.x - wa.x) * b, wa.y + (wb.y - wa.y) * b,
                                     wa.z + (wb.z - wa.z) * b};
            unity::vector3 s0 = world_to_screen_fps(fps, p0, 1.f);
            unity::vector3 s1 = world_to_screen_fps(fps, p1, 1.f);
            const bool nonfinite = !std::isfinite(s0.x) || !std::isfinite(s0.y)
                || !std::isfinite(s1.x) || !std::isfinite(s1.y);
            if (nonfinite) continue;
            // Near-plane rule (docs/optic_idea.md section 7): homogeneous clip before
            // perspective division. Dropping the piece is the fallback for the degenerate
            // case (both ends behind); a straddler is clipped to the near-plane crossing
            // so the in-front remainder survives.
            {
                const bool behind0 = s0.z <= 0.01f;
                const bool behind1 = s1.z <= 0.01f;
                if (behind0 && behind1) {
                    ++optics::lens::g_s7.seg_dropped_nearplane;
                    continue;
                }
                if (behind0 || behind1) {
                    float t_lo = 0.f, t_hi = 1.f;
                    const bool lo_behind = behind0;
                    for (int it = 0; it < 16; ++it) {
                        const float tm = 0.5f * (t_lo + t_hi);
                        const unity::vector3 wm{
                            p0.x + (p1.x - p0.x) * tm,
                            p0.y + (p1.y - p0.y) * tm,
                            p0.z + (p1.z - p0.z) * tm};
                        const unity::vector3 sm = world_to_screen_fps(fps, wm, 1.f);
                        const bool m_behind = sm.z <= 0.01f;
                        if (m_behind == lo_behind) t_lo = tm; else t_hi = tm;
                    }
                    const float t_cross = 0.5f * (t_lo + t_hi);
                    const unity::vector3 p_cross{
                        p0.x + (p1.x - p0.x) * t_cross,
                        p0.y + (p1.y - p0.y) * t_cross,
                        p0.z + (p1.z - p0.z) * t_cross};
                    const unity::vector3 s_cross = world_to_screen_fps(fps, p_cross, 1.f);
                    if (s_cross.z <= 0.01f) {
                        ++optics::lens::g_s7.seg_dropped_nearplane;
                        continue;
                    }
                    if (behind0) { p0 = p_cross; s0 = s_cross; }
                    else { p1 = p_cross; s1 = s_cross; }
                }
            }
            out.out_a[out.outside_count] = {s0.x, s0.y};
            out.out_b[out.outside_count] = {s1.x, s1.y};
            ++out.outside_count;
            ++optics::lens::g_s7.seg_outside_pieces;
        }
        const bool produced = out.has_inside || out.outside_count > 0;
        if (out.has_inside) ++game_state::esp_s7.s7_inside;
        if (out.outside_count > 0) ++game_state::esp_s7.s7_outside;
        // Split the "inside but no complement" case, because it is two different outcomes
        // and 97% of them being one of them is exactly the kind of thing worth checking
        // rather than assuming. See s7_counters for the distinction and why it matters.
        //
        // 1e-3 in t is a fraction of a pixel on any realistic ESP segment, so it separates
        // "the whole segment was inside" from "a real piece was cut" without a judgement
        // call about what counts as a crossing.
        if (out.has_inside && out.outside_count == 0)
        {
            if (t0 <= 1e-3f && t1 >= 1.f - 1e-3f) ++game_state::esp_s7.s7_fully_inside;
            else ++game_state::esp_s7.s7_complement_lost;
        }
        if (!produced) ++game_state::esp_s7.s7_none;
        return produced;
    }

    // Forward declaration: world_to_screen_optic_scoped (below) and world_to_screen_optic
    // both call optic_lens_circle for the inside/outside split; its definition sits with
    // optic_point_in_circle beside optic_pick_region below, keeping the region decision in
    // one place.
    inline bool optic_lens_circle(float& cx, float& cy, float& radius, const float radial_scale);

    // Always the optic chain — no section 7 per-point dispatch. This is the coherent
    // primitive for building geometry out of several world points: every point comes
    // from the same projection, so a box's height or a bone's length is a real distance.
    // The two-pass split is then applied to the resulting SEGMENTS, not to the points.
    inline unity::vector3 world_to_screen_optic_scoped(Il2CppObject* optic,
        unity::vector3 world_point) {
        optic_proj_stats().attempts.fetch_add(1, std::memory_order_relaxed);
        // Fail-closed flag, and deliberately NOT named `no_packet`: it is also set when
        // ensure_frame() itself returns false, which is a different condition with the
        // same consequence. Both mean "no packet for this frame".
        bool ensure_broke = false;
        if (optic_lens_ensure_frame()) {
            const optics::lens::packet* const pk = optic_lens_published();
            if (!pk) {
                ensure_broke = true;
                optic_proj_stats().ensure_failed.fetch_add(1, std::memory_order_relaxed);
            } else {
                optics::lens::v2 px{};
                const float w = static_cast<float>(menu::get_width());
                const float h = static_cast<float>(menu::get_height());
                if (optics::lens::project_point(*pk,
                        optics::lens::v3{world_point.x, world_point.y, world_point.z},
                        w, h, px)) {
                    optic_proj_stats().scoped_ok.fetch_add(1, std::memory_order_relaxed);
                    ++optics::lens::g_s7.inside_drawn_scoped;
                    return {px.x, px.y, 1.f};
                }
                // The packet was fine and the POINT was refused. This is the branch that
                // turned out to be 51.2% of attempts while reading as a packet problem.
                // It is NOT a pipeline failure and keeps the fallback below: a point
                // outside the lens opening is supposed to be drawn the normal way.
                optic_proj_stats().fell_back_proj_failed.fetch_add(1, std::memory_order_relaxed);
            }
        } else {
            ensure_broke = true;
            optic_proj_stats().ensure_failed.fetch_add(1, std::memory_order_relaxed);
        }
        if (ensure_broke)
            optic_proj_stats().fell_back_no_packet.fetch_add(1, std::memory_order_relaxed);
        optic_proj_stats().fell_back.fetch_add(1, std::memory_order_relaxed); // total, kept
        // SCOPED PROJECTION RETIRED (2026-12-01): the mesh-derived scoped mapping is gone
        // (build_route no longer reads the lens mesh, so acquire_packet never builds a
        // packet). There is no mask/section-7 split to evaluate, so the optic zoom is the
        // CPU-side radial fit below -- now the ONLY optic projection.
        const unity::vector3 raw = unity::world_to_screen_point(optic, world_point);
        const float cam_w = static_cast<float>(unity::camera_pixel_width(optic));
        const float cam_h = static_cast<float>(unity::camera_pixel_height(optic));
        // Same object-zoom fix as world_to_screen_optic's fallback: keep the optic
        // camera's FOV magnification (radial_scale 1.f) instead of shrinking by
        // game_state::esp_optic_radial (1/magnification), which cancelled it.
        const unity::vector3 out = map_optic_pixels_to_menu(raw.x, raw.y, raw.z, cam_w, cam_h,
            1.f);

        // INSIDE/OUTSIDE SPLIT (2026-12-07). Same discriminator as world_to_screen_optic,
        // so the connected-geometry path (boxes/skeleton, via world_to_screen_scoped_only)
        // and the per-point path (labels) never disagree on which camera a point belongs
        // to. This function has no radial_scale parameter, so the circle reads the
        // frame-calibrated game_state::esp_optic_radial.
        //
        // No boundary (optic_lens_circle false: esp_lens_proj_seq == 0, RecordLens not
        // published) is OUTSIDE, not inside. Fail-closed-to-inside magnified every label
        // when the hook never ran; with no glass there is nothing to be inside, so the
        // point takes the periphery path (cull, or main camera at 1x). (2026-12-13)
        if (out.z > 0.01f && game_state::esp_optic_s7)
        {
            float cx, cy, radius;
            const bool have_circle = optic_lens_circle(cx, cy, radius, game_state::esp_optic_radial);
            bool inside = false;
            if (have_circle)
            {
                const float dx = out.x - cx;
                const float dy = out.y - cy;
                inside = (dx * dx + dy * dy <= radius * radius);
            }
            if (inside)
            {
                ++optics::lens::g_s7.inside_drawn_scoped;
            }
            else
            {
                if (game_state::esp_optic_periphery == game_state::optic_periphery::cull)
                {
                    ++optics::lens::g_s7.outside_culled;
                    return {0.f, 0.f, -1.f};
                }
                Il2CppObject* const fps = g_esp_fps_cam.load(std::memory_order_acquire);
                if (fps)
                {
                    ++optics::lens::g_s7.outside_drawn_main;
                    return world_to_screen_fps(fps, world_point, 1.f);
                }
                // No main camera published: keep the magnified position.
            }
        }

        // Counted here rather than at the draw site because the decision is already made:
        // is_visible() rejects on z first, so a fallback result with z <= 0.01 is culled
        // and a result in front of the camera may be drawn. The bounds test is applied
        // after, so this is the "in front" half only -- which is the half that decides
        // whether the fallback is MISPLACING geometry or merely discarding it.
        if (out.z > 0.01f) optic_proj_stats().fallback_drawn.fetch_add(1, std::memory_order_relaxed);
        else optic_proj_stats().fallback_culled.fetch_add(1, std::memory_order_relaxed);
        return out;
    }

    // Section 7 opt-out for callers that build CONNECTED geometry. Always the optic chain
    // (or the plain eye path when not on the optic camera); never the per-point dispatch.
    // Every point then comes from one projection, so a box's height or a bone's length is
    // a real distance, and the two-pass segment split decides which camera each PIECE is
    // drawn with.
    inline unity::vector3 world_to_screen_scoped_only(Il2CppObject* camera,
        unity::vector3 world_point, float zoom) {
        if (game_state::esp_optic_proj && camera && camera == game_state::esp_optic_cam)
            return world_to_screen_optic_scoped(camera, world_point);
        return world_to_screen_fps(camera, world_point, zoom);
    }

    // ---- periphery decision for CONNECTED geometry, resolved once ----------------
    //
    // 2026-09-27, user report: "in case where we're not culling (second mode, both) ESP
    // objects still drift away multiplied by lens."
    //
    // The per-point dispatch in world_to_screen_optic routes INDEPENDENT points, and the
    // log proves it runs (`main_outside` 1945-2697 per drain under periph=1). The
    // geometry that drifts is the geometry that never asks it. Each of these has its own
    // connected shape and so cannot use the per-point path without tearing:
    //
    //   head circle -- standalone piece, radius = |head - neck| in SCREEN space, so the
    //                  two points must share one projection
    //   box + health bar -- one screen rect
    //   skeleton segments -- already handled by the two-pass split (optic_lens_segment_s7)
    //
    // The head circle was the outright bug: it had a cull in cull mode and NOTHING in
    // main-camera mode, so it was drawn at the magnified position whether or not the head
    // was past the glass. Same for the box: it was routed by its centre but never told
    // whether it was drawn scoped, so draw_corner_box clipped a main-camera-projected box
    // against a mask it lay outside of and erased it.
    //
    // So: decide ONCE from a representative point, then project every point of the piece
    // with the chosen camera. The counters are incremented here so all three geometry
    // types feed the same `culled` / `main_outside` numbers the per-point path uses --
    // previously the connected geometry was invisible to the diagnostics entirely, which
    // is why `culled` looked healthy while boxes and heads still leaked.
    struct region_pick {
        bool draw = false;     // false -> the piece is out past the glass; do not draw
        bool use_fps = false;  // true -> project with the main camera at 1x
        bool scoped = false;   // true -> drawn magnified; callers MUST clip to the mask
    };

    // Derive the scope-glass circle (menu pixels) -- the section-7 scope-corner cull and,
    // now that the mesh-derived mask is retired, the inside/outside discriminator for the
    // optic split. The glass is the lens NDC unit circle inscribed in the square render
    // target; the ESP radial fit maps that square to a screen-centre letterbox of height
    // menu_h * radial_scale, so the glass radius is menu_h/2 * radial_scale.
    //
    // 2026-12-06 (record-lens-clip follow-up): the radius MUST use the SAME radial scale
    // the projection applies (`radial_scale`, which world_to_screen_optic already received
    // as esp_optic_radial), NOT a re-derived 1/magnification. The first cut derived
    // 1/mag from the lens projection matrix (P[1][1] = 1/tan(lensFovY/2)) while the
    // projection used the probe-calibrated radial scale; those two disagree whenever the
    // probe and the FOV ratio differ (measured ~12% in the 18:45 log: probe k=0.4714 vs
    // 1/mag=0.4216). A cull circle smaller than the projected picture then removed a ring
    // of points the projection still placed inside the glass -- the cull was suppressing
    // part of the zoom instead of only clipping the scope corners. Using the projection's
    // own scale makes the circle coincide with the projected picture, so the cull can only
    // ever remove points OUTSIDE the magnified image.
    //
    // The RecordLens capture sequence (esp_lens_proj_seq) is still the "is the scope
    // actually rendering" gate: it stays non-zero only once ScopeOverlayRenderer.RecordLens
    // has published a matrix this raid. When it is zero there is no boundary, and the
    // INSIDE/OUTSIDE split routes the point OUTSIDE (cull, or main camera at 1x) instead of
    // the pre-hook full-magnification fallback (the fail-closed flip, 2026-12-13).
    inline bool optic_lens_circle(float& cx, float& cy, float& radius, const float radial_scale) {
        if (game_state::esp_lens_proj_seq.load(std::memory_order_acquire) == 0) {
            // Once-latched, TA_DEBUG_VISION-gated diagnostic for the fail-closed flip. A
            // zero sequence means RecordLens has not published a matrix this raid; with no
            // boundary the point is now routed OUTSIDE (no magnification), so the first run
            // needs to know WHY the gate stayed 0: hook not installed (hook=FAILED) vs
            // matrix read failed (hook=installed but seq still 0) vs s7 off (s7=false, the
            // split never runs at all). One line once per process; per-frame cost is nil.
            static const bool on = debug_gate("TA_DEBUG_VISION");
            static bool logged = false;
            if (on && !logged) {
                logged = true;
                const float mw = static_cast<float>(menu::get_width());
                const float mh = static_cast<float>(menu::get_height());
                const float k = radial_scale > 0.01f ? radial_scale : 1.f;
                logger::info(std::format(
                    "optic-lens-circle: no boundary seq={} hook={} s7={} radial={:.4f} circle(cx={:.1f} cy={:.1f} r={:.1f}) menu={:.0f}x{:.0f}",
                    game_state::esp_lens_proj_seq.load(std::memory_order_relaxed),
                    game_state::esp_lens_record_hook_installed ? "installed" : "FAILED",
                    game_state::esp_optic_s7,
                    radial_scale,
                    mw * 0.5f, mh * 0.5f, mh * 0.5f * k,
                    mw, mh));
            }
            return false;
        }
        const float menu_w = static_cast<float>(menu::get_width());
        const float menu_h = static_cast<float>(menu::get_height());
        if (menu_w < 1.f || menu_h < 1.f)
            return false;
        const float k = radial_scale > 0.01f ? radial_scale : 1.f;
        cx = menu_w * 0.5f;
        cy = menu_h * 0.5f;
        radius = menu_h * 0.5f * k;
        return true;
    }

    // Is a menu-pixel position inside the lens glass circle? Fail-closed: with no circle
    // (the scope has not rendered this raid) there is nothing to be outside of, so the
    // point is treated as inside -- the magnified, pre-hook behaviour.
    inline bool optic_point_in_circle(const float px, const float py, const float radial_scale) {
        float cx, cy, radius;
        if (!optic_lens_circle(cx, cy, radius, radial_scale))
            return true;
        const float dx = px - cx;
        const float dy = py - cy;
        return dx * dx + dy * dy <= radius * radius;
    }

    // Inside/outside decision for one world point under the optic camera. Projects at
    // FULL magnification (radial 1.f) -- the exact projection world_to_screen_optic draws
    // the point with -- and tests the result against the glass circle. This is the single
    // discriminator shared by the per-point path (world_to_screen_optic), the coherent
    // path (world_to_screen_optic_scoped) and the connected-geometry region picks below.
    inline bool optic_world_point_inside(Il2CppObject* optic, const unity::vector3& wp,
        const float radial_scale) {
        const unity::vector3 raw = unity::world_to_screen_point(optic, wp);
        const float cam_w = static_cast<float>(unity::camera_pixel_width(optic));
        const float cam_h = static_cast<float>(unity::camera_pixel_height(optic));
        const unity::vector3 mag = map_optic_pixels_to_menu(raw.x, raw.y, raw.z, cam_w, cam_h, 1.f);
        return optic_point_in_circle(mag.x, mag.y, radial_scale);
    }

    // Is this menu-pixel position inside the lens glass? (health-bar cull)
    inline bool optic_point_inside_menu(float px, float py) {
        return optic_point_in_circle(px, py, game_state::esp_optic_radial);
    }

    // Resolve the camera for a whole piece of geometry from a representative point.
    inline region_pick optic_pick_region(bool inside) {
        region_pick r{};
        if (!game_state::esp_optic_s7 || inside) {
            r.draw = true;
            r.scoped = true;
            ++optics::lens::g_s7.inside_drawn_scoped;
            return r;
        }
        if (game_state::esp_optic_periphery == game_state::optic_periphery::cull) {
            ++optics::lens::g_s7.outside_culled;
            return r;  // draw == false
        }
        Il2CppObject* const fps = g_esp_fps_cam.load(std::memory_order_acquire);
        if (!fps) {
            // No main camera published. Fall back to scoped rather than dropping the
            // piece, and mark it scoped so the caller still clips it to the glass.
            r.draw = true;
            r.scoped = true;
            ++optics::lens::g_s7.outside_left_scoped;
            return r;
        }
        r.draw = true;
        r.use_fps = true;
        ++optics::lens::g_s7.outside_drawn_main;
        return r;
    }

    // Project every point of one piece with the camera the pick chose. One camera for all
    // of them, so any distance derived from two of them is a real distance.
    inline unity::vector3 optic_project_region(const region_pick& r, Il2CppObject* optic_cam,
        unity::vector3 wp, float zoom) {
        if (r.use_fps) {
            Il2CppObject* const fps = g_esp_fps_cam.load(std::memory_order_acquire);
            if (fps) return world_to_screen_fps(fps, wp, 1.f);
        }
        return world_to_screen_scoped_only(optic_cam, wp, zoom);
    }

    inline unity::vector3 world_to_screen_optic(Il2CppObject* optic, unity::vector3 world_point,
        const float radial_scale) {
        // Exact lens placement first; radial-fit fallback when the pipeline
        // cannot validate this frame (shader/singleton/mesh checks failed).
        optic_proj_stats().attempts.fetch_add(1, std::memory_order_relaxed);
        if (optic_lens_ensure_frame()) {
            const optics::lens::packet* const pk = optic_lens_published();
            if (!pk) {
                optic_proj_stats().ensure_failed.fetch_add(1, std::memory_order_relaxed);
            } else {
            optics::lens::v2 px{};
            const float w = static_cast<float>(menu::get_width());
            const float h = static_cast<float>(menu::get_height());
            if (optics::lens::project_point(*pk,
                    optics::lens::v3{world_point.x, world_point.y, world_point.z},
                    w, h, px)) {
                optic_proj_stats().scoped_ok.fetch_add(1, std::memory_order_relaxed);
                // ---- section 7 per-point dispatch (line 574) --------------------
                // "Use scoped projection inside this mask and main-camera projection
                // outside it. These are two separately projected and clipped passes,
                // NOT a choice made once per player." The "not once per player" is the
                // operative part: the split is per POINT, so one entity can straddle the
                // boundary and have its box edges land in different regions.
                //
                // Measurement that motivates this (2026-09-27): cover 15-20% of the
                // screen, and 19k-30k projected points per drain landed OUTSIDE the
                // fitted mask against 2k-14k inside -- roughly 85% of all ESP drawn
                // through a camera magnifying ~5.8x, which is the reported "objects
                // outside the scope also get enlarged".
                const optics::lens::v2 ndc{px.x / w * 2.f - 1.f, 1.f - px.y / h * 2.f};
                const bool have_mask = pk->mask.size() >= 3;
                const bool inside = have_mask && optics::lens::point_in_mask(*pk, ndc);
                if (game_state::esp_optic_s7 && !inside) {
                    // Outside the lens opening. What happens is a mode choice, because the
                    // two cases are genuinely different optics:
                    //
                    //  - cull (default): a magnified scope blacks out its surround, so
                    //    there is nothing to see out there and the ESP must not be
                    //    drawn. Return an off-screen sentinel -- z <= 0.01 makes
                    //    is_visible() fail, which is the existing "don't draw this" path,
                    //    so labels / loot / extracts / symbols / health bars all drop out
                    //    through one check instead of each needing its own.
                    //  - main_camera: a 1x optic renders the eye view around the glass, so
                    //    the periphery is real and should be drawn at 1x.
                    //
                    // Both used to be "draw it", which is what produced ESP over the
                    // scope housing (user report 2026-09-27).
                    if (game_state::esp_optic_periphery == game_state::optic_periphery::cull) {
                        ++optics::lens::g_s7.outside_culled;
                        return {0.f, 0.f, -1.f};
                    }
                    Il2CppObject* const fps = g_esp_fps_cam.load(std::memory_order_acquire);
                    if (fps) {
                        ++optics::lens::g_s7.outside_drawn_main;
                        return world_to_screen_fps(fps, world_point, 1.f);
                    }
                    // No main camera published: fall through to the scoped position
                    // rather than dropping the point.
                }
                {
                    auto& reg = optics::lens::g_region;
                    if (!have_mask) {
                        ++reg.no_mask;
                    } else if (inside) {
                        ++reg.inside;
                        ++optics::lens::g_s7.inside_drawn_scoped;
                    } else {
                        ++reg.outside;
                        ++optics::lens::g_s7.outside_left_scoped;
                        // NDC spans ~2 units across the short axis; scale to pixels
                        // so this is comparable with the log's other pixel figures.
                        const float px_dist =
                            optics::lens::distance_outside_mask(*pk, ndc)
                            * 0.5f * (w < h ? w : h);
                        // Only meaningful for points still ON screen. Off-axis points
                        // project to coordinates orders of magnitude away (measured up to
                        // 2.0e7 px), and including them made this metric useless -- it
                        // reported a distance no screen could contain instead of how far
                        // outside the mask a VISIBLE point fell.
                        const bool on_screen = px.x >= 0.f && px.y >= 0.f
                            && px.x <= w && px.y <= h;
                        if (on_screen && px_dist > reg.max_outside_px)
                            reg.max_outside_px = px_dist;
                    }
                }
                return {px.x, px.y, 1.f};
            }
            }
        }
        else
        {
            optic_proj_stats().ensure_failed.fetch_add(1, std::memory_order_relaxed);
        }
        optic_proj_stats().fell_back.fetch_add(1, std::memory_order_relaxed);
        // The per-point dispatch path reaches the same fallback and shares the same
        // `attempts` / `fell_back` counters as world_to_screen_optic_scoped. It was NOT
        // covered by the split added on 2026-10-01, so the very first run of that split
        // reported fell_back=1194 against no_packet=0 proj_failed=0 -- a total that does
        // not reconcile with its parts, which is the exact failure the split was meant to
        // cure. Found in one run precisely because the parts were printed next to the
        // total; it would have been believed indefinitely otherwise.
        //
        // Counted here as its own pair, because a point dispatched per-point is a
        // different decision from a point in a connected segment, and lumping them would
        // re-create the single-total problem one level up.
        optic_proj_stats().fell_back_pointwise.fetch_add(1, std::memory_order_relaxed);
        // SCOPED PROJECTION RETIRED (2026-12-01): the mesh-derived scoped mapping is gone
        // (build_route no longer reads the lens mesh, so acquire_packet never builds a
        // packet). There is no mask/section-7 split to evaluate, so the optic zoom is the
        // CPU-side radial fit below -- now the ONLY optic projection.
        const unity::vector3 raw = unity::world_to_screen_point(optic, world_point);
        const float cam_w = static_cast<float>(unity::camera_pixel_width(optic));
        const float cam_h = static_cast<float>(unity::camera_pixel_height(optic));
        // OBJECT ZOOM FIX (2026-12-07). This fallback used to pass `radial_scale`
        // (calibrate_optic_radial_scale_impl's 1/magnification) into
        // map_optic_pixels_to_menu. unity::world_to_screen_point(optic, ...) already
        // projects through the optic camera's NARROW FOV, i.e. the magnification is
        // already in `raw`. Multiplying the offset by 1/mag then mapped every point
        // straight back to its 1x (eye) position, so boxes/skeletons/labels were drawn
        // at 1x inside a magnified scope. The correct radial fit is the FULL optic
        // projection (radial_scale 1.f), which keeps the scope's true magnification.
        const unity::vector3 out =
            map_optic_pixels_to_menu(raw.x, raw.y, raw.z, cam_w, cam_h, 1.f);

        // INSIDE/OUTSIDE SPLIT (2026-12-07). The mesh-derived mask is retired, so the
        // lens region is the screen-space glass circle (optic_lens_circle), whose radius
        // comes from the probe-calibrated `radial_scale`. A point whose full-magnification
        // projection lands INSIDE the glass keeps that magnification; a point OUTSIDE is
        // the periphery, decided by esp_optic_periphery (cull -> drop, main_camera -> eye
        // camera at 1x). `radial_scale` was [[maybe_unused]] until this split.
        //
        // No boundary (optic_lens_circle false: esp_lens_proj_seq == 0, RecordLens not
        // published) is OUTSIDE, not inside. Fail-closed-to-inside magnified every label
        // when the hook never ran; with no glass there is nothing to be inside, so the
        // point takes the periphery path (cull, or main camera at 1x). (2026-12-13)
        if (out.z > 0.01f && game_state::esp_optic_s7)
        {
            float cx, cy, radius;
            const bool have_circle = optic_lens_circle(cx, cy, radius, radial_scale);
            bool inside = false;
            if (have_circle)
            {
                const float dx = out.x - cx;
                const float dy = out.y - cy;
                inside = (dx * dx + dy * dy <= radius * radius);
            }
            if (inside)
            {
                ++optics::lens::g_s7.inside_drawn_scoped;
            }
            else
            {
                if (game_state::esp_optic_periphery == game_state::optic_periphery::cull)
                {
                    ++optics::lens::g_s7.outside_culled;
                    return {0.f, 0.f, -1.f};
                }
                Il2CppObject* const fps = g_esp_fps_cam.load(std::memory_order_acquire);
                if (fps)
                {
                    ++optics::lens::g_s7.outside_drawn_main;
                    return world_to_screen_fps(fps, world_point, 1.f);
                }
                // No main camera published: keep the magnified position.
            }
        }

        if (out.z > 0.01f)
            optic_proj_stats().fallback_drawn.fetch_add(1, std::memory_order_relaxed);
        else
            optic_proj_stats().fallback_culled.fetch_add(1, std::memory_order_relaxed);
        return out;
    }

    // Unified ESP entry: uses optic letterbox+radial when this frame projects via optic cam.
    // Optional lens_renderer parameter for full docs/optic_idea.md implementation (Section 2).
    //
    // `pre_cam_w` / `pre_cam_h`, added 2026-11-04: same contract as world_to_screen_fps's
    // pair -- pass dimensions read once per draw pass to keep the two `cached_method`
    // lookups off the per-point path. The OPTIC branch ignores them on purpose: it
    // projects through `optic` and reads those dimensions itself, and an FPS-camera
    // size is not what the letterbox maths wants.
    inline unity::vector3 world_to_screen(Il2CppObject* camera, unity::vector3 world_point,
        float zoom, Il2CppObject* lens_renderer = nullptr,
        const float pre_cam_w = -1.f, const float pre_cam_h = -1.f) {
        if (game_state::esp_optic_proj && camera && camera == game_state::esp_optic_cam)
        {
            // Record what the first point of this epoch is projected with. One integer
            // compare per call; the body runs once per distinct epoch, not per point.
            // The 600 ms dump can only ever sample the reset state (the :2746 write is
            // unconditional), so sampling there answers "what does the timer see", not
            // "what did the projection use". This answers the second.
            if (game_state::esp_optic_radial_drawn_epoch != game_state::esp_optic_radial_epoch)
            {
                game_state::esp_optic_radial_drawn_epoch = game_state::esp_optic_radial_epoch;
                game_state::esp_optic_radial_drawn = game_state::esp_optic_radial;
                game_state::esp_optic_radial_drawn_set = game_state::esp_optic_radial_set;
            }
            return world_to_screen_optic(camera, world_point, game_state::esp_optic_radial);
        }
        return world_to_screen_fps(camera, world_point, zoom, pre_cam_w, pre_cam_h);
    }

    // Lens renderer from the active weapon: Player -> HandsController -> Item
    // (FirearmController/Stationary/BTR) -> WeaponSystem -> LensRenderer field.
    inline Il2CppObject* get_lens_renderer_from_weapon(Il2CppObject* player_obj) {
        if (!player_obj || !player_obj->klass) return nullptr;

        Il2CppObject* hands_controller = nullptr;
        {
            Il2CppObjectInstance player(player_obj);
            const auto get_hands = player.get_method<Il2CppObject* (*)(Il2CppObject*)>(
                "get_HandsController", 0);
            if (get_hands)
                hands_controller = get_hands(player_obj);
        }
        if (!hands_controller || !hands_controller->klass) return nullptr;

        Il2CppObject* weapon = nullptr;
        {
            Il2CppObjectInstance fc(hands_controller);
            const auto get_item = fc.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_Item", 0);
            if (get_item)
                weapon = get_item(hands_controller);
        }
        if (!weapon || !weapon->klass) return nullptr;

        const std::string klass_name = weapon->klass->name;
        if (klass_name.find("FirearmController") == std::string::npos &&
            klass_name.find("Stationary") == std::string::npos &&
            klass_name.find("BTR") == std::string::npos)
        {
            return nullptr;
        }

        Il2CppObject* weapon_system = nullptr;
        for (const char* field : {"_weaponSystem", "WeaponSystem", "<WeaponSystem>k__BackingField"})
        {
            const FieldInfo* fi = il2utils::resolve_field(weapon->klass, field);
            if (!fi) continue;
            il2utils::try_read_field<Il2CppObject*>(weapon, fi, weapon_system);
            if (weapon_system) break;
        }
        if (!weapon_system || !weapon_system->klass) return nullptr;

        // LensRenderer / <LensRenderer>k__BackingField / _lensRenderer, then the
        // get_LensRenderer() method.
        for (const char* name : {"LensRenderer", "<LensRenderer>k__BackingField", "_lensRenderer"})
        {
            const FieldInfo* field = il2utils::resolve_field(weapon_system->klass, name);
            if (!field) continue;
            Il2CppObject* lens = nullptr;
            il2utils::try_read_field<Il2CppObject*>(weapon_system, field, lens);
            if (lens && lens->klass) return lens;
        }
        Il2CppObjectInstance ws(weapon_system);
        const auto get_lens = ws.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_LensRenderer", 0);
        if (get_lens)
        {
            Il2CppObject* lens = get_lens(weapon_system);
            if (lens && lens->klass) return lens;
        }
        return nullptr;
    }

    inline Il2CppObject* try_get_optic_camera() {
        // THE MANAGER PATH FIRST, and it is first for a reason beyond correctness.
        //
        // The name probes below are backed by unity::find_camera_if ->
        // unity::find_camera_if_best, which is Unity's Camera.all: on Unity 6 the
        // legacy get_allCameras accessor is gone, so that path allocates a FRESH MANAGED
        // Camera[] ARRAY on every call (il2cpp_array_new in unity.h). This function runs on
        // every PlayerCameraController.FixedUpdate (50 Hz), so the old name-first order paid
        // up to six managed array allocations a tick -- the exact GC churn this whole
        // module has been removing (see the MAIN-THREAD CAMERA CACHE note and
        // test_camera_resolve_once.py).
        //
        // optics::lens::optic_camera_from_manager reads CameraManager ->
        // OpticCameraManager -> Camera straight off the static singleton (observe-only field
        // reads, no class init, no scene walk) and is immune to Unity object naming
        // differences across scopes/builds. When it answers, it is the authoritative optic
        // camera and it costs no managed allocation. The name probes stay as the fallback
        // for a build/scope where the manager route is not reachable (CameraManager not yet
        // initialised, or the singleton fields moved).
        if (Il2CppObject* cam = optics::lens::optic_camera_from_manager())
            return cam;

        static const char* k_exact[] = {
            "BaseOpticCamera(Clone)",
            "BaseOpticCamera",
            "OpticCamera(Clone)",
            "OpticCamera",
        };
        for (const char* name : k_exact)
        {
            if (Il2CppObject* cam = unity::get_named_camera(name))
                return cam;
        }
        if (Il2CppObject* cam = unity::find_camera_name_contains("Optic"))
            return cam;
        if (Il2CppObject* cam = unity::find_camera_name_contains("optic"))
            return cam;
        return nullptr;
    }

    // ===================================================================
    // ===================================================================
    // ScopeMaskRenderer reachability probe -- REMOVED 2026-09-28. IT CRASHED THE GAME.
    //
    // DO NOT re-add this next to setup_esp_optic_frame. Read the rest of this first.
    //
    // What it was for. Defect A's root cause is measured: the lens mask is the
    // projected bounding box of the lens renderer's world AABB
    // (optics_lens_pipeline.h:1996-2024), and those bounds enclose the scope HOUSING
    // rather than just the clear aperture. From two 1919x1079 frames, the region
    // over-covers the visible aperture by 19-22% in radius, the excess landing on the
    // black housing. The box-vs-disc projection term explains at most 0.7% of that
    // (a real scope gives R/d ~ 0.04-0.12, box/disc = x/sqrt(1-x^2) = 1.001-1.003),
    // so the ~1.2x body-to-aperture ratio is a genuine per-optic geometric constant.
    //
    // Why the game cannot just tell us. No aperture number is exposed anywhere in
    // Assembly-CSharp (searched; the only lens/mask/size accessors belong to
    // FaceCoverMask*, NightVision* and ThermalVision*, all unrelated systems), and
    // CreateMaskTexture(Camera,int,int) only allocates a FULL-SCREEN RenderTexture --
    // its two ints are the camera input size, since CheckMaskTexture compares
    // _maskTexture.width/height against them and Camera.get_pixelHeight feeds them.
    // The aperture is painted into that texture later by DrawOptic's command buffer
    // and never sized by anything readable. So the mask bitmap is the only
    // authoritative source, and reading it means a readback.
    //
    // WHY IT CRASHED, which is the part that matters. This probe was called from
    // setup_esp_optic_frame, and that runs on the PRESENT HOOK -- the RENDER thread,
    // not Unity's main thread. The 2026-09-28 19:31:36 log proves it: the probe logged
    // on tid=8344 while every game-side line (hk_local_raid_started, Magic Aim ammo
    // cache) logged on tid=19908, and the process died immediately after, ~5.5 s into
    // "Loading in at: factory4_day".
    //
    //      19:31:30.286 tid=8344  optic-route: idle (no local player yet)
    //      19:31:30.485 tid=19908  Loading in at: factory4_day
    //      19:31:36.013 tid=8344  [optic-maskprobe] class resolved ns='' klass=0x324dad30
    //      <crash>
    //
    // No warn line follows, and both resolve_image("UnityEngine.CoreModule.dll") and
    // resolve_class(ue,"UnityEngine","Object") warn on failure, so both had succeeded:
    // execution had reached Object.FindObjectOfType(Type). Unity's object registry is
    // not thread-safe, and walking it from the render thread while the main thread is
    // still populating the raid scene is a hard crash. This was an architectural
    // mistake, not a bad argument list or a stale offset.
    //
    // The consequence is bigger than this probe: Graphics.Blit and
    // Texture2D.GetPixels32 are main-thread-only for the same reason, so the whole
    // readback plan is misfiled. It cannot be driven from the overlay at all.
    //
    // WHERE IT MUST RUN INSTEAD. UnityEngine.LateUpdate on the main thread.
    // EFT.CameraControl.OpticComponentUpdater.LateUpdate() is the right anchor: main
    // thread, alive only while the optic component is (i.e. in a raid, while scoped),
    // and an object this file already holds for the FOV work. always_on.h already
    // hooks main-thread game callbacks the same way (hk_local_raid_started logs on
    // tid=19908), so il2utils::hook_method is the established mechanism.
    //
    // Still unverified, and to be logged rather than assumed next time: whether
    // _maskTexture really sits at +0x58 (ISIL's sole RenderTexture store in
    // CreateMaskTexture says so; the probe read it BY NAME via
    // il2cpp_class_get_field_from_name precisely so the log could confirm it instead
    // of trusting it), and whether FindObjectOfType accepts the raw Il2CppType* from
    // class_get_type. Both are one cheap log line from a main-thread call site.
    // ===================================================================

    // THE -1 SENTINEL. 2026-10-11, and unlike the m_CachedPtr guards above it is
    // not a race.
    //
    // This morning's crashes (pids 23080 and 8472, build 6ACB4D10) both faulted
    // reading 0xFFFFFFFFFFFFFFFF: the probe's `ACCESS_VIOLATION READ of
    // 0xFFFFFFFFFFFFFFFF` at EspModule::draw_overlay+0x2D1, which is
    // `cmp qword ptr [rax], 0` with rax loaded as -1, and a resolve_esp_camera
    // frame under a Unity getter that had just RETURNED the same value. An
    // il2cpp wrapper whose object is gone can hand back -1 rather than null --
    // and -1 is not null, so every `if (!cam)` in this file is blind to it,
    // `cam->klass` on it faults, and the trust check below would project the
    // overlay out of it.
    //
    // WHAT THIS IS NOT: it is not the per-object liveness guard tried and removed
    // on 2026-10-04. That one read a field of a real object and raced with its
    // destruction. This one tests the POINTER ITSELF, and the value tested is
    // the value the caller passes on, with no dereference in between -- so the
    // check cannot pass for one pointer and be used with another. What it cannot
    // do is stop an object that is alive at the check and destroyed before the
    // call; that window is the is_in_raid gate's trade, stated above.
    //
    // WHERE IT APPLIES: every camera pointer this file publishes or consumes.
    // The resolver's return value is the load-bearing one -- a -1 that escapes
    // resolve_esp_camera reaches EspModule::draw_overlay, where it faulted.
    inline bool camera_ptr_invalid(const Il2CppObject* cam) {
        return !cam || reinterpret_cast<uintptr_t>(cam) == ~(uintptr_t)0;
    }

    inline bool camera_is_enabled(Il2CppObject* camera) {
        // This used to open with
        //
        //     if (!unity::is_unity_object_alive(camera)) return false;
        //
        // and the REMOVAL is the finding, not a revert. That was the correct DIAGNOSIS --
        // UnityEngine.Object.m_CachedPtr is the field every managed call dereferences at
        // this+0x10, and section 0.16's freed collider faulted on exactly that offset --
        // and it did not fix the crash. All four 2026-10-03/04 exfil crashes happened with
        // this guard deployed, three of them with byte-identical stacks across separate
        // processes.
        //
        // WHY IT SURVIVED: m_CachedPtr is the CONSEQUENCE of destruction. Reading it and then
        // calling through the wrapper is a race with no ordering between our read and the
        // game's write -- the check can pass and the object can die before the call is
        // issued. No placement of a check on that field removes the window, only shrinks it,
        // and the resolver makes hundreds of managed calls per frame, so the window was hit
        // every time.
        //
        // WHAT REPLACED IT is resolve_esp_camera's is_in_raid gate, which is different in
        // kind: hk_local_raid_ended clears that on the GAME thread before the game is handed
        // back and before anything is destroyed. A render-thread read that still sees `true`
        // therefore means teardown has not begun. That is an ordering fact, not a race.
        //
        // AND THE PER-OBJECT FORM DOMINATED THE PROFILE: 44.6% of all self time in the 08:49
        // capture -- 64.87 s over 140,875 calls, 460 us each -- because four call sites on a
        // 64-slot memo drove the hit rate from 88% to 57% (unity-memo in the log, which is
        // an independent measurement and not Tracy's), and every miss is a VirtualQuery that
        // serialises on the process address-space lock.
        //
        // What remains below is the WRAPPER check. It is free, and it still catches the case
        // the flag cannot: a null or unclassified pointer handed in from outside a raid.
        // The sentinel runs FIRST: -1 is non-null, so the old condition ran straight into
        // camera->klass on it, which is the pid-23080 fault site (draw_overlay+0x2D1 is
        // `cmp qword ptr [rax], 0` with rax = -1). See camera_ptr_invalid.
        if (camera_ptr_invalid(camera) || !camera->klass) return false;
        Il2CppObjectInstance inst(camera);
        // Behaviour.enabled
        if (const auto get_en = inst.get_method<bool (*)(Il2CppObject*)>("get_enabled", 0, false))
        {
            if (!get_en(camera))
                return false;
        }
        // GameObject.activeInHierarchy — optic GO is often disabled when not ADS
        if (Il2CppObject* go = unity::component_get_game_object(camera))
        {
            Il2CppObjectInstance goi(go);
            if (const auto get_active = goi.get_method<bool (*)(Il2CppObject*)>("get_activeInHierarchy", 0, false))
                return get_active(go);
            if (const auto get_active2 = goi.get_method<bool (*)(Il2CppObject*)>("get_active", 0, false))
                return get_active2(go);
        }
        return true;
    }

    // ===================================================================
    // Camera choice: WHICH camera, and how far it is from the local player.
    // ===================================================================
    //
    // User report 2026-10-02: as the raid started, the ESP camera looked like it had
    // landed on a BOT rather than on the local player, and corrected itself once the
    // player zoomed into a scope. There are two ways this code can return a camera that
    // is not ours, and they are different in kind:
    //
    //   a) unity::get_named_camera("FPS Camera") returns the FIRST camera in Camera.all
    //      whose name matches. Nothing establishes that the scene holds only one such
    //      camera, so with more than one match the choice is an accident of enumeration
    //      order rather than a decision.
    //   b) The fallback is Camera.current, which this file's own comment says is only
    //      reliable inside Unity's render callbacks, not from our Present hook.
    //
    // Counted rather than argued, because "it picked a bot" and "it picked a bot twice in
    // a raid start and never again" need different fixes and the counters distinguish
    // them: `named_multi` says whether (a) is reachable AT ALL, and `far` says whether
    // whatever we ended up with was near the local player. The mean and max distances are
    // logged so the threshold below can be set from a capture instead of guessed at.
    enum class cam_source : int { named = 0,
        current_fallback,
        none,
        COUNT };
    inline constexpr int kCamSourceCount = static_cast<int>(cam_source::COUNT);

    // Deliberately generous. The threshold exists to catch a camera on some other
    // character, not to police our own: a player who is airborne, prone or mid-ragdoll is
    // exactly when their rig transform and its camera disagree most, and that must not
    // start costing frames.
    inline constexpr float kCamTrustRadius = 6.0f;

    inline std::atomic<unsigned long long>* g_cam_source_counts() {
        static std::atomic<unsigned long long> counts[kCamSourceCount];
        return counts;
    }
    // Calls where the name matched more than one camera, i.e. where (a) was in play.
    inline std::atomic<unsigned long long> g_cam_named_multi{0};
    // Resolves attempted, counted separately from the sources so the closed set has a
    // denominator. Deriving the denominator from the buckets defeats the point: a bucket
    // that failed to count itself is exactly what the check exists to catch.
    inline std::atomic<unsigned long long> g_cam_calls{0};
    // Resolved cameras further than kCamTrustRadius from the local player, and how many of
    // those we refused to use.
    inline std::atomic<unsigned long long> g_cam_far{0};
    inline std::atomic<unsigned long long> g_cam_far_refused{0};
    // Millimetres, so the sum stays exact in an integer counter. 1e3 scale, not 1e6:
    // distances here are metres-to-tens-of-metres, so millimetres is already far more
    // precision than a threshold comparison needs.
    inline std::atomic<unsigned long long> g_cam_dist_mm_sum{0};
    inline std::atomic<unsigned long long> g_cam_dist_mm_max{0};

    inline void bump_cam_source(const cam_source s) {
        g_cam_source_counts()[static_cast<int>(s)].fetch_add(1, std::memory_order_relaxed);
    }

    // Un-count a source that was tentatively counted and then retracted.
    //
    // EXISTS because `pick_esp_fps_camera` counts its bucket BEFORE it has decided to
    // keep the camera, and the refuse path below has to take that count back. Two
    // separate functions rather than a raw `fetch_sub` at the call site, because the
    // MISMATCH this fixes was a double-RETACTION of the same call and neither function
    // can see the other's:
    //
    //   1. `bump_cam_source(source)` counts the tentative bucket.        (+1 source)
    //   2. refuse path: fetch_sub(1) on source, bump_cam_source(none).  (-1 source, +1 none)
    //   3. `resolve_esp_camera` sees cam == nullptr and RETURNS, and the caller --
    //      `maybe_report_camera_choice`'s own accounting, and any future caller --
    //      can also decide the resolve produced nothing and count `none` AGAIN.
    //
    // Step 3 is the bug, and it is observable: 4 of 9 `cam-choice` lines in the
    // 2026-10-04 08:37 session read `[MISMATCH]`, with `sum` EXCEEDING `resolves` --
    // e.g. `resolves=6668 named=6669`. A sum larger than the denominator is not
    // possible from the closed set alone; it needs one resolve counted twice, which is
    // exactly a `none` counted at step 2 and again at step 3.
    //
    // So the invariant is stated once, here, and the refuse path uses it:
    //
    //     exactly ONE of { bump_cam_source(source), retract_cam_source(source) }
    //
    // per resolve, and `none` is bumped exactly once per refused resolve. The reporter
    // can then keep treating `[closed]` as evidence that no path is uncounted, which is
    // the whole reason it computes the sum at all.
    inline void retract_cam_source(const cam_source s) {
        g_cam_source_counts()[static_cast<int>(s)].fetch_sub(1, std::memory_order_relaxed);
    }

    // Throttled, and read on the render thread while resolve_esp_camera is called from
    // there. Atomics rather than plain counters because the aimbot calls the resolver too.
    inline void maybe_report_camera_choice() {
        static auto s_last = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - s_last < std::chrono::milliseconds(120000)) return;  // windowed; longer = less log volume
        s_last = now;

        auto* c = g_cam_source_counts();
        // SNAPSHOT, THEN CLEAR -- and the order is the whole point.
        //
        // This used to read the three buckets with `.load()` for the printed values,
        // compute `sum` from those reads, and only afterwards `store(0)` them at the end
        // of the line. Between the load and the store, a concurrent resolve can bump a
        // bucket -- and the aimbot calls this resolver from the game thread while
        // `maybe_report_camera_choice` is called from the render thread, so that window
        // is real. Observed in the 2026-10-04 08:37 session, 4 lines of 9 mismatched, in
        // BOTH directions:
        //
        //     resolves=2734 named=2733   sum < resolves   (a resolve counted after `sum`)
        //     resolves=6668 named=6669   sum > resolves   (a resolve counted before `sum`,
        //                                                    and after `resolves` was read)
        //
        // So this was a torn read of a live counter set, not a missing count. Which
        // means the `[MISMATCH]` flag -- documented as detecting "a return path that does
        // not count itself" -- was reporting a race in the reporter. A check that cries
        // wolf on 4 of 9 lines is worse than no check, because the next reader assumes the
        // invariant is broken and goes looking for a bug that is not there.
        //
        // Each counter is now `exchange`d into a local, which takes the value AND clears
        // it in one indivisible step, so every bucket, the resolve count and the distance
        // accumulators all describe the SAME instant. `sum` is computed from the
        // snapshot, never from a second read.
        unsigned long long bucket[kCamSourceCount];
        for (int i = 0; i < kCamSourceCount; ++i)
            bucket[i] = c[i].exchange(0, std::memory_order_relaxed);

        unsigned long long sum = 0;
        for (int i = 0; i < kCamSourceCount; ++i) sum += bucket[i];
        // Every resolve counts exactly one source, including the frames it refuses, so the
        // closed set must reconcile. If it does not, a return path exists that does not
        // count itself and the rest of the line is not safe to read.
        const auto n = bucket[static_cast<int>(cam_source::named)]
            + bucket[static_cast<int>(cam_source::current_fallback)];
        const auto dist_sum = g_cam_dist_mm_sum.exchange(0, std::memory_order_relaxed);
        const auto dist_max = g_cam_dist_mm_max.exchange(0, std::memory_order_relaxed);
        const auto multi = g_cam_named_multi.exchange(0, std::memory_order_relaxed);
        const auto far_count = g_cam_far.exchange(0, std::memory_order_relaxed);
        const auto refused_count = g_cam_far_refused.exchange(0, std::memory_order_relaxed);

        const auto calls = g_cam_calls.exchange(0, std::memory_order_relaxed);
        // DEBUG, not INFO: the buckets were a once-a-30 s tuning aid and this line
        // was on the INFO path of a per-report routine, so it carried no signal in a
        // normal session. Kept at all -- and kept printing from the snapshot -- because
        // the [closed] check below is the ONLY evidence that the exchange() snapshot
        // holds, and deleting the print would delete the evidence with it. A report
        // nobody can read cannot report the race it exists to detect.
        logger::debug("cam-choice: resolves={} named={} fallback={} none={} | named_multi={} far={} far_refused={} dist_mean_m={} dist_max_m={} {} {}",
             calls, bucket[static_cast<int>(cam_source::named)],
             bucket[static_cast<int>(cam_source::current_fallback)],
             bucket[static_cast<int>(cam_source::none)],
             multi, far_count, refused_count,
             n ? static_cast<double>(dist_sum) / n / 1000.0 : 0.0,
             static_cast<double>(dist_max) / 1000.0,
             (calls == 0 ? " [idle]" : ""),
             (sum == calls ? std::string(" [closed]")
                           : std::string(" [MISMATCH sum=") + std::to_string(sum) + "]"));
        // No trailing clear: the buckets were already zeroed by the exchange() snapshot
        // above. Leaving a store(0) here would re-introduce the window that snapshot
        // exists to close -- it would discard any resolve that landed between the
        // snapshot and this line, making `sum` exceed `calls` for real.
    }

    // World position of any component-backed object: two hops to the transform.
    inline bool camera_world_position(Il2CppObject* cam, unity::vector3& out) {
        if (!cam) return false;
        Il2CppObject* go = unity::component_get_game_object(cam);
        Il2CppObject* tr = go ? unity::gameobject_get_transform(go) : nullptr;
        if (!tr) return false;
        out = unity::transform_get_pos(tr);
        return true;
    }

    // Our own reference point for "is this camera ours". Taken as a parameter rather than
    // read from g_local_player: that global is never cleared on raid exit, so dereferencing
    // it from the render thread would be a stale-pointer read on a path that currently has
    // no reason to take one. EspModule already hands main_player_ to setup_esp_optic_frame
    // on this same thread, so this adds no new trust and no new lifetime question.
    inline bool local_player_world_position(Il2CppObject* player, unity::vector3& out) {
        return camera_world_position(player, out);
    }

    // The FPS camera, chosen with the local player as the tiebreak.
    //
    // The change from get_named_camera is small and specific: when the name matches more
    // than once, take the match NEAREST the local player instead of the first enumerated.
    // When there is one match, or when no local player is known to rank against, this
    // returns exactly what the old code returned -- every score is constant and the first
    // candidate wins, which is find_camera_if's semantics by construction.
    inline Il2CppObject* pick_esp_fps_camera(Il2CppObject* local_player) {
        unity::vector3 eye{};
        const bool have_eye = local_player_world_position(local_player, eye);
        g_cam_calls.fetch_add(1, std::memory_order_relaxed);

        int named_matches = 0;
        Il2CppObject* fps = unity::find_camera_if_best(
            // NO liveness check in this predicate, deliberately, and the reason is MEASURED.
            //
            // A liveness guard here was added on 2026-10-04 and REMOVED the same day. It cost
            // ~9 calls per resolution -- find_camera_if_best enumerates every camera and this
            // runs once per candidate -- against 14,198 resolutions in one raid, which took
            // unity::is_unity_object_alive from 36,547 calls to 140,875.
            //
            // And it BACKFIRED, which is the part worth keeping. That helper's memo TTL is
            // counted in CALLS (kNativeMemoTtlCalls), so quadrupling the call volume
            // quadruples how fast the memo expires. The log's own hit/miss report fell from
            // 98% to 55% in the very same session -- the exact symptom its report text warns
            // about. The guard destroyed the caching it was relying on.
            //
            // THE RESIDUAL, stated rather than hidden: those managed calls are still made on
            // every candidate, so a camera destroyed MID-ENUMERATION is not caught here. That
            // has never faulted -- this enumeration ran unguarded for the whole project -- and
            // the two guards below cover the case that was actually reported. If a per-candidate
            // check is ever wanted again it must be a POINTER COMPARISON against last frame's
            // camera, not a syscall.
            [&](Il2CppObject* cam) { return unity::name_equals(cam, "FPS Camera RS") || unity::name_equals(cam, "FPS Camera"); },
            [&](Il2CppObject* cam) {
                // Cannot rank without a reference point: a constant score, which leaves
                // the first match standing, exactly as before.
                if (!have_eye) return 0.f;
                unity::vector3 p{};
                // Rank key only (nearest wins): find_camera_if_best compares scores
                // with `<`, so the ordering is what matters, not the exact value.
                // `1e9f` is the "no reference point" sentinel.
                return camera_world_position(cam, p) ? (p - eye).length() : 1e9f;
            },
            &named_matches);
        if (named_matches > 1) g_cam_named_multi.fetch_add(1, std::memory_order_relaxed);

        // Which bucket this call will land in, held in a local rather than re-derived from
        // named_matches when the camera is refused below. The bucket a call tentatively
        // used has to be undone if the call then produces nothing, and inferring which one
        // it was is exactly the kind of reasoning that breaks when a source is added.
        // The sentinel counts as "no named match": it arrives from the same managed
        // lookups as a real camera, and everything below this point reads it as one
        // otherwise. Same bucket arithmetic as before -- exactly one bump per call,
        // `none` when nothing usable came back. See camera_ptr_invalid.
        cam_source source = cam_source::named;
        if (camera_ptr_invalid(fps))
        {
            fps = unity::get_current_camera();
            source = camera_ptr_invalid(fps) ? cam_source::none : cam_source::current_fallback;
        }
        // REMOVED 2026-10-04, same reason as the predicate check above and for the same
        // reason it did not work: m_CachedPtr is the consequence of destruction, so testing it
        // and then using the object is a race, not a guard. The Camera.current fallback IS
        // the object most likely to die during teardown -- which is exactly why the correct
        // cover for it is resolve_esp_camera's is_in_raid gate, which is ordered by the game
        // thread BEFORE anything is destroyed, rather than a read of the wreckage.
        //
        // One call per resolution instead of nine is not the reason to remove it; the reason is
        // that it never worked and it cost 44.6% of self time. A guard that cannot fail is not
        // a guard, and one that costs half the profile will be removed by whoever inherits it.
        bump_cam_source(source);
        if (camera_ptr_invalid(fps)) return nullptr;

        if (have_eye)
        {
            unity::vector3 p{};
            const bool got = camera_world_position(fps, p);
            const float d = got ? unity::length(p - eye) : 1e9f;
            if (got)
            {
                const auto mm = static_cast<unsigned long long>(d * 1000.0f);
                g_cam_dist_mm_sum.fetch_add(mm, std::memory_order_relaxed);
                unsigned long long seen_max = g_cam_dist_mm_max.load(std::memory_order_relaxed);
                while (mm > seen_max
                    && !g_cam_dist_mm_max.compare_exchange_weak(seen_max, mm,
                        std::memory_order_relaxed))
                {
                }
            }
            if (!got || d > kCamTrustRadius)
            {
                g_cam_far.fetch_add(1, std::memory_order_relaxed);
                g_cam_far_refused.fetch_add(1, std::memory_order_relaxed);
                // Refuse rather than project every icon out of somebody else's eye. The
                // caller skips the frame, so this costs a visible pause for a moment --
                // a far smaller failure than drawing the whole overlay through a camera
                // that is following a bot around the map.
                //
                // retract + bump(none) is ONE retraction and ONE `none`. See
                // retract_cam_source for the invariant and for why the distinction was
                // observable as `[MISMATCH]` with sum EXCEEDING resolves.
                retract_cam_source(source);
                bump_cam_source(cam_source::none);
                return nullptr;
            }
        }
        return fps;
    }

    // ---- MAIN-THREAD CAMERA CACHE (2026-11-26) ---------------------------------
    //
    // The FPS and optic cameras are resolved ON THE MAIN THREAD by
    // refresh_camera_cache_on_main_thread() and published here for the render thread.
    // resolve_esp_camera() reads these atomics and never calls a managed camera API from
    // the Present hook. That is the fix for the RippleController.Update ->
    // CameraManager.get_Instance() interface-dispatch corruption: CameraManager is now a
    // static class whose _instance is lazily initialised on the main thread, and reading it
    // (or enumerating Camera.all) from the render thread while that init is in flight
    // corrupted the managed klass/interface dispatch (READ of 0x0 / earlier 0x10012E).
    //
    // The epoch tag is the invalidation signal: game_state::world_epoch is bumped by
    // set_in_raid (both edges) and begin_world_handover BEFORE the next world's cameras
    // exist, so a reader compares the cached epoch against the live one and refuses any
    // entry from a previous world rather than projecting out of a freed camera.
    inline std::atomic<unsigned long long> g_camera_cache_epoch{0};
    inline il2cpp::atomic_weak_link g_cached_fps_camera;
    inline il2cpp::atomic_weak_link g_cached_optic_camera;
    // The local Player that owns g_cached_fps_camera, resolved on the main thread as
    // PlayerCameraController.get_Player() in refresh_camera_cache_on_main_thread and
    // published alongside the camera. The controller is a MonoBehaviour on the PLAYER's
    // GameObject (PlayerCameraController.Create does player.gameObject.AddComponent), not
    // on the FPS camera's, so the camera's owner is NOT reachable by walking
    // camera -> GameObject -> GetComponent(PlayerCameraController): that walk resolves the
    // wrong GameObject. Published alongside the camera so the owner is available without a
    // managed call on the shot path.
    inline il2cpp::atomic_weak_link g_cached_fps_owner;

    // ---- CAMERA-RESOLVE EDGE (exfil eligibility +2s re-take) -------------------
    //
    // The one-shot instant a successful FPS camera resolve first happens in a raid.
    // refresh_camera_cache_on_main_thread calls this the first time a RE-PICK yields a
    // valid, non-null FPS camera for the current world_epoch; the epoch is stored
    // alongside the tick (in game_state) so a world/raid boundary -- which bumps
    // game_state::world_epoch -- leaves the edge un-armed until the next world's camera
    // resolves. eft_api::refresh_exfil_eligibility consumes it at +2000 ms to force
    // exactly one re-take of the regular eligible list.
    //
    // Idempotent per epoch, and it must stay that way: this runs on the main thread every
    // PlayerCameraController.FixedUpdate, but the caller only invokes it on a genuine
    // re-pick (epoch change or an invalidated cache), so within one epoch it fires once.
    inline void note_esp_fps_camera_resolved(const unsigned long long epoch) {
        // exchange, not compare_exchange(0 -> epoch): the shared edge is no longer cleared
        // by its exfil consumer -- it stays armed for the whole raid so the container-
        // discovery and first-loot-scan consumers can also observe it -- so the note must
        // re-arm on every new epoch rather than only when a previous raid's consume reset it
        // to 0. The prev == epoch guard keeps it idempotent within one epoch (a mid-raid
        // re-pick re-arms nothing and logs once, not per re-pick).
        const unsigned long long prev =
            game_state::camera_resolved_epoch.exchange(epoch, std::memory_order_acq_rel);
        if (prev == epoch)
            return;
        game_state::camera_resolved_ms.store(
            static_cast<long long>(GetTickCount64()), std::memory_order_relaxed);
        logger::info(std::format(
            "exfil: FPS camera resolved (epoch {}) -- +2s re-take armed",
            static_cast<unsigned long long>(epoch)));
    }

    // A player pointer alone does not prove the game has constructed CameraManager.
    inline bool player_camera_controller_ready(const Il2CppObject* controller) {
        if (!controller || !controller->klass) return false;
        static FieldInfo* current_camera_state = nullptr;
        if (!current_camera_state)
            current_camera_state = il2utils::resolve_field(controller->klass, "_currentCameraState");
        if (!current_camera_state) return false;
        const auto* state = *reinterpret_cast<Il2CppObject* const*>(
            reinterpret_cast<uintptr_t>(controller) + current_camera_state->offset);
        return state && state->klass;
    }

    // ---- LOCAL-PLAYER ONCE-PER-WORLD CACHE (2026-12-10) ----------------------
    //
    // PlayerCameraController.get_Player() was resolved by TWO call sites on the same
    // FixedUpdate hook -- refresh_camera_cache_on_main_thread below and PlayerModule's
    // speed step -- and the camera path resolved it BEFORE its in-raid gate, so the
    // hideout/menu (where PlayerCameraController.FixedUpdate still fires at 50 Hz) kept
    // re-resolving the player ~8x a frame for nothing. This is the single resolve point:
    // gated by the callers on the live raid state and cached per world_epoch (the local
    // player is stable for a raid's lifetime), so get_Player runs once per world and is
    // re-pinned -- never re-resolved -- for the rest of it.
    //
    // weak_object_handle: the GC's own "collected?" answer replaces a null check; pin()
    // returns the rooted pointer so the camera read and the speed step both write through
    // a fixed address. Untracked (older-profile) degrade -> pin() returns the raw pointer
    // and the existing null/klass gates stay the liveness check.
    inline il2cpp::weak_object_handle g_cached_local_player;
    inline unsigned long long g_cached_local_player_epoch = 0;

    // The pinned local player, or nullptr when out-of-raid / not yet ready. Resolves
    // get_Player only on a world-epoch change (or a previous miss / collection).
    inline Il2CppObject* resolve_local_player_once(Il2CppObject* controller) {
        const unsigned long long epoch = game_state::world_epoch.load(std::memory_order_acquire);
        if (g_cached_local_player_epoch == epoch) {
            if (Il2CppObject* cached = g_cached_local_player.pin())
                return cached;
            // collected since resolve -- fall through and re-resolve (re-attach below)
        }
        Il2CppObject* player = nullptr;
        if (player_camera_controller_ready(controller)) {
            Il2CppObjectInstance controller_instance(controller);
            player = controller_instance.call_or<Il2CppObject*>("get_Player", 0, nullptr);
        }
        if (!player)
            return nullptr;   // not ready this tick; the next FixedUpdate re-resolves
        g_cached_local_player.attach(player);
        g_cached_local_player_epoch = epoch;
        return g_cached_local_player.pin();
    }

    // Called after the game's FixedUpdate; its CameraState gates all CameraManager access.
    inline void refresh_camera_cache_on_main_thread(Il2CppObject* controller) {
        TA_ZONE_N("eft_api::refresh_camera_cache_on_main_thread");
        const unsigned long long epoch = game_state::world_epoch.load(std::memory_order_acquire);
        // Strong pins for the main-thread camera cache. The pin keeps the cached camera
        // rooted and at a fixed address so the render thread's raw-pointer read
        // (g_cached_fps_camera / g_cached_optic_camera) stays valid; the release-on-change
        // below (and the raid-gated release in the early-return) prevents a permanent leak.
        static il2cpp::gchandle_owner cached_fps_pin;
        static il2cpp::gchandle_owner cached_optic_pin;
        // Gate BEFORE any get_Player. is_in_raid alone is TRUE from hk_local_game_create --
        // BEFORE the destination raid world is built or loaded -- so during the
        // loading/deployment screen it already reads true and this function would run
        // pick_esp_fps_camera / try_get_optic_camera's name probes (each a fresh managed
        // Camera.all array) on every PlayerCameraController.FixedUpdate. live_game_is_raid()
        // is the world-type oracle refreshed from the live AbstractGame's Status/GameType
        // fields; it is fail-closed (sentinel -1) until the raid is actually running (Status
        // Running/Runned/Started), so it excludes the loading/deployment screen. This is the
        // same gate hk_game_world_do_world_tick already applies to every module's
        // gameworld_update. Putting the gate FIRST means the hideout/menu -- where
        // PlayerCameraController.FixedUpdate still fires -- never resolves the player at all.
        const bool in_raid = game_state::is_in_raid.load(std::memory_order_acquire);
        const bool live_raid = game_state::live_game_is_raid();
        const bool handover = game_state::world_handover_suspended();
        if (!in_raid || !live_raid || handover) {
            // One line per epoch while the gate is closed: a re-raid that keeps
            // live_game_is_raid false after the bound AbstractGame was dropped
            // (or a handover that never ends) is otherwise indistinguishable from
            // "no ESP because no player" in the log.
            static unsigned long long s_last_closed_epoch = 0;
            if (s_last_closed_epoch != epoch) {
                s_last_closed_epoch = epoch;
                logger::warn(std::format(
                    "esp: camera gate closed epoch={} is_in_raid={} live_game_is_raid={} "
                    "type={} status={} handover={}",
                    epoch, in_raid ? 1 : 0, live_raid ? 1 : 0,
                    game_state::live_game_type.load(std::memory_order_relaxed),
                    game_state::live_game_status.load(std::memory_order_relaxed),
                    handover ? 1 : 0));
            }
            // Release the once-per-world player too: a stale pin would root the previous
            // raid's player across the hideout/loading screen until the next raid resolves.
            g_cached_local_player.reset();
            g_cached_local_player_epoch = 0;
            g_cached_fps_camera.store(nullptr, std::memory_order_release);
            g_cached_optic_camera.store(nullptr, std::memory_order_release);
            g_cached_fps_owner.store(nullptr, std::memory_order_release);
            g_camera_cache_epoch.store(epoch, std::memory_order_release);
            cached_fps_pin = nullptr;   // raid-gated release: drop the pinned camera
            cached_optic_pin = nullptr;
            return;
        }

        // The local player, resolved once per world and shared with PlayerModule's speed
        // step, so get_Player runs at most once per FixedUpdate instead of twice (see the
        // cache above). A null here means the controller/player is not ready this tick --
        // the camera cache stays empty and the next FixedUpdate re-resolves.
        Il2CppObject* local_player = resolve_local_player_once(controller);
        if (!local_player) {
            g_cached_fps_camera.store(nullptr, std::memory_order_release);
            g_cached_optic_camera.store(nullptr, std::memory_order_release);
            g_cached_fps_owner.store(nullptr, std::memory_order_release);
            g_camera_cache_epoch.store(epoch, std::memory_order_release);
            cached_fps_pin = nullptr;
            cached_optic_pin = nullptr;
            return;
        }
        // The FPS camera is re-enumerated only when the cached one cannot serve this
        // epoch. pick_esp_fps_camera() is Camera.all -- a FRESH MANAGED ARRAY on every
        // call -- and this runs every PlayerCameraController.FixedUpdate (50 Hz), so the
        // unconditional enumeration is the one remaining per-frame managed allocation on
        // this path. The FPS camera does not change inside a raid, so a still-live entry
        // is reused; the epoch guard covers a world swap and the strong pin covers a GC
        // free (the object is rooted, so it cannot be collected while we hold it). The raw
        // atomics below still serve the render thread's lock-free read; these main-thread
        // pins own the lifetime. The optic camera is still re-read every tick below because
        // it legitimately changes with aim state (ADS); try_get_optic_camera now resolves it
        // through the non-allocating CameraManager route first, so that read no longer
        // pays the Camera.all enumeration unless the manager route is unavailable.
        Il2CppObject* fps = cached_fps_pin.get();
        // The pin keeps the cached camera rooted and at a fixed address, so get() is a
        // plain load. camera_ptr_invalid() is the observe-only liveness check that
        // remains; the epoch guard covers a world swap and the pin covers a GC free.
        if (g_camera_cache_epoch.load(std::memory_order_acquire) != epoch
            || camera_ptr_invalid(fps)) {
            fps = pick_esp_fps_camera(local_player);
            // The exfil-eligibility "camera is alive" edge. Fired only on a genuine
            // re-pick (epoch change or an invalidated cache), which is the single path
            // that can transition the cache from no-camera to a valid camera -- so it
            // arms once per epoch, never per FixedUpdate. A null pick does not arm; the
            // next FixedUpdate re-picks and arms when the camera finally resolves.
            if (!camera_ptr_invalid(fps))
                note_esp_fps_camera_resolved(epoch);
        }
        cached_fps_pin = fps;   // release the old pin, pin this epoch's camera; no-op when unchanged

        Il2CppObject* optic = nullptr;
        if (!camera_ptr_invalid(fps)) {
            Il2CppObject* candidate = try_get_optic_camera();
            if (!camera_ptr_invalid(candidate) && candidate != fps && camera_is_enabled(candidate))
                optic = candidate;
        }
        cached_optic_pin = optic;   // pin this tick's optic (no churn while ADS is stable)

        g_cached_fps_camera.store(fps, std::memory_order_release);
        g_cached_optic_camera.store(optic, std::memory_order_release);
        g_cached_fps_owner.store(local_player, std::memory_order_release);
        g_camera_cache_epoch.store(epoch, std::memory_order_release);
    }

    // The render thread's "is a camera available to resolve this frame" answer.
    //
    // EspModule::draw_overlay must gate on THIS, not on `main_player_->klass != nullptr`.
    // Unity 6's GC frees the raid-scoped local player, so the EspModule::main_player_
    // raw pointer reads back klass == 0/-1 across a raid boundary while this cache --
    // re-acquired every PlayerCameraController.FixedUpdate -- already holds the new
    // world's FPS camera. The gate must therefore mirror resolve_esp_camera()'s own
    // early returns exactly, so the gate and the resolver can never disagree about
    // whether a resolve is safe this frame.
    inline bool camera_cache_ready() {
        if (game_state::world_handover_suspended()) return false;
        if (!game_state::is_in_raid.load(std::memory_order_acquire)) return false;
        if (g_camera_cache_epoch.load(std::memory_order_acquire) !=
            game_state::world_epoch.load(std::memory_order_acquire)) return false;
        return !camera_ptr_invalid(g_cached_fps_camera.load(std::memory_order_acquire));
    }

    // When prefer_optic and optic camera is live (ADS — any optic, including 1x / no mag):
    // project ESP through scope camera. out_using_optic set when optic path is active.
    // out_fps_camera, when given, receives the FPS camera THIS CALL resolved.
    //
    // It exists because callers that go on to calibrate against the FPS camera
    // used to re-derive it with a second unity::get_named_camera("FPS Camera").
    // That is not a cheaper way to ask the same question -- it is the same
    // question asked twice, microseconds apart, and it is deterministic, so the
    // answer was the same pointer both times. The cost was real though:
    // find_camera_if() is backed by Unity's Camera.all, which ALLOCATES A FRESH
    // MANAGED ARRAY on every call, so the duplicate was a managed allocation plus
    // a GetName call per camera in the scene, per call, on a path the Aimbot runs
    // once per candidate per frame (97,994 calls in the 2026-10-01 15:54 capture)
    // and ESP runs far more often.
    //
    // 2026-11-26: this is now a cache read. The FPS/optic resolution -- including the
    // by-name lookup and the trust check -- moved to refresh_camera_cache_on_main_thread()
    // (see the MAIN-THREAD CAMERA CACHE block above), so WHICH camera is chosen is decided
    // there, on the main thread. local_player is retained in the signature only for callers
    // that already pass it; the trust check now uses the main thread's own player.
    inline Il2CppObject* resolve_esp_camera(const bool prefer_optic, const float scope_zoom,
        float* out_zoom, bool* out_using_optic = nullptr,
        Il2CppObject** out_fps_camera = nullptr, [[maybe_unused]] Il2CppObject* local_player = nullptr) {
        // THE CACHE, 2026-11-26, and it REPLACES the per-object liveness checks rather than
        // joining them. Both of the earlier attempts at the crash this function exists to
        // prevent are recorded in the block comment above pick_esp_fps_camera; both were
        // reasonable and both failed because they still issued managed camera calls from the
        // render thread.
        //
        // The managed resolution -- pick_esp_fps_camera (Camera.all enumeration + the trust
        // check), try_get_optic_camera (which reads CameraManager._instance / _opticCameraManager)
        // and camera_is_enabled -- has MOVED to refresh_camera_cache_on_main_thread(), hooked
        // on the main thread (PlayerCameraController.FixedUpdate). The render thread and the
        // aimbot read the cached pointers and never call a managed camera API here. Reading
        // CameraManager._instance from the render thread while the game lazily initialises it
        // on the main thread is what corrupted the managed klass/interface dispatch and produced
        // the RippleController.Update -> CameraManager.get_Instance() 0x0 read.
        //
        // The epoch compare closes the raid-boundary window: set_in_raid / begin_world_handover
        // bump game_state::world_epoch BEFORE the next world's cameras exist, so a cache entry
        // from the previous raid can never be mistaken for this one's camera -- the render
        // thread returns nullptr (draws nothing this frame) until the main thread refreshes.
        //
        // Out-params are set on the way out so a caller cannot read a stale value from a
        // previous resolution; every caller already handles nullptr.
        if (game_state::world_handover_suspended()) {
            if (out_fps_camera) *out_fps_camera = nullptr;
            if (out_zoom) *out_zoom = scope_zoom;
            if (out_using_optic) *out_using_optic = false;
            return nullptr;
        }
        if (!game_state::is_in_raid.load(std::memory_order_acquire)) {
            if (out_fps_camera) *out_fps_camera = nullptr;
            if (out_zoom) *out_zoom = scope_zoom;
            if (out_using_optic) *out_using_optic = false;
            return nullptr;
        }
        const unsigned long long epoch = game_state::world_epoch.load(std::memory_order_acquire);
        if (g_camera_cache_epoch.load(std::memory_order_acquire) != epoch) {
            if (out_fps_camera) *out_fps_camera = nullptr;
            if (out_zoom) *out_zoom = scope_zoom;
            if (out_using_optic) *out_using_optic = false;
            return nullptr;
        }
        Il2CppObject* fps = g_cached_fps_camera.load(std::memory_order_acquire);
        // THE GUARD, 2026-10-11: return invalid if cam is ~0ull. A -1 escaping here is what
        // EspModule::draw_overlay dereferenced in pid 23080 (`cmp qword ptr [rax], 0` with
        // rax = -1), after travelling through every caller that only tests null. All three
        // out-params are cleared so no caller re-reads a stale one.
        if (camera_ptr_invalid(fps)) {
            if (out_fps_camera) *out_fps_camera = nullptr;
            if (out_zoom) *out_zoom = scope_zoom;
            if (out_using_optic) *out_using_optic = false;
            return nullptr;
        }
        // Published before the optic swap below, so the caller gets the FPS camera even on the
        // frame where the optic camera is the one returned.
        if (out_fps_camera) *out_fps_camera = fps;
        if (out_zoom) *out_zoom = scope_zoom;
        if (out_using_optic) *out_using_optic = false;

        if (!prefer_optic)
            return fps;

        Il2CppObject* optic = g_cached_optic_camera.load(std::memory_order_acquire);
        if (camera_ptr_invalid(optic) || optic == fps)
            return fps;

        if (out_zoom) *out_zoom = 1.f;
        if (out_using_optic) *out_using_optic = true;
        return optic;
    }

    // Call once per ESP overlay frame after resolve_esp_camera.
    inline void setup_esp_optic_frame(const bool using_optic, Il2CppObject* cam,
        const float scope_zoom, const float user_radial_scale,
        Il2CppObject* local_player = nullptr) {
        game_state::esp_optic_proj = false;
        game_state::esp_optic_cam = nullptr;
        game_state::esp_optic_radial = 1.f;
        // Unconditional reset. Bump the epoch so a consumer reading radK can tell whether
        // this reset was the LAST write -- see the note on esp_optic_radial in game_state.h.
        ++game_state::esp_optic_radial_epoch;
        ++game_state::esp_optic_frame_calls;

        // Note the player BEFORE anything touches the pipeline — the 09-25 20:15
        // log showed the diagnostic's ensure_frame call running before the note
        // happened, so every attempt bailed on "local player missing" silently.
        if (local_player)
            optic_lens_note_local_player(local_player);

        // #7 diagnostic (TEMPORARY, on-change): which projection path the ESP is
        // actually using — pins down "skeleton not magnified at 4x" reports.
        // Only the optic-path state is logged: the eye pass alternates every
        // frame in dual mode and would spam the on-change dedupe.
        if (using_optic)
        {
            static std::string s_last_path;
            const bool pipeline_ok = optic_lens_ensure_frame();
            // NOTE: the ScopeMaskRenderer reachability probe used to be called here and
            // it crashed the game at raid entry on 2026-09-28. This block runs on the
            // PRESENT HOOK -- the render thread -- and Object.FindObjectOfType walks a
            // registry that is not thread-safe to touch from here while the main thread
            // is still building the raid scene. The full post-mortem, including the
            // thread ids and the fact that the readback plan is misfiled for the same
            // reason, is in the block comment above camera_is_enabled. Reachability and
            // the mask readback belong on the main thread -- OpticComponentUpdater's
            // LateUpdate is the intended anchor.
            std::string path = std::format("pipeline={} maskN={}",
                pipeline_ok ? "valid" : "fallback", game_state::esp_lens_mask_count);
            if (path != s_last_path)
            {
                s_last_path = path;
                std::string cam_name = "?";
                if (cam)
                {
                    if (Il2CppObject* go = unity::component_get_game_object(cam))
                        cam_name = unity::get_name(go);
                }
                logger::info(std::format("esp-path: usingOptic=true {} cam='{}'", path, cam_name));
            }
        }

        if (!using_optic || !cam)
            return;

        // Refresh the packet eagerly so the fitted mask is ready for this pass's
        // gating (esp_ads_mask_allows) before any drawing happens.
        optic_lens_ensure_frame();

        // The calibration reference is the FPS camera, never the optic camera.
        // This used to re-derive it with unity::get_named_camera("FPS Camera RS")
        // whenever get_current_camera() answered with the optic (which is every
        // frame while ADS) -- and get_named_camera is backed by Unity's Camera.all,
        // a FRESH MANAGED Camera[] ARRAY per call, issued from the PRESENT HOOK
        // (render thread). That is the exact per-frame managed allocation + render-
        // thread managed camera API the MAIN-THREAD CAMERA CACHE above was built to
        // remove. The FPS camera is already cached by
        // refresh_camera_cache_on_main_thread and is what resolve_esp_camera returned
        // as the eye camera for this same pass, so read the cache (observe-only) and
        // fall back to get_current_camera() only when the cache cannot serve.
        Il2CppObject* fps = g_cached_fps_camera.load(std::memory_order_acquire);
        if (camera_ptr_invalid(fps) || fps == cam)
            fps = unity::get_current_camera();

        float auto_k = calibrate_optic_radial_scale_impl(cam, fps, scope_zoom);
        const float user = user_radial_scale > 0.05f ? user_radial_scale : 1.f;
        float k = auto_k * user;
        // Record the provenance BEFORE clamping -- after clamping, `k` cannot
        // distinguish "calibration said 1.02" from "calibration said 4.7 and the
        // ceiling cut it".
        game_state::esp_zoom_auto_k = auto_k;
        game_state::esp_zoom_user_k = user;
        game_state::esp_zoom_scope_zoom = scope_zoom;
        game_state::esp_zoom_using_optic = using_optic;
        game_state::esp_zoom_dual = game_state::esp_dual_ads_active;
        game_state::esp_zoom_k_clamped = false;
        // Same 1/magnification quantity as the clamp in
        // calibrate_optic_radial_scale_impl, and the same bounds: 1.0 = 1x optic,
        // 1/16 = 16x scope. Was [0.15, 1.5], a magnification-shaped window, so this
        // second clamp silently re-inflated anything the (also wrong) calibration clamp
        // had let through. Two clamps with different bounds on one quantity, and the
        // banner reported only this one -- which is why `auto_k=0.200 final_k=0.200`
        // in the logs could not be reconciled with a [0.15,1.5] claim.
        if (k < 0.0625f) { k = 0.0625f; game_state::esp_zoom_k_clamped = true; }
        if (k > 1.f) { k = 1.f; game_state::esp_zoom_k_clamped = true; }
        game_state::esp_zoom_final_k = k;
        game_state::esp_zoom_packet_valid = optic_lens_published() != nullptr;

        game_state::esp_optic_proj = true;
        game_state::esp_optic_cam = cam;
        // Diagnostics that run mid-frame (the `optic-fov` trace inside
        // optic_lens_ensure_frame) read this instead, because both of its hot callers
        // run before esp_optic_cam is assigned. See game_state.h.
        game_state::esp_optic_cam_cached = cam;
        game_state::esp_optic_radial = k;
        // Record WHICH write landed last, and with what. If a later unconditional reset
        // (:2746) wins, radK reads 1.0 while final_k still shows k -- which is exactly the
        // 67-of-68 contradiction the 22:18 log shows. One epoch counter separates the two
        // explanations without guessing.
        game_state::esp_optic_radial_set = k;
        game_state::esp_optic_radial_epoch = game_state::esp_optic_radial_set_epoch =
            game_state::esp_optic_radial_epoch + 1;
    }

    // Prefer live optic cam when ADS (any mag). Self-contained — does not touch ESP frame state.
    // Used by aimbot target marker / bone pick so FOV circle matches the reticle view.
    /**
     * ONE camera resolution, reusable for every projection in the same pass.
     *
     * Why this exists. world_to_screen_prefer_optic() resolves the camera on every
     * call, and resolution is not cheap: pick_esp_fps_camera() goes through
     * unity::find_camera_if_best, which is backed by Unity's Camera.all -- a FRESH
     * MANAGED ARRAY ALLOCATION per call, plus a GetName call per camera in the scene
     * (see the note above resolve_esp_camera). The 2026-10-04 capture measured it:
     *
     *     eft_api::w2s_prefer_optic:resolve_camera
     *         154,544 calls   6.33 s self   41.0 us mean   15.71 ms max
     *     aimbot::project_to_screen   incl max 55.72 ms  <- identical, so the whole
     *                                                             stall is one resolve
     *     aimbot::candidate_pick      22,431 calls, incl 16.81 s
     *
     * 154,544 resolutions for 22,431 picks is 6.9x redundancy: the aimbot projected
     * ~7 candidate bones per pick and re-answered the identical camera question for
     * each one, microseconds apart, for a deterministic answer. And it is 92% of the
     * entire pick cost -- 15.52 s of candidate_pick's 16.81 s inclusive.
     *
     * The cam-choice diagnostic says the lookup is not even doing anything adaptive:
     * resolves=25696 named=25696 fallback=0 none=0 named_multi=0 far=0. Every call
     * succeeds by name, so there is no fallback branch being taken and no cache miss
     * to amortise -- the 41 us IS the successful name walk, paid 6.9 times per pick.
     *
     * So: resolve once per pass, project many. Deliberately NOT a cross-frame cache.
     * The camera legitimately changes between frames (ADS transitions, scope swaps),
     * and a stale camera is the exact bug the by-name lookup was chosen to fix -- see
     * the Camera.current note on resolve_esp_camera. One resolution per pick pass has
     * the same lifetime as the pass and cannot outlive it.
     */
    struct esp_camera_frame {
        Il2CppObject* cam = nullptr;
        /// The FPS camera, published even when `cam` is the optic one. Null when it
        /// is the same object, which is the case calibrate_optic_radial_scale_impl
        /// must not be handed.
        Il2CppObject* fps = nullptr;
        /// The scope_zoom AS PASSED IN. Not resolve_esp_camera's mutated out_zoom:
        /// the optic branch calibrates against this one, while the FPS branch projects
        /// with out_zoom. Those differ -- out_zoom becomes 1.f when the optic camera
        /// wins -- so collapsing them to one field would silently change the FPS path.
        float scope_zoom = 1.f;
        bool using_optic = false;

        /// Camera pixel dimensions, read ONCE per pass. Added 2026-10-05.
        ///
        /// WHY THEY ARE HERE. `world_to_screen_fps` used to call
        /// `unity::camera_pixel_width/_height` itself, PER POINT. Each of those
        /// goes through `unity::cached_method`, which on every call builds a
        /// `std::string` key (`std::to_string(clazz) + "." + name`, so at least
        /// two heap allocations) and takes a PROCESS-GLOBAL mutex
        /// (`unity::method_cache_mutex()`). Measured on `05.10_good.tracy`:
        /// `aimbot::project_to_screen` 147,706 calls, self mean 3.744 us but
        /// self MAX 39,695.575 us -- a 10,600x outlier -- with
        /// `il2utils::resolve_method` called 18,746,398 times in the same
        /// capture. A global lock on a per-point path is the shape that produces
        /// a multi-millisecond wait; that is the inference, and it is why the
        /// reads moved rather than being merely cached.
        ///
        /// `-1` would mean "not supplied"; the resolved value is passed through
        /// unchanged INCLUDING a failed read, which returns 0. So `>= 0` is the
        /// test and 0 is honoured, because `world_to_screen_fps` already has a
        /// `cam_w < 1.f` early return that yields the un-normalised point. A
        /// retry here would only repeat a lookup that already failed.
        float cam_w = -1.f;
        float cam_h = -1.f;

        /// `calibrate_optic_radial_scale_impl` for THIS frame, or -1 if it was not
        /// computed. See the note on the call site in world_to_screen_with_frame
        /// for why this was the expensive one.
        ///
        /// Every early return of that function is `1.f`, so -1 cannot collide with
        /// a real result. And if it ever could, the consumer recomputes -- which is
        /// exactly what it does today, so the failure mode of a bad sentinel here
        /// is the old cost, never a wrong number.
        float optic_radial_k = -1.f;

        [[nodiscard]] bool valid() const { return cam != nullptr; }
    };

    /// Resolve once. Prefer this at the top of a loop that will project more than
    /// one point, and pass the result to world_to_screen_with_frame.
    inline esp_camera_frame resolve_esp_camera_frame(const bool prefer_optic,
        const float scope_zoom, Il2CppObject* local_player = nullptr) {
        // A NEW name, not the old `w2s_prefer_optic:resolve_camera`. world_to_screen_prefer_optic
        // keeps that zone and still resolves per call for its own callers, so sharing a
        // name would merge "once per pass" with "once per point" and produce exactly the
        // averaged, meaningless figure the split was added to avoid.
        TA_ZONE_N("eft_api::resolve_esp_camera_frame");
        esp_camera_frame f;
        f.scope_zoom = scope_zoom;
        f.cam = resolve_esp_camera(prefer_optic, scope_zoom, nullptr, &f.using_optic,
            &f.fps, local_player);
        // Same normalisation world_to_screen_prefer_optic applies before calibrating:
        // handing the calibrator the optic camera as its own FPS reference is a
        // self-calibration, which is what the `fps == cam` guard there prevents.
        if (f.fps == f.cam) f.fps = nullptr;

        // Per-PASS, added 2026-10-05. Three reads that used to be per-POINT.
        //
        // ORDER IS LOAD-BEARING and is why this sits BELOW the `fps == cam`
        // normalisation above: `world_to_screen_with_frame` calibrated with the
        // NORMALISED f.fps, and handing the calibrator the optic camera as its
        // own FPS reference is the self-calibration the guard exists to prevent.
        // Computing it here but passing the un-normalised pointer would have been
        // a silent behaviour change on a path whose entire argument is that it is
        // not.
        if (f.cam)
        {
            f.cam_w = static_cast<float>(unity::camera_pixel_width(f.cam));
            f.cam_h = static_cast<float>(unity::camera_pixel_height(f.cam));
            if (f.using_optic)
                f.optic_radial_k = calibrate_optic_radial_scale_impl(f.cam, f.fps, f.scope_zoom);
        }
        return f;
    }

    /**
     * Project using an ALREADY-resolved camera. The arithmetic is deliberately
     * identical to world_to_screen_prefer_optic's, including the wide [0.01, 4]
     * clamp and the reason for it (see that function) -- this is the same code path
     * with the resolution lifted out, not a second opinion about magnification.
     */
    inline unity::vector3 world_to_screen_with_frame(const unity::vector3& world_point,
        const esp_camera_frame& f, const float user_radial_scale = 1.f) {
        if (!f.valid()) return {};

        if (f.using_optic) {
            // THE PER-PASS FIX, 2026-10-05. This used to be a bare
            // `calibrate_optic_radial_scale_impl(f.cam, f.fps, f.scope_zoom)` on
            // every projected point, inside the loop at AimbotModule.cpp:860.
            //
            // That call is a geometric SOLVE, not a lookup: two managed
            // resolutions (get_forward, get_right) via
            // `Il2CppObjectInstance::get_method`, a transform read, two
            // `camera_pixel_*` cached_method lookups, and two probe projections
            // -- per point. And every input is fixed for the pass: the camera,
            // the FPS reference, and the zoom.
            //
            // It was also UNZONED, which is why the cost landed where it did:
            // `aimbot::project_to_screen` has a self MAX of 39,695.575 us and no
            // zoned child to hold any of it. The per-point work now happens once
            // per pass, in resolve_esp_camera_frame, and is zoned there as
            // `eft_api::calibrate_optic_radial_scale`.
            //
            // `user_radial_scale` and the clamp stay PER CALL on purpose: they
            // are caller state, not camera state, and hoisting them would change
            // what a different caller sees.
            float k = f.optic_radial_k >= 0.f ? f.optic_radial_k
                : calibrate_optic_radial_scale_impl(f.cam, f.fps, f.scope_zoom);
            if (user_radial_scale > 0.05f) k *= user_radial_scale;
            if (k < 0.01f) k = 0.01f;
            if (k > 4.f) k = 4.f;
            return world_to_screen_optic(f.cam, world_point, k);
        }

        // Dual rear plane: never fake-zoom FPS. Otherwise legacy scope_zoom for irons.
        // f.scope_zoom, not out_zoom -- they are equal on this branch precisely
        // because resolve_esp_camera only rewrites out_zoom when using_optic.
        return world_to_screen_fps(f.cam, world_point,
            game_state::esp_dual_ads_active ? 1.f : f.scope_zoom, f.cam_w, f.cam_h);
    }

    inline unity::vector3 world_to_screen_prefer_optic(unity::vector3 world_point,
        const float scope_zoom,
        const float user_radial_scale = 1.f) {
        float z = scope_zoom;
        bool using_optic = false;
        // Collected from resolve_esp_camera's own lookup. This used to be a second
        // unity::get_named_camera("FPS Camera") here, which asked the identical
        // question a few microseconds later and got the identical pointer back --
        // at the price of another Camera.all managed-array allocation and a
        // GetName call per camera. resolve_esp_camera only returns the optic
        // camera when it differs from this one, so `fps` here is already
        // non-null and already different from `cam`; the two guards the old
        // duplicate needed cannot fire, which is why dropping them changes
        // nothing.
        Il2CppObject* fps = nullptr;
        // The split that aimbot::project_to_screen's own zone could not give.
        //
        // project_to_screen is 2.71 s over 129,895 calls (20.8 us mean) but has a
        // 54.12 ms max -- one call, 2,600x its own mean, and the same frame also
        // stalled candidate_pick (54.12 ms) and frame::AimbotModule::draw_overlay
        // (54.14 ms). One 54 ms frame in three different functions is the signature of
        // something global on that frame, not three coincidences, but the trace cannot
        // say what because there is nothing under this function at all.
        //
        // resolve_esp_camera is the candidate: the comment immediately below explains
        // that this used to ask for the camera a SECOND time via
        // unity::get_named_camera("FPS Camera"), at the cost of a Camera.all managed
        // array allocation and a GetName call PER CAMERA, PER CALL. Deduplicated once,
        // but 129,895 calls of it is still 129,895 chances for an allocation to be the
        // thing that occasionally takes 54 ms.
        //
        // So: camera resolution here, the arithmetic below, and the difference is
        // attributable rather than inferred from a comment describing a past bug.
        TA_ZONE_N("eft_api::w2s_prefer_optic:resolve_camera");
        Il2CppObject* cam = resolve_esp_camera(true, scope_zoom, &z, &using_optic, &fps);
        if (!cam)
            return {};

        if (using_optic)
        {
            if (fps == cam)
                fps = nullptr;
            float k = calibrate_optic_radial_scale_impl(cam, fps, scope_zoom);
            if (user_radial_scale > 0.05f)
                k *= user_radial_scale;
            // Deliberately a WIDE sanity band, not the calibrated range. `k` from
            // calibration is 1/magnification and is already clamped to [1/16, 1]; this
            // is AFTER the user's multiplier, so a user asking for a 2x stretch must
            // still be able to exceed 1. What must not happen is the old [0.15, 1.5]
            // floor, which sat on THIS path -- the one that actually runs when the
            // packet is invalid -- and re-inflated a correct calibration: a 12x scope's
            // true 0.083 became 0.15, an 80% size error, on exactly the frames where the
            // pipeline had already failed once.
            if (k < 0.01f) k = 0.01f;
            if (k > 4.f) k = 4.f;
            return world_to_screen_optic(cam, world_point, k);
        }

        // Dual rear plane: never fake-zoom FPS. Otherwise keep legacy scope_zoom for iron sights.
        return world_to_screen_fps(cam, world_point,
            game_state::esp_dual_ads_active ? 1.f : z);
    }

    // Aimbot marker: dual ADS = optic only inside mask, eyes without zoom outside.
    // Target pick near reticle still uses prefer_optic (center = scope).
    inline unity::vector3 world_to_screen_aim_marker(unity::vector3 world_point,
        const float scope_zoom,
        const float user_radial_scale = 1.f) {
        if (!game_state::esp_dual_ads_active)
            return world_to_screen_prefer_optic(world_point, scope_zoom, user_radial_scale);

        float z = 1.f;
        bool using_optic = false;
        Il2CppObject* optic = resolve_esp_camera(true, scope_zoom, &z, &using_optic);
        Il2CppObject* fps = resolve_esp_camera(false, 1.f, nullptr, nullptr);
        if (!fps)
            fps = unity::get_current_camera();

        if (using_optic && optic)
        {
            Il2CppObject* cal_fps = unity::get_named_camera("FPS Camera RS");
            if (!cal_fps || cal_fps == optic)
                cal_fps = fps;
            if (cal_fps == optic)
                cal_fps = nullptr;
            float k = calibrate_optic_radial_scale_impl(optic, cal_fps, scope_zoom);
            const float user = user_radial_scale > 0.05f
                ? user_radial_scale
                : (game_state::esp_optic_user_scale > 0.05f
                          ? game_state::esp_optic_user_scale
                          : 1.f);
            k *= user;
            // Same wide band as the single-pass path above, and for the same reason.
            // Currently unreachable (dual ADS is permanently off) but left consistent so
            // it cannot be reintroduced with the old magnification-shaped bounds.
            if (k < 0.01f) k = 0.01f;
            if (k > 4.f) k = 4.f;

            const unity::vector3 o = world_to_screen_optic(optic, world_point, k);
            // Inside the ADS mask → optic layer; outside → eye plane, no zoom.
            if (o.z > 0.01f && game_state::esp_ads_mask_contains(o.x, o.y))
                return o;
        }

        if (!fps)
            return {};
        return world_to_screen_fps(fps, world_point, 1.f);
    }

    // Fail-closed value here is 1 for every resolve below, because 1 is already
    // what this function returns for "no scope information" (the `return 1` that
    // used to follow the `if`). A resolve miss therefore reads as "not scoped"
    // and leaves the projection exactly as it was, rather than inventing a zoom.
    inline float get_scope_zoom(Il2CppObjectInstance& player) {
        // All five resolves below used to read `...get_method<...>(...)(obj)` --
        // the resolver's result invoked inline, never tested. A miss returns
        // nullptr, so that is a call to address 0x0: the same shape as the
        // 2026-10-04 21:24:50 crash (0xC0000005, operation 8 execute, faulting
        // address 0x0) in unity::camera_fov, which 6c8435ff fixed for the camera
        // resolvers.
        //
        // This function was missed by that sweep because four of its five calls
        // are split across lines by the formatter, and a line-based grep cannot
        // see a call whose `(` lands on the next line. tools/audit_call_through.py
        // walks the whole file text and finds 96 of these repo-wide, 9 here.
        const auto get_hands_fn =
            player.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_HandsController", 0);
        if (!get_hands_fn) return 1;
        Il2CppObject* hands_controller_object = get_hands_fn(player.get_instance());

        // The `->klass` test is new. The old condition was
        // `hands_controller_object && std::string(hands_controller_object->klass->name)`,
        // which reads through ->klass without testing it -- so a non-null wrapper
        // carrying a null klass was a null deref one line before the managed call
        // this function was crashing in. try_is_btr_by_weapon (:4604) and
        // try_read_weapon_ammo (:6585) already had this test; this did not.
        if (!hands_controller_object || !hands_controller_object->klass) return 1;
        if (std::string(hands_controller_object->klass->name) != "FirearmController")
            return 1;

        Il2CppObjectInstance firearm_controller(hands_controller_object);

        const auto is_aiming_fn =
            firearm_controller.get_method<bool (*)(Il2CppObject*)>("get_IsAiming", 0);
        if (!is_aiming_fn) return 1;
        if (!is_aiming_fn(hands_controller_object))
            return 1;

        // get_ProceduralWeaponAnimation is a compiler-generated auto-property:
        // <ProceduralWeaponAnimation>k__BackingField at 0x3C0 (dump.cs:267022),
        // so the managed getter is a pure field return. Guard the receiver before
        // adding the offset, then read the field directly.
        Il2CppObject* player_obj = player.get_instance();
        if (!player_obj) return 1;
        Il2CppObject* pwa_obj = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(player_obj)
            + game_structs::Player::procedural_weapon_animation);
        if (!pwa_obj) return 1;
        Il2CppObjectInstance procedural_weapon_animation(pwa_obj);

        const auto aiming_mod_fn = procedural_weapon_animation.get_method<Il2CppObject* (*)(Il2CppObject*)>(
            "get_CurrentAimingMod", 0);
        if (!aiming_mod_fn) return 1;
        const auto mod_ptr = aiming_mod_fn(procedural_weapon_animation.get_instance());

        if (!mod_ptr) return 1;

        Il2CppObjectInstance sight_component(mod_ptr);
        const float zoom = sight_component.get_field<float>("ScopeZoomValue");

        // get_AdjustableOpticData is a pure field return (`mov rax,[rcx+20h];
        // ret`, ISIL): SightComponent._template at 0x20. Guard the receiver,
        // then read the field directly.
        Il2CppObject* sight_obj = sight_component.get_instance();
        if (!sight_obj) return 1;
        Il2CppObject* adjustable_obj = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(sight_obj)
            + game_structs::SightComponent::adjustable_optic_data);
        // Also new. MinMaxFov is read through this object, so a null here was a
        // null deref even when the resolve itself succeeded.
        if (!adjustable_obj || !adjustable_obj->klass) return 1;
        Il2CppObjectInstance adjustable_data(adjustable_obj);

        // not a magnifying scope
        if (zoom == 0.0f) return 1;

        const auto minmax = adjustable_data.get_field<unity::vector3>("MinMaxFov");

        // calculate the actual zoom by dividing by max fov;
        return minmax.x / zoom;
    }

    inline bool is_visible(const unity::vector3& screen_point) {
        if (!(screen_point.z > 0.01f
                && screen_point.x > -100.0f && screen_point.y > -100.0f
                && screen_point.x < menu::get_width() + 100.0f
                && screen_point.y < menu::get_height() + 100.0f))
            return false;
        // Dual ADS: drop points that fall on the wrong side of the optic mask.
        return game_state::esp_ads_mask_allows(screen_point.x, screen_point.y);
    }
} // namespace eft_api
