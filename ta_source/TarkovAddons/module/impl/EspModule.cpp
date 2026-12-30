#include "common.h"
#include "EspModule.h"
#include "MapModule.h"
#include "WorldModule.h"
#include "../ai_vision_mask_probe.h"
#include "../color_schemes.h"
#include "../honeypot_spawns.h"
#include "../locked_doors.h"
#include "../playable_bounds.h"
#include "../quest_label_dedupe.h"
#include "../scene_search.h"
#include "../teleport_area_game.h"
#include "../../util/tracy_bridge.h"
#include "../../util/debug_gate.h"
#include "../../../shared/king_payload.h"

#include <string_view>
#include "../eft_camera.h"

namespace
{
// The EspModule singleton, set in init() and used by the world-reset thunk below. A raw
// function pointer in game_state's world_reset registry cannot capture `this`, so the thunk
// reaches the instance through this file-local slot.
EspModule* g_esp_module_instance = nullptr;

void esp_world_reset_thunk() {
    if (g_esp_module_instance)
        g_esp_module_instance->reset_raid_context();
}

// Screen-space bound for a section 7 skeleton piece, as a multiple of the viewport
// dimension. Deliberately loose: the job is to catch a projection blow-up (which lands at
// 1e3-1e6 px), not to clip a bone that is legitimately a little off-screen. The
// non-optic path uses 10x for the same reason (EspModule.cpp:905); this is tighter
// because the section 7 complement is projected by a camera known to disagree with the
// one that fitted the mask, so its error is larger by construction.
inline constexpr float kS7ScreenBoundFactor = 4.f;

// Pieces dropped by that bound, split by kind. Counters rather than silence, so the next
// capture can say whether the guard ever fires: if these stay at zero the bound is slack
// and costs one comparison per piece, and if they climb the guard is doing real work.
inline unsigned long long g_s7_pieces_dropped_inside = 0;
inline unsigned long long g_s7_pieces_dropped_outside = 0;

// ===========================================================================
// EXFIL DEBUG DUMP (TA_DEBUG_EXFIL=1). Opt-in, observe-only, once per world.
// ===========================================================================
//
// The eligibility label kept mislabeling points, and the investigation needed every fact that
// feeds the label in one line per point instead of a guess from a status byte. These helpers
// power that dump. They are all file-local and observe-only: nothing here writes to the game.
//
// `exfil_status_word` is the SINGLE source of truth for the availability word the ESP draws:
// the draw pass and the dump both call it, so the dump reports exactly what is on screen, never
// a re-derivation that can drift out of sync with the renderer.
inline const char* exfil_status_word(const eft_api::exfil_label_parts& p, int status,
                                     eft_api::exfil_eligibility eligibility,
                                     char* out, size_t out_size)
{
    const char *status_string = nullptr;
    char timer_buf[96];

    // THE PAYMENT, built once because two branches need it. Most not-eligible
    // exits are not waiting for anything -- they are waiting for MONEY, and the
    // game models the car extract's fee as a TransferItemRequirement whose Count
    // is the price. The user report (2026-11-04) was exactly that: the paid car
    // read a bare "Not available" with no hint that handing over roubles opens it.
    char pay_buf[96];
    pay_buf[0] = '\0';
    if (p.item_transfer && !p.item.empty())
    {
        if (p.item_count > 0)
            snprintf(pay_buf, sizeof(pay_buf), "Pay %d %s", p.item_count, p.item.c_str());
        else
            snprintf(pay_buf, sizeof(pay_buf), "Pay %s", p.item.c_str());
    }

    // TIME GATE FIRST, 2026-11-04. A TimerRequirement exit that has not opened yet
    // is not "Not available" -- it opens `StartTime - PastTime` seconds in, which
    // the scan measured against the game's own raid clock. Saying WHEN is the whole
    // point of this branch, so it outranks eligibility: an exit that is also
    // entry-point gated still opens on that timer, and the player is better served
    // by "Opens in 4:12" than by a bare "Not available".
    if (p.open_in_s > 0)
    {
        snprintf(timer_buf, sizeof(timer_buf), "Opens in %d:%02d%s%s", p.open_in_s / 60, p.open_in_s % 60,
                 p.item.empty() ? "" : ", need Item",
                 p.opens_after_raid ? " (raid ends first)" : "");
        status_string = timer_buf;
    }
    // THE ARMORED TRAIN, added 2026-11-04 for the same report.
    else if (p.train_gated && p.train_in_s >= 0)
    {
        if (p.train_in_s > 0)
        {
            snprintf(timer_buf, sizeof(timer_buf), "Train %s in %d:%02d%s", p.train_departs ? "departs" : "arrives",
                     p.train_in_s / 60, p.train_in_s % 60,
                     p.train_after_raid ? " (raid ends first)" : "");
            status_string = timer_buf;
        }
        // The gate second has been reached but the game may not have promoted the
        // state byte yet; naming the moment is true without claiming it is usable.
        else
            status_string = p.train_departs ? "Train departing" : "Train arrived";
    }
    else
    {
        switch (eligibility)
        {
        case eft_api::exfil_eligibility::eligible:
            if (p.scav_coop)
                status_string = "Open: needs co-op partner";
            else
                status_string = p.item.empty() ? "Open" : "Open: need Item";
            break;
        case eft_api::exfil_eligibility::not_eligible:
            // RegularMode (4) is the game's own "open" word -- for the spawn(s)
            // this point serves. A point that is at RegularMode AND absent from the
            // EligiblePoints snapshot was excluded by the spawn-proximity filter, so
            // "Open" is the wrong word for THIS player: it reads "Not available".
            if (status == static_cast<int>(eft_api::exfil_status::regular_mode))
            {
                status_string = "Not available";
                break;
            }
            // NotPresent (1) is the game's own "this point does not exist this raid"
            // word: defer to the status switch, which names NotPresent "Closed".
            if (status == static_cast<int>(eft_api::exfil_status::not_present))
                break;
            // NAME THE REASON before the verdict, in descending order of how much
            // it tells the player: money, a partner, an interaction, then a carried item.
            if (pay_buf[0])
                status_string = pay_buf;
            else if (p.scav_coop)
                status_string = "Needs co-op partner";
            else if (p.manual_activation)
                status_string = "Awaiting activation";
            else
                status_string = p.item.empty() ? "Not available" : "Blocked: need Item";
            break;
        case eft_api::exfil_eligibility::unknown:
        default:
            break; // fall through to the status label below
        }

        if (!status_string && p.timer_gated)
        {
            if (p.open_in_s < 0)
                status_string = p.item.empty() ? "Timer-gated" : "Timer-gated, need Item";
            else if (status == static_cast<int>(eft_api::exfil_status::uncomplete_requirements))
                status_string = "Timer met";
        }

        // The train when no countdown was resolvable. States 3/4 have MET the
        // requirement, so the train is not the thing holding the exit closed and
        // the generic status is more accurate; state 5 means it has left.
        if (!status_string && p.train_gated)
        {
            if (p.train_state == 5)
                status_string = "Train departed";
            else if (p.train_state == 2)
                status_string = "Train arrived";
            else if (p.train_state < 0)
                status_string = "Train-gated";
            else
                status_string = "Train en route";
        }

        // Eligibility `unknown` with a payment requirement: the snapshot failed but
        // the requirement was read, and the payment is the more useful reading.
        if (!status_string && pay_buf[0]
            && status == static_cast<int>(eft_api::exfil_status::uncomplete_requirements))
            status_string = pay_buf;
    }

    if (!status_string)
    {
        // THE STATUS ENUM, as the game defines it. Only RegularMode (4) is rendered
        // "Open", so an unrecognised status is never reported usable.
        switch (status)
        {
        case static_cast<int>(eft_api::exfil_status::hidden): // 7
            status_string = "Hidden";
            break;
        case static_cast<int>(eft_api::exfil_status::awaits_manual_activation): // 6
            status_string = "Awaiting activation";
            break;
        case static_cast<int>(eft_api::exfil_status::pending): // 5
            status_string = "Extracted";
            break;
        case static_cast<int>(eft_api::exfil_status::regular_mode): // 4
            status_string = p.scav_coop ? "Open: needs co-op partner" : "Open";
            break;
        case static_cast<int>(eft_api::exfil_status::countdown): // 3
            status_string = "Countdown";
            break;
        case static_cast<int>(eft_api::exfil_status::uncomplete_requirements): // 2
            status_string = p.scav_coop ? "Needs co-op partner" : "Not available";
            break;
        case static_cast<int>(eft_api::exfil_status::not_present): // 1
            status_string = "Closed";
            break;
        default:
            status_string = "Unknown";
            break;
        }
    }

    if (!status_string) status_string = "Unknown"; // defensive; unreachable in practice
    snprintf(out, out_size, "%s", status_string);
    return out;
}

// TA_DEBUG_EXFIL=1 read once and cached. debug_gate reads the config file first,
// then the env var, so the gate fires without env inheritance. (Consulted per scan.)
inline bool exfil_debug_enabled()
{
    static const bool enabled = [] {
        const bool on = debug_gate("TA_DEBUG_EXFIL");
        if (on)
            logger::info("exfil debug: TA_DEBUG_EXFIL=1 -- per-world eligibility dump enabled");
        return on;
    }();
    return enabled;
}

// One line per exfil point for the TA_DEBUG_EXFIL dump. Everything that feeds the label,
// in one place: identity, live status, the point's own EligibleEntryPoints, the player's
// spawn entry point, membership in both eligible lists, the spawn-gate miss verdict, and
// the final eligibility plus the exact availability word the ESP draws.
void exfil_debug_dump_line(Il2CppObject* exfil, const eft_api::exfil_label_parts& parts,
                           int status, eft_api::exfil_eligibility eligibility)
{
    const eft_api::exfil_eligibility_snapshot& snap = eft_api::exfil_eligibility_cache();

    bool in_regular = false;
    for (Il2CppObject* p : snap.eligible)
        if (p == exfil) { in_regular = true; break; }
    bool in_secret = false;
    for (Il2CppObject* p : snap.secret_eligible)
        if (p == exfil) { in_secret = true; break; }

    const bool miss_player = eft_api::exfil_entry_points_miss_player(exfil, snap.entry_point_lower);

    char label_buf[160];
    const char* label = exfil_status_word(parts, status, eligibility, label_buf, sizeof(label_buf));

    logger::info(std::format(
        "exfil debug: id=0x{:x} name='{}' status={} elig={} in_eligible={} in_secret={} "
        "miss_player={} entry_points=[{}] entry_point='{}' label='{}'",
        reinterpret_cast<uintptr_t>(exfil), parts.name, status,
        static_cast<int>(eligibility), in_regular, in_secret, miss_player,
        eft_api::exfil_entry_points_joined(exfil), snap.entry_point_lower, label));
}

// ===========================================================================
// TEMPORARY DIAGNOSTIC -- the 469.8 ms gameworld_update frame. REMOVE ONCE
// EXPLAINED. Not a feature; nothing depends on it.
// ===========================================================================
//
// WHAT THIS IS FOR. The 2026-10-03 capture (next_next_day.tracy) has
// frame::EspModule::gameworld_update at mean 1.64 ms, std 2.97 ms, and a single
// call at 469.8 ms -- roughly a 157-sigma outlier, so almost certainly one frame
// rather than a distribution. Two earlier notes mis-described it and this is the
// correction: it is NOT the skeleton bone resolution.
//
//   frame::EspModule::gameworld_update   max 469.8 ms   (self max 447.0 ms)
//     EspModule::collect_skeleton        max  13.6 ms
//       esp_bones::collect_skeleton_bones max 12.7 ms
//         esp_bones::get_bone_transform_by_name max 12.5 ms
//
// collect_skeleton accounts for 13.6 ms of 469.8 ms -- 2.9%. The other ~456 ms is
// SELF time in gameworld_update, i.e. code with no zone on it: the per-player row
// (get_Nickname + build_player_label + try_get_head_position + try_get_player_health),
// is_player_any_part_visible, and every post-loop scan (grenades, tripwires, loot,
// containers). The capture cannot apportion those, which is the same unattributable-
// cost problem collect_skeleton's own zone was added to solve.
//
// WHY A LOG AND NOT ONLY ZONES. Zones answer this from a capture, which costs a
// raid. The phase timers below answer it in one raid and do not depend on the Tracy
// pipeline at all -- and the profile is a week old and was taken on a different
// session, so the outlier may not even recur. Both are here: the zones (added
// alongside, permanent, free when Tracy is compiled out) attribute it in future
// captures, and these timers give the answer now.
//
// COST. Four steady_clock reads per player plus two per frame. That is ~20-40 ns
// each against a mean frame of 1.64 ms, i.e. well under 1% of a normal frame, and
// it is the price of not guessing. The REPORT is the expensive part -- it builds
// strings -- and it runs at most kSlowFrameReports times in the life of the
// process, behind a threshold 24x the mean so an ordinary frame can never reach it.
struct slow_frame_probe
{
    // 40 ms. Chosen against the measured shape rather than by taste: mean 1.64 ms,
    // std 2.97 ms, so this is >13 sigma and no ordinary frame can trip it, while
    // sitting well under the 469.8 ms outlier this exists to explain.
    static constexpr long long kThresholdUs = 40000;
    static constexpr int kMaxReports = 6;

    using clock = std::chrono::steady_clock;
    static inline long long since_us(clock::time_point t0)
    {
        return std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - t0).count();
    }

    clock::time_point t_frame{};
    long long us_setup = 0;
    long long us_row = 0;     // per-player identity/label/health work
    long long us_box = 0;     // is_player_any_part_visible
    long long us_skel = 0;    // collect_skeleton
    long long us_loop = 0;    // whole player enumeration
    long long us_tail = 0;    // post-loop scans
    long long us_stats = 0;   // refresh_cache_stats, the O(entries) walk inside tail
    long long us_loot = 0;    // the loot/container scan, the other big tail block
    long long us_poi = 0;     // quest POI scan
    long long us_misc = 0;    // grenade/tripwire/keypanel scans
    long long us_corpse = 0;  // bot corpse scan
    long long us_publish = 0; // the publish() group, which takes the cross-thread lock
    int players = 0;
    int rows_over_1ms = 0; // rows that alone cost more than 1 ms
    long long us_worst_row = 0;

    inline void begin()
    {
        t_frame = clock::now();
        // Resets EVERY per-frame accumulator, not just the clock. These are file-global
        // (gameworld_update has no instance state to hang them off), so without this a
        // reported frame inherits the previous frame's row/box/skel totals and every
        // number in the line becomes a lifetime sum rather than this frame's cost. It
        // also covers a frame that returns before reaching the loop: it must not report
        // the previous frame's loop time either.
        us_setup = us_row = us_box = us_skel = us_loop = us_tail = 0;
        us_stats = 0;
        us_loot = us_poi = us_misc = us_corpse = us_publish = 0;
        players = 0;
        rows_over_1ms = 0;
        us_worst_row = 0;
    }
    inline void add_row(long long us)
    {
        us_row += us;
        if (us > us_worst_row)
            us_worst_row = us;
        if (us > 1000)
            ++rows_over_1ms;
    }

    // Called once at the end of gameworld_update. `unaccounted` is whatever is left
    // after the named phases, which is the point: if it dominates, the cost is in
    // code this probe does not name, and the zones will.
    inline void report(long long unaccounted)
    {
        static int s_reports = 0;
        const long long total = since_us(t_frame);
        if (total < kThresholdUs)
            return;
        if (s_reports >= kMaxReports)
            return;
        ++s_reports;
        const long long loop_us = us_loop;
        logger::debug("esp-slow-frame[{}/{}]: gameworld_update total={}us "
                                 "setup={}us loop={}us row={}us box={}us skel={}us tail={}us "
                                 "cacheStats={}us lootScan={}us poiScan={}us miscScan={}us corpseScan={}us "
                                 "publish={}us unaccounted={}us "
                                 "| players={} rowsOver1ms={} worstRow={}us",
                                 s_reports, kMaxReports, total, us_setup, loop_us, us_row, us_box, us_skel, us_tail,
                                 us_stats, us_loot, us_poi, us_misc, us_corpse, us_publish, unaccounted, players,
                                 rows_over_1ms, us_worst_row);
    }
};
inline slow_frame_probe g_slow_frame{};

// ===========================================================================
// Shared helpers, each of which was written out TWICE (or, for is_valid_pos,
// three times) in this file. dup_scan's SAME-FILE bucket for EspModule is
// eight pairs; these five cover six of them, and the two that are left are
// named at the bottom rather than merged.
//
// WHY A NAMED HELPER AND NOT A LAMBDA. A lambda is a fresh type at every
// definition site, so two copies of the same lambda are two unrelated closures
// that happen to agree -- which is exactly the duplication being removed, and
// the reason the copies can drift without anything noticing.
// ===========================================================================

// A world position is drawable when it is finite AND inside the world's
// plausible bounds. Three copies of this existed: two in the skeleton draw
// paths and one inline at the second to_screen. The bounds half is not
// decoration -- a bone at 1e30 projects to a screen coordinate instead of
// being dropped, and that is a visible artefact, not a slow one.
inline bool is_valid_pos(const unity::vector3& pos) {
    const auto finite = [](float v) {
        return v == v && v != std::numeric_limits<float>::infinity() &&
               v != -std::numeric_limits<float>::infinity();
    };
    return finite(pos.x) && finite(pos.y) && finite(pos.z) &&
           std::abs(pos.x) < 1e6f && std::abs(pos.y) < 1e6f && std::abs(pos.z) < 1e6f;
}

// Dropped world positions that were never world positions, counted where they ARRIVE.
//
// is_valid_pos above bounds a position to what a raid can contain (+/-1e6, finite). The
// raid-entry window is where that bound earns its keep on the REGISTRY side: measured
// 2026-11-01 from `cam-choice`, the distance between the local player and a resolved
// camera read 1.1-2.3 MILLION metres on all six raid entries of one session
// (dist_mean 1.43M-2.32M m), while every settled window read 0.5-1.9 m. That is
// transform reads returning garbage while the raid is still being built -- the same
// reads a label position comes from.
//
// The camera path already refuses those (kCamTrustRadius, 6 m), which is why the overlay
// BLANKS instead of drawing through a broken camera. A registry entry had no equivalent
// gate: a position from such a read becomes a label that projects to a plausible on-screen
// point and sits somewhere else for a frame, then snaps back when the read is good. That
// is the shape of the reported artefact, and this is the one place it enters.
//
// Counted because the bound is otherwise unobservable, and one of the two answers is
// useful: zero means the distance gates downstream were already covering this and the
// guard costs three comparisons; non-zero on load means this is where the artefact was.
inline std::atomic<unsigned long long> g_esp_pos_rejected{ 0 };
// Its own counter, deliberately: a replaced HEAD position is a repair of an entity that
// otherwise resolved, and a dropped ENTRY is an entity that had no position at all. One
// total covering both would read as "the scan lost players" when half of it is "the box's
// top edge was moved" -- the same conflation that made `fell_back` unquotable in eft_api.
inline std::atomic<unsigned long long> g_esp_head_rejected{ 0 };
inline bool is_valid_pos_counted(const unity::vector3& pos) {
    if (is_valid_pos(pos))
        return true;
    const unsigned long long n = g_esp_pos_rejected.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 3 || (n % 256) == 0)
        logger::warn(std::format("esp: dropped an implausible world position ({}, {}, {}) at collection "
                                 "-- not a place in this raid; total #{} (first 3, then every 256)",
                                 pos.x, pos.y, pos.z, n));
    return false;
}

// The head bone's index in a link list, or nullopt when the rig has no head.
// Duplicated verbatim in both skeleton draw paths.
inline std::optional<size_t> find_head_link_index(
    const std::vector<esp_bones::bone_link>& links) {
    for (size_t i = 0; i < links.size(); ++i)
        if (links[i].to.src == esp_bones::bone_src::player_bone &&
            links[i].to.name == esp_bones::pb::head)
            return i;
    return std::nullopt;
}

// Distance from the player to every entry in a registry, and the in-range flag
// that the distance gate reads. The container and corpse registries ran this
// loop twice, identical apart from which vector they walked.
template <typename Entry>
inline void update_registry_distances(std::vector<Entry>& entries, const unity::vector3& player_pos,
    const float min_dist_sq, const float max_dist_sq) {
    for (auto& entry : entries) {
        if (!entry.has_pos)
            continue;
        const float dx = player_pos.x - entry.pos3d.x;
        const float dy = player_pos.y - entry.pos3d.y;
        const float dz = player_pos.z - entry.pos3d.z;
        entry.dist_sq = dx * dx + dy * dy + dz * dz;
        entry.distance = sqrtf(entry.dist_sq);
        entry.in_range = entry.dist_sq >= min_dist_sq && entry.dist_sq <= max_dist_sq;
    }
}

// Resolve an object's world position, or false when it is not drawable. The
// container and corpse registry position updaters were byte-identical apart
// from the entry TYPE, which is what makes this a template rather than a
// second copy.
template <typename Entry>
inline bool update_registry_position(Entry& entry) {
    Il2CppObject* obj = reinterpret_cast<Il2CppObject*>(entry.obj_key);
    if (!eft_api::is_il2cpp_object_likely_valid(obj))
        return false;
    Il2CppObject* game_object = unity::component_get_game_object(obj);
    if (!game_object)
        return false;
    Il2CppObject* transform = unity::gameobject_get_transform(game_object);
    if (!transform)
        return false;
    const unity::vector3 pos = unity::transform_get_pos(transform);
    if (!is_valid_pos_counted(pos))
        return false;
    entry.pos3d = pos;
    entry.has_pos = true;
    return true;
}

// One line of a player label, measured with the font that will draw it.
//
// The label pieces (headline, weapon) are placed against each other -- the
// weapon hangs a gap under the headline -- so they must be measured the same
// way, in one place. The HUD font is optional (get_hud_font can fall back to
// nullptr), and the esp_text helpers draw through the same fallback.
float label_line_height(const std::string &text)
{
    if (text.empty())
        return 0.f;
    const float font = esp_text::esp_font_size();
    if (ImFont *hud_font = menu::get_hud_font())
        return hud_font->CalcTextSizeA(font, FLT_MAX, 0.f, text.c_str()).y;
    return ImGui::CalcTextSize(text.c_str()).y;
}

// ===========================================================================
// THE TWO PAIRS DELIBERATELY NOT MERGED, and why:
//
// EspModule.cpp:5768 == 5842 -- the player-box pass, which runs twice: once to
// draw the geometry and once to draw the label pieces beside it. The two
// copies differ only in what they do with the projected box. Left alone.
//
// EspModule.cpp:2062 == 6759 -- the corpse/loot scan distance gate. The
// heads match and the tails do not: one ends at the distance check, the other
// goes on to extract a quest-item name and push a row. Extracting the head
// would leave a helper whose only shared part is four lines of setup.
// ===========================================================================
} // namespace

EspModule::EspModule()
    : Module("ESP", Visuals, "esp_mod"), section_world_(conf(new MenuSectionValue("world_sec"))),
      extracts(conf(new CheckboxValue(true, "extracts_cb"))),
      switches(conf(new CheckboxValue(true, "switches_cb"))),
      extracts_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Extracts),
                                               "extract_color_clr"))),
      transits(conf(new CheckboxValue(true, "transits_cb"))),
      transits_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Transits),
                                               "transit_color_clr"))),
      // Group separators. The card is one flat column of ~60 registered values;
      // these mark the boundaries between the groups the values actually belong
      // to, so exfil+transit, grenade+tripwire, and keypanel read as three
      // instead of one run. They are values rather than a bespoke draw order
      // because menu.cpp draws the card as a straight walk over config_values --
      // see SeparatorValue.h. Inserted at the START of each group (not the end)
      // so the rule sits between groups and never after the last control.
      sep_world_grenade(conf(new SeparatorValue("esp_sep_world_grenade"))),
      grenade_esp(conf(new CheckboxValue(false, "grenade_esp_cb"))),
      grenade_esp_distance(conf(new FloatSliderEditableValue(200.f, 25.f, 800.f, "grenade_esp_distance_itm"))),
      grenade_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Grenade),
                                              "grenade_color_clr"))),
      grenade_show_fuse(conf(new CheckboxValue(true, "grenade_show_fuse_cb"))),
      tripwire_esp(conf(new CheckboxValue(false, "tripwire_esp_cb"))),
      tripwire_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Tripwire),
                                               "tripwire_color_clr"))),
      tripwire_danger_color(
          conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::TripwireDanger),
                                    "tripwire_danger_color_clr"))),
      sep_world_keypanel(conf(new SeparatorValue("esp_sep_world_keypanel"))),
      keypanel_esp(conf(new CheckboxValue(false, "keypanel_esp_cb"))),
      keypanel_esp_distance(conf(new FloatSliderEditableValue(80.f, 15.f, 300.f, "keypanel_esp_distance_itm"))),
      keypanel_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Keypanel),
                                               "keypanel_color_clr"))),
      sep_world_players(conf(new SeparatorValue("esp_sep_world_players"))),
      section_players_(conf(new MenuSectionValue("players_npc_sec"))),
      players(conf(new CheckboxValue(true, "players_cb"))),
      player_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Player),
                                             "player_color_clr"))),
      npc(conf(new CheckboxValue(true, "npc_cb"))),
      scav_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Scav),
                                           "scav_color_clr"))),
      boss_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Boss),
                                           "boss_color_clr"))),
      guard_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Guard),
                                            "guard_color_clr"))),
      cultist_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Cultist),
                                              "cultist_color_clr"))),
      raider_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Raider),
                                             "raider_color_clr"))),
      defector_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Defector),
                                               "defector_color_clr"))),
      civilian_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Civilian),
                                               "civilian_color_clr"))),
      infected_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Infected),
                                               "infected_color_clr"))),
      black_division_color(conf(new ColorpickerValue(
                                      color_schemes::default_color(color_schemes::Role::BlackDivision),
                                      "black_division_color_clr"))),
      btr_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Btr),
                                          "btr_color_clr"))),
      show_bot_names(conf(new CheckboxValue(true, "show_bot_names_cb"))),
      show_player_weapon(conf(new CheckboxValue(true, "show_player_weapon_cb"))),
      player_distance(conf(new FloatSliderEditableValue(1000.f, 50.f, 1500.f, "player_distance_itm"))),
      sep_players_optic(conf(new SeparatorValue("esp_sep_players_optic"))),
      section_optic_(conf(new MenuSectionValue("esp_optic_sec"))),
      esp_optic(conf(new CheckboxValue(false, "esp_optic_cb"))),
      esp_optic_s7(conf(new CheckboxValue(true, "esp_optic_s7_cb"))),
      esp_optic_periphery(
          conf(new SelectValue(1, {"optic_periphery_cull_sel", "optic_periphery_main_sel"}, "optic_periphery_sel"))),
      // ACTIVE INVESTIGATION: A/B switch for the optic root-position
      // outlier filter in module/optics_lens_pipeline.h. ON = applies,
      // which is the shipped behaviour. See EspModule.h for why it
      // exists. Registered only -- menu.cpp:732 draws every registered
      // ConfigValue on the module's own card, so there is no ->draw()
      // call to add here.
      optic_root_corrector(conf(new CheckboxValue(true, "optic_root_corrector_cb"))),
      sep_optic_overlay(conf(new SeparatorValue("esp_sep_optic_overlay"))),
      section_overlay_(conf(new MenuSectionValue("overlay_sec"))),
      player_box(conf(new CheckboxValue(false, "esp_box_cb"))),
      box_distance(conf(new FloatSliderEditableValue(1000.f, 50.f, 1500.f, "box_distance_itm"))),
      box_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Box),
                                          "box_color_clr"))),
      box_thickness(conf(new FloatSliderEditableValue(2.f, 1.f, 5.f, "box_thickness_itm"))),
      box_style(conf(new SelectValue(0, {"box_style_classic_sel", "box_style_machine_sel"}, "box_style_sel"))),
      box_visibility(conf(new CheckboxValue(false, "box_visibility_cb"))),
      box_visible_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::BoxVisible),
                                                  "box_visible_color_clr"))),
      box_occluded_color(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::BoxOccluded), "box_occluded_color_clr"))),
      player_health(conf(new CheckboxValue(false, "health_bar_cb"))),
      health_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Health),
                                             "health_high_color_clr"))),
      health_low_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::HealthLow),
                                                 "health_low_color_clr"))),
      sep_overlay_skeleton(conf(new SeparatorValue("esp_sep_overlay_skeleton"))),
      section_skeleton_(conf(new MenuSectionValue("skeleton_sec"))),
      skeleton(conf(new CheckboxValue(false, "skeleton_cb"))),
      skeleton_health_colors(conf(new CheckboxValue(false, "health_color_limbs_cb"))),
      skeleton_distance(conf(new FloatSliderEditableValue(1000.f, 50.f, 1500.f, "skeleton_distance_itm"))),
      skeleton_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Skeleton),
                                               "skeleton_color_clr"))),
      skeleton_thickness(conf(new FloatSliderEditableValue(1.7f, 0.5f, 5.f, "skeleton_thickness_itm"))),
      skeleton_head_circle(conf(new CheckboxValue(false, "skeleton_head_circle_cb"))),
      skeleton_visibility(conf(new CheckboxValue(false, "skeleton_visibility_cb"))),
      // Default 75 m is a judgement call, not a measurement -- see the note on the member.
      // It is deliberately well under skeleton_distance's 200 m default: over two full raids
      // the ESP cast 5,420,982 rays at targets 62-86 m away and 97.6% of them concluded
      // "occluded", almost always against a prop ~3 m from the camera (docs/AGENTS_TODO.md 5.7i).
      // Skipping those rays is close to behaviour-preserving because the occluded branch is
      // what they were selecting anyway.
      skeleton_vis_distance(conf(
          new FloatSliderEditableValue(1000.f, 25.f, 1500.f, "skeleton_vis_distance_itm", "skeleton_vis_distance_tip"))),
      skeleton_visible_color(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::SkeletonVisible), "skeleton_visible_color_clr"))),
      skeleton_occluded_color(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::SkeletonOccluded), "skeleton_occluded_color_clr"))),
      // "Visibility + Health Mode" decides how a limb is coloured when BOTH the
      // skeleton visibility ESP and the per-limb health colouring are on:
      // health on visible, a blend of the two, or a darkened health colour
      // for an occluded limb.
      //
      // THIS DROPDOWN WAS DEAD CODE, AND IT WAS DEAD BECAUSE OF A BUG --
      // not because the feature was retired. It is only consulted when
      // `vis_on && health_on` (EspModule.cpp:1307), and `health_on` requires
      // `skeleton_health_colors` (EspModule.cpp:1298) -- which was one of the
      // thirty-one appearance values that were hidden from this card and
      // drawn NOWHERE. With no control for it, it read false forever, so
      // `health_on` was false forever, so this branch was never taken, so
      // all three of its options were unreachable and the dropdown itself was
      // permanently greyed out by the `dis()` below.
      //
      // It is alive again because `skeleton_health_colors` is on the
      // Appearance panel now (AppearanceModule.cpp). Which means the limb
      // health colouring this gates was ALSO dead until that fix -- the
      // skeleton was drawn in the flat `skeleton_color` and never per limb.
      // Do not "simplify" this away without checking that
      // `skeleton_health_colors` still has a control.
      skeleton_vis_health_mode(conf(new SelectValue(0, {"health_on_visible_sel", "blend_sel", "dim_occluded_sel"},
                                                    "visibility_health_mode_sel"))),
      sep_skeleton_loot(conf(new SeparatorValue("esp_sep_skeleton_loot"))),
      section_loot_(conf(new MenuSectionValue("loot_sec"))), loot_esp(conf(new CheckboxValue(true, "loot_cb"))),
      loot_min_distance(conf(new FloatSliderEditableValue(0.f, 0.f, 50.f, "loot_min_distance_itm"))),
      loot_distance(conf(new FloatSliderEditableValue(1000.f, 1.f, 1500.f, "loot_max_distance_itm"))),
      loot_min_value(conf(new IntSliderEditableValue(10000, 0, 500000, "loot_min_value_itm"))),
      show_loot_prices(conf(new CheckboxValue(false, "show_loot_prices_cb"))),
      loot_price_gradient(conf(new CheckboxValue(false, "loot_price_gradient_cb"))),
      loot_high_value_max_range(conf(new CheckboxValue(false, "loot_high_value_max_range_cb"))),
      loot_gradient_cheap(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootPriceCheap), "gradient_cheap_color_clr"))),
      loot_gradient_expensive(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootPriceExpensive), "gradient_expensive_color_clr"))),
      loot_gradient_above_max(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootPriceAboveMax), "gradient_above_max_color_clr"))),
      loot_gradient_max(conf(new IntSliderEditableValue(10000, 0, 1000000, "gradient_max_value_itm"))),
      // The price the labels show. Index 0 is the trader price, which is the
      // default: a price on a loot label is a question about what the item
      // is worth to the player, and the flea low price answers a different
      // one. The order matches price_table::source.
      loot_price_source(conf(new SelectValue(0,
                                             {
                                                 "price_src_trader_sel",
                                                 "price_src_flea_low_sel",
                                                 "price_src_flea_avg_sel",
                                                 "price_src_best_sel",
                                             },
                                             "loot_price_source_sel"))),
      // The six bands. The bounds are 5k, 15k, 50k, 150k and 500k roubles,
      // and they are MEASURED rather than guessed: on the 4,898 items that
      // have a trader price (2026-10-20), the first set that was asked for
      // -- 25k, 50k, 100k, 300k, 1M -- put 79% of every priced item in the
      // cheapest band and exactly ONE item above a million, because a
      // trader's price is a fraction of the flea's. These put 52 / 18 / 19 /
      // 7 / 1 / 0. The flea-price bands are the other way round, which is
      // why the bounds are the user's to change and the source is the
      // dropdown's.
      //
      // The colours run from a cold grey at the cheap end to a hot orange at
      // the expensive end, so the card reads left to right as "cheap" to
      // "rich" before the user has touched anything.
      // How a price is turned into a colour: a smooth gradient between two
      // colours, or the six bands below. One dropdown, because the two are
      // mutually exclusive and two checkboxes cannot say which one the user
      // just turned on.
      loot_price_mode(conf(new SelectValue(0,
                                            {
                                                "price_mode_gradient_sel",
                                                "price_mode_bands_sel",
                                            },
                                            "loot_price_mode_sel"))),
      loot_bracket_color_1(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootBand1), "loot_bracket_1_color_clr"))),
      loot_bracket_color_2(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootBand2), "loot_bracket_2_color_clr"))),
      loot_bracket_color_3(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootBand3), "loot_bracket_3_color_clr"))),
      loot_bracket_color_4(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootBand4), "loot_bracket_4_color_clr"))),
      loot_bracket_color_5(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootBand5), "loot_bracket_5_color_clr"))),
      loot_bracket_color_6(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootBand6), "loot_bracket_6_color_clr"))),
      loot_bracket_max_1(conf(new IntTextboxValue(5000, "loot_bracket_1_max_itm"))),
      loot_bracket_max_2(conf(new IntTextboxValue(15000, "loot_bracket_2_max_itm"))),
      loot_bracket_max_3(conf(new IntTextboxValue(50000, "loot_bracket_3_max_itm"))),
      loot_bracket_max_4(conf(new IntTextboxValue(150000, "loot_bracket_4_max_itm"))),
      loot_bracket_max_5(conf(new IntTextboxValue(500000, "loot_bracket_5_max_itm"))),
      loot_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Loot),
                                           "loot_color_clr"))),
      loot_hideout_color(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootHideout), "loot_hideout_color_clr"))),
      loot_wishlist_color(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootWishlist), "loot_wishlist_color_clr"))),
      loot_sidequest_color(conf(new ColorpickerValue(
          color_schemes::default_color(color_schemes::Role::LootSidequest), "loot_sidequest_color_clr"))),
      section_loot_item_filter_(conf(new MenuSectionValue("loot_item_filter_sec"))),
      sep_loot_item_filter(conf(new SeparatorValue("esp_sep_loot_item_filter"))),
      loot_selected_items_only(conf(new CheckboxValue(false, "loot_selected_items_only_cb"))),
      loot_selected_item(conf(new ItemSearchValue("loot_item_search_txt", nullptr, /*hide_quest_items=*/true, /*multi=*/true))),
      // THE SIDEQUEST PICKER: the player's own quests that name items, by
      // name.
      //
      // It is a VIEW of the SHARED selection, so the Loot Teleporter card's
      // picker and this one are the same quest -- the player picks it once and
      // both features follow. Two independent pickers were rejected: the
      // teleporter's button would have moved nothing while this card showed a
      // perfectly good quest, and a control that is inert for a reason nobody
      // can see is the failure this project keeps paying for.
      loot_sidequest(conf(new SidequestSelectValue("loot_sidequest_sel"))),
      // THE SWITCH BESIDE THE PICKER, default ON. "There's no checkbox to
      // enable magenta labels" -- every other loot feature owns a control and
      // this one owned none, so its on-state was invisible and its off-state
      // did not exist. It gates the whole ESP-side treatment (the colour, the
      // label bypasses, the filter axis); the teleporter's filter 7 does not
      // read it, because a teleport button is its own switch.
      loot_sidequest_labels(conf(new CheckboxValue(true, "loot_sidequest_labels_cb"))),
      section_loot_category_filter_(conf(new MenuSectionValue("loot_category_filter_sec"))),
      loot_category_filter(conf(new SelectValue(0,
                                                {
                                                    "loot_category_all_sel",
                                                    "loot_category_valuables_sel",
                                                    "loot_category_barter_sel",
                                                    "loot_category_medical_sel",
                                                    "loot_category_food_sel",
                                                    "loot_category_ammo_sel",
                                                    "loot_category_weapons_sel",
                                                    "loot_category_armor_sel",
                                                    "loot_category_keys_sel",
                                                },
                                                "loot_category_sel"))),
      loot_category_filter_enabled(conf(new CheckboxValue(false, "loot_category_filter_enabled_cb"))),
      loot_handbook_category(conf(new HandbookCategorySelectValue("loot_handbook_category_sel"))),
      loot_wl_filter(conf(new SelectValue(0,
                                          {
                                              "loot_wl_all_sel",
                                              "loot_wl_quests_sel",
                                              "loot_wl_hideout_sel",
                                              "loot_wl_trading_sel",
                                              "loot_wl_equipment_sel",
                                              "loot_wl_other_sel",
                                          },
                                          "loot_wl_filter_sel"))),
      loot_wishlist_filter_enabled(conf(new CheckboxValue(false, "loot_wishlist_filter_enabled_cb"))),
      show_provisions(conf(new CheckboxValue(true, "show_food_water_cb"))),
      corpse_show_loot(conf(new CheckboxValue(false, "show_corpse_loot_cb"))),
      sep_loot_containers(conf(new SeparatorValue("esp_sep_loot_containers"))),
      section_containers_(conf(new MenuSectionValue("containers_sec"))),
      container_esp(conf(new CheckboxValue(false, "containers_laggy_cb"))),
      container_show_loot(conf(new CheckboxValue(false, "show_container_loot_cb"))),
      container_show_value(conf(new CheckboxValue(false, "show_container_prices_cb"))),
      container_distance(conf(new FloatSliderEditableValue(1000.f, 1.f, 1500.f, "container_distance_itm"))),
      container_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::Container),
                                                "container_color_clr"))),
      sep_containers_quest(conf(new SeparatorValue("esp_sep_containers_quest"))),
      section_quest_(conf(new MenuSectionValue("quest_sec"))),
      quest_items(conf(new CheckboxValue(false, "quest_items_cb"))),
      quest_item_distance(conf(new FloatSliderEditableValue(1000.f, 1.f, 1500.f, "quest_item_distance_itm"))),
      quest_item_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::QuestItem),
                                                 "quest_item_color_clr"))),
      quest_esp_enabled(conf(new CheckboxValue(true, "quest_esp_cb"))),
      quest_esp_descriptions(conf(new CheckboxValue(true, "quest_descriptions_cb"))),
      quest_esp_distance(conf(new FloatSliderEditableValue(1000.f, 50.f, 2000.f, "quest_esp_dist_itm"))),
      quest_visit_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::QuestVisit),
                                                  "quest_visit_color_clr"))),
      quest_find_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::QuestFind),
                                                 "quest_find_color_clr"))),
      quest_place_color(conf(new ColorpickerValue(color_schemes::default_color(color_schemes::Role::QuestPlace),
                                                  "quest_place_color_clr")))
{
    // show_loot_prices->set_hidden_in_owner_menu(true);
    // loot_min_value->set_hidden_in_owner_menu(true);

    // The handbook reveal switch, handed to the hook.
    //
    // THE HANDBOOK REVEAL SWITCH IS NOT HERE. It lives on the Raid Dashboard card,
    // which is where the mod's own state belongs, and the dashboard installs the
    // hook's query -- the hook must not know about this module, and the switch is
    // no longer this module's.
}

ImVec4 EspModule::lerp_color(const ImVec4 &a, const ImVec4 &b, const float t)
{
    const float clamped = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
    return {a.x + (b.x - a.x) * clamped, a.y + (b.y - a.y) * clamped, a.z + (b.z - a.z) * clamped,
            a.w + (b.w - a.w) * clamped};
}

item_categories::wishlist_mask EspModule::wishlist_mask() const
{
    // loot_wl_filter SelectValue indices:
    //   0 = All (admit all groups)
    //   1 = Quests   -> wishlist_group::quests (0)
    //   2 = Hideout  -> wishlist_group::hideout (1)
    //   3 = Trading  -> wishlist_group::trading (2)
    //   4 = Equipment-> wishlist_group::equipment (3)
    //   5 = Other    -> wishlist_group::other (4)
    const auto idx = loot_wl_filter->get_value();
    if (idx == 0) return 0;
    return item_categories::group_bit(static_cast<item_categories::wishlist_group>(idx - 1));
}

bool EspModule::any_loot_category_filter() const
{
    // Each axis is gated by its own toggle now, so "is a filter active" asks the
    // toggles, not the dropdowns. A dropdown set to something other than All with its
    // toggle off is an inactive restriction, and treating it as active would keep
    // hiding items the user has switched off.
    //
    // THE HANDBOOK AXIS IS IN HERE, and it was not, which is why the card's
    // handbook-category dropdown did nothing: the container list only consults
    // the predicate when this says a filter is active, and with the class and
    // wishlist toggles off this said "no filter", so the selected category was
    // never asked about. The loose scan was never gated this way, so the world
    // filtered and the loot window did not -- which reads as "the dropdown does
    // not work" from either side.
    //
    // The handbook axis has no toggle of its own: an EMPTY selection is what the
    // control holds until the handbook is reached, and empty means "no
    // restriction" (see loot_category_allowed), so it gates itself.
    return loot_category_filter_enabled->get_value()
        || loot_wishlist_filter_enabled->get_value()
        || !loot_handbook_category->get_selected_id().empty();
}

// Only one loot-filter axis may be active at a time. This is the single place that
// decides it, and it is called from the draw path so the decision is applied before
// either predicate can read a value -- leaving both checkboxes live and hoping the
// predicates disagree would make "exclusive" advisory rather than enforced.
bool EspModule::enforce_loot_filter_exclusivity()
{
    const bool cat = loot_category_filter_enabled->get_value();
    const bool wl = loot_wishlist_filter_enabled->get_value();
    if (cat == wl)
        return false; // both off, or (defensively) both on
    if (cat && wl)
    {
        // Unreachable while the UI only ever turns one on, but a stale config file can
        // carry both. Drop the wishlist one: the category axis is the broader
        // question and its dropdown is the one with more granularity.
        loot_wishlist_filter_enabled->set_value(false);
        return true;
    }
    return false;
}

bool EspModule::loot_category_allowed(const item_categories::kind cat,
                                      const item_categories::wishlist_group group) const
{
    // The wishlist axis, gated on its own toggle. With the toggle off this returns
    // true unconditionally so it cannot hide anything.
    //
    // The comment that used to live here claimed gating on any_loot_category_filter()
    // would hide every non-wishlist item the moment the category dropdown was set;
    // that was true of the OLD shape, where both axes were applied together. It is not
    // true of this one, where each axis is decided alone.
    //
    // THE DROPDOWN'S "All" IS A RESTRICTION, NOT A PASS-THROUGH. It used to return
    // true the moment the index was 0, which made "Wishlist Only" + All groups show
    // EVERY item -- the toggle narrowed nothing. All groups means "any wishlist
    // group admits the item" (see wishlist_allows: mask 0 = every group), and the
    // wishlist-membership test below still runs: an item in no group (kind::other)
    // is refused.
    if (!loot_wishlist_filter_enabled->get_value())
        return true;
    if (cat == item_categories::kind::hideout || cat == item_categories::kind::wishlist)
        return item_categories::wishlist_allows(group, wishlist_mask());
    return false;
}

const char *EspModule::wishlist_badge(const item_categories::wishlist_group group) const
{
    if (group == item_categories::wishlist_group::none)
        return "";
    // The filter has already said it -- but only when it actually narrowed anything, which
    // is "on AND a specific group". See the declaration for why All Groups is excluded:
    // it is the one case where the badge is the only signal left on screen.
    if (loot_wishlist_filter_enabled->get_value() && loot_wl_filter->get_value() != 0)
        return "";
    return item_categories::wishlist_group_badge(group);
}

// database_name_for_template is gone.
//
// It existed only to recover an item's display name when the caller passed an empty
// one, so that the category switch had something to substring-match. The switch is
// gone, so there is nothing to match. game_items::name_by_id is still there for the
// callers that genuinely want a name (labels, pricing, the item-search dropdown);
// this was a wrapper around it that had exactly one caller, and that caller is the
// branch above.

bool EspModule::sidequest_wants(const std::string &template_id) const
{
    if (!eft_api::is_active_quest_item_id(template_id)) return false;
    return sidequest_selection::wants(sidequest_selection::item_ids(), template_id);
}

bool EspModule::loot_ui_filter_allowed(const std::string &template_id, const std::string &name) const
{
    (void)name; // no longer read: the category comes from the item's class, not its name

    if (loot_selected_items_only->get_value())
    {
        // Multi-select: "Enable Individual Loot ESP" now admits every id the
        // query matched, not just the one the user clicked. It used to require a
        // pick, which meant a query with several results labelled only one.
        if (loot_selected_item->is_multi())
        {
            // Held by value-const-ref, which EXTENDS the temporary's lifetime
            // for the block -- this must not be a reference into the search
            // box, whose member is swapped on the render thread while this
            // runs on the game thread. See get_matched_ids().
            const auto matched = loot_selected_item->get_matched_ids();
            if (!matched || matched->empty() || matched->find(template_id) == matched->end())
                return false;
        }
        else
        {
            const std::string& selected = loot_selected_item->get_selected_id();
            if (selected.empty() || template_id != selected)
                return false;
        }
    }

    // THE SIDEQUEST AXIS, and it is HERE, in the one predicate that every loot
    // row goes through.
    //
    // THAT IS THE ANSWER TO "will it work for the containers' contents too":
    // the world rows, the CONTAINER dig and the CORPSE dig all call this
    // function, so an axis added here covers all three at once. The dig was
    // never a separate filter -- it was always this predicate applied to a
    // row built from a container's inventory.
    //
    // The set is the SHARED selection's, so the ESP and the teleporter act on
    // the same quest: the player picks it once and both features follow.
    //
    // Gated on the treatment's switch, and for the same reason the bypasses
    // below are: with the switch off a picked quest must change nothing, and
    // a filter that kept running while its own bypasses had stopped would
    // concentrate the ESP on quest items it then refused to label.
    //
    // NO SELECTION ADMITS EVERYTHING, which is this predicate's convention and
    // the opposite of the teleporter's. A filter that hides everything looks
    // like a broken ESP, and the "no sidequest picked" summary line says the
    // state out loud.
    if (loot_sidequest_labels->get_value())
    {
        const auto ids = sidequest_selection::item_ids();
        if (sidequest_selection::has_selection(ids)
            && !sidequest_selection::wants(ids, template_id))
            return false;
    }

    // The category axis, gated on its own toggle. With the toggle off there is no
    // category restriction at all, so everything is allowed.
    //
    // The category is the ItemTemplate's concrete CLASS, resolved once at db build
    // time into entry::loot_kind (item_categories::loot_from_ancestry), not a
    // substring test against the display name.
    //
    // This replaces ~40 lines of English needle lists that had five provable
    // defects: Valuables was a strict subset of Barter; Barter had no positive
    // requirement, so Bolts, Duct tape and Car Battery all passed it; Ammo could
    // not see a calibre because none of its six needles contained a digit while EFT
    // ammo is named "7.62x51 M80"; buckets overlapped ("SURV-12 Sniper Rifle" was
    // both Medical and Weapons); and the needles were English against a name the
    // game localizes, so on a non-English client the whole feature silently matched
    // almost nothing. The class name is never localized.
    //
    // LootTeleportModule had already been moved onto this in the same way; see
    // item_categories::loot_category_allows, which is now the single implementation
    // and holds the "unknown allows" policy both copies must agree on.
    if (loot_category_filter_enabled->get_value()
        && !item_categories::loot_category_allows(game_items::loot_kind_by_id(template_id),
                                                  loot_category_filter->get_value()))
        return false;

    // THE HANDBOOK AXIS, which COMPOSES with the category axis rather than
    // competing with it: the two are different dimensions of the same item (what
    // class it is, versus which handbook shelf it sits on), so "Hideout wishlist AND
    // Instruments" is a meaningful question and the intersection is the answer.
    //
    // An empty selection -- which is what the control holds until the handbook is
    // reached -- admits everything, so the feature cannot hide loot by being
    // absent.
    return eft_api::handbook_category_allows(template_id,
        loot_handbook_category->get_selected_id());
}

ImVec4 EspModule::color_for_loot_category(const item_categories::kind cat) const
{
    switch (cat)
    {
    case item_categories::kind::hideout:
        return loot_hideout_color->get_value();
    case item_categories::kind::wishlist:
        return loot_wishlist_color->get_value();
    default:
        return loot_color->get_value();
    }
}

void EspModule::ensure_wishlist_sets(Il2CppObject *profile, const bool force)
{
    // THE `if (!any_loot_category_filter()) return;` THAT USED TO BE HERE IS GONE,
    // and it was an inversion rather than a tuning problem.
    //
    // classify_group() answers `none` when the set is not `ready` (item_categories.h:317),
    // so every `wl` on every loot row was `none` -- no badge anywhere -- unless a loot
    // FILTER checkbox happened to be on. But the badge is defined to appear when the
    // filter is OFF and to disappear when a SPECIFIC wishlist group is selected. So the
    // only state in which a badge could render at all was the one state the rule says
    // must not show one. The feature was not "not working"; it was unreachable in the
    // exact configuration it was written for.
    //
    // MEASURED, same log, same session, 2026-10-19:
    //   Loot Teleporter containers [filter 5/wishlist]: 23 moved / 169 matched / 564 boxes
    // That card works. LootTeleportModule::ensure_wishlist_sets has no such gate, and
    // that is the whole difference between the two cards -- it had been sitting here
    // looking like a reasonable optimisation.
    //
    // The cost is one dictionary walk per raid, already paid by the other module, and the
    // raid-stamp and `ready` checks below mean it happens once and then returns.
    //
    // What it buys back is not only the badge: the loot CATEGORY COLOURING at the draw
    // site keys on the same `cat`, so wishlist and hideout loot were not being tinted
    // either -- same cause, and indistinguishable from a colour setting the user had not
    // found yet.
    //
    // Raid generation first. A new raid is a new Profile, so a wishlist built
    // against the previous one is stale, and nothing else invalidates it: the
    // sets are `ready` and every gate below would skip the rebuild. clear_runtime_cache()
    // also clears them on raid transitions, but only when reset_raid_context() runs --
    // which is driven by the game world pointer, not by raid start, so a session that
    // reuses one (menu -> raid -> menu is fine, a transit is not the only no-change
    // case) kept the previous raid's groups. Keyed on the raid-start stamp rather
    // than a bool so a raid that never calls the hook cannot clear a good set.
    const long long raid_ms = eft_api::exfil_raid_started_ms().load(std::memory_order_relaxed);
    if (raid_ms != wishlist_sets_raid_ms_)
    {
        wishlist_sets_ = {};
        wishlist_sets_raid_ms_ = raid_ms;
    }
    if (wishlist_sets_.ready && !force)
        return;
    eft_api::refresh_wishlist_filter_sets(profile, wishlist_sets_);
    // Route hideout upgrade requirements into the hideout wishlist group, so
    // "Teleport Wishlist" (filter 5, hideout group) picks them up even when the
    // game's own Profile.WishlistManager does not list them.
    //
    // REFRESHED HERE, not just consumed. Until 2026-10-19 this read a set that only
    // the hideout CARD wrote, on the hideout card's clock -- which does not run once
    // the player leaves the hideout -- so the hideout half of filter 5 was empty for
    // the whole of every raid. The requirements do not change because a raid started;
    // only this reader's willingness to re-read did. Same call as LootTeleportModule's.
    production_panel_probe::refresh_hideout_required_item_ids(
        eft_api::g_hideout_required_item_ids, /*force=*/false, /*precollected=*/nullptr,
        &eft_api::g_hideout_required_item_counts);
    for (const auto& id : eft_api::g_hideout_required_item_ids)
        wishlist_sets_.add(id, item_categories::wishlist_group::hideout);
    // THE GROUP AND THE COUNTS, and whether they agree.
    //
    // An item that carries the [hideout] badge but no [need N] is an id in the
    // group with no count -- and the count map only holds the requirements whose
    // count is non-zero, so a requirement that reads zero is in the group,
    // untagged and uncapped. The number says how many.
    {
        size_t without_count = 0;
        for (const auto& id : eft_api::g_hideout_required_item_ids) {
            if (eft_api::g_hideout_required_item_counts.find(id)
                == eft_api::g_hideout_required_item_counts.end())
                ++without_count;
        }
        if (without_count > 0) {
            logger::warn("hideout wishlist: " + std::to_string(without_count)
                + " of " + std::to_string(eft_api::g_hideout_required_item_ids.size())
                + " requirement(s) have NO count -- they are in the hideout group with no"
                  " [need N] and no cap");
        }
    }
    wishlist_sets_refresh_ms_ = GetTickCount64();
}

item_categories::kind EspModule::classify_template(const std::string &template_id) const
{
    return item_categories::classify_id(template_id, wishlist_sets_);
}

void EspModule::refresh_price_bracket_table()
{
    // Once per frame, not once per label. The bounds are read in the order
    // the user typed them and then SORTED, so tier 1 is always the cheapest
    // band however the numbers were entered -- see
    // price_table::sort_thresholds for why that is the difference between
    // "what the user meant" and "what the user typed first".
    bracket_table_.thresholds[0] = loot_bracket_max_1->get_value();
    bracket_table_.thresholds[1] = loot_bracket_max_2->get_value();
    bracket_table_.thresholds[2] = loot_bracket_max_3->get_value();
    bracket_table_.thresholds[3] = loot_bracket_max_4->get_value();
    bracket_table_.thresholds[4] = loot_bracket_max_5->get_value();
    price_table::sort_thresholds(bracket_table_.thresholds);

    bracket_table_.colors[0] = loot_bracket_color_1->get_value();
    bracket_table_.colors[1] = loot_bracket_color_2->get_value();
    bracket_table_.colors[2] = loot_bracket_color_3->get_value();
    bracket_table_.colors[3] = loot_bracket_color_4->get_value();
    bracket_table_.colors[4] = loot_bracket_color_5->get_value();
    bracket_table_.colors[5] = loot_bracket_color_6->get_value();
}

price_table::source EspModule::current_price_source() const
{
    // The SelectValue's index IS the enum's value (see price_table.h), so
    // this is a cast with a range check rather than a mapping that could
    // drift from the option list.
    const int index = loot_price_source ? loot_price_source->get_value() : 0;
    switch (index)
    {
    case 1: return price_table::source::flea_low;
    case 2: return price_table::source::flea_avg;
    case 3: return price_table::source::best;
    case 0:
    default: return price_table::source::trader;
    }
}

bool EspModule::price_bands_mode() const
{
    return loot_price_mode && loot_price_mode->get_value() == 1;
}

ImVec4 EspModule::color_for_loot_price(const int price, const bool is_quest, const bool is_provision) const
{
    // The six bands. They are checked FIRST, because a user who turned the
    // bands on and left the gradient on would otherwise be looking at the
    // gradient and wondering why the bands they painted do nothing.
    if (loot_price_gradient->get_value() && price_bands_mode())
    {
        const int tier = price_table::tier_for_price(price, bracket_table_.thresholds);
        // UNKNOWN PRICE IS NOT A TIER. A price of zero means nobody prices
        // this item -- 582 of the 5,480 items have no trader price at all --
        // and painting it as the cheapest band would tell the player their
        // unpriceable loot is cheap. It gets the ordinary loot colour, the
        // same one a label gets with every price feature off.
        if (tier < 0) return loot_color->get_value();
        return bracket_table_.colors[tier];
    }

    if (!loot_price_gradient->get_value())
        return loot_color->get_value();

    const ImVec4 cheap = loot_gradient_cheap->get_value();
    const ImVec4 expensive = loot_gradient_expensive->get_value();
    const ImVec4 above_max = loot_gradient_above_max->get_value();

    if (price <= 0)
        return cheap;

    const int max_val = loot_gradient_max->get_value();
    if (max_val <= 0 || price >= max_val)
        return above_max;

    const float t = static_cast<float>(price) / static_cast<float>(max_val);
    return lerp_color(cheap, expensive, t);
}

ImVec4 EspModule::get_npc_color(const eft_api::npc_kind kind) const
{
    switch (kind)
    {
    case eft_api::npc_kind::boss:
        return boss_color->get_value();
    case eft_api::npc_kind::guard:
        return guard_color->get_value();
    case eft_api::npc_kind::cultist:
        return cultist_color->get_value();
    case eft_api::npc_kind::raider:
        return raider_color->get_value();
    case eft_api::npc_kind::rogue:
        // Rogues get their own role label and teleport filter, but share the
        // Raider colour until a distinct picker earns its own config key.
        return raider_color->get_value();
    case eft_api::npc_kind::defector:
        return defector_color->get_value();
    case eft_api::npc_kind::civilian:
        return civilian_color->get_value();
    case eft_api::npc_kind::infected:
        return infected_color->get_value();
    case eft_api::npc_kind::black_division:
        return black_division_color->get_value();
    case eft_api::npc_kind::btr:
        return btr_color->get_value();
    case eft_api::npc_kind::scav:
    default:
        return scav_color->get_value();
    }
}

void EspModule::draw_corner_box(ImDrawList *draw_list, const ImVec2 &pos, const ImVec2 &size, const ImU32 color,
                                const float thickness, const float corner_len, const bool drawn_scoped)
{
    const float x = pos.x;
    const float y = pos.y;
    const float w = size.x;
    const float h = size.y;

    // Clip each corner line against the real lens opening so a MAGNIFIED box crossing
    // the boundary is cut at the glass.
    //
    // `drawn_scoped` is what makes this correct rather than merely present
    // (2026-09-27, "drift away multiplied by lens" in main-camera mode). A box that
    // was already drawn through the MAIN camera lies outside the glass by
    // construction, so clipping it to the mask would erase it -- the failure was not
    // a missing clip but a clip applied to geometry that was not magnified.
    const bool optic_pass = game_state::esp_optic_proj && drawn_scoped;
    auto add_line = [&](const ImVec2 &a, const ImVec2 &b) {
        ImVec2 pa = a, pb = b;
        float t0 = 0.f, t1 = 1.f;
        if (optic_pass && eft_api::optic_lens_segment_interval({a.x, a.y, 0.f}, {b.x, b.y, 0.f}, t0, t1))
        {
            if (t1 <= t0)
                return;
            pa = {a.x + (b.x - a.x) * t0, a.y + (b.y - a.y) * t0};
            pb = {a.x + (b.x - a.x) * t1, a.y + (b.y - a.y) * t1};
        }
        draw_list->AddLine(pa, pb, color, thickness);
    };

    add_line({x, y}, {x + corner_len, y});
    add_line({x, y}, {x, y + corner_len});
    add_line({x + w - corner_len, y}, {x + w, y});
    add_line({x + w, y}, {x + w, y + corner_len});
    add_line({x, y + h - corner_len}, {x, y + h});
    add_line({x, y + h}, {x + corner_len, y + h});
    add_line({x + w - corner_len, y + h}, {x + w, y + h});
    add_line({x + w, y + h - corner_len}, {x + w, y + h});
}

void EspModule::draw_machine_focus_frame(ImDrawList *draw_list, const ImVec2 &pos, const ImVec2 &size,
                                         const ImU32 color, const float thickness, const bool drawn_scoped)
{
    // "The Machine" focus frame (Person of Interest). Geometry measured off
    // interface-references/the-machine/gui/machine/<type>_focus.tif (1000x1000):
    //   - border dashes: 18/1000 thick, 44 long, 41 apart, SQUARE ends
    //   - corner brackets: 34 thick (1.9x a dash), 78 arms, rounded OUTER elbow
    //   - mid-edge tick: 28 x 61, perpendicular to the edge, anchored on the
    //     dash's outer boundary and pointing INWARD, replacing the middle dash
    // The reference frame is stretched to the face rect, so lengths are
    // fractions of the box side, floored so small targets keep a visible frame.
    const float x = pos.x;
    const float y = pos.y;
    const float w = size.x;
    const float h = size.y;
    if (w < 12.f || h < 12.f)
        return;

    const float sf = menu::get_scale_factor();
    const float t = (std::max)(thickness, 1.5f);
    const float bracket_t = t * 1.9f; // reference: 34 / 18
    const float bracket_len = (std::min)((std::min)(w, h) * 0.083f, 16.f * sf);
    const float dash_len = (std::max)(bracket_len * 0.56f, 2.f * sf);
    const float gap = (std::max)(bracket_len * 0.52f, 2.f * sf);

    // Same lens clip the corner box applies: a magnified frame crossing the scope
    // opening is cut at the glass. `drawn_scoped` has the same meaning as there --
    // geometry already drawn through the main camera must not be re-clipped.
    const bool optic_pass = game_state::esp_optic_proj && drawn_scoped;
    auto clip_segment = [&](const ImVec2 &a, const ImVec2 &b, ImVec2 &pa, ImVec2 &pb) {
        pa = a;
        pb = b;
        if (!optic_pass)
            return true;
        float t0 = 0.f, t1 = 1.f;
        if (!eft_api::optic_lens_segment_interval({a.x, a.y, 0.f}, {b.x, b.y, 0.f}, t0, t1) || t1 <= t0)
            return false;
        pa = {a.x + (b.x - a.x) * t0, a.y + (b.y - a.y) * t0};
        pb = {a.x + (b.x - a.x) * t1, a.y + (b.y - a.y) * t1};
        return true;
    };

    // Square-ended stroke. The reference border and ticks are plain rectangles;
    // a rounded cap belongs only to the corner elbows.
    auto add_bar = [&](const ImVec2 &a, const ImVec2 &b, const float thick) {
        ImVec2 pa, pb;
        if (!clip_segment(a, b, pa, pb))
            return;
        const float r = thick * 0.5f;
        if (pa.x == pb.x)
            draw_list->AddRectFilled({pa.x - r, (std::min)(pa.y, pb.y)},
                                     {pa.x + r, (std::max)(pa.y, pb.y)}, color);
        else
            draw_list->AddRectFilled({(std::min)(pa.x, pb.x), pa.y - r},
                                     {(std::max)(pa.x, pb.x), pa.y + r}, color);
    };

    // Dashes along one edge (from/to ordered along it). The dash nearest the
    // edge's midpoint is replaced by the perpendicular tick, as in the reference;
    // `inward` points away from the frame interior.
    auto dash_edge = [&](const ImVec2 &from, const ImVec2 &to, const ImVec2 &inward) {
        const float dx = to.x - from.x;
        const float dy = to.y - from.y;
        const float len = sqrtf(dx * dx + dy * dy);
        const float mid_s = len * 0.5f;
        if (len >= dash_len)
        {
            const ImVec2 dir = {dx / len, dy / len};
            const int n = (std::max)(1, static_cast<int>((len + gap) / (dash_len + gap)));
            const float row = n * dash_len + static_cast<float>(n - 1) * gap;
            const float s0 = (len - row) * 0.5f;

            int skip = 0;
            float skip_d = 1e30f;
            for (int i = 0; i < n; ++i)
            {
                const float s = s0 + static_cast<float>(i) * (dash_len + gap);
                const float d = fabsf(s + dash_len * 0.5f - mid_s);
                if (d < skip_d)
                {
                    skip_d = d;
                    skip = i;
                }
            }
            for (int i = 0; i < n; ++i)
            {
                if (i == skip)
                    continue;
                const float s = s0 + static_cast<float>(i) * (dash_len + gap);
                add_bar({from.x + dir.x * s, from.y + dir.y * s},
                        {from.x + dir.x * (s + dash_len), from.y + dir.y * (s + dash_len)}, t);
            }
        }

        // The tick: a block perpendicular to the edge, sharing the dash's OUTER
        // boundary and pointing inward.
        const ImVec2 mid = {(from.x + to.x) * 0.5f, (from.y + to.y) * 0.5f};
        const ImVec2 outer = {mid.x - inward.x * (t * 0.5f), mid.y - inward.y * (t * 0.5f)};
        const float tick_len = (std::max)(t * 3.4f, 4.f * sf);
        add_bar(outer, {outer.x + inward.x * tick_len, outer.y + inward.y * tick_len}, t * 1.55f);
    };

    // Corner brackets: two square-ended arms plus a round join at the outer
    // elbow. The reference's corner radius is half the bracket thickness, which
    // two bars alone cannot produce.
    auto add_corner = [&](const ImVec2 &c, const float sx, const float sy) {
        add_bar(c, {c.x + sx * bracket_len, c.y}, bracket_t);
        add_bar(c, {c.x, c.y + sy * bracket_len}, bracket_t);
        if (!optic_pass)
            draw_list->AddCircleFilled(c, bracket_t * 0.5f, color);
    };

    add_corner({x, y}, 1.f, 1.f);
    add_corner({x + w, y}, -1.f, 1.f);
    add_corner({x, y + h}, 1.f, -1.f);
    add_corner({x + w, y + h}, -1.f, -1.f);

    dash_edge({x + bracket_len, y}, {x + w - bracket_len, y}, {0.f, 1.f});
    dash_edge({x, y + bracket_len}, {x, y + h - bracket_len}, {1.f, 0.f});
    dash_edge({x + w, y + bracket_len}, {x + w, y + h - bracket_len}, {-1.f, 0.f});
    dash_edge({x + bracket_len, y + h}, {x + w - bracket_len, y + h}, {0.f, -1.f});
}

void EspModule::draw_player_health_bar(ImDrawList *draw_list, const ImVec2 &box_pos, const ImVec2 &box_size,
                                       const EspModule::player &entry) const
{
    if (entry.health_max <= 0.01f)
        return;

    const float sf = menu::get_scale_factor();
    const float bar_w = 4.f * sf;
    const float bar_x = box_pos.x - 6.f * sf;
    const float bar_top = box_pos.y;
    const float bar_bottom = box_pos.y + box_size.y;

    draw_list->AddRectFilled({bar_x, bar_top}, {bar_x + bar_w, bar_bottom}, IM_COL32(0, 0, 0, 180));

    float ratio = 1.f;
    if (!entry.is_alive)
        ratio = 0.f;
    else
        ratio = (std::max)(0.f, (std::min)(1.f, entry.health_current / entry.health_max));

    const float filled_h = box_size.y * ratio;
    const ImVec4 col = ratio < 0.5f ? health_low_color->get_value() : health_color->get_value();
    draw_list->AddRectFilled({bar_x, bar_bottom - filled_h}, {bar_x + bar_w, bar_bottom}, ImGui::GetColorU32(col));

    // The number beside the bar, sharing its colour so the two cannot read as
    // two different readings. Right-aligned to the bar's left edge -- the text
    // grows AWAY from the box, never over it.
    if (entry.hp_pct < 0.f)
        return;

    const float font = esp_text::esp_font_size();
    ImFont *hud_font = menu::get_hud_font();
    const std::string text = std::format("{:.0f}%", entry.hp_pct);
    const ImVec2 size = esp_text::text_size(hud_font, font, text);
    esp_text::draw_simple(draw_list, hud_font, font,
                          {bar_x - 3.f * sf - size.x * 0.5f, (bar_top + bar_bottom) * 0.5f}, col, text, entry.distance,
                          esp_text::draw_layer::combat);
}

EspModule::label_block EspModule::build_player_headline_block(const EspModule::player &entry,
                                                              const ImVec4 &color) const
{
    // "<dist> <role> <name>", one line, above the box.
    //
    // The nickname is empty for an AI when the bot-names toggle is off -- the
    // toggle still decides whether a bot's NAME is shown -- and it is never
    // empty for a PMC, whose nickname the label has always carried.
    std::string first;
    if (!entry.dist_utf8.empty()) first = entry.dist_utf8;
    if (!entry.role_utf8.empty()) {
        if (!first.empty()) first += " ";
        first += entry.role_utf8;
    }
    if (!entry.nickname_utf8.empty()) {
        if (!first.empty()) first += " ";
        first += entry.nickname_utf8;
    }

    label_block block{};
    if (first.empty()) return block;

    label_block::line line;
    line.text = std::move(first);
    line.color = color;
    line.height = label_line_height(line.text);
    block.height = line.height;
    block.lines.push_back(std::move(line));
    return block;
}

EspModule::label_block EspModule::build_player_weapon_block(const EspModule::player &entry,
                                                            const ImVec4 &color) const
{
    // The weapon the player is holding, one line, under the box.
    label_block block{};
    if (entry.weapon_utf8.empty()) return block;

    label_block::line line;
    line.text = entry.weapon_utf8;
    line.color = color;
    line.height = label_line_height(line.text);
    block.height = line.height;
    block.lines.push_back(std::move(line));
    return block;
}

void EspModule::draw_machine_label_panel(ImDrawList *draw_list, const ImVec2 &top_centre,
                                         const EspModule::label_block &block) const
{
    // Black rounded panel with a thin white frame -- the info/status box look from
    // the reference (infobox_slim*.tif / statusbox_new.tif). Solid black in the
    // reference; 210 keeps a hint of the world visible behind it. The designation
    // colour stays on the text, exactly as the reference's "IDENTIFIED" line does.
    const float sf = menu::get_scale_factor();
    const float font = esp_text::esp_font_size();
    ImFont *hud_font = menu::get_hud_font();
    const float line_gap = 2.f * sf;

    float panel_w = 0.f;
    for (const auto &line : block.lines)
        panel_w = (std::max)(panel_w, esp_text::text_size(hud_font, font, line.text).x);

    const float pad_x = 5.f * sf;
    const float pad_y = 2.f * sf;
    const float panel_h = block.height + static_cast<float>(block.lines.size() - 1) * line_gap;
    const ImVec2 p0 = {top_centre.x - panel_w * 0.5f - pad_x, top_centre.y - pad_y};
    const ImVec2 p1 = {top_centre.x + panel_w * 0.5f + pad_x, top_centre.y + panel_h + pad_y};

    draw_list->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 210), 3.f * sf);
    draw_list->AddRect(p0, p1, IM_COL32(235, 235, 235, 255), 3.f * sf, 0, 1.f * sf);
}

const EspModule::player *EspModule::pick_machine_focus(Il2CppObject *cam, const std::vector<player> &entries,
                                                       const float max_dist) const
{
    // The Machine narrates the subject the view is AIMED at. In raid the game
    // owns the mouse, so the overlay cursor is frozen somewhere off-centre and a
    // cursor-on-box hover test picks whoever the cursor happens to sit on, or
    // nobody. The focus is therefore a cone around screen centre -- a circle in
    // screen space, which is what the reticle sweeps when the view turns.
    //
    // `kMachineFocusConeDeg` is the FULL apex angle. The converted screen radius
    // follows the active camera, so the circle also matches what the optic shows
    // instead of being a fixed pixel region.
    constexpr float kMachineFocusConeDeg = 20.f;
    constexpr float kDeg2Rad = 3.14159265f / 180.f;

    if (!cam || entries.empty())
        return nullptr;

    const float screen_w = static_cast<float>(menu::get_width());
    const float screen_h = static_cast<float>(menu::get_height());
    if (screen_w < 1.f || screen_h < 1.f)
        return nullptr;

    // Unity's camera.fov is the VERTICAL field of view. A cone whose half-angle
    // is half the focus cone covers a screen radius of
    //     tan(half_cone) / tan(vfov / 2) * (height / 2)
    // pixels. An unreadable FOV falls back to a typical 50 deg vertical EFT FOV
    // rather than to a guessed pixel radius, so the circle keeps its meaning.
    float half_fov_deg = unity::camera_fov(cam) * 0.5f;
    if (!(half_fov_deg > 1.f))
        half_fov_deg = 25.f;
    const float radius = (std::tan)(kMachineFocusConeDeg * 0.5f * kDeg2Rad) /
                         (std::tan)(half_fov_deg * kDeg2Rad) * (screen_h * 0.5f);
    const float cx = screen_w * 0.5f;
    const float cy = screen_h * 0.5f;

    float best_sq = radius * radius;
    const player *best = nullptr;
    for (const auto &entry : entries)
    {
        if (entry.distance > max_dist)
            continue;
        if (entry.kind == eft_api::npc_kind::pmc)
        {
            if (!players->get_value())
                continue;
        }
        else if (!npc->get_value())
        {
            continue;
        }

        const unity::vector3 head =
            eft_api::world_to_screen(cam, entry.head_pos, game_state::esp_draw_zoom);
        if (!eft_api::is_visible(head))
            continue;

        const float dx = head.x - cx;
        const float dy = head.y - cy;
        const float d_sq = dx * dx + dy * dy;
        if (d_sq < best_sq)
        {
            best_sq = d_sq;
            best = &entry;
        }
    }
    return best;
}

bool EspModule::machine_labels_deferred(const EspModule::player &entry, const EspModule::player *focus) const
{
    if (box_style->get_value() != 1)
        return false; // Classic: the labels always show.

    // The extra data is part of the box feature: it is revealed for the focused
    // subject only, and only inside the range the box itself draws in. Beyond
    // box_distance there is no frame to focus, so the data stays hidden rather
    // than becoming a free-floating label at any distance.
    if (entry.distance > box_distance->get_value())
        return true;
    return focus != &entry;
}

void EspModule::draw_player_label_block(ImDrawList *draw_list, const ImVec2 &top_centre,
                                         const EspModule::label_block &block, const float distance) const
{
    if (block.lines.empty()) return;

    const float font = esp_text::esp_font_size();
    ImFont *hud_font = menu::get_hud_font();
    const float line_gap = 2.f * menu::get_scale_factor();

    // Machine style: the label rides on a black status panel (see draw_machine_label_panel).
    if (box_style->get_value() == 1)
        draw_machine_label_panel(draw_list, top_centre, block);

    float y = top_centre.y;
    for (const auto &line : block.lines)
    {
        esp_text::draw_simple(draw_list, hud_font, font, {top_centre.x, y + line.height * 0.5f}, line.color,
                              line.text, distance, esp_text::draw_layer::combat);
        y += line.height + line_gap;
    }
}

bool EspModule::is_player_any_part_visible(const unity::vector3 &vis_origin, Il2CppObject *player_obj,
                                           Il2CppObject *shooter_obj,
                                           const esp_bones::bone_points *prebuilt) const
{
    // Zoned because this REBUILDS THE ENTIRE BONE MAP from scratch
    // (EspModule.cpp:373-374, collect_skeleton_bones) and then raycasts once per resolved
    // bone with no cap on the plain path.
    //
    // This is now the FALLBACK. collect_skeleton's ray batch answers the same question for
    // every target it processes (skeleton ESP on, in the view cone, inside the visibility
    // distance), and the caller passes `prebuilt` bones, so this function only casts rays
    // for the players that pass skipped -- chiefly when skeleton ESP is off while the box
    // tint is on, or past the visibility distance cap.
    TA_ZONE_N("EspModule::is_player_any_part_visible");
    if (!skeleton_vis::is_ready() || !player_obj)
        return true;

    // The memo is consulted BEFORE the bone walk: the walk is a dictionary pass per
    // player per tick, and on a hit it is pure overhead. Its identity sample is therefore
    // the player's ROOT transform, not a bone -- one cached field resolve instead of the
    // whole walk.
    //
    // With no usable root position there is nothing to compare, so the memo is skipped
    // entirely rather than keyed on the pointer alone: a recycled address must not
    // inherit a tint.
    const ULONGLONG now_ms = GetTickCount64();
    const uintptr_t memo_key = reinterpret_cast<uintptr_t>(player_obj);
    Il2CppObject *player_tr = skeleton_vis::get_player_transform(player_obj);
    unity::vector3 sample{};
    if (player_tr)
        sample = unity::transform_get_pos(player_tr);
    const bool have_sample = player_tr && !skeleton_vis::is_degenerate_origin(sample);

    // See box_vis_memo_entry. The TTL is the whole throttle; the two movement tests are
    // what make it safe, so both ends are compared rather than trusted.
    const auto memo_hit = [&](const unity::vector3 &sample, bool &out) -> bool {
        const auto it = box_vis_memo_.find(memo_key);
        if (it == box_vis_memo_.end())
            return false;
        const box_vis_memo_entry &m = it->second;
        if (now_ms - m.ms > kBoxVisMemoMs)
            return false;
        const float ox = m.origin.x - vis_origin.x;
        const float oy = m.origin.y - vis_origin.y;
        const float oz = m.origin.z - vis_origin.z;
        if (ox * ox + oy * oy + oz * oz > kBoxVisMemoMoveSq)
            return false;
        const float sx = m.sample.x - sample.x;
        const float sy = m.sample.y - sample.y;
        const float sz = m.sample.z - sample.z;
        if (sx * sx + sy * sy + sz * sz > kBoxVisMemoMoveSq)
            return false;
        out = m.visible;
        return true;
    };
    const auto memo_store = [&](const unity::vector3 &sample, const bool visible) {
        box_vis_memo_entry &m = box_vis_memo_[memo_key];
        m.ms = now_ms;
        m.origin = vis_origin;
        m.sample = sample;
        m.visible = visible;
    };

    bool cached = true;
    if (have_sample && memo_hit(sample, cached))
        return cached;

    esp_bones::bone_points bones;
    if (prebuilt)
        bones = *prebuilt;
    else
        esp_bones::collect_skeleton_bones(player_obj, bones);

    if (bones.empty())
    {
        unity::vector3 head{};
        unity::vector3 feet{};
        if (!eft_api::try_get_head_position(player_obj, head))
            return true;

        feet = player_tr ? sample : head;

        const bool visible = skeleton_vis::is_target_visible(vis_origin, head, player_obj, shooter_obj) ||
                             skeleton_vis::is_target_visible(vis_origin, feet, player_obj, shooter_obj);
        if (have_sample)
            memo_store(sample, visible);
        return visible;
    }

    const auto &geom = esp_bones::skeleton_geometry_table();
    for (int i = 0; i < geom.point_count; ++i)
    {
        if (!bones.ok[i])
            continue;
        if (skeleton_vis::is_target_visible(vis_origin, bones.pos[i], player_obj, shooter_obj))
        {
            if (have_sample)
                memo_store(sample, true);
            return true;
        }
    }
    if (have_sample)
        memo_store(sample, false);
    return false;
}

bool EspModule::compute_player_box_layout(Il2CppObject *cam, const EspModule::player &entry, ImVec2 &box_pos,
                                          ImVec2 &box_size, ImVec4 &color, bool *drawn_scoped) const
{
    // Section 7 (2026-09-27): head and feet MUST come from the same projection.
    //
    // The user report -- "if an ESP skeleton goes past the scope it gets stretched
    // and placed in both places" -- has the same root cause here: `world_to_screen`
    // dispatches per point, so a straddling body resolved head through the optic
    // chain and feet through the main camera, and then
    //
    //     height = fabsf(head_screen.y - feet_screen.y)
    //
    // subtracted one projection's y from the other's. The box tore apart.
    //
    // Interim rule: choose the camera ONCE for the whole box, by its centre, and
    // project both ends with it. That is "a choice made once per player", which
    // docs/optic_idea.md line 574 explicitly says NOT to do -- but the alternative is a
    // per-segment split of a rectangle whose horizontal edges have no world-space
    // endpoints (the width is a screen-space constant), which is real work and is
    // still outstanding. A coherent box beats a torn one, and this is the one place
    // the spec's rule is knowingly bent.
    //
    // The skeleton, which DOES have world endpoints per segment, uses the spec's
    // two-pass split instead -- see draw_skeleton_entry_optic.
    //
    // `drawn_scoped` is not cosmetic. draw_corner_box clips its corner segments to the
    // lens opening, which is correct for a MAGNIFIED box but actively wrong for one
    // already drawn with the main camera: that box sits outside the glass by
    // construction, so clipping it to the mask erases it. That was the second half of
    // the "drift away multiplied by lens" report in main-camera mode.
    const bool s7 = game_state::esp_optic_proj && game_state::esp_optic_s7;

    // Section 7: magnified inside the lens glass, 1x eye view (or culled) outside --
    // two separately projected passes, not a choice made once per player. The box's
    // vertical edge (head <-> feet) is a real world segment, so each endpoint gets its
    // own camera pick. If the endpoints disagree on camera (the box straddles the glass)
    // force the main camera for BOTH endpoints so the box height comes from a single
    // projection -- subtracting one projection's y from the other's is what tore boxes
    // apart. A straddling box is therefore drawn outside the glass rather than culled
    // whole. The inside test is the glass circle (optic_world_point_inside), the same
    // discriminator world_to_screen_optic and world_to_screen_optic_scoped use.
    auto pick_for = [&](const unity::vector3 &wp) -> eft_api::region_pick {
        eft_api::region_pick r{ true, false, true };  // draw, use_fps, scoped
        if (!s7)
            return r;  // no optic path: scoped magnified
        const bool inside =
            eft_api::optic_world_point_inside(cam, wp, game_state::esp_optic_radial);
        return eft_api::optic_pick_region(inside);
    };

    const eft_api::region_pick pick_head = pick_for(entry.head_pos);
    const eft_api::region_pick pick_feet = pick_for(entry.pos3d);

    eft_api::region_pick pick;
    bool scoped = false;
    if (pick_head.use_fps == pick_feet.use_fps && pick_head.draw && pick_feet.draw)
    {
        // Both endpoints agree on one camera: coherent single-projection box.
        pick = pick_head;
        scoped = pick_head.scoped;
    }
    else if (!pick_head.draw && !pick_feet.draw)
    {
        // Both ends outside the glass and culled: nothing to draw.
        ++optics::lens::g_s7.box_culled;
        return false;
    }
    else
    {
        // Straddle: endpoints on different sides of the glass, or one side culled.
        // Main camera for both endpoints (coherent outside pass).
        Il2CppObject *const fps = eft_api::g_esp_fps_cam.load(std::memory_order_acquire);
        if (!fps)
        {
            pick = pick_head;
            scoped = pick_head.scoped;
            if (!pick.draw)
            {
                ++optics::lens::g_s7.box_culled;
                return false;
            }
        }
        else
        {
            pick.use_fps = true;
            pick.scoped = false;
            pick.draw = true;
            scoped = false;
            ++optics::lens::g_s7.outside_drawn_main;
        }
    }

    if (drawn_scoped)
        *drawn_scoped = scoped;

    const auto project = [&](const unity::vector3 &wp) {
        return eft_api::optic_project_region(pick, cam, wp, game_state::esp_draw_zoom);
    };
    const unity::vector3 head_screen = project(entry.head_pos);
    const unity::vector3 feet_screen = project(entry.pos3d);
    if (!eft_api::is_visible(head_screen) && !eft_api::is_visible(feet_screen))
        return false;

    const float sf = menu::get_scale_factor();
    if (box_style->get_value() == 1)
    {
        // The Machine's focus frame is a square reticle on the HEAD, not a body
        // box -- the reference is a face-recognition frame (*_focus.tif). The
        // labels and the health bar key off box_pos/box_size too, so under this
        // style they gather around the head, which is where the show puts the
        // subject's info anyway. Side ~0.28 of the body height reads as
        // "roughly twice the head" at any distance; the floor keeps far
        // targets' frames from collapsing into the dash minimum.
        const float body_height = fabsf(head_screen.y - feet_screen.y) + 10.f * sf;
        const float side = (std::max)(body_height * 0.28f, 16.f * sf);
        box_pos = {head_screen.x - side * 0.5f, head_screen.y - side * 0.5f};
        box_size = {side, side};
    }
    else
    {
        const float top = head_screen.y - 10.f * sf;
        const float height = fabsf(head_screen.y - feet_screen.y) + 10.f * sf;
        const float width = height * 0.65f;
        box_pos = {feet_screen.x - width * 0.5f, top};
        box_size = {width, height};
    }
    color = entry.kind == eft_api::npc_kind::pmc ? player_color->get_value() : get_npc_color(entry.kind);
    return true;
}

void EspModule::draw_player_box_geometry(ImDrawList *draw_list, const ImVec2 &box_pos, const ImVec2 &box_size,
                                         const ImVec4 &color, const EspModule::player &entry,
                                         const bool drawn_scoped) const
{
    const float sf = menu::get_scale_factor();
    ImVec4 box_tint = color;
    if (player_box->get_value())
    {
        box_tint = box_visibility->get_value()
                       ? (entry.any_part_visible ? box_visible_color->get_value() : box_occluded_color->get_value())
                       : box_color->get_value();
    }
    const ImU32 box_col = player_box->get_value() ? ImGui::GetColorU32(box_tint) : ImGui::GetColorU32(color);

    if (player_box->get_value())
    {
        if (box_style->get_value() == 1)
            draw_machine_focus_frame(draw_list, box_pos, box_size, box_col, box_thickness->get_value() * sf,
                                     drawn_scoped);
        else
            draw_corner_box(draw_list, box_pos, box_size, box_col, box_thickness->get_value() * sf, 5.f * sf,
                            drawn_scoped);
    }

    // The health bar is a filled rect, not a line set, so it cannot be clipped the way
    // the corner segments are. It is gated on the same decision instead: a magnified
    // bar whose midpoint has fallen out past the glass is dropped rather than drawn
    // magnified over the scope housing. Coarse in the same way the box centre test is,
    // and for the same reason -- see the note on compute_player_box_layout.
    if (player_health->get_value())
    {
        bool draw_bar = true;
        if (drawn_scoped && game_state::esp_optic_proj && game_state::esp_optic_s7)
        {
            const float bar_x = box_pos.x - 6.f * sf;
            const float bar_y = (box_pos.y + (box_pos.y + box_size.y)) * 0.5f;
            if (!eft_api::optic_point_inside_menu(bar_x, bar_y))
            {
                ++optics::lens::g_s7.box_culled;
                draw_bar = false;
            }
        }
        if (draw_bar)
            draw_player_health_bar(draw_list, box_pos, box_size, entry);
    }
}

void EspModule::draw_skeleton_entry_optic(ImDrawList *draw_list, Il2CppObject *cam,
                                          const EspModule::skeleton_entry &entry) const
{
    // The other of the two variants, and the one taken whenever the optic projection is
    // live. Zoned so the two can be compared: if this dominates, the cost is in the
    // section 7 split and the per-bone world_to_screen_scoped_only, not in bone resolution.
    TA_ZONE_N("EspModule::draw_skeleton_entry_optic");
    const auto &links = esp_bones::skeleton_links();
    const float thickness = skeleton_thickness->get_value() * menu::get_scale_factor();

    // World-position sanity check, SHARED with draw_skeleton_entry (EspModule.cpp:867).
    //
    // The non-optic variant has always had this; the optic variant is the one actually
    // taken whenever the optic projection is live (EspModule.cpp:4919), and it had none.
    // That asymmetry is not a style point: `world_to_screen_scoped_only` can return
    // coordinates from either the lens projection or the main-camera fallback inside the
    // SAME frame (world_to_screen_optic_scoped falls back on a failed lens ensure,
    // eft_api.h:2657-2661), and is_visible only rejects points off the screen. A bone
    // whose position is wrong-but-finite therefore survived both and was drawn, which is
    // the "lines all over screen" report.
    //
    // The bound is 1e6 because that is what the non-optic path has always used and real
    // EFT world coordinates are three orders of magnitude below it -- so the check
    // cannot reject a legitimate bone, and can only catch a position that was never a
    // bone position at all.
    // The lambda is is_valid_pos above: this used to carry its own copy, which is
    // the third time the same test had been written out in this file. A lambda is a
    // fresh type per definition site, so two copies of it are two unrelated closures
    // that merely agree.
    auto to_screen = [&](const esp_bones::bone_ref &ref) -> std::optional<ImVec2> {
        const int pt = esp_bones::bone_point_index(ref);
        if (!entry.bones.has(pt))
            return std::nullopt;
        const unity::vector3 &pos = entry.bones.pos[pt];
        if (!is_valid_pos(pos))
            return std::nullopt;
        // Scoped-only, deliberately. The two-pass split below decides which camera
        // each PIECE of a bone is drawn with, and it needs both endpoints in ONE
        // projection to compute the inside interval. Letting `world_to_screen` also
        // dispatch per point would mix the two, which is what made a straddling
        // skeleton appear "stretched and placed in both places" (user report
        // 2026-09-27). Standalone geometry -- labels, symbols -- keeps the per-point
        // dispatch, because an independent point has nothing to be consistent with.
        const unity::vector3 screen_pos =
            eft_api::world_to_screen_scoped_only(cam, pos, game_state::esp_draw_zoom);
        if (!eft_api::is_visible(screen_pos))
            return std::nullopt;
        return ImVec2(screen_pos.x, screen_pos.y);
    };

    // World-space position of a bone reference, for the section 7 segment split.
    // The split needs world endpoints because the two cameras disagree off-mask:
    // interpolating in one projection's screen space and re-projecting with the
    // other would be wrong.
    const auto to_world = [&](const esp_bones::bone_ref &ref) -> std::optional<unity::vector3> {
        const int pt = esp_bones::bone_point_index(ref);
        if (!entry.bones.has(pt))
            return std::nullopt;
        const unity::vector3 &pos = entry.bones.pos[pt];
        // Same gate as to_screen. Without it the section 7 path is a HOLE in the check:
        // it reads to_world, not to_screen, so a bad position that to_screen would have
        // rejected still reached optic_lens_segment_s7 and was drawn from seg.in_a /
        // seg.out_a -- which is why this needed fixing here and not only in to_screen.
        if (!is_valid_pos(pos))
            return std::nullopt;
        return pos;
    };

    for (size_t link_index = 0; link_index < links.size(); ++link_index)
    {
        const auto &link = links[link_index];
        const int body_part = esp_bones::body_part_for_link(link);
        const ImU32 link_color = skeleton_link_color(entry, body_part, link_index);

        // ---- section 7 (docs/optic_idea.md line 574): two passes, disjoint geometry --
        // Inside the lens mask the bone is drawn with the optic chain; outside it is
        // drawn with the MAIN camera, and the inside interval is removed from that
        // pass so the two never overlap and never leave a gap. Up to three screen
        // pieces come out of one bone.
        if (game_state::esp_optic_s7)
        {
            const auto wa = to_world(link.from);
            const auto wb = to_world(link.to);
            if (wa && wb)
            {
                eft_api::s7_segment seg{};
                if (eft_api::optic_lens_segment_s7(*wa, *wb, seg))
                {
                    // BOUNDS CHECK, and it is missing everywhere else in this block.
                    //
                    // The section 7 pieces are the only skeleton geometry in the module that
                    // reaches AddLine without passing through to_screen, and to_screen is
                    // where the discipline lives: is_visible rejects anything outside the
                    // viewport (plus 100px), and a max_coord clamp of 10x the screen
                    // dimension catches a projection blow-up. These pieces bypass both.
                    //
                    // The complement pieces are the exposure. optic_lens_segment_s7 lerps the
                    // off-mask intervals in WORLD space and projects each end with the MAIN
                    // camera (eft_api.h:2592-2609), and the two cameras are documented there
                    // as not agreeing off-mask. Its only geometric guard is z <= 0.01f, which
                    // is a weak bound against division blow-up: a point just in front of the
                    // near plane has a tiny w, so a modest lateral offset projects to an
                    // enormous coordinate. The user reports exactly this -- "glitches when on
                    // a border and drawing goes past screen boundary" -- and it was invisible
                    // while the whole bone map was still mis-resolving.
                    //
                    // A piece is dropped rather than clipped. Clipping to the viewport is not
                    // obviously right here: a bone genuinely off-screen should still show a
                    // stub running to the edge, and ImGui already clips the raster. What must
                    // not happen is a segment endpoint landing far outside any plausible
                    // screen position, which is a projection failure rather than geometry.
                    //
                    // Counted rather than silent, because the bound is a judgement: if these
                    // counters stay at zero the bound is slack and costs nothing, and if they
                    // climb, the guard is doing real work and the optic-perf line is where to
                    // look next.
                    const auto piece_in_bounds = [](const ImVec2 &a, const ImVec2 &b) {
                        const float w = static_cast<float>(menu::get_width());
                        const float h = static_cast<float>(menu::get_height());
                        if (w < 1.f || h < 1.f)
                            return false;
                        const float bound_x = w * kS7ScreenBoundFactor;
                        const float bound_y = h * kS7ScreenBoundFactor;
                        const auto finite = [](float v) { return v == v && v < 1e7f && v > -1e7f; };
                        if (!finite(a.x) || !finite(a.y) || !finite(b.x) || !finite(b.y))
                            return false;
                        return std::abs(a.x) <= bound_x && std::abs(a.y) <= bound_y && std::abs(b.x) <= bound_x &&
                               std::abs(b.y) <= bound_y;
                    };
                    using ::g_s7_pieces_dropped_inside;
                    using ::g_s7_pieces_dropped_outside;

                    if (seg.has_inside)
                    {
                        if (piece_in_bounds(seg.in_a, seg.in_b))
                            draw_list->AddLine(seg.in_a, seg.in_b, link_color, thickness);
                        else
                            ++g_s7_pieces_dropped_inside;
                    }
                    // In cull mode the complement is the scope housing, so it is not
                    // drawn at all. In main-camera mode it is the eye view, drawn at 1x.
                    if (game_state::esp_optic_periphery == game_state::optic_periphery::main_camera)
                    {
                        for (int i = 0; i < seg.outside_count; ++i)
                        {
                            if (piece_in_bounds(seg.out_a[i], seg.out_b[i]))
                                draw_list->AddLine(seg.out_a[i], seg.out_b[i], link_color, thickness);
                            else
                                ++g_s7_pieces_dropped_outside;
                        }
                    }
                    continue;
                }
            }
        }

        const auto start = to_screen(link.from);
        const auto end = to_screen(link.to);
        if (!start || !end)
            continue;

        // Single-pass fallback (section 7 off, or no world position): clip the bone
        // link against the REAL lens opening (pipeline-fitted mask) so lines crossing
        // the scope boundary are cut at the glass instead of spilling over the scope
        // picture.
        ImVec2 a = *start, b = *end;
        float t0 = 0.f, t1 = 1.f;
        if (eft_api::optic_lens_segment_interval({a.x, a.y, 0.f}, {b.x, b.y, 0.f}, t0, t1))
        {
            if (t1 <= t0)
                continue;
            a = {start->x + (end->x - start->x) * t0, start->y + (end->y - start->y) * t0};
            b = {start->x + (end->x - start->x) * t1, start->y + (end->y - start->y) * t1};
        }

        draw_list->AddLine(a, b, link_color, thickness);
    }

    if (!skeleton_head_circle->get_value())
        return;

    // The head circle is a STANDALONE piece, not a bone, so the section 7 segment split
    // above never sees it, and `to_screen` is scoped-only. Two reports pinned this down
    // in one session:
    //
    //  1. "heads are displaced" -- with cull on, the circle was still drawn at the
    //     MAGNIFIED position when the head sat out past the glass.
    //  2. "in case where we're not culling (second mode, both) ESP objects still
    //     drift away multiplied by lens" -- because the fix for (1) was a cull, and a
    //     cull is only one of the two answers. In main-camera mode the head circle had
    //     NO periphery handling at all, so it stayed magnified unconditionally.
    //
    // So decide the camera from the head point, then project head AND neck with it --
    // the radius is |head - neck| in screen space, so the two must share a projection
    // or the radius is a subtraction across two cameras (the tearing defect again).
    const auto head_world = to_world(esp_bones::pb_ref(esp_bones::pb::head));
    const auto neck_world = to_world(esp_bones::pb_ref(esp_bones::pb::neck));
    if (!head_world || !neck_world)
        return;

    // Probe the head in the optic projection at full magnification and test it against
    // the lens glass circle -- the same discriminator the box and label paths use.
    const bool inside =
        eft_api::optic_world_point_inside(cam, *head_world, game_state::esp_optic_radial);
    const eft_api::region_pick pick = eft_api::optic_pick_region(inside);
    if (!pick.draw)
    {
        ++optics::lens::g_s7.head_culled;
        return;
    }

    const unity::vector3 head_screen = eft_api::optic_project_region(pick, cam, *head_world, game_state::esp_draw_zoom);
    const unity::vector3 neck_screen = eft_api::optic_project_region(pick, cam, *neck_world, game_state::esp_draw_zoom);
    if (!eft_api::is_visible(head_screen) || !eft_api::is_visible(neck_screen))
        return;

    const float head_radius = sqrtf((head_screen.x - neck_screen.x) * (head_screen.x - neck_screen.x) +
                                    (head_screen.y - neck_screen.y) * (head_screen.y - neck_screen.y)) *
                              1.15f;
    if (head_radius < 1.f)
        return;

    const int segments = entry.distance < 20.f ? 48 : 24;
    const std::optional<size_t> head_link_index = find_head_link_index(links);
    draw_list->AddCircle(ImVec2(head_screen.x, head_screen.y), head_radius,
                         skeleton_link_color(entry,
                                             esp_bones::body_part_for_bone(esp_bones::pb_ref(esp_bones::pb::head)),
                                             head_link_index),
                         segments, thickness);
}

void EspModule::draw_player_label_text_optic(ImDrawList *draw_list, Il2CppObject *cam, const EspModule::player &entry,
                                             const ImVec4 &color, Il2CppObject *lens_renderer) const
{
    // Use optic-aware projection for label anchor
    unity::vector3 label_screen = eft_api::world_to_screen(cam, entry.pos3d, game_state::esp_draw_zoom, lens_renderer);

    if (!eft_api::is_visible(label_screen))
        return;

    // The same two pieces the plain path draws around the box, projected
    // through the optic so they land where the scope is looking: the headline
    // above the anchor, the weapon below it.
    const float sf = menu::get_scale_factor();
    const auto headline = build_player_headline_block(entry, color);
    if (!headline.lines.empty())
        draw_player_label_block(draw_list, {label_screen.x, label_screen.y - 4.f * sf - headline.height}, headline,
                                entry.distance);

    const auto weapon_block = build_player_weapon_block(entry, color);
    if (!weapon_block.lines.empty())
        draw_player_label_block(draw_list, {label_screen.x, label_screen.y + 4.f * sf}, weapon_block, entry.distance);
}

ImVec4 EspModule::limb_health_color(const eft_api::health_value &part, const bool destroyed) const
{
    if (destroyed || part.maximum <= 0.01f || part.current <= 0.01f)
        return {0.22f, 0.22f, 0.24f, 1.f};

    const float ratio = part.current / part.maximum;
    const float t = 1.f - (std::max)(0.f, (std::min)(1.f, ratio));
    const ImVec4 healthy = {0.68f, 0.68f, 0.68f, 1.f};
    const ImVec4 critical = {0.88f, 0.14f, 0.10f, 1.f};
    return {healthy.x + (critical.x - healthy.x) * t, healthy.y + (critical.y - healthy.y) * t,
            healthy.z + (critical.z - healthy.z) * t, 1.f};
}

ImU32 EspModule::skeleton_link_color(const EspModule::skeleton_entry &entry, const int body_part,
                                     const std::optional<size_t> link_index) const
{
    const bool health_on = skeleton_health_colors->get_value() && entry.has_limb_health && body_part >= 0 &&
                           body_part < static_cast<int>(entry.limb_health.size());
    const ImVec4 health_col = health_on ? limb_health_color(entry.limb_health[static_cast<size_t>(body_part)],
                                                            entry.limb_destroyed[static_cast<size_t>(body_part)])
                                        : skeleton_color->get_value();

    const bool vis_on = skeleton_visibility->get_value() && link_index && *link_index < entry.link_visible.size();
    const bool link_visible = vis_on && entry.link_visible[*link_index];

    if (vis_on && health_on)
    {
        switch (skeleton_vis_health_mode->get_value())
        {
        case 0: // Health on Visible — visible limb uses HP color, occluded uses red
            return ImGui::GetColorU32(link_visible ? health_col : skeleton_occluded_color->get_value());
        case 1: // Blend — mix HP color with visibility tint
            return ImGui::GetColorU32(link_visible
                                          ? lerp_color(health_col, skeleton_visible_color->get_value(), 0.35f)
                                          : lerp_color(health_col, skeleton_occluded_color->get_value(), 0.55f));
        case 2: // Dim Occluded — visible full HP, hidden limb is darkened HP
        default:
            if (link_visible)
                return ImGui::GetColorU32(health_col);
            return ImGui::GetColorU32(
                {health_col.x * 0.4f, health_col.y * 0.4f, health_col.z * 0.4f, health_col.w * 0.65f});
        }
    }

    if (vis_on)
    {
        return ImGui::GetColorU32(link_visible ? skeleton_visible_color->get_value()
                                               : skeleton_occluded_color->get_value());
    }

    if (health_on)
        return ImGui::GetColorU32(health_col);

    return ImGui::GetColorU32(skeleton_color->get_value());
}

EspModule::skeleton_entry EspModule::collect_skeleton(Il2CppObject *player_obj, const eft_api::npc_kind kind,
                                                      const float distance, const bool check_visibility,
                                                      const unity::vector3 &vis_origin, Il2CppObject *shooter_obj,
                                                      const float vis_check_max_dist,
                                                      const esp_bones::bone_points *prebuilt_bones) const
{
    // The whole per-player skeleton build: bone resolution plus the visibility raycasts.
    // Nothing below this was zoned before, so it was unattributable -- the draw half has
    // its own zones but the game-thread half that PRODUCES the skeleton had none at all.
    // Its child, skeleton_vis::is_target_visible, is already zoned, so (total - self)
    // isolates bone resolution from occlusion raycasting, which are different problems
    // with different fixes.
    TA_ZONE_N("EspModule::collect_skeleton");
    skeleton_entry entry{};
    entry.kind = kind;
    entry.distance = distance;
    if (prebuilt_bones)
        entry.bones = *prebuilt_bones;
    else
        esp_bones::collect_skeleton_bones(player_obj, entry.bones);
    {
        // The last unattributed piece of the module's largest function. 34.97 s total,
        // of which collect_skeleton_bones is 5.57 s and is_target_visible 27.68 s,
        // leaving ~1.7 s that was previously spread across the whole span and could
        // not be pinned on anything. Limb health is one call into eft_api over a fixed
        // limb array per player per tick, so it is either trivial or the thing worth
        // finding -- and right now it is indistinguishable from the bone lookup it
        // sits next to.
        TA_ZONE_N("EspModule::collect_skeleton:limb_health");
        entry.has_limb_health =
            eft_api::try_get_limb_health(player_obj, entry.limb_health.data(), entry.limb_destroyed.data(),
                                         static_cast<int>(entry.limb_health.size()));
    }

    // --- skeleton visibility ESP (rollback: remove this block) ---
    if (check_visibility && !entry.bones.empty())
    {
        const auto &links = esp_bones::skeleton_links();
        entry.link_visible.assign(links.size(), false);

        // VISIBILITY-CHECK DISTANCE CAP. Skips the raycasts for distant targets while
        // keeping every link marked occluded.
        //
        // WHY A CAP AND NOT `skeleton_distance`. Lowering `skeleton_distance` would also
        // stop the skeleton being drawn at all past the limit, which is a bigger change
        // than the measurement justifies. This caps only the physics.
        //
        // WHY ALL-FALSE IS THE CORRECT ANSWER HERE, and it is not "unknown". The draw
        // path decides visibility at EspModule.cpp:994:
        //
        //   const bool vis_on = skeleton_visibility->get_value() && link_index
        //       && *link_index < entry.link_visible.size();
        //
        // so an EMPTY link_visible makes vis_on FALSE, which falls through to plain
        // `skeleton_color` -- a full-colour silhouette. Bailing out early and leaving the
        // vector empty would therefore draw an enemy behind a wall as if fully visible.
        // The `assign(links.size(), false)` above has already run, so we are in the
        // occluded branch, which is what 97.6% of rays concluded anyway
        // (docs/AGENTS_TODO.md 5.7i: 5,420,982 rays over two raids, hit_target = 0).
        //
        // So this is close to behaviour-preserving: beyond the cap the skeleton renders
        // in `skeleton_occluded_color`, which is what the rays were reporting for almost
        // every target, and we stop paying ~10.9 us per avoided ray.
        const bool cast_rays = distance <= vis_check_max_dist;
        skeleton_vis::record_vis_distance(cast_rays, entry.bones.size() > 0);
        if (!cast_rays)
        {
            // Deliberately NOT a `return`: the memo below must keep its shape, and the
            // only thing being skipped is the physics.
            //
            // The box tint reuses this answer, so `known` must still be set. Past the ray
            // cap the skeleton is drawn fully occluded (the all-false `link_visible`
            // above), and "no part visible" is the only tint consistent with that
            // silhouette. This is also what stops the fallback pass from casting the same
            // ~20 rays per player the cap just declined to cast.
            entry.any_part_visible = false;
            entry.any_part_visible_known = true;
        }
        else
        {

            // FRAME-GATED, per player, serving the previous result. See the note on
            // vis_frame_serial_ for why the gate is a draw-frame counter rather than a rate.
            //
            // The previous answer is reused rather than leaving link_visible at its all-false
            // default: resetting would repaint every limb as occluded on the ticks we skip, which
            // at this ratio is most of them -- a flicker, not a throttle.
            const unsigned long long frame_now = vis_frame_serial_.load(std::memory_order_relaxed);
            auto &memo = vis_memo_[reinterpret_cast<uintptr_t>(player_obj)];
            if (memo.frame == frame_now && memo.link_visible.size() == links.size())
            {
                // HIT: no physics at all, just a vector copy. Zoned separately from the
                // miss branch below because the ratio between them is the one number
                // that says whether the 2,533,776 occlusion raycasts are necessary.
                //
                // This function is 34.97 s of the session and is_target_visible is 27.68 s
                // of that -- the raycasts are the cost, and every one avoided is ~10.9 us
                // of game-thread time. But "cut the raycasts" is not an available fix: they
                // are the feature. What IS available is raising the memo hit rate, and that
                // is unmeasurable while both paths sit inside one unzoned span. calls(hit)
                // and calls(miss) give the hit rate directly; mean_us(miss) gives the cost
                // of the frames that actually raycast.
                TA_ZONE_N("EspModule::collect_skeleton:vis_memo_hit");
                entry.link_visible = memo.link_visible;
                entry.any_part_visible = memo.any_part_visible;
                entry.any_part_visible_known = true;
            }
            else
            {
                TA_ZONE_N("EspModule::collect_skeleton:vis_rays");
                // Point-indexed cache: each link's `to` resolves to a slot in
                // skeleton_geometry().points, so the cache is a fixed-size array
                // instead of a std::unordered_map<std::string,bool>.
                std::array<int8_t, esp_bones::kMaxBonePoints> bone_visible_cache{};
                bone_visible_cache.fill(-1);
                for (size_t i = 0; i < links.size(); ++i)
                {
                    const int pt = links[i].to_pt;
                    if (pt < 0 || !entry.bones.has(pt))
                        continue;

                    int8_t cached = pt < (int)bone_visible_cache.size() ? bone_visible_cache[pt] : -1;
                    bool visible = false;
                    if (cached != -1)
                    {
                        visible = cached == 1;
                    }
                    else
                    {
                        visible = skeleton_vis::is_target_visible(vis_origin, entry.bones.pos[pt], player_obj, shooter_obj);
                        if (pt >= 0 && pt < (int)bone_visible_cache.size())
                            bone_visible_cache[pt] = visible ? 1 : 0;
                    }

                    entry.link_visible[i] = visible;
                }

                // The box tint asks this batch's question -- "is ANY tracked point visible" --
                // and used to answer it with a second full pass over the same bones
                // (is_player_any_part_visible). Answer it here instead. Every geometry point
                // that is a link TARGET is already in the cache; only link sources that are
                // never a target (pelvis today) still cost a ray, so a fully occluded player
                // pays one extra cast rather than twenty.
                const auto &geom = esp_bones::skeleton_geometry_table();
                bool any_visible = false;
                for (int pt = 0; pt < geom.point_count; ++pt)
                {
                    if (!entry.bones.has(pt))
                        continue;
                    const int8_t cached = pt < (int)bone_visible_cache.size() ? bone_visible_cache[pt] : -1;
                    const bool visible =
                        cached != -1
                            ? cached == 1
                            : skeleton_vis::is_target_visible(vis_origin, entry.bones.pos[pt], player_obj,
                                                              shooter_obj);
                    if (visible)
                    {
                        any_visible = true;
                        break;
                    }
                }
                entry.any_part_visible = any_visible;
                entry.any_part_visible_known = true;
                memo.frame = frame_now;
                memo.link_visible = entry.link_visible;
                memo.any_part_visible = any_visible;
            }
        } // cast_rays
    }
    // --- end skeleton visibility ESP ---

    return entry;
}

void EspModule::draw_skeleton_entry(ImDrawList *draw_list, Il2CppObject *cam, const EspModule::skeleton_entry &entry,
                                    Il2CppObject *lens_renderer) const
{
    TA_ZONE_N("EspModule::draw_skeleton_entry");
    const auto &links = esp_bones::skeleton_links();
    const float thickness = skeleton_thickness->get_value() * menu::get_scale_factor();

    // Get screen dimensions for clamping
    ImVec2 screen_size = ImGui::GetIO().DisplaySize;
    const float max_coord = (screen_size.x > screen_size.y ? screen_size.x : screen_size.y) * 10.f; // generous clamp

    auto to_screen = [&](const esp_bones::bone_ref &ref) -> std::optional<ImVec2> {
        const int pt = esp_bones::bone_point_index(ref);
        if (!entry.bones.has(pt))
            return std::nullopt;
        const unity::vector3 &pos = entry.bones.pos[pt];
        if (!is_valid_pos(pos))
            return std::nullopt;
        // Pass lens_renderer to optic-aware projection
        const unity::vector3 screen_pos =
            eft_api::world_to_screen(cam, pos, game_state::esp_draw_zoom, lens_renderer);
        if (!eft_api::is_visible(screen_pos))
            return std::nullopt;
        // Clamp to prevent wild lines from near-plane/infinite projections
        auto finite = [](float v) {
            return v == v && v != std::numeric_limits<float>::infinity() &&
                   v != -std::numeric_limits<float>::infinity();
        };
        if (!finite(screen_pos.x) || !finite(screen_pos.y) || !finite(screen_pos.z))
            return std::nullopt;
        if (std::abs(screen_pos.x) > max_coord || std::abs(screen_pos.y) > max_coord)
            return std::nullopt;
        return ImVec2(screen_pos.x, screen_pos.y);
    };

    for (size_t link_index = 0; link_index < links.size(); ++link_index)
    {
        const auto &link = links[link_index];
        const auto start = to_screen(link.from);
        const auto end = to_screen(link.to);
        if (!start || !end)
            continue;

        const int body_part = esp_bones::body_part_for_link(link);
        // draw_list->AddLine(*start, *end, skeleton_link_color(entry, body_part), thickness);
        draw_list->AddLine(*start, *end, skeleton_link_color(entry, body_part, link_index), thickness);
    }

    if (!skeleton_head_circle->get_value())
        return;

    const auto head_screen = to_screen(esp_bones::pb_ref(esp_bones::pb::head));
    const auto neck_screen = to_screen(esp_bones::pb_ref(esp_bones::pb::neck));
    if (!head_screen || !neck_screen)
        return;

    const float head_radius = sqrtf((head_screen->x - neck_screen->x) * (head_screen->x - neck_screen->x) +
                                    (head_screen->y - neck_screen->y) * (head_screen->y - neck_screen->y)) *
                              1.15f;
    if (head_radius < 1.f || head_radius > max_coord)
        return;

    const int segments = entry.distance < 20.f ? 48 : 24;
    const std::optional<size_t> head_link_index = find_head_link_index(links);
    // draw_list->AddCircle(*head_screen, head_radius,
    //     skeleton_link_color(entry, esp_bones::body_part_for_bone(esp_bones::pb_ref(esp_bones::pb::head))),
    //     segments, thickness);
    draw_list->AddCircle(*head_screen, head_radius,
                         skeleton_link_color(entry,
                                             esp_bones::body_part_for_bone(esp_bones::pb_ref(esp_bones::pb::head)),
                                             head_link_index),
                         segments, thickness);
}

float EspModule::get_transform_yaw_y(Il2CppObject *transform)
{
    float yaw = 0.f;
    (void)try_get_transform_yaw_y(transform, yaw);
    return yaw;
}

// WHY THIS EXISTS ALONGSIDE get_transform_yaw_y. The float version cannot express
// failure: it returns 0.f for a null transform, for an unresolved `get_eulerAngles`,
// and for a genuine 0 degrees, and a caller has no way to tell those apart.
//
// That ambiguity is not academic. The 2026-10-04 06:56 raid used a view-cone cull whose
// DIRECTION came from this read, and the first three 30 s windows reported
//
//   vis-cone: built=0 culled=29544 of=29544 culledPct=100%
//   vis-cone: built=0 culled=28800 of=28800 culledPct=100%
//   vis-cone: built=0 culled=29132 of=29132 culledPct=100%
//
// -- every skeleton culled, in every direction, for the first ~90 s of the raid, which is
// exactly "the cull cannot tell which way is forward and is therefore pointing somewhere
// arbitrary". A cull that cannot establish the view direction must NOT fire, and that
// requires being able to say "I could not read it".
bool EspModule::try_get_transform_yaw_y(Il2CppObject *transform, float &out_deg)
{
    out_deg = 0.f;
    if (!transform || !transform->klass)
        return false;

    const MethodInfo *method = il2utils::resolve_method(transform->klass, "get_eulerAngles", 0);
    if (!method || !method->methodPointer)
        return false;

    const auto get_euler = il2utils::bind_method<unity::vector3* (*)(unity::vector3*, Il2CppObject*, const MethodInfo*)>(method);
    unity::vector3 euler{};
    get_euler(&euler, transform, method);
    out_deg = euler.y;
    return std::isfinite(out_deg);
}

float EspModule::get_view_yaw(Il2CppObject *cam)
{
    if (!cam)
        return 0.f;

    Il2CppObject *cam_go = unity::component_get_game_object(cam);
    if (!cam_go)
        return 0.f;

    Il2CppObject *cam_tr = unity::gameobject_get_transform(cam_go);
    return get_transform_yaw_y(cam_tr);
}

float EspModule::normalize_degrees(float deg)
{
    while (deg < 0.f)
        deg += 360.f;
    while (deg >= 360.f)
        deg -= 360.f;
    return deg;
}

float EspModule::shortest_angle_delta(float from_deg, float to_deg)
{
    float delta = to_deg - from_deg;
    while (delta > 180.f)
        delta -= 360.f;
    while (delta < -180.f)
        delta += 360.f;
    return delta;
}

void EspModule::update_compass_anim(const float target_yaw) const
{
    const ULONGLONG now = GetTickCount64();
    if (!compass_anim_initialized_)
    {
        compass_anim_yaw_ = target_yaw;
        compass_anim_initialized_ = true;
        compass_anim_last_ms_ = now;
        return;
    }

    float dt = static_cast<float>(now - compass_anim_last_ms_) * 0.001f;
    compass_anim_last_ms_ = now;
    dt = (std::min)(dt, 0.1f);

    const float delta = shortest_angle_delta(compass_anim_yaw_, target_yaw);
    const float smooth = 1.f - expf(-dt * 14.f);
    compass_anim_yaw_ = normalize_degrees(compass_anim_yaw_ + delta * smooth);
}

bool EspModule::world_to_radar_point(const unity::vector3 &pos, const float view_yaw, const float cx, const float cy,
                                     const float range, const float scale, ImVec2 &out) const
{
    const float dx = pos.x - my_pos.x;
    const float dz = pos.z - my_pos.z;
    const float horiz_dist = sqrtf(dx * dx + dz * dz);
    if (horiz_dist < 0.01f)
        return false;

    constexpr float deg2rad = 3.14159265f / 180.f;
    const float rel = atan2f(dx, dz) - view_yaw * deg2rad;
    const float sin_r = sinf(rel);
    const float cos_r = cosf(rel);
    const float axis_denom = fmaxf(fabsf(sin_r), fabsf(cos_r));
    if (axis_denom < 0.0001f)
        return false;

    const float max_horiz_dist = range / axis_denom;
    if (horiz_dist > max_horiz_dist)
        return false;

    const float off_x = horiz_dist * sin_r * scale;
    const float off_y = -horiz_dist * cos_r * scale;
    out = {cx + off_x, cy + off_y};
    return true;
}

bool EspModule::player_moved_on_map(const unity::vector3 &current, const unity::vector3 &previous)
{
    constexpr float eps = 0.015f;
    const float dx = current.x - previous.x;
    const float dz = current.z - previous.z;
    return dx * dx + dz * dz > eps * eps;
}

ImU32 EspModule::col_alpha(const ImU32 col, const float opacity)
{
    const int a = static_cast<int>(((col >> IM_COL32_A_SHIFT) & 0xFF) * opacity);
    return (col & ~IM_COL32_A_MASK) | (static_cast<ImU32>(a) << IM_COL32_A_SHIFT);
}

ImU32 EspModule::col4_alpha(const ImVec4 &color, const float opacity)
{
    return ImGui::GetColorU32(ImVec4(color.x, color.y, color.z, color.w * opacity));
}

float EspModule::minimap_glyph_half_extent(ImFont *hud_font, const float font_size, const char *symbol)
{
    const ImVec2 size =
        hud_font ? hud_font->CalcTextSizeA(font_size, FLT_MAX, 0.f, symbol) : ImGui::CalcTextSize(symbol);
    return (std::max)(size.x, size.y) * 0.5f;
}

float EspModule::minimap_label_anchor_y(const ImVec2 &point, const float icon_font, const float height_dy,
                                        const float sf, ImFont *hud_font, const char *marker_symbol)
{
    const esp_text::minimap_marker_settings &mm = esp_text::minimap_markers();
    const float gap = 0.5f * sf;
    const char *sym = (marker_symbol && marker_symbol[0]) ? marker_symbol : mm.exfil.c_str();
    const float sym_half = minimap_glyph_half_extent(hud_font, icon_font, sym);
    float stack_bottom = point.y + sym_half;

    if (height_dy <= -1.f)
    {
        const float height_half = minimap_glyph_half_extent(hud_font, mm.size_height_down, mm.height_down.c_str());
        stack_bottom = point.y + sym_half + gap + height_half * 2.f;
    }

    return stack_bottom + gap;
}

void EspModule::draw_minimap_player_marker(ImDrawList *draw_list, const ImVec2 &origin, const float dir_x,
                                           const float dir_y, const float sf, const float opacity,
                                           const bool rotate_map) const
{
    float rotation_rad = 0.f;
    if (!rotate_map)
    {
        const float dir_len_sq = dir_x * dir_x + dir_y * dir_y;
        if (dir_len_sq > 0.0001f)
            rotation_rad = atan2f(dir_x, -dir_y);
    }

    // Draw the local player as a normal minimap arrow instead of a font glyph.
    // North-up maps rotate the arrow with the player; rotating maps keep it upright.
    const float size = 11.f * sf;
    const float sine = sinf(rotation_rad);
    const float cosine = cosf(rotation_rad);
    const auto point = [&](const float x, const float y) {
        return ImVec2(origin.x + x * cosine - y * sine, origin.y + x * sine + y * cosine);
    };

    const ImVec2 arrow[] = {point(0.f, -size), point(size * 0.74f, size * 0.78f), point(0.f, size * 0.36f),
                            point(-size * 0.74f, size * 0.78f)};
    const float clamped_opacity = (std::max)(0.f, (std::min)(1.f, opacity));
    const int alpha = static_cast<int>(255.f * clamped_opacity);
    const ImU32 fill = IM_COL32(72, 181, 222, alpha); // menu steel blue
    const ImU32 outline = IM_COL32(5, 19, 31, alpha);

    draw_list->AddConvexPolyFilled(arrow, IM_ARRAYSIZE(arrow), fill);
    draw_list->AddPolyline(arrow, IM_ARRAYSIZE(arrow), outline, 2.f * sf, ImDrawFlags_Closed);
}

void EspModule::rotate_draw_list_verts(ImDrawList *draw_list, const int vtx_start, const ImVec2 &center,
                                       const float rad)
{
    if (rad == 0.f)
        return;

    const float s = sinf(rad);
    const float c = cosf(rad);
    for (int i = vtx_start; i < draw_list->VtxBuffer.Size; ++i)
    {
        ImDrawVert &v = draw_list->VtxBuffer[i];
        const ImVec2 rel = {v.pos.x - center.x, v.pos.y - center.y};
        v.pos.x = center.x + rel.x * c - rel.y * s;
        v.pos.y = center.y + rel.x * s + rel.y * c;
    }
}

void EspModule::draw_minimap_symbol_marker(ImDrawList *draw_list, const ImVec2 &center, const char *symbol,
                                           const float font_size, const float opacity, const ImVec4 &color,
                                           const float rotation_rad) const
{
    if (!symbol || !symbol[0])
        return;

    ImFont *hud_font = menu::get_hud_font();
    const ImVec2 text_size =
        hud_font ? hud_font->CalcTextSizeA(font_size, FLT_MAX, 0.f, symbol) : ImGui::CalcTextSize(symbol);

    const ImVec2 top_left = {center.x - text_size.x * 0.5f, center.y - text_size.y * 0.5f};

    const ImVec4 tinted = ImVec4(color.x, color.y, color.z, color.w * opacity);
    const int vtx_start = draw_list->VtxBuffer.Size;

    if (esp_text::minimap_marker_outline_enabled())
    {
        esp_text::draw_outlined(draw_list, hud_font, font_size, top_left, tinted, symbol);
        rotate_draw_list_verts(draw_list, vtx_start, center, rotation_rad);
        return;
    }

    const ImU32 shadow_col = col_alpha(IM_COL32(0, 0, 0, 210), opacity);
    const ImU32 fill_col = col4_alpha(color, opacity);
    const ImVec2 shadow_offset = {0.8f, 0.8f};

    if (hud_font)
    {
        draw_list->AddText(hud_font, font_size, {top_left.x + shadow_offset.x, top_left.y + shadow_offset.y},
                           shadow_col, symbol);
        draw_list->AddText(hud_font, font_size, top_left, fill_col, symbol);
    }
    else
    {
        draw_list->AddText({top_left.x + shadow_offset.x, top_left.y + shadow_offset.y}, shadow_col, symbol);
        draw_list->AddText(top_left, fill_col, symbol);
    }

    rotate_draw_list_verts(draw_list, vtx_start, center, rotation_rad);
}

float EspModule::pick_grid_spacing(const float range)
{
    if (range >= 450.f)
        return 100.f;
    if (range >= 280.f)
        return 50.f;
    if (range >= 140.f)
        return 25.f;
    return 10.f;
}

void EspModule::draw_minimap_grid(ImDrawList *draw_list, const bool use_map, const minimap::map_bounds &display_bounds,
                                  const minimap::map_view_transform &view, const float map_yaw_deg, const float cx,
                                  const float cy, const float range, const float radar_scale, const float rx,
                                  const float ry, const float size, const float sf, const float opacity,
                                  const bool rotate_map) const
{
    // 2026-09-30. Crash #3 (00:15:41) faulted with a NULL read inside this function,
    // reached from draw_skeleton_entry_optic <- gameworld_update: i.e. while drawing a
    // radar point for a skeleton entry, which is what an NPC death triggers. Every
    // draw_list dereference below (AddLine in draw_world_line, and the frame rectangles)
    // was unguarded.
    //
    // This is also the radar branch, which is the ONLY branch that runs when the built-in
    // map assets are unavailable: with no map, use_map is false and the grid draws in
    // radar mode. The RCDATA reader was failing 22/22 on that run, so this was the common
    // case rather than the edge case, and it had no guard at all.
    //
    // The exact null is NOT established. The innermost frame resolved only to an unnamed
    // static (the PDB global stream carries no entry for a lambda), so this is defence in
    // depth on the one pointer every line here needs, not a proven fix.
    if (!draw_list)
        return;

    const float spacing = pick_grid_spacing(range);
    const float extent_scale = rotate_map ? 1.48f : 1.08f;
    const float extent = range * extent_scale;

    float grid_center_x = my_pos.x;
    float grid_center_z = my_pos.z;
    if (use_map && !minimap_follow_player_)
    {
        const float world_w = display_bounds.max_x - display_bounds.min_x;
        const float world_h = display_bounds.max_z - display_bounds.min_z;
        grid_center_x = display_bounds.min_x + minimap_center_u_ * world_w;
        grid_center_z = display_bounds.min_z + (1.f - minimap_center_v_) * world_h;
    }

    const auto draw_world_line = [&](const float x0, const float z0, const float x1, const float z1, const ImU32 col,
                                     const float thickness) {
        ImVec2 p0{};
        ImVec2 p1{};
        if (use_map)
        {
            if (!minimap::world_to_map_point(display_bounds, x0, z0, view, p0) ||
                !minimap::world_to_map_point(display_bounds, x1, z1, view, p1))
                return;
        }
        else
        {
            const unity::vector3 w0{x0, my_pos.y, z0};
            const unity::vector3 w1{x1, my_pos.y, z1};
            if (!world_to_radar_point(w0, map_yaw_deg, cx, cy, range, radar_scale, p0) ||
                !world_to_radar_point(w1, map_yaw_deg, cx, cy, range, radar_scale, p1))
                return;
        }

        draw_list->AddLine(p0, p1, col, thickness);
    };

    const auto is_major_line = [&](const float value) {
        const float major = spacing * 2.f;
        const float mod = fmodf(fabsf(value), major);
        return mod < 0.05f || major - mod < 0.05f;
    };

    const float start_x = floorf((grid_center_x - extent) / spacing) * spacing;
    for (float wx = start_x; wx <= grid_center_x + extent + 0.01f; wx += spacing)
    {
        const bool major = is_major_line(wx);
        const ImU32 col = col_alpha(major ? IM_COL32(210, 220, 230, 95) : IM_COL32(180, 190, 200, 45), opacity);
        const float thickness = (major ? 1.15f : 0.75f) * sf;
        draw_world_line(wx, grid_center_z - extent, wx, grid_center_z + extent, col, thickness);
    }

    const float start_z = floorf((grid_center_z - extent) / spacing) * spacing;
    for (float wz = start_z; wz <= grid_center_z + extent + 0.01f; wz += spacing)
    {
        const bool major = is_major_line(wz);
        const ImU32 col = col_alpha(major ? IM_COL32(210, 220, 230, 95) : IM_COL32(180, 190, 200, 45), opacity);
        const float thickness = (major ? 1.15f : 0.75f) * sf;
        draw_world_line(grid_center_x - extent, wz, grid_center_x + extent, wz, col, thickness);
    }
}

ImVec2 EspModule::square_compass_ring_point(const float cx, const float cy, const float outer_half, const float deg)
{
    float d = normalize_degrees(deg);
    const float side = outer_half * 2.f;

    if (d < 45.f)
    {
        const float t = (d + 45.f) / 90.f;
        return {cx - outer_half + t * side, cy - outer_half};
    }
    if (d < 135.f)
    {
        const float t = (d - 45.f) / 90.f;
        return {cx + outer_half, cy - outer_half + t * side};
    }
    if (d < 225.f)
    {
        const float t = (d - 135.f) / 90.f;
        return {cx + outer_half - t * side, cy + outer_half};
    }
    if (d < 315.f)
    {
        const float t = (d - 225.f) / 90.f;
        return {cx - outer_half, cy + outer_half - t * side};
    }

    const float t = (d - 315.f) / 90.f;
    return {cx - outer_half + t * side, cy - outer_half};
}

void EspModule::minimap_compass_padding(const float sf, float &pad_h, float &pad_v)
{
    const float frame = 20.f * sf;
    const float label_ring = 12.f * sf;
    const ImVec2 cardinal_sz = ImGui::CalcTextSize("N");
    const ImVec2 deg_sz = ImGui::CalcTextSize("315");
    const float label_half_w = (std::max)(cardinal_sz.x, deg_sz.x) * 0.5f;
    const float label_half_h = cardinal_sz.y * 0.5f;
    const float edge = frame + label_ring;
    pad_h = edge + label_half_w;
    pad_v = edge + label_half_h;
}

void EspModule::draw_minimap_compass_frame(ImDrawList *draw_list, const float rx, const float ry, const float size,
                                           const float sf, const float opacity, const float heading_deg,
                                           const bool rotate_map, const bool draw_backdrop,
                                           const ImVec4 &backdrop_color) const
{
    const float cx = rx + size * 0.5f;
    const float cy = ry + size * 0.5f;
    const float inner_half = size * 0.5f;
    const float pad = 20.f * sf;
    const float outer_half = inner_half + pad;
    const float frame_l = cx - outer_half;
    const float frame_t = cy - outer_half;
    const float frame_r = cx + outer_half;
    const float frame_b = cy + outer_half;
    const float inner_l = cx - inner_half;
    const float inner_t = cy - inner_half;
    const float inner_r = cx + inner_half;
    const float inner_b = cy + inner_half;

    const float flow_offset = rotate_map ? heading_deg : 0.f;
    const auto ring_pt = [&](const float deg, const float radius) -> ImVec2 {
        return square_compass_ring_point(cx, cy, radius, deg - flow_offset);
    };

    const ImU32 frame_bg = col4_alpha(backdrop_color, opacity);
    const ImU32 frame_line = col_alpha(IM_COL32(220, 228, 235, 220), opacity);
    const ImU32 tick_col = col_alpha(IM_COL32(190, 198, 208, 180), opacity);
    const ImU32 major_tick_col = col_alpha(IM_COL32(235, 240, 245, 230), opacity);
    const ImU32 north_col = col_alpha(IM_COL32(255, 70, 70, 220), opacity);

    if (draw_backdrop)
    {
        draw_list->AddRectFilled({frame_l, frame_t}, {frame_r, inner_t}, frame_bg);
        draw_list->AddRectFilled({frame_l, inner_b}, {frame_r, frame_b}, frame_bg);
        draw_list->AddRectFilled({frame_l, inner_t}, {inner_l, inner_b}, frame_bg);
        draw_list->AddRectFilled({inner_r, inner_t}, {frame_r, inner_b}, frame_bg);
    }
    draw_list->AddRect({frame_l, frame_t}, {frame_r, frame_b}, frame_line, 5.f * sf, 0, 1.4f * sf);

    for (int deg_i = 0; deg_i < 360; deg_i += 5)
    {
        const float deg = static_cast<float>(deg_i);
        const bool major = (deg_i % 15) == 0;
        const float tick_outer = outer_half;
        const float tick_inner = outer_half - (major ? 7.f : 4.f) * sf;

        const ImVec2 p_out = ring_pt(deg, tick_outer);
        const ImVec2 p_in = ring_pt(deg, tick_inner);
        draw_list->AddLine(p_in, p_out, major ? major_tick_col : tick_col, (major ? 1.4f : 0.9f) * sf);

        if (major && (deg_i % 90) != 0)
        {
            char deg_buf[8];
            snprintf(deg_buf, sizeof(deg_buf), "%d", deg_i);
            const ImVec2 label_pos = ring_pt(deg, outer_half + 10.f * sf);
            const ImVec2 text_size = ImGui::CalcTextSize(deg_buf);
            draw_list->AddText({label_pos.x - text_size.x * 0.5f, label_pos.y - text_size.y * 0.5f},
                               col_alpha(IM_COL32(200, 206, 214, 170), opacity), deg_buf);
        }
    }

    static const char *cardinals[] = {"N", "E", "S", "W"};
    static const float cardinal_deg[] = {0.f, 90.f, 180.f, 270.f};
    for (int i = 0; i < 4; ++i)
    {
        const ImVec2 pos = ring_pt(cardinal_deg[i], outer_half + 12.f * sf);
        const ImVec2 text_size = ImGui::CalcTextSize(cardinals[i]);
        const ImU32 col = i == 0 ? north_col : col_alpha(IM_COL32(220, 225, 232, 220), opacity);
        draw_list->AddText({pos.x - text_size.x * 0.5f, pos.y - text_size.y * 0.5f}, col, cardinals[i]);
    }

    const ImU32 marker_col = col_alpha(IM_COL32(255, 90, 70, 240), opacity);
    const ImVec2 marker_outer = ring_pt(heading_deg, outer_half - 1.f * sf);
    const ImVec2 marker_inner = ring_pt(heading_deg, inner_half + 3.f * sf);
    draw_list->AddLine(marker_inner, marker_outer, marker_col, 2.4f * sf);
    draw_list->AddCircleFilled(marker_outer, 2.6f * sf, marker_col);
}

void EspModule::draw_minimap_height_indicator(ImDrawList *draw_list, const ImVec2 &point, const float marker_y,
                                              const float player_y, const float marker_font, const char *marker_symbol,
                                              const float sf, const ImVec4 &color, const float opacity) const
{
    const float dy = marker_y - player_y;
    if (dy > -1.f && dy < 1.f)
        return;

    const bool above = dy >= 1.f;
    const esp_text::minimap_marker_settings &mm = esp_text::minimap_markers();
    ImFont *hud_font = menu::get_hud_font();
    const float gap = 0.5f * sf;
    const float sym_half = minimap_glyph_half_extent(hud_font, marker_font, marker_symbol);
    const char *height_symbol = above ? mm.height_up.c_str() : mm.height_down.c_str();
    const float glyph_font = above ? mm.size_height_up : mm.size_height_down;
    const float height_half = minimap_glyph_half_extent(hud_font, glyph_font, height_symbol);
    const float offset = sym_half + height_half + gap;
    const ImVec2 glyph_center = above ? ImVec2{point.x, point.y - offset} : ImVec2{point.x, point.y + offset};

    draw_minimap_symbol_marker(draw_list, glyph_center, height_symbol, glyph_font, opacity, color);
}

bool EspModule::is_point_inside_minimap(const ImVec2 &point, const float rx, const float ry, const float size,
                                        const float pad)
{
    return point.x >= rx - pad && point.x <= rx + size + pad && point.y >= ry - pad && point.y <= ry + size + pad;
}

void EspModule::draw_radar_marker_label(ImDrawList *draw_list, const ImVec2 &point, const ImVec4 &color,
                                        const std::string &text, const float font_size, const float opacity,
                                        const float clip_rx, const float clip_ry, const float clip_size,
                                        const float marker_icon_font, const float height_dy, const float sf) const
{
    if (text.empty())
        return;

    ImFont *hud_font = menu::get_hud_font();
    const ImVec2 text_size =
        hud_font ? hud_font->CalcTextSizeA(font_size, FLT_MAX, 0.f, text.c_str()) : ImGui::CalcTextSize(text.c_str());

    const float anchor_y = marker_icon_font > 0.f
                               ? minimap_label_anchor_y(point, marker_icon_font, height_dy, sf, hud_font)
                               : point.y + 5.f;
    ImVec2 top_left = {point.x - text_size.x * 0.5f, anchor_y};

    if (clip_size > 0.f)
    {
        const float clip_max_x = clip_rx + clip_size;
        const float clip_max_y = clip_ry + clip_size;
        top_left.x = (std::max)(clip_rx, (std::min)(top_left.x, clip_max_x - text_size.x));
        top_left.y = (std::max)(clip_ry, (std::min)(top_left.y, clip_max_y - text_size.y));
    }

    const ImVec4 tinted = ImVec4(color.x, color.y, color.z, color.w * opacity);
    esp_text::draw_simple_topleft(draw_list, hud_font, font_size, top_left, tinted, text);
}

bool EspModule::resolve_minimap_marker_point(const bool use_map, const minimap::map_bounds &display_bounds,
                                             const minimap::map_view_transform &view, const unity::vector3 &pos,
                                             const float map_yaw, const float cx, const float cy, const float range,
                                             const float radar_scale, const float rx, const float ry, const float size,
                                             ImVec2 &out) const
{
    if (use_map)
    {
        float u = 0.f;
        float v = 0.f;
        if (!minimap::world_to_uv(display_bounds, pos.x, pos.z, u, v))
            return false;
        if (u < 0.f || u > 1.f || v < 0.f || v > 1.f)
            return false;
        if (!minimap::world_to_map_point(display_bounds, pos.x, pos.z, view, out))
            return false;
    }
    else if (!world_to_radar_point(pos, map_yaw, cx, cy, range, radar_scale, out))
    {
        return false;
    }

    return is_point_inside_minimap(out, rx, ry, size, 2.f);
}

void EspModule::draw_radar_header_label(ImDrawList *draw_list, const ImVec2 &top_left, const std::string &text,
                                        const float font_size, const float opacity) const
{
    if (text.empty())
        return;

    // Always draw immediately — never via depth_sort queue (begin_frame clears pending).
    const ImVec4 color = ImVec4(1.f, 1.f, 1.f, 0.9f * opacity);
    ImFont *font = menu::get_hud_font();
    const ImU32 col = ImGui::GetColorU32(color);
    if (font)
        draw_list->AddText(font, font_size, top_left, col, text.c_str());
    else
        draw_list->AddText(top_left, col, text.c_str());
}

std::string EspModule::read_location_id(const Il2CppClass *game_world_class, Il2CppObjectInstance &game_world_instance)
{
    // THE FIELD SCAN AND THE get_LocationId PROPERTY FALLBACK BOTH LIVE IN
    // eft_api::read_location_id now.
    //
    // This copy used to be the only reader with the property fallback, and that
    // asymmetry is how the big map came up empty on a build where the location
    // id is exposed only as a property: the radar asked EspModule and got an
    // id, the big map asked eft_api and got "", and the big map's window never
    // opened. One reader, so the two views cannot disagree about which map they
    // are on.
    return eft_api::read_location_id(game_world_class, game_world_instance);
}

EspModule::minimap_layout EspModule::compute_minimap_layout(const float sf) const
{
    minimap_layout layout{};
    const float screen_w = menu::get_width();
    constexpr float fixed_margin = 24.f;

    float compass_pad_h = 0.f;
    float compass_pad_v = 0.f;
    if (minimap_module_self->radar_minimap_compass->get_value())
        minimap_compass_padding(sf, compass_pad_h, compass_pad_v);

    layout.size = eft_api::is_external_loot_inventory_open_cached() ? 120.f * sf
                                                                    : minimap_module_self->radar_size->get_value() * sf;

    // The layout controls are hidden.  Do not allow old saved values to
    // move the overlay away from its intended fixed upper-right anchor.
    layout.rx = screen_w - fixed_margin * sf - compass_pad_h - layout.size;
    layout.ry = fixed_margin * sf + compass_pad_v;

    return layout;
}

float EspModule::minimap_header_label_y(const float ry, const float size, const int corner)
{
    if (corner == 1)
        return ry + size + 4.f;
    return ry - 18.f;
}

void EspModule::handle_radar_window_input(const float rx, const float ry, const float size,
                                          const minimap::map_view_transform *view) const
{
    ImGuiIO &io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const bool hovered = mouse.x >= rx && mouse.x <= rx + size && mouse.y >= ry && mouse.y <= ry + size;

    if (!hovered)
    {
        minimap_dragging_ = false;
        return;
    }

    if (io.MouseWheel != 0.f)
    {
        // Multiplicative, like the big map's wheel: zooming is a ratio, so a
        // fixed step per notch crawls at 4x and leaps at 0.25x. set_value
        // clamps to the slider's own 0.25..4, which is the only place the
        // limits are written down.
        FloatSliderEditableValue *zoom = minimap_module_self->radar_zoom;
        const float current = zoom->get_value();
        const float next = current * (1.f + io.MouseWheel * 0.15f);
        if (next != current)
            zoom->set_value(next);
    }

    if (!view)
    {
        minimap_dragging_ = false;
        return;
    }

    if (io.MouseDown[0])
    {
        if (!minimap_dragging_)
        {
            minimap_dragging_ = true;
            minimap_drag_last_ = mouse;
        }
        else if (view->map_w > 1.f && view->map_h > 1.f)
        {
            const ImVec2 delta = {mouse.x - minimap_drag_last_.x, mouse.y - minimap_drag_last_.y};

            constexpr float drag_threshold = 4.f;
            if (fabsf(delta.x) > drag_threshold || fabsf(delta.y) > drag_threshold)
                minimap_follow_player_ = false;

            const ImVec2 uv_last = minimap::screen_to_map_uv(*view, minimap_drag_last_);
            const ImVec2 uv_now = minimap::screen_to_map_uv(*view, mouse);
            minimap_drag_last_ = mouse;

            minimap_center_u_ += uv_last.x - uv_now.x;
            minimap_center_v_ += uv_last.y - uv_now.y;
        }
    }
    else
    {
        minimap_dragging_ = false;
    }
}

void EspModule::scan_bot_corpses_for_minimap(Il2CppObjectInstance &game_world_instance,
                                             std::vector<EspModule::bot_corpse_marker> &out) const
{
    out.clear();
    if (!minimap_module_self || !minimap_module_self->radar->get_value() ||
        !minimap_module_self->radar_minimap_bot_corpses->get_value())
        return;

    Il2CppObject *game_world = game_world_instance.get_instance();
    if (!game_world)
        return;
    const ULONGLONG now = GetTickCount64();
    // Shared event-driven store (OnLootSpawn dirty edge + 5 s heal), not a
    // direct GameWorld list read on this scan's own clock.
    eft_api::loot_items::maybe_heal(game_world, now);
    // The range the RADAR is currently covering, not a separate number: this
    // cull exists to skip the scan work for corpses the radar would not draw,
    // so it has to use the same view distance the radar uses.
    const float range = minimap_module_self->render_range_meters();
    const float max_dist_sq = range * range;
    constexpr ULONGLONG ai_profile_refresh_ms = 3000;
    if (now - bot_corpse_ai_profiles_ms_ >= ai_profile_refresh_ms)
    {
        eft_api::collect_ai_profile_ids(game_world, bot_corpse_ai_profiles_);
        bot_corpse_ai_profiles_ms_ = now;
    }

    out.reserve(16);
    for (Il2CppObject *loot_obj : eft_api::loot_items::live_view())
    {
        if (!loot_obj || !eft_api::class_name_contains(loot_obj, "Corpse"))
            continue;
        if (!eft_api::try_is_bot_corpse(loot_obj, game_world, &bot_corpse_ai_profiles_))
            continue;

        Il2CppObject *game_object = unity::component_get_game_object(loot_obj);
        if (!game_object)
            continue;
        Il2CppObject *transform = unity::gameobject_get_transform(game_object);
        if (!transform)
            continue;

        const unity::vector3 pos = unity::transform_get_pos(transform);
        const float dx = my_pos.x - pos.x;
        const float dy = my_pos.y - pos.y;
        const float dz = my_pos.z - pos.z;
        const float dist_sq = dx * dx + dy * dy + dz * dz;
        if (dist_sq > max_dist_sq)
            continue;

        out.push_back({pos, sqrtf(dist_sq)});
    }
}

// The three categories the shipped map configs carry. Colours match the
// DynamicMaps source (door_with_lock yellow, the teal switch/secret pair) so a
// screenshot of one is readable against the other. Anything unrecognised draws
// white rather than not at all: a new category in the data should be visible
// and mis-coloured, never invisible.
static ImVec4 static_marker_color(const std::string& category) {
    if (category == "LockedDoor")
        return {1.f, 0.92f, 0.02f, 1.f};
    if (category == "Switch")
        return {0.1f, 0.6f, 0.6f, 1.f};
    if (category == "Secret")
        return {0.75f, 0.35f, 0.85f, 1.f};
    return {1.f, 1.f, 1.f, 1.f};
}

// The three quest colours are one glyph, so the legend has to name what the
// COLOUR means; the big map's pickables carry the kind for the same reason the
// hover needs a name. Same mapping as quest_poi_color() below, kept next to the
// static-category equivalent so the two tables are read together.
static big_map_markers::kind quest_marker_kind(const quest_esp::poi_type type) {
    switch (type)
    {
    case quest_esp::poi_type::find:
        return big_map_markers::kind::quest_find;
    case quest_esp::poi_type::place:
        return big_map_markers::kind::quest_place;
    case quest_esp::poi_type::visit:
        break;
    }
    return big_map_markers::kind::quest_visit;
}

// ---------------------------------------------------------------------------
// Static marker placement check -- added 2026-10-14.
//
// The one thing the step-5 integrity tests CANNOT prove is the question that
// matters: a marker whose position is inside the map bounds can still be metres
// from the door it names. The bounds check proves "on the right map"; only a
// comparison against the game's own doors proves "on the right door". That was
// left as a first-raid eyeball check, and an eyeball check on 34 markers across
// eleven maps is exactly the kind of thing that quietly never happens.
//
// So the module answers it: once per map entry (DEBUG-gated), enumerate
// EFT.Interactive.Door -- the same enumeration DoorsModule uses to unlock them
// -- and report each LockedDoor marker's nearest door and the distance. The
// per-map summary line is the gate: a map where every marker sits within a few
// metres of a door is verified; the worst-case line says where to look.
//
// DEBUG-GATED so the default build pays nothing: the door enumeration plus a
// world position per door is a few hundred managed calls, which is free once
// per raid and not free per frame. With DEBUG off this function's first line
// returns and none of its arguments are built.
// ---------------------------------------------------------------------------
static void verify_static_marker_placement(const std::string& location_id,
                                           const Il2CppClass* game_world_class) {
    if (!logger::debug_enabled() || location_id.empty() || !game_world_class)
        return;

    const std::shared_ptr<const minimap::map_config> cfg = minimap::find_config(location_id);
    if (!cfg)
        return;

    std::size_t door_markers = 0;
    for (const auto& m : cfg->static_markers)
        if (m.category == "LockedDoor")
            ++door_markers;
    if (door_markers == 0)
        return; // nothing this check knows how to verify on this map

    // The game's own door list, via the same type DoorsModule unlocks.
    Il2CppObject* door_type =
        il2utils::get_system_type(game_world_class->image, "EFT.Interactive", "Door");
    if (!door_type) {
        logger::debug("marker-door: map={} doors=UNKNOWN -- EFT.Interactive.Door "
                      "did not resolve; placement unverified this session", location_id);
        return;
    }
    // Shared walk (module/scene_search.h): locked_doors::scan_doors asks for the same Door
    // type on the same location edge, so whichever of the two runs second reuses the list
    // instead of walking the scene twice. kDoorSceneShareMs is the freshness bound; this
    // check only exists to VERIFY marker placement, and door membership is static within a
    // location.
    const scene_search::view door_view = scene_search::find_objects(door_type, false,
        GetTickCount64(), locked_doors::kDoorSceneShareMs);
    const size_t door_count = door_view.objects.size();
    if (door_count == 0) {
        logger::debug("marker-door: map={} doors=0 -- no Door objects in the scene; placement unverified", location_id);
        return;
    }

    struct door_ref {
        unity::vector3 pos{};
        std::string name;
    };
    std::vector<door_ref> door_refs;
    door_refs.reserve(door_count);
    for (size_t i = 0; i < door_count; ++i) {
        Il2CppObject* door = door_view.objects[i];
        if (!eft_api::is_live_object(door)) {
            static bool logged = false;
            if (!logged) {
                logged = true;
                logger::info("liveness: marker-door scan skipped a dead Door element");
            }
            continue;
        }
        Il2CppObject* go = unity::component_get_game_object(door);
        if (!go)
            continue;
        Il2CppObject* tr = unity::gameobject_get_transform(go);
        if (!tr)
            continue;
        door_refs.push_back({unity::transform_get_pos(tr), unity::get_name(go)});
    }
    if (door_refs.empty()) {
        logger::debug("marker-door: map={} doors=0 -- no door transforms read; "
                      "placement unverified", location_id);
        return;
    }

    // Same mapping the draw path uses (read_dynamic_maps_position is the single
    // place it lives), so a disagreement here is a data disagreement and not a
    // convention mismatch between the two paths.
    std::size_t within_2m = 0;
    std::size_t within_5m = 0;
    std::size_t no_door = 0;
    float worst_dist = -1.f;
    std::string worst_text;
    for (const auto& marker : cfg->static_markers) {
        if (marker.category != "LockedDoor")
            continue;
        const unity::vector3 pos{marker.x, marker.y, marker.z};

        float best = 1e30f;
        const door_ref* best_ref = nullptr;
        for (const auto& d : door_refs) {
            const float dx = pos.x - d.pos.x;
            const float dy = pos.y - d.pos.y;
            const float dz = pos.z - d.pos.z;
            const float dist_sq = dx * dx + dy * dy + dz * dz;
            if (dist_sq < best) {
                best = dist_sq;
                best_ref = &d;
            }
        }
        const float dist = sqrtf(best);
        if (dist <= 2.f)
            ++within_2m;
        if (dist <= 5.f)
            ++within_5m;
        if (!best_ref) {
            ++no_door;
            continue;
        }
        if (dist > worst_dist) {
            worst_dist = dist;
            worst_text = marker.text;
        }
        logger::debug("marker-door: map={} '{}' at ({:.0f} {:.0f} {:.0f}) nearest='{}' dist={:.1f}m",
                      location_id, marker.text, pos.x, pos.y, pos.z, best_ref->name, dist);
    }

    logger::debug("marker-door: map={} markers={} doors={} within_2m={} within_5m={} unmatched={} worst={:.1f}m ('{}')",
                  location_id, door_markers, door_refs.size(), within_2m, within_5m, no_door,
                  worst_dist, worst_text);
}

void EspModule::draw_radar_overlay(ImDrawList *draw_list, const std::vector<EspModule::player> &players,
                                   const std::vector<EspModule::exfil> &exfils,
                                   const std::vector<EspModule::transit> &transits,
                                   const std::vector<quest_esp::poi_entry> &quest_pois,
                                   const std::vector<EspModule::bot_corpse_marker> &bot_corpses,
                                   const std::vector<EspModule::switch_entry> &switches,
                                   const float view_yaw) const
{
    const float sf = menu::get_scale_factor();
    const minimap_layout layout = compute_minimap_layout(sf);
    const float size = layout.size;
    const float rx = layout.rx;
    const float ry = layout.ry;
    const float opacity =
        (std::min)(1.f, (std::max)(0.f, minimap_module_self->radar_minimap_opacity->get_value() / 100.f));
    // The zoom control scales a fixed 75 m base view, and the module owns that
    // arithmetic (MinimapModule::render_range_meters) so the drag maths, the
    // corpse cull and the picture all cover the same ground. A literal here is
    // what made the old Range slider a control that changed nothing.
    const float range = minimap_module_self->render_range_meters();
    // Map Display is hidden in the streamlined UI.  Always render the
    // available abstract map instead of inheriting a legacy false value.
    const bool show_map_texture = true;
    const bool rotate = minimap_module_self->radar_minimap_rotate->get_value();
    const bool calibrate = minimap::editor_state().minimap_calibrate;
    const float map_yaw = rotate ? view_yaw : 0.f;
    const float cx = rx + size * 0.5f;
    const float cy = ry + size * 0.5f;
    const float half = size * 0.5f;
    const float radar_scale = half / range;
    const esp_text::minimap_marker_settings &mm = esp_text::minimap_markers();
    const float label_font = esp_text::minimap_label_font_size();

    const minimap::map_floor *floor = nullptr;
    minimap::map_bounds display_bounds{};
    minimap::map_view_transform view{};
    bool use_map = false;

    {
        const int style_idx = minimap_module_self->radar_minimap_style->get_value();
        minimap::set_map_style(style_idx >= 1 ? minimap::map_style::satellite_style
                                              : minimap::map_style::abstract_style);
        minimap::request_active_map(current_location_id);

        uint32_t map_w = 0;
        uint32_t map_h = 0;
        if (minimap::get_active_floor(my_pos.x, my_pos.y, my_pos.z, floor) && minimap::is_map_ready() && floor &&
            minimap::get_active_display_bounds(display_bounds) && minimap::get_map_size(map_w, map_h))
        {
            float player_u = 0.5f;
            float player_v = 0.5f;
            minimap::world_to_uv(display_bounds, my_pos.x, my_pos.z, player_u, player_v);

            if (!minimap_follow_player_ && minimap_has_last_player_pos_ &&
                player_moved_on_map(my_pos, minimap_last_player_pos_))
                minimap_follow_player_ = true;

            if (minimap_follow_player_)
            {
                minimap_center_u_ = player_u;
                minimap_center_v_ = player_v;
            }

            minimap_last_player_pos_ = my_pos;
            minimap_has_last_player_pos_ = true;

            if (minimap::build_map_view(display_bounds, map_w, map_h, rx, ry, size, minimap_center_u_,
                                        minimap_center_v_, range, map_yaw, rotate, view))
            {
                use_map = true;
                handle_radar_window_input(rx, ry, size, &view);
            }
        }
    }

    if (!use_map)
        handle_radar_window_input(rx, ry, size, nullptr);

    // Same call path as the crash, guarded for the same reason: minimap_module_self is a
    // module pointer and radar_minimap_backdrop is a ConfigValue*, so each of these two
    // lines is a double dereference with nothing in front of it. And draw_list is about
    // to be dereferenced immediately below and again inside draw_minimap_grid.
    if (!minimap_module_self || !draw_list)
        return;

    const bool draw_backdrop = minimap_module_self->radar_minimap_backdrop->get_value();
    const ImVec4 backdrop_color = minimap_module_self->radar_minimap_backdrop_color->get_value();

    draw_list->PushClipRect({rx, ry}, {rx + size, ry + size}, true);
    if (draw_backdrop)
    {
        draw_list->AddRectFilled({rx, ry}, {rx + size, ry + size}, col4_alpha(backdrop_color, opacity), 4.f);
    }

    if (use_map && show_map_texture)
        minimap::draw_active_map(draw_list, view, opacity);

    if (minimap_module_self->radar_minimap_grid->get_value())
    {
        const float grid_opacity = opacity * (minimap_module_self->radar_minimap_grid_opacity->get_value() / 100.f);
        draw_minimap_grid(draw_list, use_map && floor, display_bounds, view, map_yaw, cx, cy, range, radar_scale, rx,
                          ry, size, sf, grid_opacity, rotate);
    }

    if (use_map && floor && minimap::editor_show_zone_outlines())
    {
        const minimap::map_editor_state &map_editor = minimap::editor_state();
        minimap::draw_overlay_zone_outlines(draw_list, *floor, view, map_editor.overlay_layers, opacity,
                                            map_editor.selected_overlay);
    }

    constexpr float deg2rad = 3.14159265f / 180.f;
    const float view_yaw_rad = view_yaw * deg2rad;

    if (use_map && floor)
    {
        ImVec2 player_point{};
        if (minimap::world_to_map_point(display_bounds, my_pos.x, my_pos.z, view, player_point))
        {
            float dir_x = sinf(view_yaw_rad);
            float dir_y = -cosf(view_yaw_rad);
            const float ahead_x = my_pos.x + sinf(view_yaw_rad) * 6.f;
            const float ahead_z = my_pos.z + cosf(view_yaw_rad) * 6.f;
            ImVec2 ahead_point{};
            if (minimap::world_to_map_point(display_bounds, ahead_x, ahead_z, view, ahead_point))
            {
                dir_x = ahead_point.x - player_point.x;
                dir_y = ahead_point.y - player_point.y;
            }

            draw_minimap_player_marker(draw_list, player_point, dir_x, dir_y, sf, opacity, rotate);
            if (calibrate)
            {
                char buf[128];
                snprintf(buf, sizeof(buf), "You [%.0f,%.1f,%.0f]", my_pos.x, my_pos.y, my_pos.z);
                draw_radar_marker_label(draw_list, player_point, ImVec4(1.f, 1.f, 1.f, 1.f), buf, label_font, opacity,
                                        0.f, 0.f, 0.f, mm.size_player, 0.f, sf);
            }
        }
    }
    else
    {
        draw_minimap_player_marker(draw_list, {cx, cy}, sinf(view_yaw_rad), -cosf(view_yaw_rad), sf, opacity, rotate);
        if (calibrate)
        {
            char buf[128];
            snprintf(buf, sizeof(buf), "You [%.0f,%.1f,%.0f]", my_pos.x, my_pos.y, my_pos.z);
            draw_radar_marker_label(draw_list, {cx, cy}, ImVec4(1.f, 1.f, 1.f, 1.f), buf, label_font, opacity, 0.f, 0.f,
                                    0.f, mm.size_player, 0.f, sf);
        }
    }

    if (minimap_module_self->radar_minimap_quest_esp->get_value())
    {
        const float max_dist = quest_esp_distance->get_value();
        for (const auto &poi : quest_pois)
        {
            if (my_pos.distance(poi.pos) > max_dist)
                continue;

            const ImVec4 color = quest_poi_color(poi.type);

            ImVec2 point{};
            if (!resolve_minimap_marker_point(use_map && floor, display_bounds, view, poi.pos, map_yaw, cx, cy, range,
                                              radar_scale, rx, ry, size, point))
                continue;

            draw_minimap_symbol_marker(draw_list, point, mm.quest.c_str(), mm.size_quest, opacity, color);
            draw_minimap_height_indicator(draw_list, point, poi.pos.y, my_pos.y, mm.size_quest, mm.quest.c_str(), sf,
                                          color, opacity);

            if (minimap_module_self->radar_minimap_quest_names->get_value() || calibrate)
            {
                char buf[160];
                if (calibrate)
                    snprintf(buf, sizeof(buf), "%s [%.0f,%.0f]", poi.quest_name.c_str(), poi.pos.x, poi.pos.z);
                else
                    snprintf(buf, sizeof(buf), "%s", poi.quest_name.c_str());
                draw_radar_marker_label(draw_list, point, color, buf, label_font, opacity, rx, ry, size, mm.size_quest,
                                        poi.pos.y - my_pos.y, sf);
            }
        }
    }

    if (minimap_module_self->radar_exfils->get_value())
    {
        for (const auto &exfil : exfils)
        {
            ImVec2 point{};
            if (!resolve_minimap_marker_point(use_map && floor, display_bounds, view, exfil.pos3d, map_yaw, cx, cy,
                                              range, radar_scale, rx, ry, size, point))
                continue;

            const ImVec4 color = extracts_color->get_value();
            draw_minimap_symbol_marker(draw_list, point, mm.exfil.c_str(), mm.size_exfil, opacity, color);
            draw_minimap_height_indicator(draw_list, point, exfil.pos3d.y, my_pos.y, mm.size_exfil, mm.exfil.c_str(),
                                          sf, color, opacity);

            std::string label = exfil.parts.name;
            if (calibrate)
            {
                char buf[128];
                snprintf(buf, sizeof(buf), "%s [%.0f,%.0f]", exfil.parts.name.c_str(), exfil.pos3d.x, exfil.pos3d.z);
                label = buf;
            }
            draw_radar_marker_label(draw_list, point, color, label, label_font, opacity, rx, ry, size, mm.size_exfil,
                                    exfil.pos3d.y - my_pos.y, sf);
        }

        for (const auto &transit : transits)
        {
            ImVec2 point{};
            if (!resolve_minimap_marker_point(use_map && floor, display_bounds, view, transit.pos3d, map_yaw, cx, cy,
                                              range, radar_scale, rx, ry, size, point))
                continue;

            const ImVec4 color = transits_color->get_value();
            draw_minimap_symbol_marker(draw_list, point, mm.transit.c_str(), mm.size_transit, opacity, color);
            draw_minimap_height_indicator(draw_list, point, transit.pos3d.y, my_pos.y, mm.size_transit,
                                          mm.transit.c_str(), sf, color, opacity);

            std::string label = transit.name;
            if (calibrate)
            {
                char buf[128];
                snprintf(buf, sizeof(buf), "%s [%.0f,%.0f]", transit.name.c_str(), transit.pos3d.x, transit.pos3d.z);
                label = buf;
            }
            draw_radar_marker_label(draw_list, point, color, label, label_font, opacity, rx, ry, size, mm.size_transit,
                                    transit.pos3d.y - my_pos.y, sf);
        }
    }

    if (minimap_module_self->radar_switches->get_value() && !switches.empty())
    {
        for (const auto &sw : switches)
        {
            ImVec2 point{};
            if (!resolve_minimap_marker_point(use_map && floor, display_bounds, view, sw.pos3d, map_yaw, cx, cy,
                                              range, radar_scale, rx, ry, size, point))
                continue;
            const ImVec4 sw_color = sw.is_on
                ? ImVec4(0.30f, 0.90f, 0.30f, 1.f)
                : ImVec4(0.80f, 0.30f, 0.30f, 1.f);
            draw_minimap_symbol_marker(draw_list, point, mm.switch_.c_str(), mm.size_switch, opacity, sw_color);
            draw_minimap_height_indicator(draw_list, point, sw.pos3d.y, my_pos.y, mm.size_switch,
                                          mm.switch_.c_str(), sf, sw_color, opacity);
            std::string label = sw.name;
            if (calibrate)
            {
                char buf[128];
                snprintf(buf, sizeof(buf), "%s [%.0f,%.0f]", sw.name.c_str(), sw.pos3d.x, sw.pos3d.z);
                label = buf;
            }
            draw_radar_marker_label(draw_list, point, sw_color, label, label_font, opacity, rx, ry, size,
                                    mm.size_switch, sw.pos3d.y - my_pos.y, sf);
        }
    }

    if (minimap_module_self->radar_minimap_bots->get_value())
    {
        for (const auto &p : players)
        {
            ImVec2 point{};
            if (!resolve_minimap_marker_point(use_map && floor, display_bounds, view, p.pos3d, map_yaw, cx, cy, range,
                                              radar_scale, rx, ry, size, point))
                continue;

            const ImVec4 col = p.kind == eft_api::npc_kind::pmc ? player_color->get_value() : get_npc_color(p.kind);
            draw_minimap_symbol_marker(draw_list, point, mm.entity.c_str(), mm.size_entity, opacity, col);
            draw_minimap_height_indicator(draw_list, point, p.pos3d.y, my_pos.y, mm.size_entity, mm.entity.c_str(), sf,
                                          col, opacity);

            if (minimap_module_self->radar_minimap_bot_names->get_value())
            {
                const std::string &name_text = !p.name_utf8.empty() ? p.name_utf8 : p.label_utf8;
                if (!name_text.empty())
                {
                    draw_radar_marker_label(draw_list, point, col, name_text, label_font, opacity, rx, ry, size,
                                            mm.size_entity, p.pos3d.y - my_pos.y, sf);
                }
            }
            else if (calibrate)
            {
                char buf[128];
                snprintf(buf, sizeof(buf), "%s [%.0f,%.0f]", p.name_utf8.c_str(), p.pos3d.x, p.pos3d.z);
                draw_radar_marker_label(draw_list, point, col, buf, label_font, opacity, rx, ry, size, mm.size_entity,
                                        p.pos3d.y - my_pos.y, sf);
            }
        }
    }

    if (minimap_module_self->radar_minimap_bot_corpses->get_value())
    {
        const ImVec4 corpse_col = minimap_module_self->radar_minimap_bot_corpse_color->get_value();
        for (const auto &corpse : bot_corpses)
        {
            ImVec2 point{};
            if (!resolve_minimap_marker_point(use_map && floor, display_bounds, view, corpse.pos3d, map_yaw, cx, cy,
                                              range, radar_scale, rx, ry, size, point))
                continue;

            draw_minimap_symbol_marker(draw_list, point, mm.entity.c_str(), mm.size_entity, opacity, corpse_col);
            draw_minimap_height_indicator(draw_list, point, corpse.pos3d.y, my_pos.y, mm.size_entity, mm.entity.c_str(),
                                          sf, corpse_col, opacity);
        }
    }

    // ---------------------------------------------------------------------------
    // Static markers and labels -- bigmap plan step 5.
    //
    // Both come from the active map's CONFIG, so this is the one radar layer
    // with no live game state behind it and nothing that can desync. That is
    // also why Extracts and Transits are not here: those are read live above,
    // and a static copy would silently disagree with them.
    //
    // find_config returns an OWNING shared_ptr (its own comment explains why),
    // so a map reload on the game thread mid-draw cannot invalidate the vectors
    // being iterated -- the render thread holds the config alive.
    // ---------------------------------------------------------------------------
    if (minimap_module_self->radar_minimap_static_markers->get_value())
    {
        const std::shared_ptr<const minimap::map_config> static_cfg =
            minimap::find_config(current_location_id);
        if (static_cfg)
        {
            for (const auto& marker : static_cfg->static_markers)
            {
                unity::vector3 pos{};
                pos.x = marker.x;
                pos.y = marker.y;
                pos.z = marker.z;

                ImVec2 point{};
                if (!resolve_minimap_marker_point(use_map && floor, display_bounds, view, pos, map_yaw, cx, cy,
                                                  range, radar_scale, rx, ry, size, point))
                    continue;

                const ImVec4 color = static_marker_color(marker.category);
                draw_list->AddCircleFilled(point, (std::max)(1.5f, 2.5f * sf), ImGui::GetColorU32(color), 8);
                // height_dy is the same offset the exfil labels use: it pushes
                // the text down when the marker sits above the player, so a
                // door on another floor reads as "not on my level" rather than
                // as a wrong position.
                draw_radar_marker_label(draw_list, point, color, marker.text, label_font, opacity, rx, ry, size,
                                        0.f, marker.y - my_pos.y, sf);
            }

            if (minimap_module_self->radar_minimap_labels->get_value())
            {
                // Dimmer than a marker label on purpose: place names are context,
                // not state, and at Streets' 46 labels they must not compete with
                // the things that can kill you.
                const ImVec4 name_color = {0.78f, 0.78f, 0.78f, 0.9f * opacity};
                for (const auto& label : static_cfg->labels)
                {
                    unity::vector3 pos{};
                    pos.x = label.x;
                    pos.y = label.y;
                    pos.z = label.z;

                    ImVec2 point{};
                    if (!resolve_minimap_marker_point(use_map && floor, display_bounds, view, pos, map_yaw, cx, cy,
                                                      range, radar_scale, rx, ry, size, point))
                        continue;

                    draw_radar_marker_label(draw_list, point, name_color, label.text, label_font, opacity, rx, ry,
                                            size, 0.f, 0.f, sf);
                }
            }
        }
    }

    draw_list->PopClipRect();

    if (minimap_module_self->radar_minimap_compass->get_value())
    {
        update_compass_anim(view_yaw);
        draw_minimap_compass_frame(draw_list, rx, ry, size, sf, opacity, compass_anim_yaw_, rotate, draw_backdrop,
                                   backdrop_color);
    }
    else
    {
        draw_list->AddRect({rx, ry}, {rx + size, ry + size}, col_alpha(IM_COL32(255, 255, 255, 200), opacity), 4.f);
    }

    const std::string floor_label = use_map ? minimap::get_minimap_floor_label() : std::string();
    const std::string &location_label =
        !current_location_display_name.empty() ? current_location_display_name : current_location_id;
    const std::string &map_status = minimap::get_status_message();
    // Soft bg failures still leave use_map=true; surface the note in the header.
    const bool bg_warn =
        map_status.find("SVG") != std::string::npos || map_status.find("tile") != std::string::npos ||
        map_status.find("Satellite") != std::string::npos || map_status.find("not found") != std::string::npos ||
        map_status.find("unavailable") != std::string::npos || map_status.find("failed") != std::string::npos;
    char label[320];
    if (use_map && calibrate)
    {
        if (bg_warn)
            snprintf(label, sizeof(label), "Entities: %zu | %s | %s | Y:%.1f | Range: %dm | %s", players.size(),
                     location_label.c_str(), floor_label.c_str(), my_pos.y, static_cast<int>(range),
                     map_status.c_str());
        else
            snprintf(label, sizeof(label), "Entities: %zu | %s | %s | Y:%.1f | Range: %dm", players.size(),
                     location_label.c_str(), floor_label.c_str(), my_pos.y, static_cast<int>(range));
    }
    else if (use_map)
    {
        if (bg_warn)
            snprintf(label, sizeof(label), "Entities: %zu | %s | %s | Range: %dm | %s", players.size(),
                     location_label.c_str(), floor_label.c_str(), static_cast<int>(range), map_status.c_str());
        else
            snprintf(label, sizeof(label), "Entities: %zu | %s | %s | Range: %dm", players.size(),
                     location_label.c_str(), floor_label.c_str(), static_cast<int>(range));
    }
    else
    {
        snprintf(label, sizeof(label), "Entities: %zu | Range: %dm | %s", players.size(), static_cast<int>(range),
                 map_status.c_str());
    }

    draw_radar_header_label(draw_list, {rx, minimap_header_label_y(ry, size, 1)}, label, label_font, opacity);
}

// ---------------------------------------------------------------------------
// Big-map markers -- bigmap plan 4.3.
//
// Every line below has a counterpart in draw_radar_overlay, and that is
// deliberate: the two views must not disagree about what an extract looks like,
// how high off the floor a marker is, or which side a label sits on. The only
// things that differ are the ones that CANNOT be shared:
//
//   1. There is no no-map-loaded fallback. The radar can draw entities with no
//      map at all (radially around its centre), which is what resolve_minimap_-
//      marker_point's else-branch is for. MapModule::draw_overlay returns before
//      calling this when no map is loaded, so that path would be dead code here.
//   2. The clip rectangle is the map window, not the radar square. The radar's
//      helpers take a SQUARE clip (rx, ry, clip_size), and the window is square,
//      so the same call shape works -- but the numbers differ and that is the
//      caller's, not ours.
//   3. No distance cull. The radar hides anything past quest_esp_distance
//      because a 75 m window cannot show it usefully; a whole-map view exists
//      precisely to show it, so culling there would make the map lie about what
//      is on it.
// ---------------------------------------------------------------------------
void EspModule::draw_big_map_markers(const big_map_marker_context &ctx, const std::string &location_id,
                                     const std::vector<EspModule::switch_entry> &switches) const
{
    // Reset first, so the counters describe THIS call and not the last one.
    // A stale count here would be a number that is confidently wrong, which is
    // the worst kind. The click targets go with them, and BEFORE the guard
    // below: a frame that draws no window at all must leave nothing clickable,
    // or a click would teleport to a marker that is not on the screen.
    big_map_static_drawn_ = 0;
    big_map_labels_drawn_ = 0;
    big_map_extracts_drawn_ = 0;
    big_map_transits_drawn_ = 0;
    big_map_players_drawn_ = 0;
    big_map_pickables_.clear();

    if (!ctx.draw_list)
        return;

    const float sf = menu::get_scale_factor();
    const esp_text::minimap_marker_settings &mm = esp_text::minimap_markers();
    const float label_font = esp_text::minimap_label_font_size();
    constexpr float opacity = 1.f;

    // Same shape as the radar's: the map bounds are the clip test, so a marker
    // outside the published map is not drawn at all rather than drawn at a
    // wrapped or clamped position.
    const float clip_rx = ctx.clip_min.x;
    const float clip_ry = ctx.clip_min.y;
    const float clip_size = ctx.clip_max.x - ctx.clip_min.x;

    const auto to_point = [&](const unity::vector3 &pos, ImVec2 &out) {
        float u = 0.f;
        float v = 0.f;
        if (!minimap::world_to_uv(ctx.bounds, pos.x, pos.z, u, v))
            return false;
        if (u < 0.f || u > 1.f || v < 0.f || v > 1.f)
            return false;
        if (!minimap::world_to_map_point(ctx.bounds, pos.x, pos.z, ctx.view, out))
            return false;
        return is_point_inside_minimap(out, clip_rx, clip_ry, clip_size, 2.f);
    };

    // The live-scanned layers (exfil/transit/player) can legitimately sit OFF
    // the published map rectangle -- a transit BTR spawns off-map, and an
    // extract's trigger origin can land just past the bounds. For those, an
    // out-of-bounds projection is CLAMPED to the map rectangle's nearest border
    // instead of culled, so the marker appears on the edge rather than vanish.
    //
    // In-bounds positions take the exact same path as to_point (world_to_uv
    // then map_uv_to_screen), so nothing that already projects is changed. The
    // final screen-clip test is still applied: a clamped point the current
    // zoom/pan has moved off the viewport is culled like any off-screen marker.
    const auto to_point_clamped = [&](const unity::vector3 &pos, ImVec2 &out) {
        // The un-clamped path culls a NaN for free -- it fails the clip test --
        // but a NaN would clamp to a corner here, so the non-finite cull has to
        // be explicit.
        if (!std::isfinite(pos.x) || !std::isfinite(pos.z))
            return false;
        float u = 0.f;
        float v = 0.f;
        if (!minimap::world_to_uv(ctx.bounds, pos.x, pos.z, u, v))
            return false;
        u = (std::min)(1.f, (std::max)(0.f, u));
        v = (std::min)(1.f, (std::max)(0.f, v));
        out = minimap::map_uv_to_screen(ctx.view, u, v);
        return is_point_inside_minimap(out, clip_rx, clip_ry, clip_size, 2.f);
    };

    const auto draw_label = [&](const ImVec2 &point, const ImVec4 &color, const std::string &text,
                                const float marker_font, const float height_dy) {
        draw_radar_marker_label(ctx.draw_list, point, color, text, label_font, opacity, clip_rx, clip_ry, clip_size,
                                marker_font, height_dy, sf);
    };

    if (ctx.show_quest && quest_poi_store)
    {
        for (const auto &poi : *quest_poi_store)
        {
            ImVec2 point{};
            if (!to_point(poi.pos, point))
                continue;

            const ImVec4 color = quest_poi_color(poi.type);
            big_map_pickables_.push_back({point, poi.pos, quest_marker_kind(poi.type), poi.quest_name});
            draw_minimap_symbol_marker(ctx.draw_list, point, mm.quest.c_str(), mm.size_quest, opacity, color);
            draw_minimap_height_indicator(ctx.draw_list, point, poi.pos.y, ctx.player_pos.y, mm.size_quest,
                                          mm.quest.c_str(), sf, color, opacity);

            if (ctx.show_quest_names)
                draw_label(point, color, poi.quest_name, mm.size_quest, poi.pos.y - ctx.player_pos.y);
        }
    }

    if (ctx.show_extracts)
    {
        const ImVec4 exfil_color = extracts_color->get_value();
        if (exfil_store)
        {
            for (const auto &exfil : *exfil_store)
            {
                ImVec2 point{};
                if (!to_point_clamped(exfil.pos3d, point))
                    continue;

                ++big_map_extracts_drawn_;
                big_map_pickables_.push_back(
                    {point, exfil.pos3d, big_map_markers::kind::exfil, exfil.parts.name, exfil.zone});
                draw_minimap_symbol_marker(ctx.draw_list, point, mm.exfil.c_str(), mm.size_exfil, opacity, exfil_color);
                draw_minimap_height_indicator(ctx.draw_list, point, exfil.pos3d.y, ctx.player_pos.y, mm.size_exfil,
                                              mm.exfil.c_str(), sf, exfil_color, opacity);
                draw_label(point, exfil_color, exfil.parts.name, mm.size_exfil, exfil.pos3d.y - ctx.player_pos.y);
            }
        }
    }

    // A SEPARATE layer, with its own switch and its own count. Transit points
    // used to be drawn only while the EXTRACT switch was on, so turning exits
    // off silently took the transit points with them.
    if (ctx.show_transits)
    {
        const ImVec4 transit_color = transits_color->get_value();
        if (transits_store)
        {
            for (const auto &transit : *transits_store)
            {
                ImVec2 point{};
                if (!to_point_clamped(transit.pos3d, point))
                    continue;

                ++big_map_transits_drawn_;
                big_map_pickables_.push_back(
                    {point, transit.pos3d, big_map_markers::kind::transit, transit.name, transit.zone});
                draw_minimap_symbol_marker(ctx.draw_list, point, mm.transit.c_str(), mm.size_transit, opacity,
                                           transit_color);
                draw_minimap_height_indicator(ctx.draw_list, point, transit.pos3d.y, ctx.player_pos.y,
                                              mm.size_transit, mm.transit.c_str(), sf, transit_color, opacity);
                draw_label(point, transit_color, transit.name, mm.size_transit, transit.pos3d.y - ctx.player_pos.y);
            }
        }
    }

    if (ctx.show_switches && !switches.empty())
    {
        for (const auto &sw : switches)
        {
            ImVec2 point{};
            if (!to_point(sw.pos3d, point))
                continue;
            const ImVec4 sw_color = sw.is_on
                ? ImVec4(0.30f, 0.90f, 0.30f, 1.f)
                : ImVec4(0.80f, 0.30f, 0.30f, 1.f);
            big_map_pickables_.push_back(
                {point, sw.pos3d, big_map_markers::kind::switch_marker, sw.name});
            draw_minimap_symbol_marker(ctx.draw_list, point, mm.switch_.c_str(), mm.size_switch, opacity, sw_color);
            draw_minimap_height_indicator(ctx.draw_list, point, sw.pos3d.y, ctx.player_pos.y, mm.size_switch,
                                          mm.switch_.c_str(), sf, sw_color, opacity);
            draw_label(point, sw_color, sw.name, mm.size_switch, sw.pos3d.y - ctx.player_pos.y);
        }
    }

    if (ctx.show_players && player_store)
    {
        for (const auto &p : *player_store)
        {
            ImVec2 point{};
            if (!to_point_clamped(p.pos3d, point))
                continue;

            ++big_map_players_drawn_;
            const ImVec4 col = p.kind == eft_api::npc_kind::pmc ? player_color->get_value() : get_npc_color(p.kind);
            draw_minimap_symbol_marker(ctx.draw_list, point, mm.entity.c_str(), mm.size_entity, opacity, col);
            draw_minimap_height_indicator(ctx.draw_list, point, p.pos3d.y, ctx.player_pos.y, mm.size_entity,
                                          mm.entity.c_str(), sf, col, opacity);

            // The name gate is the same as the radar's: an unlabelled dot is a
            // cleaner map, and the label is the expensive part at map scale.
            if (ctx.show_player_names)
            {
                const std::string &name_text = !p.name_utf8.empty() ? p.name_utf8 : p.label_utf8;
                if (!name_text.empty())
                    draw_label(point, col, name_text, mm.size_entity, p.pos3d.y - ctx.player_pos.y);
            }
        }
    }

    if (ctx.show_corpse && bot_corpse_store_)
    {
        const ImVec4 corpse_col = minimap_module_self ? minimap_module_self->radar_minimap_bot_corpse_color->get_value()
                                                      : ImVec4(0.6f, 0.6f, 0.6f, 1.f);
        for (const auto &corpse : *bot_corpse_store_)
        {
            ImVec2 point{};
            if (!to_point(corpse.pos3d, point))
                continue;

            draw_minimap_symbol_marker(ctx.draw_list, point, mm.entity.c_str(), mm.size_entity, opacity, corpse_col);
            draw_minimap_height_indicator(ctx.draw_list, point, corpse.pos3d.y, ctx.player_pos.y, mm.size_entity,
                                          mm.entity.c_str(), sf, corpse_col, opacity);
        }
    }

    // Static markers and labels come from the map CONFIG, so find_config is the
    // same owning-pointer call the radar makes and the vectors cannot be pulled
    // out from under this loop by a reload on the game thread.
    if ((ctx.show_static_markers || ctx.show_labels || ctx.show_switches) && !location_id.empty())
    {
        const std::shared_ptr<const minimap::map_config> cfg = minimap::find_config(location_id);
        if (cfg)
        {
            if (ctx.show_static_markers || ctx.show_switches)
            {
                for (const auto &marker : cfg->static_markers)
                {
                    const big_map_markers::kind kind = big_map_markers::static_kind(marker.category);
                    // A config marker in the Switch category is a switch, so it
                    // belongs to the switch layer -- the legend has ONE row for
                    // switches and it has to own every one of them.
                    if (kind == big_map_markers::kind::switch_marker)
                    {
                        if (!ctx.show_switches)
                            continue;
                    }
                    else if (!ctx.show_static_markers)
                    {
                        continue;
                    }

                    unity::vector3 pos{};
                    pos.x = marker.x;
                    pos.y = marker.y;
                    pos.z = marker.z;

                    ImVec2 point{};
                    if (!to_point(pos, point))
                        continue;

                    big_map_pickables_.push_back(
                        {point, pos, kind, marker.text});
                    const ImVec4 color = static_marker_color(marker.category);
                    ctx.draw_list->AddCircleFilled(point, (std::max)(1.5f, 2.5f * sf), ImGui::GetColorU32(color), 8);
                    draw_label(point, color, marker.text, 0.f, marker.y - ctx.player_pos.y);
                    ++big_map_static_drawn_;
                }
            }

            if (ctx.show_labels)
            {
                // Dimmer than a marker label for the same reason the radar dims
                // it: place names are context, not state.
                const ImVec4 name_color = {0.78f, 0.78f, 0.78f, 0.9f};
                for (const auto &label : cfg->labels)
                {
                    unity::vector3 pos{};
                    pos.x = label.x;
                    pos.y = label.y;
                    pos.z = label.z;

                    ImVec2 point{};
                    if (!to_point(pos, point))
                        continue;

                    draw_radar_marker_label(ctx.draw_list, point, name_color, label.text, label_font, opacity, clip_rx,
                                            clip_ry, clip_size, 0.f, 0.f, sf);
                    ++big_map_labels_drawn_;
                }
            }
        }
    }
}

const EspModule::big_map_pickable *EspModule::big_map_pickable_at(const ImVec2 &screen_point,
                                                                 const float radius) const
{
    const big_map_pickable *best = nullptr;
    float best_sq = radius * radius;
    for (const big_map_pickable &candidate : big_map_pickables_)
    {
        const float dx = candidate.point.x - screen_point.x;
        const float dy = candidate.point.y - screen_point.y;
        const float dist_sq = dx * dx + dy * dy;
        // `<=` rather than `<`: two markers one pixel apart are a real case on a
        // crowded map, and a strict comparison would let the winner flip between
        // frames as the cursor moved a fraction. Equal distance keeps the LAST
        // one drawn, which is stable until the draw order changes.
        if (dist_sq <= best_sq)
        {
            best_sq = dist_sq;
            best = &candidate;
        }
    }
    return best;
}

ImVec4 EspModule::big_map_marker_color(const big_map_markers::kind what) const
{
    switch (what)
    {
    case big_map_markers::kind::you:
        // The dot MapModule draws for the player, in the same white -- a legend
        // swatch that does not match the thing it names is worse than none.
        return {1.f, 1.f, 1.f, 235.f / 255.f};
    case big_map_markers::kind::entity:
        // Players and bots are each drawn in the colour of their own kind, so a
        // single swatch cannot be exact. The PMC colour is the one the user is
        // most likely to have seen, and the label says "players and bots".
        return player_color->get_value();
    case big_map_markers::kind::quest_visit:
        return quest_poi_color(quest_esp::poi_type::visit);
    case big_map_markers::kind::quest_find:
        return quest_poi_color(quest_esp::poi_type::find);
    case big_map_markers::kind::quest_place:
        return quest_poi_color(quest_esp::poi_type::place);
    case big_map_markers::kind::exfil:
        return extracts_color->get_value();
    case big_map_markers::kind::transit:
        return transits_color->get_value();
    // Static categories go through the SAME function the map draws them with, keyed
    // by the string static_kind() matches on -- so a category renamed in one place
    // cannot quietly leave the legend swatch the default white.
    case big_map_markers::kind::locked_door:
        return static_marker_color("LockedDoor");
    case big_map_markers::kind::switch_marker:
        return static_marker_color("Switch");
    case big_map_markers::kind::secret:
        return static_marker_color("Secret");
    case big_map_markers::kind::other_static:
        return static_marker_color("");
    case big_map_markers::kind::place_name:
        break;
    }
    // Place names are context, not state: the dim grey the map draws them in.
    return {0.78f, 0.78f, 0.78f, 0.9f};
}

void EspModule::format_price_suffix(char *buf, const size_t buf_size, const int price)
{
    if (price >= 1000)
        snprintf(buf, buf_size, "[%dK]", price / 1000);
    else
        snprintf(buf, buf_size, "(%d \xE2\x82\xBD)", price);
}

bool EspModule::should_show_container_item(const EspModule::container_item_entry &item) const
{
    // The same bypass the world loot rows carry, for the same reason: both
    // thresholds here -- provisions at the top, minimum value at the bottom --
    // sit OUTSIDE loot_ui_filter_allowed(), which is where the sidequest axis
    // lives, so a picked sidequest's item was dropped by either one before the
    // axis was ever asked.
    const bool in_sidequest = sidequest_wants(item.template_id);
    // Hide quest items no started quest wants any more (its quest is finished,
    // awaiting turn-in, or was never started): the game keeps the loot object
    // in the world but does not render it, so the row would mark nothing.
    if (eft_api::is_unwanted_quest_item(item.template_id))
        return false;
    // The treatment reads its switch: with the checkbox off a picked quest
    // changes nothing here, so both thresholds keep their ordinary meaning.
    const bool sidequest_active = in_sidequest && loot_sidequest_labels->get_value();
    const bool wants_provisions = show_provisions->get_value();
    if (item.is_provision && !wants_provisions && !sidequest_active)
        return false;
    if (any_loot_category_filter() && !loot_category_allowed(item.cat, item.wl))
        return false;
    if (!loot_ui_filter_allowed(item.template_id, item.name))
        return false;
    if (item.is_quest)
        return true;
    if (sidequest_active)
        return true;
    if (item.is_money)
        return true; // cash always visible (not flea-priced)
    if (!item_pricing::has_prices())
        return true;
    if (item.price <= 0)
        return true;
    return item.price >= loot_min_value->get_value();
}

bool EspModule::should_show_corpse_item(const EspModule::container_item_entry &item) const
{
    // Provisions is the only threshold on this path, and it too runs before the
    // shared predicate -- so it gets the same bypass. Short-circuited: the
    // membership question is only asked of a provision row the toggle would
    // hide, and only while the treatment's switch is on.
    if (item.is_provision && !show_provisions->get_value()
        && !(loot_sidequest_labels->get_value() && sidequest_wants(item.template_id)))
        return false;
    if (eft_api::is_unwanted_quest_item(item.template_id))
        return false;
    if (any_loot_category_filter() && !loot_category_allowed(item.cat, item.wl))
        return false;
    if (!loot_ui_filter_allowed(item.template_id, item.name))
        return false;
    return true;
}

EspModule::container_item_cache *EspModule::find_container_item_cache(const uintptr_t obj_key)
{
    const auto found = container_item_caches_.find(obj_key);
    return found == container_item_caches_.end() ? nullptr : &found->second;
}

std::string EspModule::resolve_localized_item_name(Il2CppObject *item_obj)
{
    return resolve_localized_item_name(item_obj, eft_api::try_get_item_template_id(item_obj));
}

// THE ONE PLACE AN ITEM'S DISPLAY NAME IS DECIDED.
//
// Both the container/corpse rows and the ground-loot labels come through here, so
// a localization outage cannot mean two different things on the same screen. The
// two halves that matter:
//
//   * ONLY A LOCALIZED ANSWER IS CACHED. The cache is keyed by template id and
//     held for the life of the process, which is right for a name -- a name is a
//     fact about the game's data -- and wrong for a failure, which is a fact
//     about the locale table at that instant. A failure stored here is that
//     item's label for the rest of the session, so a failed lookup is not
//     cached at all and the next frame retries. The retry is cheap: the locale
//     layer memoises the key, and its own misses are dropped at the raid
//     boundary (eft_api::clear_object_display_caches).
//
//   * when the key lookup comes back empty the game's own template name is used
//     for THAT FRAME (try_get_item_display_name reads the ItemTemplate's
//     ShortName field, which needs no localization). It is a stand-in, not a
//     name: for the items whose locale entry is blank that field holds the
//     design name ("g_..."), so it is returned without being stored. The
//     sentinel below is what an UNREADABLE item gets, not what a missing
//     locale entry gets.
//
// LocalizationExtensions.LocalizedShortName/LocalizedName each have TWO 1-arg
// overloads (Item and MongoID). il2cpp_class_get_method_from_name matches by
// name+arg_count only, so it is a coin flip which one resolves; if MongoID wins,
// passing an Item* corrupts the 24-byte value type and every name reads raw. So
// the key-based path is the one used here.
std::string EspModule::resolve_localized_item_name(Il2CppObject *item_obj, const std::string &template_id,
                                                   bool *is_localized)
{
    if (is_localized)
        *is_localized = false;
    if (!eft_api::is_il2cpp_object_strict(item_obj))
        return "item_mod";

    if (!template_id.empty())
    {
        const auto cached_it = template_name_cache_.find(template_id);
        // A hit is a name, because only a name is ever stored. The empty and
        // sentinel arms are unreachable from this build's writer and kept so a
        // stale entry can never be returned as one.
        if (cached_it != template_name_cache_.end()
            && !cached_it->second.empty()
            && cached_it->second != "item_mod")
        {
            if (is_localized)
                *is_localized = true;
            return cached_it->second;
        }
    }

    const std::string localized = template_id.empty()
        ? std::string{}
        : eft_api::try_get_item_short_name_for_template_id(template_id);
    if (localized.empty() || localized == "item_mod")
        return eft_api::try_get_item_display_name(item_obj);
    if (is_localized)
        *is_localized = true;

    // Assign through the reference and return what was stored -- NOT a
    // moved-from local. `template_name_cache_[template_id] = std::move(name);`
    // followed by `return name;` returned an EMPTY string on every call where
    // the template id is non-empty, because MSVC's STL leaves a moved-from
    // string empty. The symptom was a blank ESP label for every templated item
    // while the cache itself looked perfectly healthy, which is why it
    // survived: clang-tidy bugprone-use-after-move, docs/AGENTS_TODO.md section
    // 5.7ag, "THE REAL BUG".
    std::string &stored = template_name_cache_[template_id];
    stored = localized;
    return stored;
}

void EspModule::fill_item_cache_entries(
    EspModule::container_item_cache &entry, Il2CppObject *root_item,
    const std::function<bool(const std::function<bool(Il2CppObject *)> &)> &foreach_items,
    const bool use_root_item_name)
{
    entry.items.clear();
    entry.items_ptr.reset();
    entry.cached_item_count = 0;
    entry.total_price = 0;

    if (!eft_api::is_il2cpp_object_strict(root_item))
        return;

    // The root item names a CRATE. A corpse's root is the generic "Default
    // Inventory" container, so taking it would replace the owner's name with the
    // container's; the caller leaves `entry.name` alone in that case.
    const std::string root_name = use_root_item_name ? resolve_localized_item_name(root_item) : std::string();
    if (!root_name.empty() && root_name != "item_mod")
        entry.name = root_name;

    std::unordered_map<std::string, size_t> merged_indices;
    int raw_item_count = 0;

    // Cache per-item template names for this refresh to avoid repeated resolve_localized_item_name calls
    std::unordered_map<Il2CppObject *, std::string> item_name_cache_;

    foreach_items([&](Il2CppObject *item_obj) -> bool {
        if (!eft_api::is_inventory_item_valid(item_obj))
            return true;

        const int stack_count = eft_api::try_get_item_stack_count(item_obj);
        const int stack_max = eft_api::try_get_item_stack_max(item_obj);
        const bool is_money = eft_api::try_get_item_is_money(item_obj);
        // Old cap stack_count > 100 dropped cash stacks (RUB often 500–50000).
        if (!is_money && (stack_count > stack_max || stack_count > 100))
            return true;
        if (is_money && stack_count <= 0)
            return true;

        // Use cached name if available — only resolve once per item for this frame
        std::string cached_name;
        auto cache_it = item_name_cache_.find(item_obj);
        if (cache_it != item_name_cache_.end())
            cached_name = cache_it->second;

        if (!cached_name.empty())
        {
            cached_name = resolve_localized_item_name(item_obj);
            // Cache the result for this frame
            item_name_cache_[item_obj] = cached_name;
        }

        ++raw_item_count;

        const std::string template_id = eft_api::try_get_item_template_id(item_obj);
        // Dormant quest spawns: the game keeps the loot object in the world but
        // hides/ignores it, so SKIP the entry entirely (demoting to a regular item
        // still lists something ungrabable). STILL keyed on the template flag, and
        // deliberately so: this rule asks "does the flag promise a quest, and did that
        // quest go away?", which is a different question from the one below.
        // DORMANT SPAWN GUARD, REMOVED 2026-10-19. The whole rule was:
        //
        //   if (quest_flagged && !is_active_quest_item_id(template_id)) return true;
        //
        // "the game keeps the loot object but hides it until the quest starts, so
        // skip it" -- and that was true of what it was written for, and wrong about
        // ConditionHandover.
        //
        // It is wrong because the set it tests cannot hold every sidequest item. A
        // quest that asks for "a wide variety of items" names a handbook CATEGORY, not
        // an item: that is a real condition class with a real field
        // (ConditionFindItem.TargetIsCategory, GameDump 115147510), and the category
        // id is in the 597a... range, which is NOT in the ItemTemplate dictionary and
        // is not reachable through IBaseHandbook either (a closed generic
        // instantiation). Measured: the set was 15/15 known templates on
        // 2026-10-19 and the container walk still matched none of them.
        //
        // So a sidequest handover item -- quest-flagged, genuinely wanted by a
        // started quest, simply named by a condition this collector cannot resolve --
        // failed the membership test and was DROPPED FROM THE LIST ENTIRELY. No
        // label, no row, no way to see it. That is the whole of "[quest] never
        // appears for sidequest items", and it was an invisibility bug wearing the
        // costume of a tidiness rule.
        //
        // Demoting instead of skipping was the 2026-10-19 fix: an item whose
        // quest status is merely unproven is shown as ordinary loot rather than
        // deleted. A wrong label on one row is recoverable; a missing row is
        // not, and the player cannot tell the difference from "the game did not
        // spawn it". The 2026-11-03 revision below keeps that trade -- it only
        // skips items the started-quest set positively does not name.
        //
        // THE GUARD IS BACK, NARROWER, 2026-11-03 (end of day). Demoting
        // instead of skipping was tried for one session and reverted on the
        // player's screenshot: the leftovers of FINISHED quests -- Папка,
        // Посылка, Письмо, Флешка УЗ ... -- covered the ground in the QUEST
        // colour. is_quest_required_item cannot see those: its last two
        // fallbacks are the template's static QuestItem flag, which stays set
        // for life. The started-quest set can, because the target table now
        // carries the expanded handover categories (the 2026-11-03 log names
        // the LBT gear list from a category condition), so an item a started
        // quest genuinely wants is in it.
        //
        // So the row is skipped only when the item is quest-DESIGNATED and no
        // started quest names it -- eft_api::is_unwanted_quest_item. It has no
        // opinion on money, bolts or hose, which carry no QuestItem flag; the
        // global quest_targets fallback that once hid those is not consulted.
        if (eft_api::is_unwanted_quest_item(template_id, item_obj))
            return true;
        //
        // "Is this quest-related for the player" -- membership of a started quest's
        // conditions OR the template flag, so quest keys (CompletableItem, whose
        // virtual QuestItem override the field never sees) colour as quest loot
        // instead of plain gear. Falls back to the flag alone while the cache is cold,
        // so nothing changes pre-refresh.
        const bool is_quest = eft_api::is_quest_required_item(template_id, item_obj);
        const bool is_provision = eft_api::try_get_item_is_provision(item_obj);
        int add_count = 1;
        if (stack_count > 1)
            add_count += stack_count - 1;

        // Money: resolve_item_sell_price = face*stack (full stack). Other items: unit flea price.
        int line_price = item_pricing::resolve_item_sell_price(item_obj, template_id, current_price_source());
        if (!is_money && line_price > 0 && add_count > 1)
            line_price *= add_count;

        const auto found = merged_indices.find(template_id);
        if (!template_id.empty() && found != merged_indices.end())
        {
            auto &existing = entry.items[found->second];
            existing.count += add_count;
            existing.price += line_price;
            entry.total_price += line_price;
            return true;
        }

        container_item_entry loot_item{};
        if (!cached_name.empty())
            loot_item.name = cached_name;
        else
        {
            // Inline name resolution to avoid extra function call overhead
            std::string inline_name = resolve_localized_item_name(item_obj);
            if (!inline_name.empty())
                loot_item.name = inline_name;
        }
        loot_item.count = add_count;
        loot_item.price = line_price;
        loot_item.is_quest = is_quest;
        loot_item.is_provision = is_provision;
        loot_item.is_money = is_money;
        loot_item.template_id = template_id;
        loot_item.cat = classify_template(template_id);
        // THE HIDEOUT'S OUTSTANDING COUNT, and it is a lookup, not a walk.
        //
        // The hideout's requirements carry a count ("10 x Bolts", and the stash
        // already holds 3, so 7 are missing) and the set that carries them lost
        // the count -- a set cannot say "7 more". So the counts ride alongside
        // it, and the row shows what is missing.
        //
        // WHY IT IS SHOWN AND NOT ENFORCED: the teleporter moves whole stacks,
        // so a cap could only skip the SECOND stack of a template and never trim
        // one -- and a player who wants their 5000-rouble stack moved wants it
        // moved, surplus and all. The count is information; the teleport stays
        // the player's decision.
        {
            // The OUTSTANDING count: the requirement, less what the stash has, less
            // what the player is CARRYING. It shrinks as the player picks things up,
            // which is the whole point of showing it.
            loot_item.need_count = eft_api::hideout_outstanding_count(template_id);
        }
        loot_item.wl = item_categories::classify_group(template_id, wishlist_sets_);

        if (!template_id.empty())
            merged_indices.emplace(template_id, entry.items.size());

        entry.total_price += loot_item.price;
        entry.items.push_back(std::move(loot_item));
        return true;
    });

    entry.cached_item_count = raw_item_count;
    entry.items_ptr = std::make_shared<std::vector<container_item_entry>>(entry.items);
}

void EspModule::refresh_container_item_cache(EspModule::container_item_cache &entry, Il2CppObject *container_obj)
{
    entry.last_refresh = GetTickCount64();

    if (!eft_api::is_il2cpp_object_strict(container_obj))
        return;
    if (!eft_api::is_container_object_alive(container_obj))
        return;
    if (!eft_api::is_lootable_container_valid(container_obj))
        return;

    Il2CppObject *item_owner = eft_api::try_get_container_item_owner(container_obj);
    Il2CppObject *root_item = eft_api::try_get_controller_root_item(item_owner);
    if (!eft_api::is_il2cpp_object_strict(root_item))
        return;

    fill_item_cache_entries(entry, root_item,
                            [&](const auto &visitor) { return eft_api::foreach_container_item(root_item, visitor); });
}

void EspModule::refresh_corpse_item_cache(EspModule::container_item_cache &entry, Il2CppObject *inventory_root)
{
    if (!eft_api::is_corpse_lootable_inventory(inventory_root))
        return;

    fill_item_cache_entries(entry, inventory_root, [&](const auto &visitor) {
        return eft_api::foreach_corpse_lootable_item(inventory_root, visitor);
    }, /*use_root_item_name=*/false);
    entry.last_refresh = GetTickCount64();
}

EspModule::container_item_cache *EspModule::find_corpse_item_cache(const uintptr_t obj_key)
{
    const auto found = corpse_item_caches_.find(obj_key);
    return found == corpse_item_caches_.end() ? nullptr : &found->second;
}

// Both of these were byte-identical apart from the entry TYPE -- same four
// guards, same field writes, same return. The template above is the body; these
// are the two names the call sites already use, kept so the API does not move.
bool EspModule::update_container_registry_position(EspModule::container_registry_entry &entry)
{
    return update_registry_position(entry);
}

std::string EspModule::colocation_key(const unity::vector3 &pos)
{
    constexpr float cell = 0.25f; // 25 cm — drawers / cash registers share origin
    const int x = static_cast<int>(std::floor(pos.x / cell + (pos.x >= 0.f ? 0.5f : -0.5f)));
    const int y = static_cast<int>(std::floor(pos.y / cell + (pos.y >= 0.f ? 0.5f : -0.5f)));
    const int z = static_cast<int>(std::floor(pos.z / cell + (pos.z >= 0.f ? 0.5f : -0.5f)));
    char buf[64];
    snprintf(buf, sizeof(buf), "%d|%d|%d", x, y, z);
    return buf;
}

void EspModule::merge_colocated_container_markers(std::vector<EspModule::loot_entry> &markers)
{
    if (markers.size() < 2)
        return;

    std::unordered_map<std::string, std::vector<size_t>> groups;
    groups.reserve(markers.size());
    for (size_t i = 0; i < markers.size(); ++i)
        groups[colocation_key(markers[i].pos3d)].push_back(i);

    std::vector<loot_entry> out;
    out.reserve(markers.size());
    std::vector<char> used(markers.size(), 0);

    for (size_t i = 0; i < markers.size(); ++i)
    {
        if (used[i])
            continue;
        auto &indices = groups[colocation_key(markers[i].pos3d)];
        if (indices.size() < 2)
        {
            out.push_back(std::move(markers[i]));
            used[i] = 1;
            continue;
        }

        std::sort(indices.begin(), indices.end(), [&](const size_t a, const size_t b) {
            const int cmp = markers[a].name.compare(markers[b].name);
            if (cmp != 0)
                return cmp < 0;
            return a < b;
        });

        loot_entry merged = markers[indices.front()];
        // Keep exact shared origin (first) — no Y fan that multiplies sway on screen.
        std::string name = merged.name;
        // Deduplicate display names
        std::unordered_set<std::string> seen;
        seen.insert(name);
        for (size_t s = 1; s < indices.size(); ++s)
        {
            const std::string &n = markers[indices[s]].name;
            if (seen.insert(n).second)
            {
                name += " / ";
                name += n;
            }
        }
        if (indices.size() > 1)
        {
            name += " (x";
            name += std::to_string(indices.size());
            name += ")";
        }
        merged.name = std::move(name);
        out.push_back(std::move(merged));
        for (const size_t idx : indices)
            used[idx] = 1;
    }

    markers = std::move(out);
}

void EspModule::merge_colocated_container_lists(std::vector<EspModule::container_esp_entry> &list)
{
    if (list.size() < 2)
        return;

    std::unordered_map<std::string, std::vector<size_t>> groups;
    groups.reserve(list.size());
    for (size_t i = 0; i < list.size(); ++i)
        groups[colocation_key(list[i].pos3d)].push_back(i);

    std::vector<container_esp_entry> out;
    out.reserve(list.size());
    std::vector<char> used(list.size(), 0);

    for (size_t i = 0; i < list.size(); ++i)
    {
        if (used[i])
            continue;
        auto &indices = groups[colocation_key(list[i].pos3d)];
        if (indices.size() < 2)
        {
            out.push_back(std::move(list[i]));
            used[i] = 1;
            continue;
        }

        std::sort(indices.begin(), indices.end(), [&](const size_t a, const size_t b) {
            const int cmp = list[a].container_name.compare(list[b].container_name);
            if (cmp != 0)
                return cmp < 0;
            return a < b;
        });

        container_esp_entry merged = list[indices.front()];
        std::string name = merged.container_name;
        std::unordered_set<std::string> seen_names;
        seen_names.insert(name);

        std::vector<container_item_entry> items;
        if (merged.items)
            items = *merged.items;
        int total = merged.total_price;

        for (size_t s = 1; s < indices.size(); ++s)
        {
            const auto &other = list[indices[s]];
            if (seen_names.insert(other.container_name).second)
            {
                name += " / ";
                name += other.container_name;
            }
            total += other.total_price;
            if (other.items)
            {
                for (const auto &it : *other.items)
                    items.push_back(it);
            }
        }
        name += " (x";
        name += std::to_string(indices.size());
        name += ")";
        merged.container_name = std::move(name);
        merged.total_price = total;
        if (!items.empty())
            merged.items = std::make_shared<const std::vector<container_item_entry>>(std::move(items));
        out.push_back(std::move(merged));
        for (const size_t idx : indices)
            used[idx] = 1;
    }

    list = std::move(out);
}

namespace
{
// ---- Container co-location merge offload ---------------------------------
//
// The per-frame merge stage (group-by-cell + sort + string dedup) is pure CPU
// with no Unity reads and no shared mutable state, so it runs on a dedicated
// worker while the main thread blocks for the result before publish. A single
// reusable thread (started on first use and detached, matching the tile/svg
// raster workers) avoids paying a thread spawn on every large frame. Frames
// below the threshold stay inline: the merge of a handful of containers costs
// less than a mutex + condition-variable handoff.
constexpr std::size_t kMergeOffloadThreshold = 32;

std::mutex g_merge_mutex;
std::condition_variable g_merge_work_cv;
std::condition_variable g_merge_done_cv;
std::function<void()> g_merge_work;
bool g_merge_has_work = false;
bool g_merge_done = false;
std::once_flag g_merge_worker_once;

void merge_worker_loop()
{
    for (;;)
    {
        {
            std::function<void()> work;
            {
                std::unique_lock<std::mutex> lock(g_merge_mutex);
                g_merge_work_cv.wait(lock, [] { return g_merge_has_work; });
                work = std::move(g_merge_work);
                g_merge_has_work = false;
            }
            work();
        }
        {
            std::lock_guard<std::mutex> lock(g_merge_mutex);
            g_merge_done = true;
        }
        g_merge_done_cv.notify_one();
    }
}

void ensure_merge_worker()
{
    std::call_once(g_merge_worker_once, [] { std::thread(merge_worker_loop).detach(); });
}

// Synchronous handoff: move the vector to the worker, merge it there, block for
// the result, then move it back. `result` is a caller-local that the worker
// writes before signalling `g_merge_done`, and the worker's copy of the lambda
// is destroyed before that signal, so no reference outlives the caller's frame.
template <typename T>
void merge_offload(std::vector<T> &vec, void (*merge_fn)(std::vector<T> &))
{
    if (vec.size() < kMergeOffloadThreshold)
    {
        merge_fn(vec);
        return;
    }
    ensure_merge_worker();
    std::vector<T> result;
    {
        std::unique_lock<std::mutex> lock(g_merge_mutex);
        g_merge_work = [&result, src = std::move(vec), merge_fn]() mutable {
            merge_fn(src);
            result = std::move(src);
        };
        g_merge_done = false;
        g_merge_has_work = true;
        g_merge_work_cv.notify_one();
        g_merge_done_cv.wait(lock, [] { return g_merge_done; });
    }
    vec = std::move(result);
}
} // namespace

void EspModule::merge_colocated_container_markers_offload(std::vector<EspModule::loot_entry> &markers)
{
    merge_offload(markers, &EspModule::merge_colocated_container_markers);
}

void EspModule::merge_colocated_container_lists_offload(std::vector<EspModule::container_esp_entry> &list)
{
    merge_offload(list, &EspModule::merge_colocated_container_lists);
}

bool EspModule::show_esp_distance_labels()
{
    return !game_state::esp_manual_refresh_mode;
}

void EspModule::refresh_container_registry_distances(const unity::vector3 &player_pos, const float min_dist_sq,
                                                     const float max_dist_sq)
{
    for (auto &entry : container_registry_)
    {
        if (!entry.has_pos)
            continue;

        const float dx = player_pos.x - entry.pos3d.x;
        const float dy = player_pos.y - entry.pos3d.y;
        const float dz = player_pos.z - entry.pos3d.z;
        entry.dist_sq = dx * dx + dy * dy + dz * dz;
        entry.distance = sqrtf(entry.dist_sq);
        entry.in_range = entry.dist_sq >= min_dist_sq && entry.dist_sq <= max_dist_sq;
    }
}

bool EspModule::update_corpse_registry_position(EspModule::corpse_registry_entry &entry)
{
    return update_registry_position(entry);
}

bool EspModule::is_active_thrown_grenade(Il2CppObject *obj)
{
    if (!obj || !obj->klass || !obj->klass->name)
        return false;

    const char *cls = obj->klass->name;
    if (strstr(cls, "Flare") != nullptr)
        return false;
    if (strstr(cls, "Grenade") == nullptr)
        return false;

    Il2CppObjectInstance inst(obj);
    if (!inst.get_field<bool>("_live"))
        return false;
    if (inst.get_field<bool>("_isDestroyed"))
        return false;

    if (const FieldInfo *planted_field = il2utils::resolve_field(obj->klass, "_isPlantedItem"))
    {
        const bool planted = *reinterpret_cast<bool *>(reinterpret_cast<uintptr_t>(obj) + planted_field->offset);
        if (planted)
            return false;
    }

    return true;
}

float EspModule::try_get_grenade_fuse_remaining(Il2CppObject *grenade_obj)
{
    if (!grenade_obj)
        return -1.f;

    // get_WeaponSource is a pure `mov rax,[rcx+0x98]; ret` field return -- read
    // <WeaponSource>k__BackingField directly instead of the managed call.
    Il2CppObject *weapon = *reinterpret_cast<Il2CppObject **>(
        reinterpret_cast<uintptr_t>(grenade_obj) + game_structs::Grenade::weapon_source);
    if (!weapon)
        return -1.f;

    Il2CppObjectInstance weapon_inst(weapon);
    const auto get_delay = weapon_inst.get_method<float (*)(Il2CppObject *)>("get_GetExplDelay", 0);
    if (!get_delay)
        return -1.f;

    const float expl_delay = get_delay(weapon);
    if (expl_delay <= 0.f)
        return -1.f;

    const FieldInfo *time_field = il2utils::resolve_field(grenade_obj->klass, "_timeSpent");
    if (!time_field)
        return -1.f;

    const float time_spent = *reinterpret_cast<float *>(reinterpret_cast<uintptr_t>(grenade_obj) + time_field->offset);
    return (std::max)(0.f, expl_delay - time_spent);
}

std::string EspModule::resolve_grenade_label(Il2CppObject *grenade_obj)
{
    if (!grenade_obj)
        return i18n::tr("grenade_lbl");

    // Grenade holds a WeaponSource (ThrowWeap). get_WeaponSource is a pure
    // `mov rax,[rcx+0x98]; ret` field return, so read <WeaponSource>k__BackingField
    // directly. Resolve via the template-id key path — LocalizedShortName(Item) has a
    // MongoID overload that would corrupt the value type if resolve_method picks the
    // wrong one (build 1.2.5.0.48146).
    Il2CppObject *weapon = *reinterpret_cast<Il2CppObject **>(
        reinterpret_cast<uintptr_t>(grenade_obj) + game_structs::Grenade::weapon_source);

    if (weapon)
    {
        const std::string name = eft_api::try_get_item_short_name_for_template_id(
            eft_api::try_get_item_template_id(weapon));
        if (!name.empty())
            return name;
    }

    if (const FieldInfo *ammo_field = il2utils::resolve_field(grenade_obj->klass, "_grenadeAmmo"))
    {
        Il2CppObject *ammo =
            *reinterpret_cast<Il2CppObject **>(reinterpret_cast<uintptr_t>(grenade_obj) + ammo_field->offset);
        if (ammo)
        {
            const std::string name = eft_api::try_get_item_short_name_for_template_id(
                eft_api::try_get_item_template_id(ammo));
            if (!name.empty())
                return name;
        }
    }

    return i18n::tr("grenade_lbl");
}

void EspModule::scan_grenade_esp(Il2CppObjectInstance &game_world_instance, const unity::vector3 &player_pos,
                                 std::vector<EspModule::grenade_entry> &out_grenades)
{
    Il2CppObject *grenades_hydra_obj = game_world_instance.get_field<Il2CppObject *>("Grenades");
    if (!grenades_hydra_obj)
        return;

    Il2CppObjectInstance grenades_hydra(grenades_hydra_obj);
    unity::list *grenade_list = grenades_hydra.get_field<unity::list *>("_iteration");
    if (!grenade_list || !grenade_list->m_p_list_array)
        return;

    static auto *assembly_csharp = il2utils::resolve_image("Assembly-CSharp.dll");

    Il2CppArray *grenade_array = grenade_list->m_p_list_array;
    const int count = static_cast<int>(grenade_array->max_length);
    out_grenades.reserve(static_cast<size_t>(count));

    const float max_dist = grenade_esp_distance->get_value();
    const float max_dist_sq = max_dist * max_dist;

    const auto grenade_obj_elems = eft_api::il2cpp_array_range<Il2CppObject *>(grenade_array);
    for (int i = 0; i < count; ++i)
    {
        Il2CppObject *grenade_obj = grenade_obj_elems[i];
        if (!is_active_thrown_grenade(grenade_obj))
            continue;

        Il2CppObject *game_object = unity::component_get_game_object(grenade_obj);
        if (!game_object)
            continue;
        Il2CppObject *transform = unity::gameobject_get_transform(game_object);
        if (!transform)
            continue;

        const unity::vector3 pos = unity::transform_get_pos(transform);
        if (!is_valid_pos_counted(pos))
            continue;
        const float dx = player_pos.x - pos.x;
        const float dy = player_pos.y - pos.y;
        const float dz = player_pos.z - pos.z;
        const float dist_sq = dx * dx + dy * dy + dz * dz;
        if (dist_sq > max_dist_sq)
            continue;

        grenade_entry entry;
        entry.label = resolve_grenade_label(grenade_obj);
        entry.pos3d = pos;
        entry.distance = sqrtf(dist_sq);
        entry.fuse_remaining = try_get_grenade_fuse_remaining(grenade_obj);
        out_grenades.push_back(std::move(entry));
    }
}

void EspModule::for_each_il2cpp_list(Il2CppObject *list_obj, const std::function<void(Il2CppObject *)> &fn)
{
    if (!eft_api::is_il2cpp_object_likely_valid(list_obj) || !list_obj->klass)
        return;

    Il2CppArray *items = nullptr;
    int size = -1;
    if (FieldInfo *items_f = il2utils::resolve_field(list_obj->klass, "_items"))
    {
        if (items_f->offset > 0)
            items = *reinterpret_cast<Il2CppArray **>(reinterpret_cast<uintptr_t>(list_obj) + items_f->offset);
    }
    if (!items)
    {
        // Fallback to our unity::list layout (items at first managed field).
        auto *ul = reinterpret_cast<unity::list *>(list_obj);
        items = ul->m_p_list_array;
    }
    if (!items)
        return;

    if (FieldInfo *size_f = il2utils::resolve_field(list_obj->klass, "_size"))
    {
        if (size_f->offset > 0)
            size = *reinterpret_cast<int *>(reinterpret_cast<uintptr_t>(list_obj) + size_f->offset);
    }
    int count = size >= 0 ? size : static_cast<int>(items->max_length);
    if (count < 0)
        count = 0;
    if (count > static_cast<int>(items->max_length))
        count = static_cast<int>(items->max_length);
    if (count > 512)
        count = 512;

    const auto el_elems = eft_api::il2cpp_array_range<Il2CppObject *>(items);
    for (int i = 0; i < count; ++i)
    {
        Il2CppObject *el = el_elems[i];
        if (eft_api::is_il2cpp_object_likely_valid(el) && el->klass)
            fn(el);
    }
}

bool EspModule::try_tripwire_world_pos(Il2CppObject *obj, unity::vector3 &out)
{
    if (!obj || !obj->klass)
        return false;

    // Prefer planted wire endpoints (TripwireSynchronizableObject). The object here
    // is a generic SynchronizableObject from the tripwire lists, so the read is
    // gated on resolving the backing fields -- a non-tripwire object has neither and
    // falls through to the `_line` / transform fallbacks. get_FromPosition /
    // get_ToPosition are pure Vector3 sret field returns
    // (`mov rax,[rcx+0x14C]` / `mov rax,[rcx+0x158]`), so the fields are read
    // directly instead of through the managed getters.
    const FieldInfo *from_f = il2utils::resolve_field(obj->klass, "<FromPosition>k__BackingField");
    const FieldInfo *to_f = il2utils::resolve_field(obj->klass, "<ToPosition>k__BackingField");
    if (from_f && to_f && from_f->offset > 0 && to_f->offset > 0)
    {
        const unity::vector3 a = *reinterpret_cast<const unity::vector3 *>(
            reinterpret_cast<uintptr_t>(obj) + from_f->offset);
        const unity::vector3 b = *reinterpret_cast<const unity::vector3 *>(
            reinterpret_cast<uintptr_t>(obj) + to_f->offset);
        const float span = std::fabs(a.x - b.x) + std::fabs(a.y - b.y) + std::fabs(a.z - b.z);
        if (span > 0.05f)
        {
            out = {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f + 0.15f, (a.z + b.z) * 0.5f};
            return true;
        }
    }

    // Stakes / line mesh often sit at better positions than the root (0,0,0).
    if (FieldInfo *line_f = il2utils::resolve_field(obj->klass, "_line"))
    {
        if (line_f->offset > 0)
        {
            Il2CppObject *line = *reinterpret_cast<Il2CppObject **>(reinterpret_cast<uintptr_t>(obj) + line_f->offset);
            if (eft_api::is_il2cpp_object_likely_valid(line))
            {
                if (Il2CppObject *go = unity::component_get_game_object(line))
                {
                    if (Il2CppObject *tr = unity::gameobject_get_transform(go))
                    {
                        out = unity::transform_get_pos(tr);
                        if (std::fabs(out.x) + std::fabs(out.z) > 0.01f)
                            return true;
                    }
                }
            }
        }
    }

    Il2CppObject *go = unity::component_get_game_object(obj);
    if (!go)
        return false;
    Il2CppObject *tr = unity::gameobject_get_transform(go);
    if (!tr)
        return false;
    out = unity::transform_get_pos(tr);
    return true;
}

void EspModule::scan_tripwire_esp(Il2CppObjectInstance &game_world_instance, const unity::vector3 &player_pos,
                                  std::vector<EspModule::tripwire_entry> &out_tripwires)
{
    out_tripwires.clear();
    if (!game_world_instance.get_instance())
        return;

    // get_SynchronizableObjectLogicProcessor is a pure
    // `mov rax,[rcx+0x278]; ret` field return -- read
    // <SynchronizableObjectLogicProcessor>k__BackingField directly.
    Il2CppObject *processor = *reinterpret_cast<Il2CppObject **>(
        reinterpret_cast<uintptr_t>(game_world_instance.get_instance())
        + game_structs::GameWorld::synchronizable_object_logic_processor);
    if (!eft_api::is_il2cpp_object_likely_valid(processor) || !processor->klass)
        return;

    const float max_dist = grenade_esp_distance->get_value();
    const float max_dist_sq = max_dist * max_dist;
    constexpr int k_tripwire_type = 2; // SynchronizableObjectType.Tripwire

    std::unordered_set<uintptr_t> seen;
    seen.reserve(32);
    out_tripwires.reserve(16);

    auto consider = [&](Il2CppObject *obj, const bool trust_tripwire_type) {
        if (!eft_api::is_il2cpp_object_likely_valid(obj) || !obj->klass)
            return;
        const uintptr_t key = reinterpret_cast<uintptr_t>(obj);
        if (seen.count(key))
            return;

        if (!trust_tripwire_type)
        {
            int type_val = -1;
            // Walk klass chain — Type lives on SynchronizableObject base.
            for (Il2CppClass *k = obj->klass; k; k = k->parent)
            {
                if (FieldInfo *tf = il2utils::resolve_field(k, "Type"))
                {
                    if (tf->offset > 0)
                    {
                        type_val = *reinterpret_cast<int *>(reinterpret_cast<uintptr_t>(obj) + tf->offset);
                        break;
                    }
                }
            }
            // Also accept objects whose class name contains Tripwire.
            bool name_ok = false;
            if (obj->klass->name && strstr(obj->klass->name, "Tripwire"))
                name_ok = true;
            if (type_val != k_tripwire_type && !name_ok)
                return;
        }

        // Skip clearly inactive / not inited when flags exist.
        for (Il2CppClass *k = obj->klass; k; k = k->parent)
        {
            if (FieldInfo *af = il2utils::resolve_field(k, "IsActive"))
            {
                if (af->offset > 0 && !*reinterpret_cast<bool *>(reinterpret_cast<uintptr_t>(obj) + af->offset))
                {
                    // Still show if inited/static — planted wires may flip IsActive.
                }
                break;
            }
        }

        unity::vector3 pos{};
        if (!try_tripwire_world_pos(obj, pos))
            return;

        const float dx = player_pos.x - pos.x;
        const float dy = player_pos.y - pos.y;
        const float dz = player_pos.z - pos.z;
        const float dist_sq = dx * dx + dy * dy + dz * dz;
        if (dist_sq > max_dist_sq)
            return;

        seen.insert(key);
        tripwire_entry e;
        e.pos3d = pos;
        e.distance = sqrtf(dist_sq);
        out_tripwires.push_back(e);
    };

    // 1) Authoritative planted list: TripwireManager._tripwires
    Il2CppObject *trip_mgr = nullptr;
    if (FieldInfo *tm_f = il2utils::resolve_field(processor->klass, "TripwireManager"))
    {
        if (tm_f->offset > 0)
            trip_mgr = *reinterpret_cast<Il2CppObject **>(reinterpret_cast<uintptr_t>(processor) + tm_f->offset);
    }
    if (eft_api::is_il2cpp_object_likely_valid(trip_mgr) && trip_mgr->klass)
    {
        Il2CppObject *tw_list = nullptr;
        if (FieldInfo *lf = il2utils::resolve_field(trip_mgr->klass, "_tripwires"))
        {
            if (lf->offset > 0)
                tw_list = *reinterpret_cast<Il2CppObject **>(reinterpret_cast<uintptr_t>(trip_mgr) + lf->offset);
        }
        for_each_il2cpp_list(tw_list, [&](Il2CppObject *el) { consider(el, /*trust_tripwire_type=*/true); });
    }

    // 2) Both processor lists (planted wires often leave active → static)
    for (const char *list_name : {"_activeSynchronizableObjects", "_staticSynchronizableObjects"})
    {
        Il2CppObject *list_obj = nullptr;
        if (FieldInfo *f = il2utils::resolve_field(processor->klass, list_name))
        {
            if (f->offset > 0)
                list_obj = *reinterpret_cast<Il2CppObject **>(reinterpret_cast<uintptr_t>(processor) + f->offset);
        }
        for_each_il2cpp_list(list_obj, [&](Il2CppObject *el) { consider(el, /*trust_tripwire_type=*/false); });
    }
}

std::string EspModule::read_il2cpp_string_field(Il2CppObject *obj, const char *field_name)
{
    if (!obj || !obj->klass || !field_name)
        return {};
    for (Il2CppClass *k = obj->klass; k; k = k->parent)
    {
        if (FieldInfo *f = il2utils::resolve_field(k, field_name))
        {
            if (f->offset <= 0)
                continue;
            Il2CppString *s = *reinterpret_cast<Il2CppString **>(reinterpret_cast<uintptr_t>(obj) + f->offset);
            if (!s)
                return {};
            return eft_api::try_read_il2cpp_string(s);
        }
    }
    return {};
}

void EspModule::collect_panel_positions(Il2CppObject *wio, std::vector<unity::vector3> &out_pos)
{
    out_pos.clear();
    if (!wio || !wio->klass)
        return;

    for (const char *fname : {"Proxies", "_proxies"})
    {
        FieldInfo *pf = nullptr;
        for (Il2CppClass *k = wio->klass; k && !pf; k = k->parent)
            pf = il2utils::resolve_field(k, fname);
        if (!pf || pf->offset <= 0)
            continue;

        Il2CppArray *arr = *reinterpret_cast<Il2CppArray **>(reinterpret_cast<uintptr_t>(wio) + pf->offset);
        if (!arr || arr->max_length <= 0)
            continue;

        auto **proxies = eft_api::il2cpp_array_elements<Il2CppObject *>(arr, arr->max_length);
        if (!proxies) return;
        for (il2cpp_array_size_t i = 0; i < arr->max_length; ++i)
        {
            Il2CppObject *proxy = proxies[i];
            if (!eft_api::is_il2cpp_object_likely_valid(proxy))
                continue;
            unity::vector3 pos{};
            if (unity::component_world_position(proxy, pos))
                out_pos.push_back(pos);
        }
        if (!out_pos.empty())
            return;
    }

    unity::vector3 pos{};
    if (unity::component_world_position(wio, pos))
        out_pos.push_back(pos);
}

void EspModule::consider_key_interactive(Il2CppObject *obj, std::unordered_set<uintptr_t> &seen_objs,
                                         std::vector<EspModule::keypanel_entry> &out)
{
    if (!eft_api::is_il2cpp_object_likely_valid(obj) || !obj->klass)
        return;
    const uintptr_t key = reinterpret_cast<uintptr_t>(obj);
    if (seen_objs.count(key))
        return;

    // The key ids and their names come from locked_doors.h, which the Teleport
    // tab's Locked Doors card reads too. It used to be four private copies of
    // this same walk (KeyId, _additionalKeys, _keyMap, and the name chain), and
    // the card had a fifth, hard-coded one. One core now.
    const std::vector<locked_doors::requirement> reqs = locked_doors::collect_requirements(obj);
    if (reqs.empty())
        return;

    bool any_code = false;
    bool any_key = false;
    for (const locked_doors::requirement &r : reqs)
    {
        any_code = any_code || r.is_code;
        any_key = any_key || !r.is_code;
    }
    const std::string label = locked_doors::label_for(reqs);
    if (label.empty())
        return;

    std::vector<unity::vector3> positions;
    collect_panel_positions(obj, positions);
    if (positions.empty())
        return;

    seen_objs.insert(key);
    // Keep every panel (open or closed). Distance is applied only when drawing.
    for (const auto &pos : positions)
    {
        keypanel_entry e;
        e.label = label;
        e.pos3d = pos;
        e.distance = 0.f;
        e.is_code = any_code && !any_key;
        out.push_back(std::move(e));
    }
}

void EspModule::collect_string_string_dict(Il2CppObject *dict_obj, std::unordered_map<std::string, std::string> &out)
{
    if (!eft_api::is_il2cpp_object_likely_valid(dict_obj))
        return;
    auto *d = reinterpret_cast<unity::dict<Il2CppString *, Il2CppString *> *>(dict_obj);
    if (!d || !d->m_p_entries || d->m_p_entries->max_length == 0)
        return;

    const int n = static_cast<int>(d->m_p_entries->max_length);
    auto *entries = d->get_entry();
    if (!entries)
        return;

    for (int i = 0; i < n; ++i)
    {
        if (entries[i].m_i_hash_code < 0)
            continue;
        const std::string key = eft_api::try_read_il2cpp_string(entries[i].m_t_key);
        const std::string val = eft_api::try_read_il2cpp_string(entries[i].m_t_value);
        if (key.empty() || val.empty())
            continue;
        out[key] = val;
    }
}

Il2CppObject *EspModule::resolve_passcode_controller(Il2CppObjectInstance &game_world_instance)
{
    if (!game_world_instance.get_instance())
        return nullptr;

    // GameWorld.PasscodeController (property backing field).
    if (Il2CppObject *pc = game_world_instance.get_field<Il2CppObject *>("<PasscodeController>k__BackingField"))
    {
        if (eft_api::is_il2cpp_object_likely_valid(pc))
            return pc;
    }
    if (Il2CppObject *pc = game_world_instance.get_field<Il2CppObject *>("PasscodeController"))
    {
        if (eft_api::is_il2cpp_object_likely_valid(pc))
            return pc;
    }
    // get_PasscodeController is a pure `mov rax,[rcx+0x48]; ret` field return --
    // read <PasscodeController>k__BackingField directly as a last resort before
    // the ClientPasscodeController.Exist fallback below.
    if (Il2CppObject *pc = *reinterpret_cast<Il2CppObject **>(
            reinterpret_cast<uintptr_t>(game_world_instance.get_instance())
            + game_structs::GameWorld::passcode_controller))
    {
        if (eft_api::is_il2cpp_object_likely_valid(pc))
            return pc;
    }

    // ClientPasscodeController.Exist(out controller)
    static const Il2CppImage *assembly = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!assembly)
        return nullptr;
    static const Il2CppClass *cls = il2utils::resolve_class(assembly, "EFT.Passcodes", "ClientPasscodeController");
    if (!cls)
        return nullptr;
    using exist_fn = bool (*)(Il2CppObject **);
    static auto exist = il2utils::get_method<exist_fn>(cls, "Exist", 1);
    if (!exist)
        return nullptr;

    Il2CppObject *out_ctrl = nullptr;
    if (!exist(&out_ctrl) || !eft_api::is_il2cpp_object_likely_valid(out_ctrl))
        return nullptr;
    return out_ctrl;
}

void EspModule::build_generated_passcode_map(Il2CppObject *controller,
                                             std::unordered_map<std::string, std::string> &out)
{
    out.clear();
    if (!eft_api::is_il2cpp_object_likely_valid(controller) || !controller->klass)
        return;

    // ClientLocalPasscodeController._generatedPasscodes (Dictionary<string,string>).
    // Walk class hierarchy — field only on local controller, not network base.
    bool found_field = false;
    for (Il2CppClass *k = controller->klass; k; k = k->parent)
    {
        if (FieldInfo *f = il2utils::resolve_field(k, "_generatedPasscodes"))
        {
            found_field = true;
            if (f->offset > 0)
            {
                Il2CppObject *dict =
                    *reinterpret_cast<Il2CppObject **>(reinterpret_cast<uintptr_t>(controller) + f->offset);
                collect_string_string_dict(dict, out);
            }
            break;
        }
    }
    if (!found_field)
        logger::warn("keypad: _generatedPasscodes field not found on controller class hierarchy — codes will not resolve");
}

void EspModule::foreach_passcode_terminal_from_controller(Il2CppObject *controller,
                                                          const std::function<void(Il2CppObject *)> &fn)
{
    if (!eft_api::is_il2cpp_object_likely_valid(controller) || !controller->klass || !fn)
        return;

    Il2CppObject *dict_obj = nullptr;
    bool found_field = false;
    for (Il2CppClass *k = controller->klass; k; k = k->parent)
    {
        if (FieldInfo *f = il2utils::resolve_field(k, "_passcodeTerminals"))
        {
            found_field = true;
            if (f->offset > 0)
                dict_obj = *reinterpret_cast<Il2CppObject **>(reinterpret_cast<uintptr_t>(controller) + f->offset);
            break;
        }
    }
    if (!found_field)
        logger::warn("keypad: _passcodeTerminals field not found on controller class hierarchy — terminal scan will fall back to scene search");
    if (!eft_api::is_il2cpp_object_likely_valid(dict_obj))
        return;

    // Dictionary<string, List<PasscodeTerminal>>
    auto *d = reinterpret_cast<unity::dict<Il2CppString *, Il2CppObject *> *>(dict_obj);
    if (!d || !d->m_p_entries || d->m_p_entries->max_length == 0)
        return;

    const int n = static_cast<int>(d->m_p_entries->max_length);
    auto *entries = d->get_entry();
    if (!entries)
        return;

    for (int i = 0; i < n; ++i)
    {
        if (entries[i].m_i_hash_code < 0)
            continue;
        Il2CppObject *list_obj = entries[i].m_t_value;
        if (!eft_api::is_il2cpp_object_likely_valid(list_obj))
            continue;

        // List<T>: _items / m_p_list_array
        Il2CppArray *arr = nullptr;
        if (FieldInfo *items_f = il2utils::resolve_field(list_obj->klass, "_items"))
        {
            if (items_f->offset > 0)
                arr = *reinterpret_cast<Il2CppArray **>(reinterpret_cast<uintptr_t>(list_obj) + items_f->offset);
        }
        if (!arr)
        {
            auto *as_list = reinterpret_cast<unity::list *>(list_obj);
            arr = as_list->m_p_list_array;
        }
        if (!arr || arr->max_length <= 0)
            continue;

        int size = static_cast<int>(arr->max_length);
        if (FieldInfo *size_f = il2utils::resolve_field(list_obj->klass, "_size"))
        {
            if (size_f->offset > 0)
            {
                const int s = *reinterpret_cast<int *>(reinterpret_cast<uintptr_t>(list_obj) + size_f->offset);
                if (s >= 0 && s < size)
                    size = s;
            }
        }

        auto **items = reinterpret_cast<Il2CppObject **>(&arr->data);
        for (int j = 0; j < size; ++j)
        {
            if (eft_api::is_il2cpp_object_likely_valid(items[j]))
                fn(items[j]);
        }
    }
}

void EspModule::consider_passcode_terminal(Il2CppObject *terminal,
                                           const std::unordered_map<std::string, std::string> &passcodes,
                                           std::unordered_set<uintptr_t> &seen_objs,
                                           std::vector<EspModule::keypanel_entry> &out)
{
    if (!eft_api::is_il2cpp_object_likely_valid(terminal) || !terminal->klass)
        return;
    const uintptr_t key = reinterpret_cast<uintptr_t>(terminal);
    if (seen_objs.count(key))
        return;

    std::string passcode_id = read_il2cpp_string_field(terminal, "_passcodeId");
    if (passcode_id.empty())
    {
        // get_PasscodeId is a pure `mov rax,[rcx+0x58]; ret` field return -- read
        // _passcodeId directly instead of the managed call.
        Il2CppString *id_str = *reinterpret_cast<Il2CppString **>(
            reinterpret_cast<uintptr_t>(terminal) + game_structs::PasscodeTerminal::passcode_id);
        if (id_str)
            passcode_id = eft_api::try_read_il2cpp_string(id_str);
    }
    if (passcode_id.empty())
        return;

    std::string code;
    if (const auto it = passcodes.find(passcode_id); it != passcodes.end())
        code = it->second;

    // Prefer real generated code; keep passcode_id for late resolve if codes not ready yet.
    std::string label = !code.empty() ? code : passcode_id;

    unity::vector3 pos{};
    if (!unity::component_world_position(terminal, pos))
        return;

    seen_objs.insert(key);
    keypanel_entry e;
    e.label = std::move(label);
    e.passcode_id = std::move(passcode_id);
    e.pos3d = pos;
    e.distance = 0.f;
    e.is_code = true;
    out.push_back(std::move(e));
}

void EspModule::refresh_passcode_labels(Il2CppObjectInstance &game_world_instance)
{
    // CALLER MUST HOLD data_mutex. See the note at the call site.
    //
    // 2026-10-01. This function locked data_mutex itself, at the old lines 3200
    // and 3234, while its only caller already held it (old line 5261). std::mutex
    // is not recursive, so that is a self-deadlock -- and on MSVC it is a THROW,
    // not a hang, because the standard requires lock() to raise
    // std::system_error when the calling thread already owns the mutex.
    //
    // That is what killed the game at 09:01 on 2026-10-01. The crash probe named
    // the type directly -- ".?AVsystem_error@std@@" -- thrown 5900+ times on the
    // game's update thread, in a chain of hk_game_world_update ->
    // ModuleManager::apply -> refresh_passcode_labels. The frames are in
    // TarkovAddons/Workstream_status_2026-09-24.md, 2026-10-01 entry.
    //
    // The lock is the CALLER's to take, because the caller needs the critical
    // section to span both the read and the write-back: taking it only around
    // each individual access would let the render thread observe a snapshot and
    // a published vector that disagree about which pass produced them.
    //
    // Copy-on-write. The published snapshot is const and the render thread may
    // be iterating it right now, so labels are applied to a private copy which
    // is then published back. Mutating the shared vector in place was a second
    // race in this file, independent of the pointer escape.
    //
    // The snapshot is copied under the lock the caller already holds. That copy
    // is the point of the shared_ptr: it keeps the vector alive after the lock
    // is dropped, so the expensive work below runs unlocked.
    std::shared_ptr<const std::vector<keypanel_entry>> snapshot = keypanel_store;
    if (snapshot->empty())
        return;

    bool any_pending = false;
    for (const auto &e : *snapshot)
    {
        if (!e.passcode_id.empty() && (e.label == e.passcode_id || e.label.empty()))
        {
            any_pending = true;
            break;
        }
    }
    if (!any_pending)
        return;

    Il2CppObject *controller = resolve_passcode_controller(game_world_instance);
    if (!controller)
        return;

    std::unordered_map<std::string, std::string> passcodes;
    build_generated_passcode_map(controller, passcodes);
    if (passcodes.empty())
        return;

    auto labelled = std::make_shared<std::vector<keypanel_entry>>(*snapshot);
    for (auto &e : *labelled)
    {
        if (e.passcode_id.empty())
            continue;
        const auto it = passcodes.find(e.passcode_id);
        if (it == passcodes.end() || it->second.empty())
            continue;
        e.label = it->second;
        e.is_code = true;
    }
    // Publish under the caller's lock -- no second acquisition. See the header
    // note: this function no longer locks data_mutex itself.
    keypanel_store = std::move(labelled);
}

void EspModule::scan_passcode_terminals(Il2CppObjectInstance &game_world_instance, std::unordered_set<uintptr_t> &seen,
                                        std::vector<EspModule::keypanel_entry> &out_panels)
{
    Il2CppObject *controller = resolve_passcode_controller(game_world_instance);
    std::unordered_map<std::string, std::string> passcodes;
    if (controller)
        build_generated_passcode_map(controller, passcodes);

    // Prefer controller registry (already discovered terminals) — no FindObjectsOfType.
    if (controller)
    {
        foreach_passcode_terminal_from_controller(
            controller, [&](Il2CppObject *term) { consider_passcode_terminal(term, passcodes, seen, out_panels); });
    }

    // Fallback: scene search if controller list empty / not ready yet.
    if (out_panels.empty() || passcodes.empty())
    {
        static const Il2CppImage *assembly = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!assembly)
            return;
        Il2CppObject *type = il2utils::get_system_type(assembly, "EFT.Passcodes", "PasscodeTerminal");
        if (!type)
            return;
        // Shared walk (module/scene_search.h). PasscodeTerminal membership is static within a
        // location, like the Door list the keypanel scan above already shares, so a 60 s cached
        // list stays fresh for the once-per-location cadence this fallback runs on. The epoch
        // check inside find_objects ties the list to the world, so a transit or world swap can
        // never serve a stale PasscodeTerminal either.
        const scene_search::view view = scene_search::find_objects(type, false,
            GetTickCount64(), locked_doors::kDoorSceneShareMs);
        for (size_t i = 0; i < view.objects.size(); ++i) {
            Il2CppObject* obj = view.objects[i];
            if (!eft_api::is_live_object(obj)) {
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    logger::info("liveness: passcode terminal scan skipped a dead element");
                }
                continue;
            }
            consider_passcode_terminal(obj, passcodes, seen, out_panels);
        }
    }
}

void EspModule::scan_keypanel_esp(Il2CppObjectInstance &game_world_instance,
                                  std::vector<EspModule::keypanel_entry> &out_panels)
{
    out_panels.clear();

    static const Il2CppImage *assembly = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!assembly)
        return;

    std::unordered_set<uintptr_t> seen;
    seen.reserve(64);
    out_panels.reserve(32);

    auto scan_type = [&](const char *ns, const char *name) {
        Il2CppObject *type = il2utils::get_system_type(assembly, ns, name);
        if (!type)
            return;
        // Shared walk (module/scene_search.h): this is the same Door scene the locked-doors
        // scan, the marker check and the unlock button ask for, and keypad membership is as
        // static as the doors themselves. The cache is a strict saving here -- the scan is
        // already latched to once per location, and a hit costs a four-entry lookup.
        const scene_search::view view = scene_search::find_objects(type, false,
            GetTickCount64(), locked_doors::kDoorSceneShareMs);
        for (size_t i = 0; i < view.objects.size(); ++i) {
            Il2CppObject* obj = view.objects[i];
            if (!eft_api::is_live_object(obj)) {
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    logger::info("liveness: scan_keypanel_esp skipped a dead door/keycard element");
                }
                continue;
            }
            consider_key_interactive(obj, seen, out_panels);
        }
    };

    // Door includes KeycardDoor (subclass). CardReader is separate (WIO base).
    scan_type("EFT.Interactive", "Door");
    scan_type("EFT.Interactive", "KeycardDoor");
    scan_type("EFT.Interactive", "CardReader");

    // Modern keypad locks (Ground Zero / Terminal / etc.) — PasscodeTerminal.
    scan_passcode_terminals(game_world_instance, seen, out_panels);
}

void EspModule::refresh_corpse_registry_distances(const unity::vector3 &player_pos, const float min_dist_sq,
                                                  const float max_dist_sq)
{
    for (auto &entry : corpse_registry_)
    {
        if (!entry.has_pos)
            continue;

        const float dx = player_pos.x - entry.pos3d.x;
        const float dy = player_pos.y - entry.pos3d.y;
        const float dz = player_pos.z - entry.pos3d.z;
        entry.dist_sq = dx * dx + dy * dy + dz * dz;
        entry.distance = sqrtf(entry.dist_sq);
        entry.in_range = entry.dist_sq >= min_dist_sq && entry.dist_sq <= max_dist_sq;
    }
}

void EspModule::scan_corpse_registry(Il2CppObjectInstance &game_world_instance, const unity::vector3 &player_pos,
                                     const float min_dist_sq, const float max_dist_sq)
{
    Il2CppObject *game_world = game_world_instance.get_instance();
    if (!game_world)
        return;
    // Shared event-driven store (OnLootSpawn dirty edge + 5 s heal), not a
    // direct GameWorld list read on this scan's own clock.
    eft_api::loot_items::maybe_heal(game_world, GetTickCount64());
    const std::vector<Il2CppObject *> &live = eft_api::loot_items::live_view();

    std::unordered_map<uintptr_t, corpse_registry_entry> existing;
    existing.reserve(corpse_registry_.size());
    for (auto &entry : corpse_registry_)
        existing.emplace(entry.obj_key, std::move(entry));

    std::vector<corpse_registry_entry> merged;
    merged.reserve(16);

    for (Il2CppObject *loot_obj : live)
    {
        if (!loot_obj || !eft_api::class_name_contains(loot_obj, "Corpse"))
            continue;

        Il2CppObject *game_object = unity::component_get_game_object(loot_obj);
        if (!game_object)
            continue;
        Il2CppObject *transform = unity::gameobject_get_transform(game_object);
        if (!transform)
            continue;

        const unity::vector3 pos = unity::transform_get_pos(transform);
        if (!is_valid_pos_counted(pos))
            continue;
        const float dx = player_pos.x - pos.x;
        const float dy = player_pos.y - pos.y;
        const float dz = player_pos.z - pos.z;
        const float dist_sq = dx * dx + dy * dy + dz * dz;
        if (dist_sq < min_dist_sq || dist_sq > max_dist_sq)
            continue;

        Il2CppObjectInstance loot_instance(loot_obj);
        Il2CppObject *item_obj = loot_instance.get_field<Il2CppObject *>("_item");
        if (!item_obj)
            continue;

        Il2CppObject *inventory_root = eft_api::try_resolve_corpse_inventory_root(loot_obj, item_obj);
        if (!inventory_root)
            continue;

        const uintptr_t obj_key = reinterpret_cast<uintptr_t>(loot_obj);
        const auto prev = existing.find(obj_key);
        if (prev != existing.end())
        {
            corpse_registry_entry entry = std::move(prev->second);
            existing.erase(prev);
            entry.inventory_root = inventory_root;
            entry.pos3d = pos;
            entry.has_pos = true;
            entry.dist_sq = dist_sq;
            entry.distance = sqrtf(dist_sq);
            entry.in_range = true;
            merged.push_back(std::move(entry));
            continue;
        }

        // The body's own name. A corpse carries no name of its own -- only the
        // profile id of the player it used to be -- so the label comes from the
        // Player the world still remembers for that id. Resolved once, when the
        // corpse is first registered: the nickname cannot change after death.
        std::string corpse_name = eft_api::try_get_corpse_owner_nickname(
            loot_obj, game_world_instance.get_instance());
        if (corpse_name.empty())
            corpse_name = "Corpse";

        merged.push_back({obj_key, inventory_root, std::move(corpse_name), pos, sqrtf(dist_sq), dist_sq, true, true});
    }

    corpse_registry_ = std::move(merged);
    refresh_corpse_registry_distances(player_pos, min_dist_sq, max_dist_sq);
}

void EspModule::update_corpse_loot_esp(Il2CppObjectInstance &game_world_instance,
                                       std::vector<EspModule::container_esp_entry> &out_corpses, bool &store_dirty,
                                       const bool force_full_refresh)
{
    const ULONGLONG now = GetTickCount64();
    constexpr ULONGLONG corpse_tick_interval_ms = 150;
    constexpr ULONGLONG corpse_scan_interval_ms = 500;
    constexpr int max_corpse_refreshes_per_tick = 1;
    constexpr ULONGLONG corpse_refresh_interval_ms = 5000;
    constexpr size_t max_tracked_corpses = 16;

    if (!force_full_refresh && now - corpse_last_tick_ms_ < corpse_tick_interval_ms)
        return;
    corpse_last_tick_ms_ = now;

    const float loot_min = loot_min_distance->get_value();
    const float min_dist_sq = loot_min * loot_min;
    const float max_dist = loot_distance->get_value();
    const float max_dist_sq = max_dist * max_dist;

    if (force_full_refresh || now - corpse_last_scan_ms_ >= corpse_scan_interval_ms || corpse_registry_.empty())
    {
        scan_corpse_registry(game_world_instance, my_pos, min_dist_sq, max_dist_sq);
        corpse_last_scan_ms_ = now;

        std::unordered_set<uintptr_t> live_keys;
        live_keys.reserve(corpse_registry_.size());
        for (const auto &entry : corpse_registry_)
            live_keys.insert(entry.obj_key);

        for (auto it = corpse_item_caches_.begin(); it != corpse_item_caches_.end();)
        {
            if (live_keys.find(it->first) == live_keys.end())
                it = corpse_item_caches_.erase(it);
            else
                ++it;
        }
    }
    else
    {
        for (auto &entry : corpse_registry_)
            update_corpse_registry_position(entry);
        refresh_corpse_registry_distances(my_pos, min_dist_sq, max_dist_sq);
    }

    std::vector<corpse_registry_entry *> nearby;
    nearby.reserve(corpse_registry_.size());
    for (auto &entry : corpse_registry_)
    {
        if (entry.in_range)
            nearby.push_back(&entry);
    }

    if (nearby.size() > max_tracked_corpses)
    {
        std::partial_sort(
            nearby.begin(), nearby.begin() + static_cast<std::ptrdiff_t>(max_tracked_corpses), nearby.end(),
            [](const corpse_registry_entry *a, const corpse_registry_entry *b) { return a->dist_sq < b->dist_sq; });
        nearby.resize(max_tracked_corpses);
    }

    if (!nearby.empty())
    {
        if (force_full_refresh)
        {
            // Manual refresh: rebuild inventory for every nearby corpse in one press.
            for (corpse_registry_entry *reg_ptr : nearby)
            {
                corpse_registry_entry &reg = *reg_ptr;
                if (!eft_api::is_il2cpp_object_strict(reg.inventory_root))
                    continue;
                container_item_cache &cache = corpse_item_caches_[reg.obj_key];
                cache.obj_key = reg.obj_key;
                if (cache.name.empty())
                    cache.name = reg.name;
                refresh_corpse_item_cache(cache, reg.inventory_root);
            }
        }
        else
        {
            int refreshed = 0;
            for (size_t n = 0; n < nearby.size() && refreshed < max_corpse_refreshes_per_tick; ++n)
            {
                const size_t idx = (corpse_loot_refresh_cursor_ + n) % nearby.size();
                corpse_registry_entry &reg = *nearby[idx];
                if (!eft_api::is_il2cpp_object_strict(reg.inventory_root))
                    continue;

                container_item_cache &cache = corpse_item_caches_[reg.obj_key];
                cache.obj_key = reg.obj_key;
                if (cache.name.empty())
                    cache.name = reg.name;

                const bool needs_items = !cache.items_ptr || cache.items_ptr->empty();
                const bool stale = cache.last_refresh == 0 || now - cache.last_refresh >= corpse_refresh_interval_ms;
                if (!stale && !needs_items)
                    continue;

                refresh_corpse_item_cache(cache, reg.inventory_root);
                ++refreshed;
            }
            corpse_loot_refresh_cursor_ = (corpse_loot_refresh_cursor_ + 1) % nearby.size();
        }
    }

    out_corpses.clear();
    out_corpses.reserve(nearby.size());
    for (const corpse_registry_entry *reg : nearby)
    {
        container_esp_entry visible{};
        visible.container_name = reg->name;
        visible.pos3d = reg->pos3d;
        visible.distance = reg->distance;

        if (container_item_cache *cache_ptr = find_corpse_item_cache(reg->obj_key))
        {
            visible.total_price = cache_ptr->total_price;
            visible.items = cache_ptr->items_ptr;
            if (!cache_ptr->name.empty())
                visible.container_name = cache_ptr->name;
        }

        if (any_loot_category_filter())
        {
            bool any_match = false;
            if (visible.items)
            {
                for (const auto &it : *visible.items)
                {
                    if (should_show_corpse_item(it))
                    {
                        any_match = true;
                        break;
                    }
                }
            }
            if (!any_match)
                continue;
        }

        out_corpses.push_back(std::move(visible));
    }

    store_dirty = true;
}

void EspModule::draw_inventory_list_entry(ImDrawList *draw_list, Il2CppObject *cam,
                                          const EspModule::container_esp_entry &entry, char *text_buf,
                                          const size_t text_buf_size, const ImVec4 &header_color,
                                          const bool show_total_price, const bool show_item_prices,
                                          const bool corpse_list, const float screen_y_offset) const
{
    const float sf = menu::get_scale_factor();
    ImFont *hud_font = menu::get_hud_font();
    const float hud_font_size = esp_text::esp_font_size();
    const float line_h = esp_text::text_size(hud_font, hud_font_size, "Ay").y + 2.f * menu::get_scale_factor();
    const float line_w = 2.f * sf;
    const float text_gap = 4.f * sf;
    const float initial_y_offset = line_h + 4.f * sf;
    const float line_x = 10.f * sf;

    std::vector<const container_item_entry *> visible_items;
    if (entry.items)
    {
        visible_items.reserve(entry.items->size());
        for (const auto &item : *entry.items)
        {
            const bool visible = corpse_list ? should_show_corpse_item(item) : should_show_container_item(item);
            if (visible)
                visible_items.push_back(&item);
        }
    }

    unity::vector3 screen_pos = eft_api::world_to_screen(cam, entry.pos3d, game_state::esp_draw_zoom);
    if (!eft_api::is_visible(screen_pos))
        return;
    screen_pos.y += screen_y_offset;

    const int distance_m = static_cast<int>(entry.distance);
    const bool show_dist = show_esp_distance_labels();
    const float sort_dist = show_dist ? entry.distance : 0.f;

    if (visible_items.empty())
    {
        if (show_dist)
            snprintf(text_buf, text_buf_size, "[%dm] %s", distance_m, entry.container_name.c_str());
        else
            snprintf(text_buf, text_buf_size, "%s", entry.container_name.c_str());
        esp_text::draw_simple(draw_list, hud_font, hud_font_size, ImVec2(screen_pos.x, screen_pos.y), header_color,
                              text_buf, sort_dist);
        return;
    }

    const ImVec2 anchor = {screen_pos.x, screen_pos.y};
    const float bar_top = anchor.y - initial_y_offset;
    const float bar_height = static_cast<float>(visible_items.size()) * line_h + line_h * 0.5f;
    const float bar_left = anchor.x - line_x;
    const float text_right = bar_left - line_w - text_gap;

    // The bar is the same colour as the header it labels, so it follows the
    // container/corpse colour instead of a fixed yellow that no scheme owned.
    draw_list->AddRectFilled({bar_left, bar_top}, {bar_left + line_w, bar_top + bar_height},
                             ImGui::ColorConvertFloat4ToU32(
                                 {header_color.x, header_color.y, header_color.z, 0.86f}));

    if (show_total_price && entry.total_price > 0)
    {
        char price_suffix[32]{};
        format_price_suffix(price_suffix, sizeof(price_suffix), entry.total_price);
        if (show_dist)
            snprintf(text_buf, text_buf_size, "[%dm] %s %s", distance_m, entry.container_name.c_str(), price_suffix);
        else
            snprintf(text_buf, text_buf_size, "%s %s", entry.container_name.c_str(), price_suffix);
    }
    else if (show_dist)
    {
        snprintf(text_buf, text_buf_size, "[%dm] %s", distance_m, entry.container_name.c_str());
    }
    else
    {
        snprintf(text_buf, text_buf_size, "%s", entry.container_name.c_str());
    }

    {
        const ImVec2 header_size = esp_text::text_size(hud_font, hud_font_size, text_buf);
        esp_text::draw_simple_topleft(draw_list, hud_font, hud_font_size,
                                      {text_right - header_size.x, bar_top - line_h}, header_color, text_buf,
                                      sort_dist);
    }

    float item_y = bar_top;
    for (const container_item_entry *item : visible_items)
    {
        const ImVec4 item_color = color_for_loot_price(item->price, item->is_quest, item->is_provision);
        // Read per visible item: two toggle loads and an enum switch on a path that
        // already measures text for every row. Nothing is allocated -- the badge is a
        // literal, and "" is what a non-wishlist row gets.
        const char *wl_tag = wishlist_badge(item->wl);

        // THE HIDEOUT'S OUTSTANDING COUNT, and it rides with the row rather
        // than under it: "Rouble (5000) [need 7]" says both the amount here
        // and the amount still missing, and the two are different questions.
        //
        // COMPUTED AT DRAW TIME, for the same reason as the world label: the
        // container cache is refreshed on an interval, so a count read from
        // the cached entry is as old as the last refresh, and a count that
        // only moves once a minute reads as static.
        char need_suffix[32]{};
        {
            const int need = item->template_id.empty()
                ? item->need_count
                : eft_api::hideout_outstanding_count(item->template_id);
            if (need > 0)
                snprintf(need_suffix, sizeof(need_suffix), " [need %d]", need);
        }

        if (show_item_prices && item->price > 0)
        {
            char price_suffix[32]{};
            format_price_suffix(price_suffix, sizeof(price_suffix), item->price);

            if (item->count > 1)
            {
                snprintf(text_buf, text_buf_size, "%s%s%s %s (%d)", wl_tag, item->name.c_str(),
                         need_suffix, price_suffix, item->count);
            }
            else
            {
                snprintf(text_buf, text_buf_size, "%s%s%s %s", wl_tag, item->name.c_str(), need_suffix,
                         price_suffix);
            }
        }
        else if (item->count > 1)
        {
            snprintf(text_buf, text_buf_size, "%s%s%s (%d)", wl_tag, item->name.c_str(), need_suffix,
                     item->count);
        }
        else
        {
            snprintf(text_buf, text_buf_size, "%s%s%s", wl_tag, item->name.c_str(), need_suffix);
        }

        const ImVec2 item_size = esp_text::text_size(hud_font, hud_font_size, text_buf);
        esp_text::draw_simple_topleft(draw_list, hud_font, hud_font_size, {text_right - item_size.x, item_y},
                                      item_color, text_buf, entry.distance);
        item_y += line_h;
    }
}

void EspModule::draw_container_entry(ImDrawList *draw_list, Il2CppObject *cam,
                                     const EspModule::container_esp_entry &entry, char *text_buf,
                                     const size_t text_buf_size, const float screen_y_offset) const
{
    const bool show_prices = container_show_value->get_value();
    draw_inventory_list_entry(draw_list, cam, entry, text_buf, text_buf_size, container_color->get_value(), show_prices,
                              show_prices, false, screen_y_offset);
}

void EspModule::draw_corpse_entry(ImDrawList *draw_list, Il2CppObject *cam, const EspModule::container_esp_entry &entry,
                                  char *text_buf, const size_t text_buf_size) const
{
    const bool show_prices = show_loot_prices->get_value();
    draw_inventory_list_entry(draw_list, cam, entry, text_buf, text_buf_size, loot_color->get_value(), show_prices,
                              show_prices, true);
}

ImVec4 EspModule::quest_poi_color(const quest_esp::poi_type type) const
{
    switch (type)
    {
    case quest_esp::poi_type::visit:
        return quest_visit_color->get_value();
    case quest_esp::poi_type::find:
        return quest_find_color->get_value();
    case quest_esp::poi_type::place:
        return quest_place_color->get_value();
    }
    return quest_visit_color->get_value();
}

std::string EspModule::quest_poi_group_key(const quest_esp::poi_entry &poi)
{
    return quest_labels::group_key(poi.condition, poi.pos.x, poi.pos.y, poi.pos.z, poi.quest_name,
                                   static_cast<int>(poi.type));
}

void EspModule::draw_quest_esp_overlay(ImDrawList *draw_list, Il2CppObject *cam,
                                       const std::vector<quest_esp::poi_entry> &pois, char *text_buf,
                                       const size_t text_buf_size) const
{
    if (!quest_esp_enabled->get_value())
        return;

    const float max_dist = quest_esp_distance->get_value();
    const float font = esp_text::quest_esp_font_size();
    ImFont *hud_font = menu::get_hud_font();

    // Groups: the POIs of ONE OBJECTIVE. An objective can own several markers
    // (a place condition offering several locations, a find condition with
    // several matching items), and those are one objective -- one label. The
    // key is the condition, falling back to name/kind/spot when a POI has none.
    std::unordered_map<std::string, std::vector<const quest_esp::poi_entry *>> groups;
    groups.reserve(pois.size());

    for (const auto &poi : pois)
    {
        const float live_dist = my_pos.distance(poi.pos);
        if (live_dist > max_dist)
            continue;
        groups[quest_poi_group_key(poi)].push_back(&poi);
    }

    // ONE LABEL PER OBJECTIVE, AND ONE WHERE OBJECTIVES OVERLAP.
    //
    // The group above is one objective, so a multi-place objective no longer
    // labels every place it offers. What is left is the other direction:
    // several objectives of ONE quest at ONE place ("place the ComTacs and the
    // 6B47 in one place") -- different conditions, so different groups, whose
    // labels land on top of each other.
    //
    // quest_labels::plan decides which label survives -- the one on the
    // NEAREST marker, so its colour and position do not change from frame
    // to frame -- and which markers fold into it, carrying their descriptions
    // over. The decision is arithmetic and lives in its own header so the
    // harness can test the real thing; see module/quest_label_dedupe.h.
    struct marker
    {
        const quest_esp::poi_entry *anchor = nullptr;
        unity::vector3 screen_pos{};
        float distance = 0.f;
        ImVec4 color{};
        std::string text;
        std::vector<std::string> descriptions;
    };
    std::unordered_map<std::string, std::vector<marker>> by_name;

    for (const auto &[key, group] : groups)
    {
        (void)key;
        if (group.empty())
            continue;

        // The anchor is the NEAREST VISIBLE marker of the objective, not the
        // first one the collect reached. Emission order is zone-id order, and
        // the nearest place is the one the player is looking at; using the
        // first also meant a multi-place objective whose first place was off
        // screen drew no label even with another place in view.
        const quest_esp::poi_entry *anchor_poi = nullptr;
        unity::vector3 screen_pos{};
        float anchor_distance = 0.f;
        for (const quest_esp::poi_entry *poi : group)
        {
            if (!poi)
                continue;
            const unity::vector3 projected =
                eft_api::world_to_screen(cam, poi->pos, game_state::esp_draw_zoom);
            if (!eft_api::is_visible(projected))
                continue;
            const float distance = my_pos.distance(poi->pos);
            if (!anchor_poi || distance < anchor_distance)
            {
                anchor_poi = poi;
                screen_pos = projected;
                anchor_distance = distance;
            }
        }
        if (!anchor_poi)
            continue;

        marker m{};
        m.anchor = anchor_poi;
        m.screen_pos = screen_pos;
        m.distance = anchor_distance;
        m.color = quest_poi_color(anchor_poi->type);
        if (show_esp_distance_labels())
            snprintf(text_buf, text_buf_size, "[QUEST] [%dm] %s", static_cast<int>(m.distance),
                     anchor_poi->quest_name.c_str());
        else
            snprintf(text_buf, text_buf_size, "[QUEST] %s", anchor_poi->quest_name.c_str());
        m.text = text_buf;

        // Descriptions pre-filled on game thread (fill_poi_descriptions). Draw is string-only —
        // never call IL2CPP from ImGui/present (caused Runtime abort when Descriptions ON).
        if (quest_esp_descriptions->get_value())
        {
            m.descriptions.reserve(group.size());
            for (const quest_esp::poi_entry *poi : group)
            {
                if (!poi || poi->description.empty())
                    continue;

                const auto duplicate = std::find(m.descriptions.begin(), m.descriptions.end(), poi->description);
                if (duplicate != m.descriptions.end())
                    continue;

                m.descriptions.push_back(poi->description);
            }
        }

        by_name[anchor_poi->quest_name].push_back(std::move(m));
    }

    const float overlap_radius = quest_labels::default_radius * menu::get_scale_factor();

    for (auto &[name, markers] : by_name)
    {
        (void)name;
        if (markers.empty())
            continue;

        std::vector<quest_labels::marker> positions;
        positions.reserve(markers.size());
        for (const marker &m : markers)
            positions.push_back({m.screen_pos.x, m.screen_pos.y, m.distance});

        const quest_labels::result laid_out = quest_labels::plan(positions, overlap_radius);

        // A folded marker's descriptions are carried over to the label that
        // survived, rather than dropped. An objective's text is information;
        // the overlap was a layout problem, not a reason to hide it.
        for (size_t i = 0; i < markers.size(); ++i)
        {
            if (laid_out.entries[i].keeps_label) continue;
            const size_t owner = laid_out.entries[i].folds_into;
            if (owner >= markers.size()) continue;
            for (const std::string &description : markers[i].descriptions)
            {
                const auto duplicate = std::find(markers[owner].descriptions.begin(),
                                                 markers[owner].descriptions.end(), description);
                if (duplicate != markers[owner].descriptions.end()) continue;
                markers[owner].descriptions.push_back(description);
            }
        }

        // Drawn in the plan's order: nearest first, so the label that is
        // on top is the one on the closest marker.
        for (const size_t index : laid_out.order)
        {
            if (!laid_out.entries[index].keeps_label) continue;
            const marker &m = markers[index];

            esp_text::draw_simple(draw_list, hud_font, font, {m.screen_pos.x, m.screen_pos.y}, m.color,
                                  m.text, show_esp_distance_labels() ? m.distance : 0.f);

            if (m.descriptions.empty()) continue;
            const float sf = menu::get_scale_factor();
            const float desc_font = font * 0.85f;
            const ImVec4 desc_color = {0.92f, 0.92f, 0.92f, 0.88f};
            float line_y = m.screen_pos.y + esp_text::text_size(hud_font, font, m.text).y + 2.f * sf;

            for (const std::string &description : m.descriptions)
            {
                esp_text::draw_simple(draw_list, hud_font, desc_font, {m.screen_pos.x, line_y}, desc_color,
                                      description, m.distance);
                line_y += esp_text::text_size(hud_font, desc_font, description).y + 1.f * sf;
            }
        }
    }
}

// Shared by the Loot Teleporter card.  These deliberately use the selected
// controls even when the corresponding ESP-only toggle is off.
//
// The predicate itself now lives in item_categories::matches_teleport_filter,
// because LootTeleportModule had a verbatim copy of this switch and the two had
// already drifted: the copy there had been moved onto the class taxonomy, this one
// was still delegating to the substring category_allows. What stays here is the
// part that genuinely is per-module -- which ConfigValues to read, and the lazy
// wishlist refresh, which needs a live Il2CppObject*.
//
// Deliberate difference from the ESP draw path below: this filter picks ONE
// option, so each option decides alone -- option 2 asks category OR wishlist,
// never "is this the selected item too". loot_ui_filter_allowed has two
// independent checkboxes and applies the "selected items only" gate BEFORE the
// category gate, so with both on it shows only the selected item if it is in the
// category. Different UI shape, different answer; not a drift.
bool EspModule::matches_loot_teleport_filter(const int filter, const std::string &template_id, std::string name,
                                             const bool is_quest, Il2CppObject *local_player)
{
    (void)name; // the shared predicate does not match on the display name

    if (filter == 2 && local_player && !wishlist_sets_.ready)
    {
        // get_Profile is a pure field return (`mov rax,[rcx+0AB0h]; ret`):
        // read Player._profile directly. local_player was checked above.
        Il2CppObject* profile_obj = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(local_player)
            + game_structs::Player::profile);
        if (profile_obj)
            ensure_wishlist_sets(profile_obj);
    }

    const std::string& selected = loot_selected_item->get_selected_id();
    item_categories::teleport_filter_input in;
    in.is_quest = is_quest;
    in.wishlist = classify_template(template_id);
    // The group and the user's selection, so the shared predicate can answer "is this in
    // the wishlist group I picked" rather than only "is this on the wishlist at all".
    in.wl_group = item_categories::classify_group(template_id, wishlist_sets_);
    in.wl_mask = wishlist_mask();
    in.category_kind = game_items::loot_kind_by_id(template_id);
    in.category = loot_category_filter->get_value();
    in.selected_id = selected.c_str();
    if (loot_selected_item->is_multi())
        in.selected_ids = loot_selected_item->get_matched_ids();
    in.template_id = template_id.c_str();
    return item_categories::matches_teleport_filter(filter, in);
}

void EspModule::export_exfil_coords()
{
    if (king_payload::enabled())
    {
        logger::warn("Export exfils is disabled in memory-only mode.");
        return;
    }
    if (!game_state::is_in_raid)
    {
        logger::warn("Export exfils: enter a raid first.");
        return;
    }

    std::vector<exfil> local_exfils;
    std::vector<transit> local_transits;
    unity::vector3 player_pos{};
    std::string location = current_location_id;

    {
        std::lock_guard<std::mutex> lock(data_mutex);
        local_exfils = *exfil_store;
        local_transits = *transits_store;
        player_pos = my_pos;
        if (location.empty())
            location = current_location_id;
    }

    if (local_exfils.empty() && local_transits.empty())
    {
        logger::warn("Export exfils: no data yet. Enable Extracts & Transits and wait ~1s in raid.");
        return;
    }

    using json = nlohmann::json;
    json root;
    root["location"] = location.empty() ? "unknown" : location;
    root["player"] = json::array({player_pos.x, player_pos.y, player_pos.z});

    json exfils_json = json::array();

    for (const auto &exfil : local_exfils)
    {
        exfils_json.push_back(
            {{"name", exfil.parts.name}, {"world", json::array({exfil.pos3d.x, exfil.pos3d.z})}, {"y", exfil.pos3d.y}});

        logger::debug("Exfil '{}' world=[{},{}] y={}", exfil.parts.name,
                      static_cast<int>(exfil.pos3d.x), static_cast<int>(exfil.pos3d.z),
                      static_cast<int>(exfil.pos3d.y));
    }

    json transits_json = json::array();
    for (const auto &transit : local_transits)
    {
        transits_json.push_back({{"name", transit.name},
                                 {"world", json::array({transit.pos3d.x, transit.pos3d.z})},
                                 {"y", transit.pos3d.y}});
        logger::debug("Transit '{}' world=[{},{}]", transit.name,
                      static_cast<int>(transit.pos3d.x), static_cast<int>(transit.pos3d.z));
    }

    root["exfils"] = exfils_json;
    root["transits"] = transits_json;
    root["note"] = "Exfil world coordinates for minimap calibration.";

    const std::string maps_dir = minimap::get_maps_directory();
    std::error_code ec;
    if (!maps_dir.empty())
        std::filesystem::create_directories(maps_dir, ec);

    const std::string file_name = "exfil_coords_" + (location.empty() ? "unknown" : location) + ".json";
    const std::string out_path = maps_dir.empty() ? file_name : item_pricing::join_path(maps_dir, file_name);

    std::ofstream out(out_path);
    if (!out.is_open())
    {
        logger::error("Export exfils: failed to write " + out_path);
        return;
    }

    out << root.dump(2);
    logger::info("Export exfils: saved " + out_path);
    logger::info("Player pos: x=" + std::to_string(static_cast<int>(player_pos.x)) +
                 " y=" + std::to_string(static_cast<int>(player_pos.y)) +
                 " z=" + std::to_string(static_cast<int>(player_pos.z)));
}

void EspModule::clear_runtime_cache()
{
    // Report the raid that just ended before its counters reset: "N item(s)"
    // proves the scan ran, and the closest-point count proves the managed call
    // fired -- so a raid with zero loot-oob lines is "ran and found nothing",
    // not "never armed" and not "armed but never called".
    if (logger::debug_enabled() && loot_oob_scanned_ > 0)
    {
        logger::debug("loot-oob: raid scan done: {} item(s) checked, {} closest-point probe(s), "
                      "{} outside-bounds hit(s), {} inside-geometry hit(s)",
                      loot_oob_scanned_, playable_bounds::closest_calls(),
                      playable_bounds::outside_hits(), playable_bounds::solid_hits());
    }
    playable_bounds::reset();
    loot_oob_scanned_ = 0;
    loot_oob_armed_logged_ = false;
    loot_honeypot_logged_ = false;
    // Cleared here rather than left to run for the session: the keys are raw player pointers,
    // and a stale entry whose address is reused by a different object would serve one
    // player's visibility for another's skeleton.
    vis_memo_.clear();
    // Same reason, and its answers are tint decisions that must not cross a raid boundary.
    box_vis_memo_.clear();
    // Same reason again: the identity cache is keyed by the player object address, so a
    // new raid reusing an address must not serve the previous player's name, health or
    // kind.
    player_identity_.clear();
    // Same defect as switch_objects_ (see reset_raid_context): this cache is keyed by the
    // loot object's address and stores the transform resolved from it. A new raid that
    // reuses an address for an object of the SAME class passes loot_node_cache_valid's
    // klass compare -- the one guard it has -- and hands back the previous raid's
    // transform, which is a freed pointer or a position in a world that no longer exists.
    loot_node_cache_.clear();
    {
        std::lock_guard<std::mutex> lock(data_mutex);
        item_info_cache.clear();
        // template_name_cache_ is NOT cleared: it is keyed by template id and
        // holds the game's own text, which a raid transition republishes
        // unchanged (see clear_object_display_caches). item_info_cache above IS
        // keyed by the item object, an address the next raid hands to something
        // else.
        // The key names the keypad overlay draws come from the game's own
        // localization and item database, so they are held for the same reason,
        // and their cache lives in locked_doors.h. What a raid transition does
        // invalidate is a NAME THAT NAMES AN OBJECT -- the exfil, transit and
        // container labels, which are keyed by a raw pointer.
        eft_api::clear_object_display_caches();
        container_registry_.clear();
        container_item_caches_.clear();
        corpse_registry_.clear();
        corpse_item_caches_.clear();
        container_marker_snapshot_.clear();
        container_position_cursor_ = 0;
        container_loot_refresh_cursor_ = 0;
        corpse_loot_refresh_cursor_ = 0;
        corpse_last_tick_ms_ = 0;
        corpse_last_scan_ms_ = 0;
        container_registry_scan_ms_ = 0;
        container_first_scan_ms_ = 0;
        container_camera_edge_epoch_ = 0;
        container_last_tick_ms_ = 0;
        quest_esp_last_refresh_ms_ = 0;
        quest_poi_sweep_ms_ = 0;
        loot_esp_last_scan_ms_ = 0;
        loot_camera_edge_epoch_ = 0;
        quest_items_last_scan_ms_ = 0;
        // The three slow-layer clocks start over with everything else, so the first
        // frame of the new raid scans instead of waiting out the previous raid's tick.
        exfil_state_ms_ = 0;
        switch_state_ms_ = 0;
        transit_set_ms_ = 0;
        wishlist_sets_ = {};
        wishlist_sets_refresh_ms_ = 0;
        // Cross-raid reset: the sidequest pick is a process-global that otherwise
        // carries a completed quest's item set into the next raid (ghost items).
        sidequest_selection::clear();
        quest_esp::reset_incremental();
        // Publish EMPTY snapshots rather than resetting the pointers. A reset
        // shared_ptr would make `*store` undefined for every reader, and these
        // are dereferenced from the render thread with no lock held.
        exfil_store = publish_empty<exfil>();
        transits_store = publish_empty<transit>();
        player_store = publish_empty<player>();
        loot_store = publish_empty<loot_entry>();
        quest_item_store = publish_empty<loot_entry>();
        grenade_store = publish_empty<grenade_entry>();
        tripwire_store = publish_empty<tripwire_entry>();
        // Keypad store is intentionally NOT cleared here: panel positions are
        // world-based, not player-based, and clearing keypanel_scanned_once_
        // here forced a re-run of FindObjectsOfType every time
        // reset_raid_context() ran (game-world pointer instability between
        // frames made it run every frame, killing FPS while keypad ESP was on).
        // Keypad rescan is gated on location change in gameworld_update instead.
        container_store_ = publish_empty<container_esp_entry>();
        corpse_store_ = publish_empty<container_esp_entry>();
        skeleton_store = publish_empty<skeleton_entry>();
        quest_poi_store = publish_empty<quest_esp::poi_entry>();
        bot_corpse_store_ = publish_empty<bot_corpse_marker>();
        bot_corpse_ai_profiles_.clear();
        bot_corpse_last_scan_ms_ = 0;
        bot_corpse_ai_profiles_ms_ = 0;
    }

    quest_esp::clear_caches();
    last_prices_version_ = 0;
    // Zero the published numbers now rather than letting the panel show a
    // freshly emptied cache as non-empty for up to a second.
    stats_entries_.store(0, std::memory_order_relaxed);
    stats_bytes_.store(0, std::memory_order_relaxed);
    stats_last_computed_ms_ = 0;
}

// Walks every cache. GAME THREAD ONLY -- the containers below are game-thread
// confined, and this is what keeps it that way. Called at most once a second
// from gameworld_update(), and unconditionally from clear_runtime_cache() so
// the numbers drop to zero the moment the caches are emptied.
void EspModule::refresh_cache_stats()
{
    // Zoned, and it is the answer to the 469.8 ms frame.
    //
    // The 2026-10-03 capture put EspModule::gameworld_update at mean 1.64 ms / max
    // 469.8 ms, and the phase probe showed 457 ms of that (94.2%) in `tail` -- the
    // post-loop block this call sits in. Four unbounded containers are walked here
    // (item_info_cache, template_name_cache_, container_item_caches_,
    // corpse_item_caches_), plus quest_esp's two counters, on the GAME THREAD, once
    // per second. A cache that grows without bound walked once a second is exactly the
    // shape that produces one lone multi-hundred-millisecond frame, and until now it
    // had no zone, so nothing in any capture could name it.
    TA_ZONE_N("esp_scan::refresh_cache_stats");
    size_t count = item_info_cache.size() + template_name_cache_.size();
    size_t bytes = 0;

    for (const auto &[_, info] : item_info_cache)
        bytes += info.name.size() + 64;
    for (const auto &[_, name] : template_name_cache_)
        bytes += name.size() + 32;

    for (const auto &[_, cache] : container_item_caches_)
    {
        count += 1 + cache.items.size();
        bytes += 48;
        for (const auto &item : cache.items)
            bytes += item.name.size() + 48;
    }
    for (const auto &[_, cache] : corpse_item_caches_)
    {
        count += 1 + cache.items.size();
        bytes += 48;
        for (const auto &item : cache.items)
            bytes += item.name.size() + 48;
    }

    count += quest_esp::get_runtime_cache_count();
    bytes += quest_esp::get_runtime_cache_bytes();

    stats_entries_.store(count, std::memory_order_relaxed);
    stats_bytes_.store(bytes, std::memory_order_relaxed);
    stats_last_computed_ms_ = GetTickCount64();
}

// Render thread. A plain atomic load: no lock, no map iteration, and therefore
// no way to collide with the game thread's inserts. A second of staleness on a
// diagnostics readout costs nothing.
[[nodiscard]] size_t EspModule::get_runtime_cache_count()
{
    return stats_entries_.load(std::memory_order_relaxed);
}

[[nodiscard]] size_t EspModule::get_runtime_cache_bytes()
{
    return stats_bytes_.load(std::memory_order_relaxed);
}

bool EspModule::prices_feature_enabled() const
{
    // The bands count as a price feature. Leaving them out would mean the
    // price table is never loaded when a user has ONLY the bands turned on,
    // and every price would be zero -- which is the "the colours I painted
    // do nothing" bug, caused by a missing term in a boolean.
    return show_loot_prices->get_value() || container_show_value->get_value() ||
           loot_price_gradient->get_value();
}

// The checkbox behind the plain-function query the hook uses. A STATIC because
// THE HANDBOOK REVEAL'S QUERY LIVES ON THE RAID DASHBOARD now, with the switch
// itself. The hook must not know about a module, and the switch is the
// dashboard's.

void EspModule::init()
{
    g_esp_module_instance = this;

    // Per-world cache resets registered on the world_reset registry so they fire uniformly
    // at every world boundary (raid start, raid end, transit) instead of relying on the
    // scattered !is_in_raid switch-gate and the gameworld_update world_changed pull alone.
    // The existing pull (last_world_epoch_ != game_world_identity()) stays as a safety net.
    game_state::register_world_reset(&esp_world_reset_thunk, "EspModule::reset_raid_context");
    game_state::register_world_reset(&quest_esp::clear_caches, "quest_esp::clear_caches");
    game_state::register_world_reset(&eft_api::reset_exfil_camera_edge,
        "eft_api::reset_exfil_camera_edge");

    // Retain these implementations but omit their controls from Visuals.
    //
    // "Omit their controls from Visuals" is what this card IS now. The
    // comment was written when the Visuals category had no cards at all and
    // the plan was to move these there; the card that plan wanted is the
    // Appearance panel, which now draws the forty-four appearance colours
    // under a heading that says "ESP". The block below is still commented
    // out, and it is a different set -- the grenade, tripwire and keypanel
    // controls, which are BEHAVIOUR rather than appearance and belong on a
    // card of their own if they are ever to be shown. Their colours are
    // appearance and are drawn there.
    /*grenade_esp->set_hidden_in_owner_menu(true);
        grenade_esp_distance->set_hidden_in_owner_menu(true);
        grenade_color->set_hidden_in_owner_menu(true);
        grenade_show_fuse->set_hidden_in_owner_menu(true);
        tripwire_esp->set_hidden_in_owner_menu(true);
        tripwire_color->set_hidden_in_owner_menu(true);
        keypanel_esp->set_hidden_in_owner_menu(true);
        keypanel_esp_distance->set_hidden_in_owner_menu(true);
        keypanel_color->set_hidden_in_owner_menu(true);
        loot_price_gradient->set_hidden_in_owner_menu(true);
        loot_high_value_max_range->set_hidden_in_owner_menu(true);
        loot_gradient_cheap->set_hidden_in_owner_menu(true);
        loot_gradient_expensive->set_hidden_in_owner_menu(true);
        loot_gradient_above_max->set_hidden_in_owner_menu(true);
        loot_gradient_max->set_hidden_in_owner_menu(true);*/

    // Keep the visual features active while simplifying their card UI.
    ConfigValue *hidden_visual_values[] = {
        extracts_color,
        transits_color,
        player_color,
        scav_color,
        boss_color,
        guard_color,
        cultist_color,
        raider_color,
        defector_color,
        civilian_color,
        infected_color,
        black_division_color,
        btr_color,
        box_color,
        box_thickness,
        box_visible_color,
        box_occluded_color,
        health_color,
        health_low_color,
        skeleton_health_colors,
        skeleton_color,
        skeleton_thickness,
        skeleton_visible_color,
        skeleton_occluded_color,
        grenade_color,
        tripwire_color,
        tripwire_danger_color,
        keypanel_color,
        loot_color,
        loot_hideout_color,
        loot_wishlist_color,
        loot_sidequest_color,
        loot_gradient_cheap,
        loot_gradient_expensive,
        loot_gradient_above_max,
        loot_bracket_color_1,
        loot_bracket_color_2,
        loot_bracket_color_3,
        loot_bracket_color_4,
        loot_bracket_color_5,
        loot_bracket_color_6,
        container_color,
        quest_item_color,
        quest_visit_color,
        quest_find_color,
        quest_place_color,
    };
    for (ConfigValue *value : hidden_visual_values)
        value->set_hidden_in_owner_menu(true);
    extracts->set_master_toggle(true);
    switches->set_master_toggle(true);
    transits->set_master_toggle(true);
    players->set_master_toggle(true);
    npc->set_master_toggle(true);
    player_box->set_master_toggle(true);
    player_health->set_master_toggle(true);
    skeleton->set_master_toggle(true);
    esp_optic->set_master_toggle(true);
    loot_esp->set_master_toggle(true);
    container_esp->set_master_toggle(true);
    quest_items->set_master_toggle(true);
    quest_esp_enabled->set_master_toggle(true);
    grenade_esp->set_master_toggle(true);
    keypanel_esp->set_master_toggle(true);
}

bool EspModule::is_active() const
{
    // Masters that were missing. player_box / player_health / skeleton /
    // esp_optic are all set_master_toggle(true) in init().
    const bool esp_master_on = players->get_value() || npc->get_value() || loot_esp->get_value() ||
                               grenade_esp->get_value() || tripwire_esp->get_value() ||
                               keypanel_esp->get_value() || container_esp->get_value() ||
                               quest_items->get_value() || quest_esp_enabled->get_value() ||
                               extracts->get_value() || switches->get_value() || transits->get_value() ||
                               player_box->get_value() || player_health->get_value() || skeleton->get_value() ||
                               esp_optic->get_value();
    if (esp_master_on)
        return true;

    // The radar and the big map do not own a game-world scan: this module does.
    // Both read the stores published by gameworld_update below, so a user who
    // turned every ESP toggle off and left the map on had a map with no
    // extracts, no transits and no players on it.
    const bool radar_on = minimap_module_self && minimap_module_self->radar->get_value();
    const bool big_map_on = map_module_self && map_module_self->big_map->get_value();
    return radar_on || big_map_on;
}

EspModule::big_map_store_counts EspModule::big_map_stores() const
{
    std::lock_guard<std::mutex> lock(data_mutex);
    return {exfil_store ? static_cast<int>(exfil_store->size()) : 0,
        transits_store ? static_cast<int>(transits_store->size()) : 0,
        player_store ? static_cast<int>(player_store->size()) : 0};
}

void EspModule::prepare_menu_draw()
{
    const auto dis = [](ConfigValue *v, const bool disabled) { v->set_disabled(disabled); };

    const bool world_extracts = extracts->get_value();
    const bool world_switches = switches->get_value();
    const bool world_transits = transits->get_value();
    const bool grenades_on = grenade_esp->get_value();
    const bool players_on = players->get_value();
    const bool npc_on = npc->get_value();
    const bool player_labels_on = players_on || npc_on;
    const bool box_on = player_box->get_value();
    const bool health_on = player_health->get_value();
    const bool skeleton_on = skeleton->get_value();
    const bool loot_on = loot_esp->get_value();
    // "Colour the labels by price" -- the master switch. What it paints with
    // is the mode dropdown's business (a gradient, or the six bands).
    const bool price_colour_on = loot_on && loot_price_gradient->get_value();
    const bool high_value_range_on = loot_on && loot_high_value_max_range->get_value();
    // Gradient Max Value is shared by price gradient colors and high-value max-range threshold.
    const bool gradient_max_needed = price_colour_on || high_value_range_on;
    const bool containers_on = container_esp->get_value();
    const bool quest_items_on = quest_items->get_value();
    const bool quest_overlay_on = quest_esp_enabled->get_value();
    // Map quest markers only count when the minimap master toggle is on (no silent work).
    const bool quest_map_on = minimap_module_self && minimap_module_self->radar->get_value() &&
                              minimap_module_self->radar_minimap_quest_esp->get_value();
    const bool quest_poi_on = quest_overlay_on || quest_map_on;
    const bool quest_section_on = quest_items_on || quest_poi_on;

    const bool trip_on = tripwire_esp->get_value();
    const bool keypanels_on = keypanel_esp->get_value();
    section_world_->set_section_active(world_extracts || world_switches || world_transits || grenades_on || trip_on || keypanels_on);
    dis(extracts_color, !world_extracts);
    dis(transits_color, !world_transits);
    dis(grenade_esp_distance, !grenades_on);
    dis(grenade_color, !grenades_on);
    dis(grenade_show_fuse, !grenades_on);
    dis(tripwire_color, !trip_on);
    dis(tripwire_danger_color, !trip_on);
    dis(keypanel_esp_distance, !keypanels_on);
    dis(keypanel_color, !keypanels_on);

    section_players_->set_section_active(player_labels_on);
    dis(player_color, !players_on);
    dis(scav_color, !npc_on);
    dis(boss_color, !npc_on);
    dis(guard_color, !npc_on);
    dis(cultist_color, !npc_on);
    dis(raider_color, !npc_on);
    dis(defector_color, !npc_on);
    dis(civilian_color, !npc_on);
    dis(infected_color, !npc_on);
    dis(black_division_color, !npc_on);
    dis(btr_color, !npc_on);
    dis(show_bot_names, !player_labels_on);
    dis(player_distance, !player_labels_on);

    const bool optic_on = esp_optic->get_value();
    section_optic_->set_section_active(optic_on);
    dis(esp_optic_s7, !optic_on);
    dis(esp_optic_periphery, !optic_on || !esp_optic_s7->get_value());
    section_overlay_->set_section_active(box_on || health_on);
    dis(box_distance, !box_on);
    const bool box_vis_on = box_on && box_visibility->get_value();
    dis(box_color, !box_on || box_vis_on);
    dis(box_thickness, !box_on);
    dis(box_style, !box_on);
    dis(box_visibility, !box_on);
    dis(box_visible_color, !box_vis_on);
    dis(box_occluded_color, !box_vis_on);
    dis(health_color, !health_on);
    dis(health_low_color, !health_on);

    section_skeleton_->set_section_active(skeleton_on);
    dis(skeleton_health_colors, !skeleton_on);
    dis(skeleton_distance, !skeleton_on);
    dis(skeleton_color, !skeleton_on);
    dis(skeleton_thickness, !skeleton_on);
    dis(skeleton_head_circle, !skeleton_on);
    // --- skeleton visibility ESP (rollback: remove block) ---
    const bool skeleton_vis_on = skeleton_on && skeleton_visibility->get_value();
    const bool skeleton_vis_health_on = skeleton_vis_on && skeleton_health_colors->get_value();
    dis(skeleton_visibility, !skeleton_on);
    dis(skeleton_visible_color, !skeleton_vis_on);
    dis(skeleton_vis_distance, !skeleton_vis_on);
    dis(skeleton_occluded_color, !skeleton_vis_on);
    dis(skeleton_vis_health_mode, !skeleton_vis_health_on);
    // --- end skeleton visibility ESP ---

    section_loot_->set_section_active(loot_on);
    dis(loot_min_distance, !loot_on);
    dis(loot_distance, !loot_on);
    dis(loot_min_value, !loot_on);
    // Exclusive loot-filter toggles, decided before any dropdown is disabled or any
    // predicate reads a value. Order matters: enforce first, then gate on the result.
    enforce_loot_filter_exclusivity();
    const bool cat_filter_on = loot_on && loot_category_filter_enabled->get_value();
    const bool wl_filter_on = loot_on && loot_wishlist_filter_enabled->get_value();
    dis(loot_category_filter_enabled, !loot_on);
    dis(loot_wishlist_filter_enabled, !loot_on || loot_category_filter_enabled->get_value());
    dis(loot_category_filter, !cat_filter_on);

    // THE HANDBOOK DROPDOWN. Its options are the game's own 90 categories, so
    // they have to be pulled from the handbook table rather than listed in a lang
    // file, and the list has to be rebuilt when the table arrives.
    //
    // rebuild_labels() is a no-op when the id set has not changed, so this can be
    // called every frame.
    loot_handbook_category->rebuild_labels();
    // Greyed out while the handbook has not been reached: a control with nothing
    // in it should look like that rather than like a broken one.
    dis(loot_handbook_category, loot_handbook_category->is_empty());

    // THE SIDEQUEST PICKER, and it lives in the ITEM FILTER section because
    // that is what it is: a filter on items, not a category.
    //
    // It is DRAWN BY THE AUTOMATIC PASS, like every other value on this card
    // -- so it is not drawn by hand here. A value drawn twice in one frame
    // gets the same ImGui ID twice, and the second draw is a no-op that
    // leaves the cursor in the wrong place; the double-draw check is what
    // holds that line.
    //
    // Greyed out while the quest book has not been read -- the same rule as
    // the handbook category's dropdown.
    dis(loot_sidequest, loot_sidequest->is_empty());
    dis(loot_sidequest_labels, !loot_on);

    // The reveal switch and its edges live on the Raid Dashboard card, with the
    // switch itself. See the note in the constructor.
    // The wishlist dropdown both disables on its own toggle and greys out when the
    // category toggle is on, so the user can see WHY it is unavailable rather than
    // finding it silently inert.
    dis(loot_wl_filter, !wl_filter_on || loot_category_filter_enabled->get_value());
    dis(show_loot_prices, !loot_on);
    dis(loot_price_gradient, !loot_on);
    dis(loot_high_value_max_range, !loot_on);
    // The mode dropdown and the rows of the mode it selects. The two are
    // exclusive by construction -- one dropdown, one answer -- so the rows
    // that are not the current mode are greyed out rather than fighting over
    // the same label.
    const bool bands_on = price_colour_on && price_bands_mode();
    const bool gradient_on = price_colour_on && !price_bands_mode();
    dis(loot_price_mode, !price_colour_on);
    dis(loot_gradient_cheap, !gradient_on);
    dis(loot_gradient_expensive, !gradient_on);
    dis(loot_gradient_above_max, !gradient_on);
    dis(loot_gradient_max, !gradient_max_needed);
    dis(loot_bracket_color_1, !bands_on);
    dis(loot_bracket_color_2, !bands_on);
    dis(loot_bracket_color_3, !bands_on);
    dis(loot_bracket_color_4, !bands_on);
    dis(loot_bracket_color_5, !bands_on);
    dis(loot_bracket_color_6, !bands_on);
    dis(loot_bracket_max_1, !bands_on);
    dis(loot_bracket_max_2, !bands_on);
    dis(loot_bracket_max_3, !bands_on);
    dis(loot_bracket_max_4, !bands_on);
    dis(loot_bracket_max_5, !bands_on);
    // The source dropdown decides what every price on the screen means, so
    // it is greyed out when no price feature is on -- there is nothing for
    // it to decide.
    const bool any_price_feature = loot_on && (show_loot_prices->get_value() ||
                                                loot_price_gradient->get_value() ||
                                                container_show_value->get_value());
    dis(loot_price_source, !any_price_feature);
    dis(loot_color, !loot_on);
    dis(show_provisions, !loot_on);
    dis(loot_wl_filter, !loot_on);
    dis(loot_hideout_color, !loot_on);
    dis(loot_wishlist_color, !loot_on);
    dis(loot_sidequest_color, !loot_on);
    section_loot_item_filter_->set_section_active(loot_on);
    section_loot_category_filter_->set_section_active(loot_on);
    dis(loot_category_filter, !loot_on);

    section_containers_->set_section_active(containers_on);
    dis(container_show_loot, !containers_on);
    dis(container_show_value, !containers_on);
    dis(corpse_show_loot, !loot_on);
    dis(container_distance, !containers_on);
    dis(container_color, !containers_on);

    section_quest_->set_section_active(quest_section_on);
    dis(quest_item_distance, !quest_items_on);
    dis(quest_item_color, !quest_items_on);
    dis(quest_esp_distance, !quest_poi_on);
    dis(quest_esp_descriptions, !quest_overlay_on);
    dis(quest_visit_color, !quest_poi_on);
    dis(quest_find_color, !quest_poi_on);
    dis(quest_place_color, !quest_poi_on);

    // Keep these settings visible but unavailable in the Visuals card.
    /*grenade_esp->set_disabled(true);
        grenade_esp_distance->set_disabled(true);
        grenade_color->set_disabled(true);
        grenade_show_fuse->set_disabled(true);
        tripwire_esp->set_disabled(true);
        tripwire_color->set_disabled(true);
        keypanel_esp->set_disabled(true);
        keypanel_esp_distance->set_disabled(true);
        keypanel_color->set_disabled(true);*/
}

void EspModule::draw_optic_region_debug(ImDrawList *draw_list)
{
    if (!logger::debug_enabled())
        return;
    const optics::lens::packet *const p = eft_api::optic_lens_packet();
    if (!p || p->mask.size() < 3)
        return;

    const float w = static_cast<float>(menu::get_width());
    const float h = static_cast<float>(menu::get_height());
    if (w < 1.f || h < 1.f)
        return;

    auto to_px = [&](const optics::lens::v2 &n) { return ImVec2((n.x + 1.f) * w * 0.5f, (1.f - n.y) * h * 0.5f); };

    // --- cyan: the cull region polygon, as the code sees it -------------------
    std::vector<ImVec2> ring;
    ring.reserve(p->mask.size());
    for (const auto &n : p->mask)
        ring.push_back(to_px(n));
    draw_list->AddPolyline(ring.data(), static_cast<int>(ring.size()), IM_COL32(0, 255, 255, 255), 2.f,
                           ImDrawFlags_Closed);

    // --- yellow: the image quad ----------------------------------------------
    if (p->image_quad[0].x != 0.f || p->image_quad[0].y != 0.f)
    {
        ImVec2 q[4];
        for (int i = 0; i < 4; ++i)
            q[i] = to_px(p->image_quad[i]);
        draw_list->AddPolyline(q, 4, IM_COL32(255, 255, 0, 255), 1.f, ImDrawFlags_Closed);

        // --- magenta: full-lens reference circle at the quad's half-height ----
        const float qx0 = (std::min<float>)(q[0].x, (std::min<float>)(q[1].x, (std::min<float>)(q[2].x, q[3].x)));
        const float qx1 = (std::max<float>)(q[0].x, (std::max<float>)(q[1].x, (std::max<float>)(q[2].x, q[3].x)));
        const float qy0 = (std::min<float>)(q[0].y, (std::min<float>)(q[1].y, (std::min<float>)(q[2].y, q[3].y)));
        const float qy1 = (std::max<float>)(q[0].y, (std::max<float>)(q[1].y, (std::max<float>)(q[2].y, q[3].y)));
        const float rcx = (qx0 + qx1) * 0.5f;
        const float rcy = (qy0 + qy1) * 0.5f;
        const float r_ref = (std::min<float>)((qx1 - qx0) * 0.5f, (qy1 - qy0) * 0.5f);

        // measured region radius: mean distance from the quad centre to the polygon
        double sum = 0.0;
        for (const ImVec2 &v : ring)
            sum += std::hypot(static_cast<double>(v.x - rcx), static_cast<double>(v.y - rcy));
        const double r_meas = sum / static_cast<double>(ring.size());

        draw_list->AddCircle(ImVec2(rcx, rcy), static_cast<float>(r_ref), IM_COL32(255, 0, 255, 255), 24, 2.f);
        // crosshair at the reference centre, so a displaced region is obvious
        draw_list->AddLine(ImVec2(rcx - 12.f, rcy), ImVec2(rcx + 12.f, rcy), IM_COL32(255, 0, 255, 255), 1.f);
        draw_list->AddLine(ImVec2(rcx, rcy - 12.f), ImVec2(rcx, rcy + 12.f), IM_COL32(255, 0, 255, 255), 1.f);

        char buf[224];
        std::snprintf(buf, sizeof(buf),
                      "optic region  cyan=cull  yellow=imageQuad  magenta=ref\n"
                      "  region r=%.0f px   ref r=%.0f px   ratio=%.2f   cover=%.1f%%\n"
                      "  centre offset=(%.0f,%.0f) px   quads=%d",
                      static_cast<double>(r_meas), static_cast<double>(r_ref), r_ref > 1.0 ? r_meas / r_ref : 0.0,
                      static_cast<double>(optics::lens::g_region.mask_cover_frac) * 100.0,
                      static_cast<double>(rcx - w * 0.5f), static_cast<double>(rcy - h * 0.5f),
                      static_cast<int>(p->mask.size()));
        draw_list->AddText(ImVec2(24.f, 24.f), IM_COL32(255, 255, 255, 255), buf);
    }
}

void EspModule::draw_overlay(ImDrawList *draw_list)
{
    // The render half of the frame. draw_overlay and gameworld_update below are
    // separate zones because they run on different sides of the frame: gameworld
    // reads game state, draw_overlay consumes the stores it filled. A profile
    // that shows draw_overlay expensive with gameworld_update cheap points at
    // the stores or the ImGui submission, not at the reflection.
    TA_ZONE_N("frame::EspModule::draw_overlay");
    if (!game_state::is_in_raid)
        return;

    // Hide the minimap when a UI screen is open over it. The out-of-raid gate
    // above is unchanged; this adds the inventory case. The bug: opening your
    // own backpack is screen type 15 with no LootItem, so
    // is_external_loot_inventory_open_cached() returned false and the minimap
    // stayed full-size over the inventory. See query_ui_blocking_screen_open().
    bool _ui_block = false;
    try { _ui_block = eft_api::is_ui_blocking_screen_open_cached(); }
    catch (...) { logger::warn("esp: is_ui_blocking_screen_open_cached threw (managed)"); }
    if (_ui_block)
        return;

    // The six price bands, resolved once for the whole frame. Every label
    // that asks for a price colour below reads this table, so the eleven
    // config values are read once per frame instead of once per label.
    try { refresh_price_bracket_table(); } catch (...) { logger::warn("esp: refresh_price_bracket_table threw (managed)"); }

    // The visibility gate's clock. Incremented once per PRESENTED frame on the render thread
    // and read by collect_skeleton on the game thread, so "once per frame" means once per
    // drawn frame rather than once per tick.
    //
    // THAT distinction is the whole design, and it was measured: the 2026-10-02 nextday+1
    // capture ran hk_game_world_update 1.67x per drawn frame. A tick-rate throttle would have
    // let through 1.67 evaluations per displayed frame -- i.e. it would not have throttled
    // anything the user can see. relaxed is sufficient and all that is needed here: this is a
    // change-detector, not a synchronisation point, and a stale read costs one extra
    // evaluation at worst.
    vis_frame_serial_.fetch_add(1, std::memory_order_relaxed);

    // Camera choice, reported from here because this is where the resolver is called.
    // See the cam_source block in eft_api.h for what the numbers mean.
    eft_api::maybe_report_camera_choice();

    // Use const references instead of copying vectors every frame.
    // The stores are only read during draw_overlay, never modified.
    // The mutex is still needed because gameworld_update (game thread) writes
    // to these stores while draw_overlay (render thread) reads them.
    // SNAPSHOTS, not raw pointers. Copying the shared_ptr under the lock pins
    // the immutable vector for the rest of this frame, so the ~500 lines of
    // drawing below need no lock. Taking `&store` here -- as this did until
    // 2026-09-30 -- handed the render thread a pointer the game thread was free
    // to free, and it did: the fault was a READ of 0x288 inside
    // `entry.bones.find()`. See the store block in EspModule.h.
    exfil_snapshot local_exfils;
    transit_snapshot local_transits;
    player_snapshot local_players;
    loot_snapshot local_loots;
    loot_snapshot local_quest_items;
    std::shared_ptr<const std::vector<container_esp_entry>> local_containers;
    std::shared_ptr<const std::vector<container_esp_entry>> local_corpses;
    skeleton_snapshot local_skeletons;
    quest_poi_snapshot local_quest_poi;
    grenade_snapshot local_grenades;
    tripwire_snapshot local_tripwires;
    keypanel_snapshot local_keypanels;
    bot_corpse_snapshot local_bot_corpses;
    switch_snapshot local_switches;

    {
        std::lock_guard<std::mutex> lock(data_mutex);
        local_exfils = exfil_store;
        // switch_store joins the capture LAST and for a reason: it was added after this
        // block existed and was left out of it, so three draw paths dereferenced the member
        // unlocked. 2026-11-05, 0xC0000005 in draw_radar_overlay -- a snapshot the game
        // thread had already freed. Everything below iterates `local_switches`.
        local_switches = switch_store;
        local_transits = transits_store;
        local_grenades = grenade_store;
        local_tripwires = tripwire_store;
        local_keypanels = keypanel_store;
        local_players = player_store;
        local_loots = loot_store;
        local_quest_items = quest_item_store;
        local_containers = container_store_;
        local_corpses = corpse_store_;
        local_skeletons = skeleton_store;
        local_quest_poi = quest_poi_store;
        local_bot_corpses = bot_corpse_store_;
    }

    // Cameras: FPS (eyes) always; optic when ADS and BaseOpticCamera is live.
    // Dual rear layer always uses zoom=1 (no ADS fake zoom on eye ESP).
    // Cache esp_camera state once for the entire render pass to avoid repeated IL2CPP calls

    // main_player_ is passed so the resolver can (a) break ties when the scene holds more
    // than one camera named "FPS Camera" and (b) refuse a camera that is nowhere near us.
    // It is the same pointer this function already hands to setup_esp_optic_frame below,
    // on this same thread, so neither call introduces a lifetime question.
    // ---- IS THE SCENE STILL SAFE TO TOUCH? ----
    //
    // Measured 2026-10-04, two runs: a managed (non-std) exception thrown from inside this
    // function ~0.6 s after `Local Raid Ended`, out of find_camera_if_best ->
    // camera_get_all_internal(), which is Unity's `Camera.all`. The overlay stage named the
    // module (ESP::draw_overlay); per-widget instrumentation named nothing, so the throw is
    // here rather than in any ConfigValue.
    //
    // WHY is_in_raid IS NOT ENOUGH: the raid is over from the game's side while our flag is
    // still true, because the flag drops on the LocalRaidEnded event / InRaid poll and there
    // is a window before that lands. ISIL confirms `InGameStatus.InRaid` is the game's OWN
    // gate (TarkovApplication.txt:5865 -- `typeof(EFT.InGameStatus)`, null-check, read
    // `v33.InRaid`), so this is not a proxy we invented; it is simply too coarse for teardown.
    //
    // WHAT THIS GATE IS, after being cut down on 2026-10-04. It was
    // `main_player_ resolves AND try_get_health_controller() returns non-null`, on the theory
    // that a dying player would stop resolving. MEASURED WRONG. The throw line carries its own
    // state:
    //
    //     esp: camera resolution threw (managed) -- ... scene_objects_live=true is_in_raid=true
    //
    // Both the player and its health controller resolved, and `Camera.all` threw anyway. So the
    // health-controller half cannot see this window -- 5.7r repeating one level out, where that
    // guard tested a managed WRAPPER rather than the object behind it and this one tested a
    // managed PLAYER rather than whether calling into Unity is safe.
    //
    // It is gone for two reasons, and the second is the one that mattered:
    //
    //   1. It is the expensive half. `main_player_ && main_player_->klass` is pointer
    //      arithmetic; try_get_health_controller is two MANAGED calls on the render thread,
    //      once per draw_overlay. (The parallel session added a per-object memo to it for
    //      exactly this reason -- which is a fix for a cost this gate should not have created.)
    //   2. It sat OUTSIDE the try block. The local `catch (...)` exists so a managed throw
    //      cannot escape to menu::draw, and the gate was putting a managed call back into the
    //      one path with no protection -- on a dying player, which is precisely when it can
    //      throw. It did not throw in either run; that is luck, not design.
    //
    // What remains is the free half, and it does earn its place: it fired on both runs during
    // transits, and skipping the resolve then is correct and costs nothing.
    //
    // NOT IsAlive, deliberately, and no longer consulted at all: a DEAD player is still in a
    // raid with a perfectly working camera, so any liveness test that drops the ESP would also
    // drop it for corpses and for anyone spectating a death.
    static std::atomic<int> s_scene_gone_reported{0};
    // ---- CAMERA CIRCUIT BREAKER ----
    //
    // Measured 2026-10-04, run pid 27460: 6,913 managed throws from the two resolve calls
    // between 18:34:19 and 18:38:33 -- 27.3/second, unbroken, for 253 seconds, every
    // sampled line reading `scene_objects_live=true is_in_raid=true`. The raid had ended at
    // 18:32:40, so both the RATE and the reason it kept firing were visible at once.
    //
    // They are CHEAP, and that decides the shape of the fix: the whole camera path
    // (`eft_api::resolve_esp_camera_frame`) totals 22.6 ms over 2,107 calls, mean 10.7 us,
    // so ~6,900 caught managed exceptions cost tens of milliseconds. **This is NOT the
    // 4-second freeze** -- that is the game's own MoveNext, measured at 99.8% of
    // `hk_on_game_end` by the ::orig zones.
    //
    // So this is not a performance fix either. It is 6,913 pointless trips into a Unity
    // subsystem that has already gone away, on the render thread, every frame -- and the
    // reporter capped at 5 lines, so from the log it did not look like 6,913 at all.
    //
    // A camera that has thrown N times running is not going to recover inside the same raid,
    // so stop asking. Keyed on the PLAYER pointer, because a new raid has a new player
    // object and a fresh camera: a process-lifetime latch would disarm the overlay for
    // every raid after the first bad one, which is the opposite of what is wanted.
    //
    // Render-thread state only. draw_overlay is called from menu::draw on the render thread,
    // so plain statics are correct here and an atomic would imply a cross-thread contract
    // that does not exist.
    static Il2CppObject *s_breaker_player = nullptr;
    static int s_cam_consecutive_throws = 0;
    if (s_breaker_player != main_player_.load(std::memory_order_acquire)) // new player, i.e. new raid: re-arm
    {
        s_breaker_player = main_player_.load(std::memory_order_acquire);
        s_cam_consecutive_throws = 0;
    }
    // 8 consecutive is ~0.3 s at the measured 27.3/s. Low enough to stop promptly, high
    // enough that one unlucky frame in normal play does not disarm the overlay all raid.
    constexpr int kEspCamConsecutiveThrowLimit = 8;
    const bool cameras_are_gone = s_cam_consecutive_throws >= kEspCamConsecutiveThrowLimit;
    // 2026-11-27 (Unity 6): "live" is the MAIN-THREAD CAMERA CACHE, not main_player_->klass.
    // main_player_ is the weak-link cache written by gameworld_update; Unity 6's GC frees
    // the raid-scoped player across the raid boundary, so a raw `main_player_->klass != nullptr`
    // stays false even while the cache already holds the new raid's FPS camera (re-acquired
    // each PlayerCameraController.FixedUpdate). resolve_esp_camera now reads only that camera
    // cache, so its readiness IS the gate; the weak link's null-on-collection is the
    // stale-player answer below, with is_live_object as the degrade-path net for the
    // two non-camera consumers of main_player_.
    const bool scene_objects_live = eft_api::camera_cache_ready();
    if (!scene_objects_live)
    {
        game_state::esp_optic_proj = false;
        game_state::esp_optic_cam = nullptr;
        game_state::esp_optic_cam_cached = nullptr;
        eft_api::note_esp_fps_camera(nullptr);
    }


    // Cameras are resolved INSIDE A CATCH, and that is the point of the block.
    //
    // menu::draw already wraps this function in a catch, so the throw was never fatal -- but
    // the parallel session's poison pill stops calling menu::draw after 120 consecutive
    // throws, which means an exception from ONE subsystem costs the ENTIRE overlay: skeletons,
    // boxes and labels all stop. Catching here makes the failure local -- no cameras this
    // frame, everything else drawn -- and it lets the poison pill's counter reset, because
    // menu::draw then completes cleanly.
    //
    // `catch (...)` rather than `catch (const std::exception&)` because the thrower is a
    // MANAGED exception, which is not a std::exception and would sail past the typed arm.
    Il2CppObject *fps_cam = nullptr;
    Il2CppObject *optic_cam = nullptr;
    float optic_zoom = 1.f;
    bool optic_live = false;
    if (scene_objects_live && !cameras_are_gone)
    {
        try
        {
            fps_cam = eft_api::resolve_esp_camera(false, 1.f, nullptr, nullptr, nullptr, main_player_.load(std::memory_order_acquire));
            optic_cam = eft_api::resolve_esp_camera(true, game_state::current_zoom, &optic_zoom, &optic_live, nullptr,
                                                    main_player_.load(std::memory_order_acquire));
            s_cam_consecutive_throws = 0; // a resolve worked; re-arm
        }
        catch (...)
        {
            // The first three, then every 256th, and the number printed is always the
            // RUNNING TOTAL.
            //
            // This was a hard cap of 5 lines. That answered "does it happen" and then made
            // the rate unquotable: the 2026-10-04 runs logged exactly five lines each, and
            // nothing in the log distinguishes 5 throws from 500. Same failure as the
            // probe-memo line that cried wolf -- a counter that stops counting cannot report
            // a magnitude. Suppressing the FLOOD is right; suppressing the RATE is not,
            // because the rate is the thing being measured.
            static std::atomic<int> s_cam_throws{0};
            const int n = s_cam_throws.fetch_add(1, std::memory_order_relaxed);
            ++s_cam_consecutive_throws;
            if (s_cam_consecutive_throws == kEspCamConsecutiveThrowLimit)
            {
                logger::warn(std::format("esp: camera resolution has now thrown {} times in a row on this "
                                         "player; not asking again for the rest of this raid "
                                         "(throw #{} total)",
                                         s_cam_consecutive_throws, n + 1));
            }
            if (n < 3 || (n % 256) == 0)
            {
                // game_state::is_in_raid is std::atomic<bool> and std::format has no
                // formatter for it, so it is loaded into a plain bool first.
                const bool in_raid_now = game_state::is_in_raid.load(std::memory_order_relaxed);
                logger::warn(std::format("esp: camera resolution threw (managed) -- throw #{} so far (first 3, "
                                         "then every 256); drawing without cameras this frame; "
                                         "scene_objects_live={} is_in_raid={}",
                                         n + 1, scene_objects_live, in_raid_now));
            }
        }
    }
    else
    {
        // Same reporting policy as the throw counter above, and for the same reason: the
        // 2026-10-04 runs logged five of these and the real count is unknown. DEBUG, not
        // WARN (2026-11-30): a missing camera cache is the EXPECTED state for the whole
        // loading/deployment screen -- the game has not spawned the player's FPS camera
        // yet -- which is the ~4000-frame window this otherwise reports as a fault. The
        // camera link line below (INFO) is the signal that resolution finally succeeded.
        const int m = s_scene_gone_reported.fetch_add(1, std::memory_order_relaxed);
        if (m < 3 || (m % 256) == 0)
            logger::debug("esp: no camera cached for this world (scene_objects_live=false) while "
                                     "is_in_raid is still true -- skipping camera resolution; frame #{} since "
                                     "the camera cache went unready (first 3, then every 256); the raid has "
                                     "ended, is handing over, or its camera has not been resolved yet",
                                     m + 1);
    }

    // ---- IS THE CAMERA LINK SETTLED? MEASURED FIRST, GATED ONLY IF THE DATA SAYS SO ----
    //
    // Report, 2026-11-01: labels land away from their subject for a frame while a raid is
    // still loading, and stay put once the raid is running.
    //
    // The existing gates do not cover that window and are not supposed to. is_in_raid is
    // the game's own "the world exists" signal (game_state.h) and resolve_esp_camera
    // re-reads it immediately before every managed call, but it flips the instant
    // GameWorld.MainPlayer exists -- before Unity has pointed the FPS camera at the raid
    // view. A camera that RESOLVED is not the same thing as a camera that is SHOWING
    // this raid, and nothing above this line can tell the two apart.
    //
    // The projection is a function of exactly two camera facts: which camera, and the
    // render size its pixels are in -- world_to_screen_fps scales by `menu_w / cam_w` and
    // `menu_h / cam_h`, so a stale size moves EVERY label by that ratio. Both are read
    // once per FRAME here (they are already read once per POINT on the projection path),
    // and a change in either is reported. The menu size is reported with them because it
    // is the other half of that ratio.
    //
    // NOTHING IS REFUSED YET, deliberately. A hold that fires on a guess would hide the
    // evidence it is supposed to be justified by, and "camera changed" is also what an
    // ordinary raid entry, a transit and a scope swap look like. This line is what says
    // whether the load-window frames are actually changing, and how -- one change, a
    // burst, or none at all (in which case the cause is elsewhere and no gate belongs
    // here).
    //
    // EVERY change is printed, with the running total: the event is bounded by raid
    // entries, not by frames, so a rate limit would suppress the answer rather than a
    // flood. The first cut of this used "first 3, then every 256th" -- the same policy as
    // the throw counters above -- and the 2026-11-01 session had six raid entries, so
    // changes 4, 5 and 6 were counted and never printed. Six line-flooding events in
    // eighty-three minutes is not a flood.
    {
        static Il2CppObject *s_link_cam = nullptr;
        static float s_link_cam_w = -1.f;
        static float s_link_cam_h = -1.f;
        static unsigned long long s_link_changes = 0;
        static unsigned long long s_link_frames = 0;
        ++s_link_frames;
        if (fps_cam)
        {
            // Managed calls, and this block sits outside the catch that wraps the two
            // resolvers above -- a throw here would cost the whole overlay through
            // menu::draw's own handler. -1 is a value neither read can legitimately
            // return, so a throw reads as "the size changed", which is the truth.
            float cam_w = -1.f;
            float cam_h = -1.f;
            try
            {
                cam_w = static_cast<float>(unity::camera_pixel_width(fps_cam));
                cam_h = static_cast<float>(unity::camera_pixel_height(fps_cam));
            }
            catch (...)
            {
                cam_w = -1.f;
                cam_h = -1.f;
            }
            const bool new_camera = fps_cam != s_link_cam;
            if (new_camera || cam_w != s_link_cam_w || cam_h != s_link_cam_h)
            {
                const unsigned long long n = ++s_link_changes;
                const bool in_raid_now = game_state::is_in_raid.load(std::memory_order_relaxed);
                logger::warn(std::format(
                    "esp: camera link changed ({}: {}x{} was {}x{}; menu {}x{}; "
                    "is_in_raid={}) -- change #{} over {} overlay frames",
                    new_camera ? "new camera" : "same camera, new size",
                    static_cast<int>(cam_w), static_cast<int>(cam_h),
                    static_cast<int>(s_link_cam_w), static_cast<int>(s_link_cam_h),
                    static_cast<int>(menu::get_width()), static_cast<int>(menu::get_height()),
                    in_raid_now, n, s_link_frames));
                s_link_cam = fps_cam;
                s_link_cam_w = cam_w;
                s_link_cam_h = cam_h;
            }
        }
        else
        {
            s_link_cam = nullptr;
            s_link_cam_w = -1.f;
            s_link_cam_h = -1.f;
        }
    }

    // Dual ADS is permanently OFF (toggle removed 2026-09-27). The name is
    // kept so the residual `dual_active` guards in the draw body below stay
    // self-documenting, and so the draw body reads as "single pass, plus the
    // removed second pass" rather than as an unexplained block.
    //
    // Section 7 (docs/optic_idea.md line 574) is a CORRECTNESS requirement and is
    // NOT this: it wants a per-segment clip so that nothing is drawn twice
    // and nothing vanishes, not a per-object cull producing a split view.
    const bool dual_active = false;
    game_state::esp_dual_ads_active = dual_active;
    game_state::esp_optic_user_scale = kFallbackRadialScale;

    // Section 7 region split (docs/optic_idea.md line 574), and the main camera the
    // outside region is drawn through. Published here because this is the only place
    // that resolves BOTH cameras: the projection path is handed only the optic one,
    // and the optic camera's projection is exactly what must not be used outside the
    // lens mask.
    game_state::esp_optic_s7 = esp_optic_s7->get_value();
    // ACTIVE INVESTIGATION: publish the A/B switch for the root-position outlier
    // filter. Polled here, next to the other optic flags, so the menu toggle is live
    // mid-raid. Inverted on the way in because the checkbox reads as the filter
    // being ENABLED while the consumer wants to know whether it is DISABLED -- and
    // the failure mode of getting that backwards is silent: the switch would appear
    // to work while the corrector kept running.
    game_state::optic_root_corrector_off.store(!optic_root_corrector->get_value(), std::memory_order_relaxed);
    game_state::esp_optic_periphery = esp_optic_periphery->get_value() == 0 ? game_state::optic_periphery::cull
                                                                            : game_state::optic_periphery::main_camera;
    eft_api::note_esp_fps_camera(fps_cam);

    // Single mode: optic transfer if enabled, else eyes. Reuse cached cameras to avoid redundant calls.
    float draw_zoom = game_state::current_zoom;
    bool using_optic = false;
    Il2CppObject *cam;
    if (esp_optic->get_value() && optic_live)
    {
        // Single-mode optic projection: ADS with a live optic camera draws
        // through the lens pipeline (exact scope magnification). The old
        // `!optic_live` condition was inverted — it fell through to the eye
        // camera with fake zoom, so skeletons/boxes stayed 1x inside a 4x
        // scope picture (user report 2026-09-24 night 2).
        cam = optic_cam;
        using_optic = true;
        draw_zoom = 1.f;
    }
    else
    {
        cam = fps_cam;
    }
    if (!cam && fps_cam)
        cam = fps_cam;
    if (!cam)
        return;

    // The camera came from the main-thread cache, which re-acquires a live player each
    // FixedUpdate. main_player_ (from game_world.MainPlayer) can still be the freed
    // raid-scoped object here, so hand the two non-camera consumers a player that is
    // proven live instead of the raw pointer (is_live_object is the same guard the
    // optics/AbstractGame re-acquire paths use; a dead player falls out as null and is
    // re-acquired next frame).
    Il2CppObject *cached_player = main_player_.load(std::memory_order_acquire);
    Il2CppObject *render_player = eft_api::is_live_object(cached_player) ? cached_player : nullptr;

    game_state::esp_draw_zoom = draw_zoom;
    eft_api::setup_esp_optic_frame(using_optic, cam, game_state::current_zoom, kFallbackRadialScale, render_player);

    // Fallback mask geometry (screen center, size from shorter half-side). Only
    // consulted when the fitted mask is unavailable — see kFallbackMaskSize above.
    // With no culling pass there is no user-facing circle, so esp_ads_mask_half
    // is pinned to 0.
    //
    // CORRECTION 2026-10-01. The comment here used to say `esp_ads_mask_allows()`
    // "short-circuits true on half <= 0 and nothing is hidden". That named the wrong
    // variable and was never checked. The actual short-circuit is the first line of
    // that function: `if (esp_ads_mask_mode == 0) return true;` — and the very next
    // line below this block, `clear_esp_ads_mask()`, sets esp_ads_mask_mode = 0. So
    // mode is 0 on every frame and the function always returns true. `half` is never
    // read on this path at all; it is only consulted inside esp_ads_mask_contains,
    // which this path never reaches.
    //
    // Left as measured rather than "tidied", because the consequence is the point: the
    // cull counters reported by `optic-cull` (checks/rejected) are structurally always
    // zero, and the real clipping happens through optic_lens_segment_interval against
    // the FITTED polygon. The `optic-maskgate` line added in eft_api.h prints mode,
    // half and fitted_pts so this is checkable instead of a comment nobody re-reads.
    //
    // `mask_half`/`mask_circle` went with the Dual ADS outline (2026-09-27): it
    // drew the *guessed* fallback circle, which by construction did not match the
    // real scope opening. Outlining the FITTED mask from the packet would be
    // accurate and is a candidate for a future control; guessing was not.
    const float menu_w = menu::get_width();
    const float menu_h = menu::get_height();
    const float mask_cx = menu_w * 0.5f;
    const float mask_cy = menu_h * 0.5f;
    game_state::esp_ads_mask_cx = mask_cx;
    game_state::esp_ads_mask_cy = mask_cy;
    game_state::esp_ads_mask_half = 0.f;
    game_state::esp_ads_mask_circle = kFallbackMaskCircle;
    game_state::clear_esp_ads_mask();

    // Optic region rings, right after the packet is live and the mask state is
    // published, and before any geometry is drawn. No-op unless the Enable Debug Log
    // toggle is on. See the header comment on draw_optic_region_debug.
    draw_optic_region_debug(draw_list);

    const float player_max_dist = player_distance->get_value();
    const float hud_font_size = esp_text::esp_font_size();
    ImFont *hud_font = menu::get_hud_font();
    const esp_text::settings text_settings = esp_text::current_settings();
    const bool batch_loot_labels = text_settings.clustering || text_settings.depth_sort;
    std::vector<esp_text::label> loot_labels;

    char text_buf[256];

    // depth_sort queue must start BEFORE minimap so marker labels are not wiped by begin_frame.
    if (text_settings.depth_sort)
        esp_text::begin_frame();

    // Minimap once from eye camera (not dual-scoped).
    Il2CppObject *minimap_cam = fps_cam ? fps_cam : cam;
    if (minimap_module_self->radar->get_value())
        draw_radar_overlay(draw_list, *local_players, *local_exfils, *local_transits, *local_quest_poi,
                           *local_bot_corpses, *local_switches, get_view_yaw(minimap_cam));

    // Optic projection: lens pipeline via eft_api::world_to_screen
    const bool use_optic_projection = esp_optic->get_value();
    Il2CppObject *lens_renderer = nullptr;
    if (use_optic_projection && render_player)
        lens_renderer = eft_api::get_lens_renderer_from_weapon(render_player);

    // ===================================================================
    // DRAW BODY. A bare scope, not a pass loop.
    //
    // This WAS `for (int pass = 0; pass < (dual_active ? 2 : 1); ++pass)`
    // with pass 0 = eye/outside-mask and pass 1 = optic/inside-mask. Removed
    // 2026-09-27 with the Dual ADS toggle. The `if (dual_active)` guards still
    // below are the remainder of that scaffolding.
    //
    // Note the two passes are NOT what docs/optic_idea.md section 7 (line 574)
    // wants. Section 7 is a PER-SEGMENT CLIP: "For the main-camera pass,
    // remove the interval inside the mask; the remaining zero, one or two
    // pieces stay visible." That is line-level clipping via
    // optic_lens_segment_interval, and the two passes draw DISJOINT
    // geometry at the SAME magnification.
    //
    // What the removed passes did instead was a whole-OBJECT cull
    // (esp_ads_mask_mode 1/2 -> esp_ads_mask_allows) at DIFFERENT
    // magnifications per region -- a deliberate divergence from the game,
    // which is why it removed ~50% of objects. The shape looks reusable
    // for section 7 and is not; the masking semantics are inverted.
    // Section 7 needs a rewrite, not a flag.
    // ===================================================================
    {

        // Do NOT call begin_frame here — would clear minimap labels queued above.
        loot_labels.clear();
        if (batch_loot_labels)
            loot_labels.reserve(local_loots->size());

        // World ESP text first (extracts/loot/…). Combat geometry + player/NPC labels draw after
        // so boxes/skeletons/names always sit on top of other ESP text (incl. depth sort).
        const bool show_player_esp = players->get_value() || npc->get_value();
        const float box_max_dist = box_distance->get_value();

        // The Machine's hover reveal is part of the box feature, so its subject is
        // picked ONCE, here, and only from the players the box can draw: inside
        // both the player and box ranges. Both draw loops below compare against
        // this pointer; picking per loop would let the two disagree.
        const player *machine_focus = nullptr;
        if (box_style->get_value() == 1 && show_player_esp && local_players)
            machine_focus = pick_machine_focus(cam, *local_players, (std::min)(player_max_dist, box_max_dist));

        if (extracts->get_value())
        {
            TA_ZONE_N("esp_draw::exfils");
            // `parts` carries every fact about the POINT the label needs -- name, kind,
            // required item with amount, and both time gates already resolved against the
            // raid clock. `status` and `eligibility` are the two live readings the draw
            // combines with them. (The positional binding this replaces grew from 4 to 10
            // members in three reports; see the struct.)
            for (const exfil &e : *local_exfils)
            {
                const eft_api::exfil_label_parts &p = e.parts;
                const int status = e.status;
                const eft_api::exfil_eligibility eligibility = e.eligibility;
                const unity::vector3 pos3d = e.pos3d;
                // Unified projection: in the optic pass `cam` IS the optic
                // camera and world_to_screen routes through the lens pipeline
                // (radial fallback when the pipeline rejects the frame).
                unity::vector3 screen_pos = eft_api::world_to_screen(cam, pos3d, game_state::esp_draw_zoom);

                if (!eft_api::is_visible(screen_pos))
                    continue;

                const float distance = my_pos.distance(pos3d);

                // ELIGIBILITY DECIDES THE WORD. Status says what phase an extract is in;
                // eligibility says whether THIS PLAYER may leave by it. They are different
                // questions, and reading the status alone is what made an unusable extract read
                // "Open" (user report, 2026-10-05).
                //
                // NEW SINCE THEN, and the report came back: membership in `EligiblePoints` is
                // not availability either. It answers "does this point EXIST for my entry
                // point" and never reads `_status`. So `exfil_eligibility_of` is now the
                // conjunction of membership AND a live status of `RegularMode (4)`.
                //
                // Fail-open on `unknown`: if the snapshot could not be taken we keep the status
                // label, because a possibly-stale word is better than no word at all. Treating a
                // failed snapshot as authoritative is how the original bug shipped.
                // The availability word is computed in exfil_status_word (single source of
                // truth), shared with the TA_DEBUG_EXFIL dump so the dump reports exactly the
                // word that is drawn here.
                char status_buf[160];
                const char *status_string =
                    exfil_status_word(p, status, eligibility, status_buf, sizeof(status_buf));

                // WHAT KIND OF EXIT, in the user's words:
                //     "Exfil: <name>"  /  "Co-op Exfil: <name>"  /  "Secret Exfil: <name>"
                //
                // Derived from the OBJECT (its class and its Requirements), not from which
                // array it was found in, so the prefix stays right if a different caller hands
                // over a point it did not discover there.
                const char *prefix = p.secret ? "Secret Exfil" : (p.scav_coop ? "Co-op Exfil" : "Exfil");

                snprintf(text_buf, sizeof(text_buf), "[%dm] %s: %s (%s)", static_cast<int>(distance), prefix,
                         p.name.c_str(), status_string);

                // A SECRET exit's item goes on its own line rather than being appended to the
                // status. Two reasons, both against the alternative: "Note with code word Voron"
                // is 24 characters, so "(Open Note with code word Voron)" pushes the label past
                // a readable width; and the item is a different KIND of fact from the status, so
                // burying it in a status suffix is what made the old label confusing.
                //
                // ImGui::AddText does NOT honour \n -- it is not a wrapping call -- so the
                // second line is a second draw at a y-offset, not an embedded newline. That
                // helper now exists (esp_text::draw_simple_two_line, esp_text.h:299) and is
                // called just below; while esp_text.h was under the [CLEANUP-PENDING:OPTICS]
                // freeze (lifted 2026-10-13) it could not be added there, and this comment
                // said so. The freeze is gone and the helper is in place, so the note is kept
                // only for the \n reasoning above.
                char item_buf[192];
                item_buf[0] = '\0';
                if (p.secret && !p.item.empty())
                    snprintf(item_buf, sizeof(item_buf), "Item: %s", p.item.c_str());

                // draw_simple_two_line centres the PAIR on the anchor, which two offset
                // draw_simple calls do not: draw_simple centres one line, so the pair would sit
                // half a line low, and under depth_sort the two would be separate queue entries
                // sorting independently against every other label at the same distance.
                esp_text::draw_simple_two_line(draw_list, hud_font, hud_font_size, {screen_pos.x, screen_pos.y},
                                               extracts_color->get_value(), text_buf, item_buf, distance);
            }
        }

        if (switches->get_value() && local_switches)
        {
            TA_ZONE_N("esp_draw::switches");
            for (const auto &sw : *local_switches)
            {
                unity::vector3 screen_pos = eft_api::world_to_screen(cam, sw.pos3d, game_state::esp_draw_zoom);
                if (!eft_api::is_visible(screen_pos))
                    continue;
                const float distance = my_pos.distance(sw.pos3d);
                // Green when armed, red when not: the state tells the player
                // whether the switch-controlled exit can be used right now.
                const ImVec4 sw_color = sw.is_on
                    ? ImVec4(0.30f, 0.90f, 0.30f, 1.f)
                    : ImVec4(0.80f, 0.30f, 0.30f, 1.f);
                snprintf(text_buf, sizeof(text_buf), "[%dm] Switch: %s (%s)", static_cast<int>(distance),
                         sw.name.c_str(), sw.is_on ? "On" : "Off");
                esp_text::draw_simple_two_line(draw_list, hud_font, hud_font_size, {screen_pos.x, screen_pos.y},
                                               sw_color, text_buf, "", distance);
            }
        }

        if (transits->get_value())
        {
            TA_ZONE_N("esp_draw::transits");
            for (const auto &[name, pos3d, _] : *local_transits)
            {
                // Use optic-aware projection when in dual mode and inside mask
                unity::vector3 screen_pos;
                if (dual_active && game_state::esp_ads_mask_mode == 2)
                {
                    // Optic layer: use optic camera with lens renderer
                    screen_pos = eft_api::world_to_screen(cam, pos3d, game_state::esp_draw_zoom, lens_renderer);
                }
                else
                {
                    // Eye layer or single mode: standard projection
                    screen_pos = eft_api::world_to_screen(cam, pos3d, game_state::esp_draw_zoom);
                }

                if (!eft_api::is_visible(screen_pos))
                    continue;

                const float distance = my_pos.distance(pos3d);
                snprintf(text_buf, sizeof(text_buf), "[%dm] %s", static_cast<int>(distance), name.c_str());

                esp_text::draw_simple(draw_list, hud_font, hud_font_size, {screen_pos.x, screen_pos.y},
                                      transits_color->get_value(), text_buf, distance);
            }
        }

        if (grenade_esp->get_value())
        {
            TA_ZONE_N("esp_draw::grenades");
            const float grenade_max = grenade_esp_distance->get_value();
            const ImVec4 grenade_col = grenade_color->get_value();
            const bool show_fuse = grenade_show_fuse->get_value();

            for (const auto &entry : *local_grenades)
            {
                if (entry.distance > grenade_max)
                    continue;

                // Use optic-aware projection when in dual mode and inside mask
                unity::vector3 screen_pos;
                if (dual_active && game_state::esp_ads_mask_mode == 2)
                {
                    // Optic layer: use optic camera with lens renderer
                    screen_pos = eft_api::world_to_screen(cam, entry.pos3d, game_state::esp_draw_zoom, lens_renderer);
                }
                else
                {
                    // Eye layer or single mode: standard projection
                    screen_pos = eft_api::world_to_screen(cam, entry.pos3d, game_state::esp_draw_zoom);
                }

                if (!eft_api::is_visible(screen_pos))
                    continue;

                if (show_fuse && entry.fuse_remaining >= 0.f)
                {
                    snprintf(text_buf, sizeof(text_buf), "[%dm] %s (%.1fs)", static_cast<int>(entry.distance),
                             entry.label.c_str(), entry.fuse_remaining);
                }
                else
                {
                    snprintf(text_buf, sizeof(text_buf), "[%dm] %s", static_cast<int>(entry.distance),
                             entry.label.c_str());
                }

                esp_text::draw_simple(draw_list, hud_font, hud_font_size, {screen_pos.x, screen_pos.y}, grenade_col,
                                      text_buf, entry.distance);
            }
        }

        if (tripwire_esp->get_value())
        {
            TA_ZONE_N("esp_draw::tripwires");
            const float trip_max = grenade_esp_distance->get_value();
            for (const auto &entry : *local_tripwires)
            {
                if (entry.distance > trip_max)
                    continue;
                unity::vector3 screen_pos = eft_api::world_to_screen(cam, entry.pos3d, game_state::esp_draw_zoom);
                if (!eft_api::is_visible(screen_pos))
                    continue;
                const ImVec4 col =
                    entry.distance <= 5.f ? tripwire_danger_color->get_value() : tripwire_color->get_value();
                snprintf(text_buf, sizeof(text_buf), "[%dm] ! Trip Wire !", static_cast<int>(entry.distance));
                esp_text::draw_simple(draw_list, hud_font, hud_font_size, {screen_pos.x, screen_pos.y}, col, text_buf,
                                      entry.distance);
            }
        }

        if (keypanel_esp->get_value())
        {
            TA_ZONE_N("esp_draw::keypanels");
            const float key_max = keypanel_esp_distance->get_value();
            const ImVec4 key_col = keypanel_color->get_value();
            for (const auto &entry : *local_keypanels)
            {
                const float distance = my_pos.distance(entry.pos3d);
                if (distance > key_max)
                    continue;

                unity::vector3 screen_pos = eft_api::world_to_screen(cam, entry.pos3d, game_state::esp_draw_zoom);
                if (!eft_api::is_visible(screen_pos))
                    continue;

                if (entry.is_code)
                {
                    snprintf(text_buf, sizeof(text_buf), "[%dm] Code: %s", static_cast<int>(distance),
                             entry.label.c_str());
                }
                else
                {
                    snprintf(text_buf, sizeof(text_buf), "[%dm] %s", static_cast<int>(distance), entry.label.c_str());
                }

                esp_text::draw_simple(draw_list, hud_font, hud_font_size, {screen_pos.x, screen_pos.y}, key_col,
                                      text_buf, distance);
            }
        }

        const bool show_loot = loot_esp->get_value();
        // The quest-label treatment's switch, read once for the whole block:
        // the ownership skip, the distance gate and the colour all ask it. On,
        // every quest-required row is magenta -- no pick needed. Off means
        // quest-required rows are ordinary loot rows, with the ordinary marker
        // (the loot colour, the item's own name) and the ordinary thresholds;
        // only a PICKED quest's filter axis changes anything then.
        const bool sidequest_labels_on = loot_sidequest_labels->get_value();
        const bool show_containers = container_esp->get_value();
        const bool show_container_loot = show_containers && container_show_loot->get_value();
        const bool show_corpse_loot = show_loot && corpse_show_loot->get_value();
        const float loot_max = loot_distance->get_value();
        const float container_max = container_distance->get_value();
        const bool high_value_max_range = show_loot && loot_high_value_max_range->get_value();
        const int high_value_threshold = loot_gradient_max->get_value();
        const float high_value_max = k_loot_distance_slider_max;
        const float high_value_max_sq = high_value_max * high_value_max;

        if (show_container_loot && local_containers)
        {
            TA_ZONE_N("esp_draw::containers");
            // Already merged by world colocation at scan time — single stable label per stack.
            for (const auto &container : *local_containers)
            {
                if (container.distance > container_max)
                    continue;
                draw_container_entry(draw_list, cam, container, text_buf, sizeof(text_buf));
            }
        }

        if (show_corpse_loot && local_corpses)
        {
            TA_ZONE_N("esp_draw::corpses");
            for (const auto &corpse : *local_corpses)
            {
                if (corpse.distance > loot_max)
                    continue;
                draw_corpse_entry(draw_list, cam, corpse, text_buf, sizeof(text_buf));
            }
        }

        if (show_loot || show_containers)
        {
            TA_ZONE_N("esp_draw::loot_rows");
            const bool show_dist = show_esp_distance_labels();

            // Read ONCE per pass, 2026-11-04. `unity::camera_pixel_width/_height` are
            // managed calls routed through `unity::cached_method`, which builds a
            // std::string key and takes the process-global method-cache mutex on every
            // call -- the same per-point cost `resolve_esp_camera_frame` already hoists
            // for the pick passes. loot_rows was paying it twice per row (~0.65-1 us per
            // call) on every visible row, every frame.
            //
            // 0 is passed through, not retried: world_to_screen_fps honours a supplied
            // 0 and drops that row this frame (its `cam_w < 1` early return), exactly as
            // resolve_esp_camera_frame's pair is passed through. The optic branch inside
            // world_to_screen ignores both values and reads the optic camera's own size.
            const float row_cam_w = static_cast<float>(unity::camera_pixel_width(cam));
            const float row_cam_h = static_cast<float>(unity::camera_pixel_height(cam));

            // WHAT THE QUEST ITEM ESP ACTUALLY DRAWS, by template id. The skip
            // below hands quest-required loot to that feature -- but the feature
            // only draws what the game put in QuestItemsList, and a handover
            // item never enters it. Without this set the skip is a guess: it
            // hides a row on the strength of a feature that is not drawing it,
            // which is exactly how the picked sidequest's instruments ended up
            // with no label anywhere.
            std::unordered_set<std::string> quest_labelled;
            if (quest_items->get_value() && !local_quest_items->empty())
            {
                quest_labelled.reserve(local_quest_items->size());
                for (const auto &q : *local_quest_items)
                    if (!q.template_id.empty())
                        quest_labelled.insert(q.template_id);
            }

            for (const auto &l : *local_loots)
            {
                if (l.is_container && show_container_loot)
                    continue;
                if (l.is_corpse_loot && show_corpse_loot)
                    continue;
                // A quest-required row belongs to the Quest Item ESP only when
                // that feature is actually drawing it; otherwise the LOOT ESP
                // labels it -- magenta while the treatment's switch is on, an
                // ordinary cyan row with it off. The 2026-10-22 report is this
                // skip's earlier shape: with no sidequest picked and the quest
                // ESP off it hid every document and instrument, on the strength
                // of a feature that was not drawing them.
                if (l.is_quest && quest_labelled.count(l.template_id) > 0)
                    continue;

                float dist_sq = 0.f;
                if (l.is_container && l.distance > 0.f)
                    dist_sq = l.distance * l.distance;
                else
                {
                    const float dx = my_pos.x - l.pos3d.x;
                    const float dy = my_pos.y - l.pos3d.y;
                    const float dz = my_pos.z - l.pos3d.z;
                    dist_sq = dx * dx + dy * dy + dz * dz;
                }

                const float normal_max = l.is_container ? container_max : loot_max;
                const bool within_normal = dist_sq <= normal_max * normal_max;
                const bool high_value_extended = !l.is_container && high_value_max_range && high_value_threshold > 0 &&
                                                 l.price >= high_value_threshold && dist_sq <= high_value_max_sq;
                const bool show_normal =
                    ((l.is_container ? show_containers : show_loot) && (within_normal || high_value_extended)) ||
                    // The distance half is clutter reduction, and the scan already
                    // let a sidequest row -- and, with the switch on, every
                    // quest-required row -- past its own copy of the same
                    // threshold; repeating it here would drop the row between the
                    // two gates.
                    ((l.in_sidequest || l.is_quest) && sidequest_labels_on && show_loot);

                if (!show_normal)
                    continue;

                unity::vector3 screen_pos =
                    eft_api::world_to_screen(cam, l.pos3d, game_state::esp_draw_zoom, nullptr, row_cam_w, row_cam_h);
                if (!eft_api::is_visible(screen_pos))
                    continue;

                const int distance = l.is_container && l.distance > 0.f ? static_cast<int>(l.distance)
                                                                        : static_cast<int>((float)sqrtf(dist_sq));

                {
                    // Same badge, same rule, and deliberately the SAME position as the
                    // [QUEST] prefix the quest-item layer draws at :6233 -- one leading
                    // bracket group on every HUD label, rather than two conventions for
                    // the reader to learn.
                    const char *wl_tag = wishlist_badge(l.wl);
                    // THE HIDEOUT'S COUNT, on the world label as well as on the
                    // loot-window row: "Bolts [need 10]". It is the requirement's
                    // IntCount -- the number the teleporter bounds the press by -- so
                    // the label and the press agree.
                    //
                    // COMPUTED HERE, AT DRAW TIME, and not read from the scanned
                    // entry. The scan visits the map in CHUNKS, so an entry's count
                    // is as old as the last time the scan passed that item -- on a
                    // big map, tens of seconds. A count that only moves once a
                    // minute is a count the player reads as static, and the
                    // report was exactly that: "the [need N] does not go down as I
                    // pick things up".
                    //
                    // The cost is a hash lookup per VISIBLE label per frame, which
                    // is nothing next to the text measurement the draw already
                    // does for every row.
                    char need_suffix[32]{};
                    {
                        const int need = l.template_id.empty()
                            ? l.need_count
                            : eft_api::hideout_outstanding_count(l.template_id);
                        if (need > 0)
                            snprintf(need_suffix, sizeof(need_suffix), " [need %d]", need);
                    }

                    if (show_loot_prices->get_value() && !l.is_container && l.price > 0)
                    {
                        if (show_dist)
                            snprintf(text_buf, sizeof(text_buf), "%s[%dm] %s%s (%d\xE2\x82\xBD)", wl_tag, distance,
                                     l.name.c_str(), need_suffix, l.price);
                        else
                            snprintf(text_buf, sizeof(text_buf), "%s%s%s (%d\xE2\x82\xBD)", wl_tag, l.name.c_str(),
                                     need_suffix, l.price);
                    }
                    else if (show_dist)
                    {
                        snprintf(text_buf, sizeof(text_buf), "%s[%dm] %s%s", wl_tag, distance,
                            l.name.c_str(), need_suffix);
                    }
                    else
                    {
                        snprintf(text_buf, sizeof(text_buf), "%s%s%s", wl_tag, l.name.c_str(), need_suffix);
                    }

                    ImVec4 color = l.is_container
                                       ? container_color->get_value()
                                       : (l.is_corpse_loot ? loot_color->get_value()
                                                           : color_for_loot_price(l.price, l.is_quest, false));
                    // A hideout or wishlist item keeps its own colour while
                    // price colouring is OFF. Once it is on -- in either
                    // mode -- the price decides, because that is what the
                    // user asked for: a wishlist item that is also worth
                    // 400k is more useful as "400k" than as "wishlist".
                    if (!l.is_container && !l.is_corpse_loot &&
                        (l.cat == item_categories::kind::hideout || l.cat == item_categories::kind::wishlist) &&
                        !loot_price_gradient->get_value())
                    {
                        color = color_for_loot_category(l.cat);
                    }
                    // The quest colour wins over the price gradient AND over the
                    // hideout/wishlist colours, deliberately unlike those two: the
                    // row carries no badge and no prefix, so the colour is the
                    // only thing on screen that says this row is quest-required.
                    // It needs NO pick -- that is the 2026-10-22 report: the
                    // magenta was unreachable unless a sidequest happened to be
                    // picked, and the player reads the colour as "the documents
                    // and instruments", not as "one picker's items". With the
                    // switch off the row keeps the ordinary marker -- the loot
                    // colour (cyan by default) and the item's own name.
                    if (!l.is_container && !l.is_corpse_loot && sidequest_labels_on &&
                        (l.in_sidequest || l.is_quest))
                        color = loot_sidequest_color->get_value();

                    const float sort_dist = show_dist ? static_cast<float>(distance) : 0.f;
                    if (batch_loot_labels)
                    {
                        esp_text::label entry;
                        entry.pos = {screen_pos.x, screen_pos.y};
                        entry.color = color;
                        entry.text = text_buf;
                        entry.distance = sort_dist;
                        entry.price = l.price;
                        loot_labels.push_back(std::move(entry));
                    }
                    else
                    {
                        esp_text::draw_simple(draw_list, hud_font, hud_font_size, {screen_pos.x, screen_pos.y}, color,
                                              text_buf, sort_dist);
                    }
                }
            }
        }

        if (batch_loot_labels && !loot_labels.empty())
        {
            TA_ZONE_N("esp_draw::loot_flush");
            esp_text::draw_labels(draw_list, hud_font, hud_font_size, loot_labels, text_settings);
        }

        // Quest Item ESP — GameWorld.QuestItemsList (independent of loot / quest POI ESP)
        if (quest_items->get_value() && !local_quest_items->empty())
        {
            TA_ZONE_N("esp_draw::quest_items");
            const float quest_item_max = quest_item_distance->get_value();
            const float quest_item_max_sq = quest_item_max * quest_item_max;
            const ImVec4 q_color = quest_item_color->get_value();
            for (const auto &l : *local_quest_items)
            {
                const float dx = my_pos.x - l.pos3d.x;
                const float dy = my_pos.y - l.pos3d.y;
                const float dz = my_pos.z - l.pos3d.z;
                const float dist_sq = dx * dx + dy * dy + dz * dz;
                if (dist_sq > quest_item_max_sq)
                    continue;

                // Use optic-aware projection when in dual mode and inside mask
                unity::vector3 screen_pos;
                if (dual_active && game_state::esp_ads_mask_mode == 2)
                {
                    // Optic layer: use optic camera with lens renderer
                    screen_pos = eft_api::world_to_screen(cam, l.pos3d, game_state::esp_draw_zoom, lens_renderer);
                }
                else
                {
                    // Eye layer or single mode: standard projection
                    screen_pos = eft_api::world_to_screen(cam, l.pos3d, game_state::esp_draw_zoom);
                }

                if (!eft_api::is_visible(screen_pos))
                    continue;

                const int distance = static_cast<int>(sqrtf(dist_sq));
                if (show_esp_distance_labels())
                    snprintf(text_buf, sizeof(text_buf), "[QUEST] [%dm] %s", distance, l.name.c_str());
                else
                    snprintf(text_buf, sizeof(text_buf), "[QUEST] %s", l.name.c_str());
                esp_text::draw_simple(draw_list, hud_font, hud_font_size, {screen_pos.x, screen_pos.y}, q_color,
                                      text_buf, show_esp_distance_labels() ? static_cast<float>(distance) : 0.f);
            }
        }

        {
            TA_ZONE_N("esp_draw::quest_poi");
            draw_quest_esp_overlay(draw_list, cam, *local_quest_poi, text_buf, sizeof(text_buf));
        }

        // --- Combat layer (always above world ESP text) ---
        // Flush depth-sorted world labels first so boxes/skeletons/names paint over them.
        if (text_settings.depth_sort)
        {
            TA_ZONE_N("esp_draw::flush_world");
            esp_text::flush_pending_layer(draw_list, hud_font, esp_text::draw_layer::world);
        }

        if (show_player_esp)
        {
            TA_ZONE_N("esp_draw::player_boxes");
            for (const auto &entry : *local_players)
            {
                if (entry.distance > player_max_dist)
                    continue;
                // The store carries every player now, because the radar and the big
                // map need the whole raid. The BOX is still the camera's view, so it
                // keeps the cull the store used to do.
                if (!entry.in_view_cone)
                    continue;

                if (entry.kind == eft_api::npc_kind::pmc)
                {
                    if (!players->get_value())
                        continue;
                }
                else if (!npc->get_value())
                {
                    continue;
                }

                // Use optic-aware projection for player boxes when in dual mode and inside mask
                ImVec2 box_pos{}, box_size{};
                ImVec4 color{};

                if ((player_box->get_value() || player_health->get_value()) && entry.distance <= box_max_dist)
                {
                    // One box layout, and it is optic-aware: it picks the camera for the
                    // whole box by its centre. The former `use_optic_projection` branch
                    // here selected a second, optic-specific layout, but the condition
                    // behind it (`dual_active && esp_ads_mask_mode == 2`) was a hard
                    // `const bool = false` against a mode nothing ever sets, so the
                    // branch had been compiled away. It was not harmless: that second
                    // layout projected head and feet independently and so could mix
                    // two projections into the box height. See the note where it used
                    // to live.
                    bool drawn_scoped = true;
                    // Honour the return value. It was ignored here while the layout was
                    // void, and became meaningful when cull mode started returning false
                    // for a box centred out past the glass -- ignoring it drew a
                    // zero-size box at the origin for every culled player.
                    bool _box_ok = false;
                    try { _box_ok = compute_player_box_layout(cam, entry, box_pos, box_size, color, &drawn_scoped); }
                    catch (...) { logger::warn(std::format("esp: box layout threw (managed) dist={:.1f}", entry.distance)); }
                    if (_box_ok)
                    {
                        draw_player_box_geometry(draw_list, box_pos, box_size, color, entry, drawn_scoped);
                    }
                }
            }
        }

        if (skeleton->get_value())
        {
            TA_ZONE_N("esp_draw::skeletons");
            const float skel_max_dist = skeleton_distance->get_value();
            for (const auto &entry : *local_skeletons)
            {
                if (entry.distance > skel_max_dist)
                    continue;

                // Route through the optic-aware path whenever the optic projection is
                // live, NOT on `dual_active`.
                //
                // 2026-09-27: this was still gated on `dual_active && mode == 2`,
                // permanently false since Dual ADS was removed -- so the section 7
                // SEGMENT split inside draw_skeleton_entry_optic was UNREACHABLE and
                // logged `segs inside=0` on every single drain, while the section 7
                // POINT dispatch worked fine (it lives in world_to_screen_optic,
                // which both variants reach). My error: I put the segment split in
                // the dual-gated copy.
                //
                // Behaviour-preserving for the point path -- both variants call
                // world_to_screen with the same lens_renderer, so they differ only in
                // the segment handling this branch now selects.
                if (game_state::esp_optic_proj)
                {
                    try {
                        draw_skeleton_entry_optic(draw_list, cam, entry);
                    } catch (...) {
                        logger::warn(std::format("esp: draw_skeleton_entry_optic threw (managed) dist={:.1f}", entry.distance));
                    }
                }
                else
                {
                    try {
                        draw_skeleton_entry(draw_list, cam, entry, lens_renderer);
                    } catch (...) {
                        logger::warn(std::format("esp: draw_skeleton_entry threw (managed) dist={:.1f}", entry.distance));
                    }
                }
            }
        }

        if (show_player_esp)
        {
            TA_ZONE_N("esp_draw::player_labels");
            for (const auto &entry : *local_players)
            {
                if (entry.distance > player_max_dist)
                    continue;
                // The store carries every player now, because the radar and the big
                // map need the whole raid. The BOX is still the camera's view, so it
                // keeps the cull the store used to do.
                if (!entry.in_view_cone)
                    continue;

                if (entry.kind == eft_api::npc_kind::pmc)
                {
                    if (!players->get_value())
                        continue;
                }
                else if (!npc->get_value())
                {
                    continue;
                }

                const ImVec4 color =
                    entry.kind == eft_api::npc_kind::pmc ? player_color->get_value() : get_npc_color(entry.kind);

                if ((player_box->get_value() || player_health->get_value()) && entry.distance <= box_max_dist)
                {
                    ImVec2 box_pos{};
                    ImVec2 box_size{};
                    ImVec4 box_color{};
                    bool _box_ok2 = false;
                    try { _box_ok2 = !compute_player_box_layout(cam, entry, box_pos, box_size, box_color, nullptr); }
                    catch (...) { logger::warn(std::format("esp: box layout threw (managed) dist={:.1f}", entry.distance)); _box_ok2 = true; }
                    if (_box_ok2)
                        continue;

                    // The label pieces, around the box:
                    //
                    //   ABOVE  "<dist> <role> <name>"
                    //   BELOW  the weapon
                    //   LEFT   the health bar and its percentage (drawn with
                    //          the box geometry, in draw_player_box_geometry)
                    //
                    // The distance line used to sit INSIDE the box, on top of
                    // the body it was describing, with the health and the
                    // weapon stacked under it. Every piece now has a place the
                    // outline does not cover.
                    //
                    // Machine style narrates only the subject in the aim cone
                    // (machine_labels_deferred): the focus frame is always there,
                    // the extra data belongs to the subject under the reticle.
                    // Use optic-aware projection for player labels when in dual mode and inside mask
                    if (!machine_labels_deferred(entry, machine_focus))
                    {
                        if (dual_active && game_state::esp_ads_mask_mode == 2)
                        {
                            draw_player_label_text_optic(draw_list, cam, entry, color, lens_renderer);
                        }
                        else
                        {
                            const float sf = menu::get_scale_factor();
                            const float centre_x = box_pos.x + box_size.x * 0.5f;
                            // The box's bottom edge IS the feet. The box carries the
                            // same 10 px margin at the top that the height adds at
                            // the bottom, so top + height works out to feet_screen.y.
                            const float feet_y = box_pos.y + box_size.y;

                            const auto headline = build_player_headline_block(entry, color);
                            if (!headline.lines.empty())
                                draw_player_label_block(draw_list,
                                                        {centre_x, box_pos.y - 4.f * sf - headline.height}, headline,
                                                        entry.distance);

                            const auto weapon_block = build_player_weapon_block(entry, color);
                            if (!weapon_block.lines.empty())
                                draw_player_label_block(draw_list, {centre_x, feet_y + 6.f * sf}, weapon_block,
                                                        entry.distance);
                        }
                    }
                    continue;
                }

                unity::vector3 screen_pos = eft_api::world_to_screen(cam, entry.pos3d, game_state::esp_draw_zoom);
                if (!eft_api::is_visible(screen_pos))
                    continue;

                // No box: the headline and the weapon hang below the player,
                // stacked, as the old single label did with its one line.
                // Machine style still reveals them only for the subject in the
                // aim cone, inside the box draw range (machine_labels_deferred).
                if (machine_labels_deferred(entry, machine_focus))
                    continue;

                const auto headline = build_player_headline_block(entry, color);
                if (!headline.lines.empty())
                {
                    const float top = screen_pos.y + 10.f * menu::get_scale_factor();
                    draw_player_label_block(draw_list, {screen_pos.x, top}, headline, entry.distance);

                    const auto weapon_block = build_player_weapon_block(entry, color);
                    if (!weapon_block.lines.empty())
                        draw_player_label_block(draw_list, {screen_pos.x, top + headline.height + 2.f * menu::get_scale_factor()},
                                                weapon_block, entry.distance);
                }
            }
        }

        if (text_settings.depth_sort)
        {
            TA_ZONE_N("esp_draw::flush_combat");
            esp_text::flush_pending_layer(draw_list, hud_font, esp_text::draw_layer::combat);
        }
    } // ESP draw body (was the dual/single pass loop; single pass since 2026-09-27)

    // Safety: any leftover pending text (e.g. minimap-queued) world→combat.
    if (text_settings.depth_sort)
    {
        TA_ZONE_N("esp_draw::flush_leftover");
        esp_text::flush_pending(draw_list, hud_font);
    }

    game_state::clear_esp_ads_mask();
    eft_api::setup_esp_optic_frame(false, nullptr, 1.f, 1.f);
    eft_api::note_esp_fps_camera(nullptr);
    game_state::esp_optic_cam_cached = nullptr;
}

void EspModule::reset_raid_context()
{
    minimap_center_u_ = 0.5f;
    minimap_center_v_ = 0.5f;
    minimap_follow_player_ = true;
    minimap_has_last_player_pos_ = false;
    minimap_dragging_ = false;
    compass_anim_initialized_ = false;
    compass_anim_last_ms_ = 0;

    // DROP THE PLAYER POINTER. Added 2026-10-12 after the crash in pid 24116 (dump
    // EscapeFromTarkov.exe.24116.dmp), which is the first evidence that this was needed.
    //
    // The camera-resolve gate in draw_overlay() is `scene_objects_live && !cameras_are_gone`,
    // and scene_objects_live is derived ONLY from this pointer:
    //
    //     const bool scene_objects_live = (main_player_ != nullptr && main_player_->klass != nullptr);
    //
    // It is not gated on is_in_raid -- the comment above that gate explains why on purpose,
    // because is_in_raid lags the game by a window. So before this change, a pointer captured
    // in a finished raid stayed truthy for as long as the object read as non-null, and
    // draw_overlay kept calling resolve_esp_camera() on a dead raid's player from the RENDER
    // thread. The stack from that dump is unambiguous and every frame of it is a genuine
    // return address (verified against a preceding call):
    //
    //     dxhook::dxPresent11 -> dxhook::draw_imgui -> menu::draw -> ModuleManager::apply
    //       -> EspModule::draw_overlay+0x33A -> eft_api::resolve_esp_camera+0xA1
    //       -> UnityPlayer.dll+0xB97C8D          <- fault, READ of 0xFFFFFFFFFFFFFFFF
    //
    // NOT in a raid at all: zero cam-choice / vis-breakdown / vis-cone lines in that session,
    // and the fault is in UnityPlayer rather than in GameAssembly -- a different subsystem from
    // the 0x5B1DA4 crashes, reached from the render path rather than the game thread.
    //
    // Clearing here rather than adding an is_in_raid term to the gate is deliberate. The gate
    // comment records that is_in_raid was MEASURED INSUFFICIENT for teardown, and adding it
    // back would reintroduce the very window that produced the 6,913-throw incident documented
    // there (camera resolution throwing 27x/second for 253 s because the raid was over and the
    // flag had not caught up). Clearing the pointer makes scene_objects_live mean what it says:
    // "this raid has a player". One term, one meaning, no new window.
    //
    // This also covers the gap between raids without needing a second reset: draw_overlay
    // runs every PRESENTED frame while gameworld_update only runs in a raid, so the pointer is
    // null for the whole out-of-raid window, which is exactly when the crash happened.
    main_player_.store(nullptr);

    // The transit handover raised by always_on::hk_transit is now lowered by common_hooks
    // (hk_game_world_do_world_tick detects the new world), not here: the lower edge must be
    // always-on so disabling this module cannot leave the aimbot/optics camera resolution
    // suspended for the whole failsafe window after a transit.

    // DROP THE CACHED SWITCH POINTERS. Added 2026-11-04 after the crash in pid 12468,
    // which faulted natively inside UnityPlayer+0xB5FF2 out of
    // component_get_game_object on one of these:
    //
    //   hk_game_world_update -> ModuleManager::apply -> EspModule::gameworld_update+0xDF2
    //     -> UnityPlayer+0xB97C9A (Component.get_gameObject) -> fault
    //
    // The scan at 09:06:55 had cached 10 switches in raid A (Lighthouse). The raid
    // ended, raid B loaded on the SAME map, so switch_location_flipped stayed false
    // and the scan never re-ran: the loop below called the Unity getter on the dead
    // raid's objects and one of them had already been reused (the pointer it read was
    // the UTF-16 text "mry"). `sw->klass != nullptr` cannot detect that -- freed
    // memory stays readable and the reused slot's first field looks plausible.
    //
    // The scan LATches deliberately stay out of clear_runtime_cache() (EspModule.h:
    // the keypad precedent -- per-frame resets would re-run a ~100 ms scene scan).
    // They are re-armed at the RAID-END edge in application_update(), not here for
    // the same reason: reset_raid_context() is driven by the GameWorld pointer, and
    // when that is unstable between frames it fires every frame. Re-arming the latch
    // here would then re-run FindObjectsOfType every frame, which is the exact O(100
    // ms) per-frame spike the 2 s timer was removed to stop. The POINTERS have no
    // such excuse and are dropped on every reset, so a transit is covered too -- and
    // the set cache holds the same pointers plus the names read through them.
    switch_objects_.clear();
    switch_set_.clear();

    clear_runtime_cache();

    if (chams_module_self)
        chams_module_self->applied_players.clear();
}

void EspModule::report_bone_cache_stats()
{
    esp_bones::BoneCacheStats &st = esp_bones::bone_cache_stats();
    const uint64_t raid_ms = esp_bones::bone_raid_stamp();
    const uint64_t probes = st.probes.load(std::memory_order_relaxed);
    const uint64_t hits = st.hits.load(std::memory_order_relaxed);
    const uint64_t absent = st.absent.load(std::memory_order_relaxed);
    const uint64_t rejected = st.rejected.load(std::memory_order_relaxed);
    const uint64_t cross_hits = st.cross_raid_hits.load(std::memory_order_relaxed);
    const uint64_t cross_rejects = st.cross_raid_rejects.load(std::memory_order_relaxed);
    const uint64_t stores = st.stores.load(std::memory_order_relaxed);
    const uint64_t stores_over_stale = st.stores_over_stale.load(std::memory_order_relaxed);

    // Stale entries are read from the table, not from a counter: an entry in a raid that
    // never asked for it was never probed, so no counter saw it. `used` is also the measure
    // of what non-persistence costs -- the table never evicts, so each raid that rebuilds
    // its skeletons adds entries until the cap is reached.
    int used = 0;
    int stale = 0;
    {
        const esp_bones::BoneTransformCacheEntry *table = esp_bones::bone_transform_table();
        used = esp_bones::bone_transform_used();
        for (int i = 0; i < used; ++i)
            if (table[i].skeleton_root && table[i].raid_stamp != raid_ms)
                ++stale;
    }

    // The table is per-raid now, so a crossing is no longer a question to answer -- it is a
    // defect: a boundary happened without this edge emptying the table.
    std::string verdict;
    if (raid_ms == 0)
        verdict = "NO RAID STAMP (hk_local_raid_started never fired; boundaries cannot be told apart)";
    else if (stale > 0 || cross_hits > 0 || cross_rejects > 0)
        verdict = std::format(
            "MISSED EDGE ({} entries from an earlier raid survived: accepted={} rejected={}; "
            "no raid-end report ran on that boundary)",
            stale, cross_hits, cross_rejects);
    else if (probes == 0)
        verdict = "PER-RAID (no bone lookups this raid: skeleton ESP was off)";
    else
        verdict = "PER-RAID (edge observed; table emptied at the previous raid end)";

    logger::info(std::format(
        "esp-bones: RAID BOUNDARY -- raid_ms={} entries={}/{} stale={} probes={} hits={} absent={} "
        "rejected={} cross_raid_hits={} cross_raid_rejects={} stores={} stores_over_stale={} => {}",
        raid_ms, used, esp_bones::kMaxCachedBoneTransforms, stale, probes, hits, absent, rejected,
        cross_hits, cross_rejects, stores, stores_over_stale, verdict));

    // Re-arm for the next raid. The TABLE is not touched here: the caller empties it right
    // after this returns, which is why `stale` above is the only way a crossing can still be
    // seen at all.
    st.reset();
}

void EspModule::application_update()
{
    TA_ZONE_N("frame::EspModule::application_update");

    // THE HIDEOUT COUNTS, recounted when a raid starts.
    //
    // The counts are the requirement's IntCount, and they are read by the HIDEOUT
    // card on a 30 s clock that only runs while the player is standing in the
    // hideout with it open. So a player who read them once and then left has
    // STALE counts -- and the count is the number the teleporter bounds the press
    // by and the number the loot row shows, so a stale one is a wrong one.
    //
    // The profile's own hideout DTO is readable in a raid -- it is how the card's
    // "26/26 areas read" works at all -- so the recount does not need the hideout
    // to be open. It needs the raid to have started.
    if (game_state::is_in_raid && !hideout_counts_read_this_raid_)
    {
        hideout_counts_read_this_raid_ = true;
        production_panel_probe::refresh_hideout_required_item_ids(
            eft_api::g_hideout_required_item_ids, /*force=*/true, /*precollected=*/nullptr,
            &eft_api::g_hideout_required_item_counts);
    }
    else if (!game_state::is_in_raid)
    {
        hideout_counts_read_this_raid_ = false;
    }

    const uint64_t prices_version = item_pricing::get_version();
    if (prices_version != last_prices_version_)
    {
        item_info_cache.clear();
        container_item_caches_.clear();
        corpse_item_caches_.clear();
        last_prices_version_ = prices_version;
    }

    if (!game_state::is_in_raid && (last_game_world_ptr || !last_raid_location_id_.empty()))
    {
        // MEASURE THE RAID THAT JUST ENDED, before anything on this edge clears state.
        // It reads the ending raid's stamp and the table as raid B left them. The question
        // it was built for is settled (skeletons do not persist), so the line reports
        // PER-RAID as the steady state and MISSED EDGE if a boundary ever skipped this
        // block -- see report_bone_cache_stats and the BoneCacheStats block in EspModule.h.
        report_bone_cache_stats();
        // THEN DROP THE BONE TABLE. The measurement answered the question the header used
        // to assert: skeletons do NOT survive a raid boundary. Keeping the entries is not
        // merely dead weight -- once the never-evicting table filled (two raids), every
        // lookup paid the table scan AND the walk and no store could land. The report above
        // must come first; it is the only reader of the ended raid's entries.
        esp_bones::reset_bone_transform_cache();
        reset_raid_context();
        last_game_world_ptr = nullptr;
        last_world_epoch_ = 0;
        last_raid_location_id_.clear();
        current_location_id.clear();
        current_location_display_name.clear();
        // RE-ARM THE SWITCH SCAN. reset_raid_context() has just dropped the cached
        // switch pointers, and this is the one edge that knows a raid ENDED rather
        // than a world being swapped underneath a live one. The location id cannot
        // carry that fact on its own: a Lighthouse -> Lighthouse session has the same
        // id in both raids, which is why the 2026-11-04 crash walked the dead raid's
        // switches (see reset_raid_context). Once per raid end, never per frame.
        //
        // found_any goes with it. It is otherwise only cleared on a location flip,
        // and a same-map re-raid has none, so leaving it true from raid A would
        // suppress the streaming retries if raid B's first scan lands before
        // the scene has spawned its switches. The backoff interval goes with both:
        // raid A may have climbed to the cap, and raid B deserves the base wait.
        switch_scanned_once_ = false;
        switch_scan_found_any_ = false;
        switch_retry_interval_ms_ = kSwitchRetryBaseMs;
        // The retry BUDGET goes with the interval for the same reason: raid A may
        // have spent it on a map with no switches, and raid B must get its own.
        switch_empty_scans_ = 0;
    }
}

void EspModule::gameworld_update(const Il2CppClass *game_world_class, Il2CppObjectInstance game_world_instance,
                                 Il2CppObjectInstance main_player)
{
    // The read half of the frame -- see the note on draw_overlay. This is also
    // the function that crashed on 2026-10-01 (the recursive data_mutex in
    // refresh_passcode_labels, called from here), so a zone on it is also how a
    // future profile would show that path's cost rather than only its existence.
    TA_ZONE_N("frame::EspModule::gameworld_update");
    // TEMPORARY (slow_frame_probe) -- must precede every timed region below.
    g_slow_frame.begin();
    // Keep the active-quest item id cache warm (10 s throttle inside).
    eft_api::refresh_active_quest_item_ids(main_player.get_instance());
    main_player_.store(main_player.get_instance());

    // Reported from HERE on purpose: gameworld_update is the game thread, which is the same
    // thread is_target_visible runs on, so the counters are read by the writer and need no
    // synchronisation. Calling it from the render thread would be reading counters another
    // thread is incrementing.
    skeleton_vis::maybe_report_hit_breakdown();
    // Observe-only, DEBUG-gated: hook LookSensor.SetLookThroughGrass and read the
    // AI's vision mask (LookSensor.Mask @ 0xB8) next to the LayersMaskController
    // statics it is written from, so a degenerate 0x80000000 is visible. Runs here
    // -- the game thread, every raid frame, independent of the aimbot toggle --
    // because the question is whether the GAME's own AI
    // collision, not the mod's raycast, is seeing through walls.
    ai_vision_probe::ensure_installed();
    ai_vision_probe::maybe_log_ai_mask_statics();

    if (!minimap_configs_scanned)
    {
        minimap::scan_configs();
        minimap_configs_scanned = true;
    }

    if (prices_feature_enabled())
        item_pricing::ensure_loaded();

    current_location_id = read_location_id(game_world_class, game_world_instance);
    current_location_display_name = eft_api::try_get_location_display_name(current_location_id);
    eft_api::update_external_loot_inventory_open_cached();
    eft_api::update_ui_blocking_screen_open_cached();

    // Sidequest selection is cleared on raid reset (clear_runtime_cache) to
    // prevent cross-raid ghost items. In-raid clearing was removed because
    // snapshot staleness (10s throttle) caused false-positive clears that
    // made the filter a no-op (everything shows). Use the Reset button for
    // mid-raid clearing.
    (void)0;

    const Il2CppObject *game_world_ptr = game_world_instance.get_instance();
    // Key reset_raid_context on game_state::world_epoch, NOT the raw GameWorld
    // pointer. The pointer is measured unstable between frames (the game ticks
    // two local worlds alternately around a hideout->raid load), so keying the
    // reset on it fires every DoWorldTick; clear_runtime_cache() then resets
    // quest_esp_last_refresh_ms_, which re-arms start_collect_cycle and its
    // scene-wide FindObjectsOfType (full_scan_triggers) once a frame -- the
    // +1019 MB/min GC leak. world_epoch moves only on the boundaries that
    // actually replace a scene (set_in_raid both edges, begin_world_handover
    // transit, hk_local_game_create).
    //
    // The location-change test is keyed on a REAL raid map, not on the raw
    // location id read from whichever world is ticked this frame. During the
    // hideout->raid transition the hideout world and the destination raid world
    // tick alternately, so read_location_id (fed the raw world instance)
    // returns the hideout's id on the hideout ticks; a non-map id must not read
    // as a location change, or this block re-runs every tick -- the marker-door
    // verify walks the whole door list and reset_raid_context re-arms the quest
    // collect's scene-wide FindObjectsOfType once a frame. minimap::find_config
    // is exactly the set verify_static_marker_placement and the minimap already
    // consume, so a non-map location is a no-op for them.
    const unsigned long long world_epoch = game_state::game_world_identity();
    const bool world_changed = world_epoch != last_world_epoch_;
    const bool current_is_map = !current_location_id.empty() &&
                                minimap::find_config(current_location_id) != nullptr;
    const bool location_changed = current_is_map &&
                                  current_location_id != last_raid_location_id_;

    if (world_changed || location_changed)
    {
        reset_raid_context();
        if (current_is_map)
            minimap::notify_location_changed(current_location_id);
        // Once per map entry: the radar's LockedDoor markers against the game's
        // own door list (DEBUG-gated, see the function). Runs here because this
        // is the one place that knows both the map and that it just changed,
        // and because it is a game-thread read of game data.
        if (current_is_map)
            verify_static_marker_placement(current_location_id, game_world_class);
        last_game_world_ptr = game_world_ptr;
        last_world_epoch_ = world_epoch;
    }

    if (current_is_map)
        last_raid_location_id_ = current_location_id;

    // NO LOCAL PLAYER THIS FRAME -- do NOT return, and do NOT dereference the player.
    // The pid 15628 crash this block used to guard against was `Player.get_Profile()`
    // called with a null `this` (GameAssembly+0x419B0E0, `mov rax,[rcx+0xab0]` with
    // rcx==NULL -- Player.<Profile>k__BackingField). That is now prevented by the
    // null-guarded profile_of() field read a few lines below, not by this early return.
    //
    // The world-object layers that follow (doors/items/exfil/transit/quest ESP) resolve
    // from the GameWorld and must keep collecting when TA_DISABLE_MODULES=Player leaves
    // the local player absent, or before the player has spawned. They fail closed on the
    // null player:
    //   * my_pos reads {0,0,0}, so the degenerate-origin guard culls the distance-based
    //     scans (grenades, tripwires, corpse/container/loot) to empty -- no wrong picture;
    //   * profile_of() returns null, so the enemy-label loop skips every entry instead of
    //     reading the game's non-null-checked Profile field;
    //   * try_get_visibility_origin / try_get_transform_yaw_y / try_get_fireport_position
    //     / refresh_exfil_eligibility / start_collect_cycle all null-check the player and
    //     fail closed.
    //
    // has_local_player is the one piece of that contract the callers must state: the
    // alive-player scan dereferences GameWorld.AllAlivePlayersList, which is only safe once
    // the world (and its local player) is actually loaded, so that layer is gated below.
    //
    // NOT AN EARLY RETURN AT THE TOP: the work above this point is not player-dependent
    // and is wanted on a playerless frame -- refresh_active_quest_item_ids, the minimap
    // config scan, price loading, and the location/world change detection that drives
    // reset_raid_context(). Putting the guard at the top would silently stop all of it.
    const bool has_local_player = main_player_.load(std::memory_order_acquire) != nullptr;

    // Weak oracle + pin for the local player right before handing it to Unity,
    // mirroring always_on::force_local_raid_mode. main_player_ is the weak-link
    // cross-thread cache -- stored a few lines above, then possibly cleared by
    // reset_raid_context on a world change. load() reads the GC's own answer
    // (null once collected), so attach() to its CURRENT value (still the fresh
    // MainPlayer this frame, alive), pin for the managed reads below
    // (component_get_game_object -> gameobject_get_transform -> transform_get_pos,
    // then get_Profile). Untracked (older-profile) degrade -> pin() returns the raw
    // pointer and the existing null/klass gates stay the liveness check (no
    // behaviour change); a null pin (collected / no player) falls through to the
    // null-safe Unity getters and yields the same {0,0,0} degenerate origin.
    il2cpp::weak_object_handle player_held;
    player_held.attach(main_player_.load(std::memory_order_acquire));
    Il2CppObject* held_player = player_held.pin();

    const auto main_player_game_object = unity::component_get_game_object(held_player);
    const auto main_player_transform = unity::gameobject_get_transform(main_player_game_object);
    my_pos = unity::transform_get_pos(main_player_transform);

    // get_Profile is a pure `mov rax,[rcx+0xAD0]; ret` field return, so the Profile
    // is read straight off the backing field (game_structs::Player::profile) rather
    // than through a resolved-and-invoked managed getter. The read is routed through
    // one null-safe shim: both call sites below (this one and the per-player profile
    // fetch in the alive-player scan) may see a null receiver -- the local player is
    // absent when TA_DISABLE_MODULES=Player, and the alive-player scan is skipped in
    // that case -- so the `p` guard is what keeps the field read from dereferencing a
    // null `this` -- the pid 15628 crash.
    const auto profile_of = [](Il2CppObject* p) -> Il2CppObject* {
        return p ? *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(p) + game_structs::Player::profile) : nullptr;
    };
    Il2CppObjectInstance main_profile(profile_of(held_player));

    const bool skeleton_vis_enabled =
        skeleton->get_value() && skeleton_visibility->get_value() && skeleton_vis::is_ready();
    const bool box_vis_enabled = player_box->get_value() && box_visibility->get_value() && skeleton_vis::is_ready();
    // ---- FIREPORT GATE PROBE (temporary; remove once the regime is characterised) ----
    //
    // TWO QUESTIONS, and the second is about MY change rather than the game's.
    //
    // Q1, the user's: this getter runs while we are not properly placed in the world and it hogs
    // the CPU. Answered, and worse than "slow" -- duty cycle = rate_hz x mean, from pid 27516:
    //
    //     21:10:34   12 Hz  41,022 us   49% of the game thread
    //     21:16:14   24 Hz  32,652 us   78%
    //     21:18:44   25 Hz  29,815 us   75%   <- five straight minutes
    //     21:21:21  141 Hz       2 us    0%   <- and then it is gone
    //
    // At 60 fps a frame is 16.7 ms, so ONE of those calls overruns it by roughly 2x, 24 times a
    // second, on the GAME thread. That is three quarters of a core in a single managed getter,
    // and it is the whole of "slows down everything else".
    //
    // Q2, mine: the gate below is `!is_degenerate_origin(my_pos)`, TRUE only for a position
    // essentially {0,0,0}. That rests on the callee's note (an unpopulated rig must not become
    // the yardstick), NOT on a measurement of the ESP's own gate -- and the log cannot settle it,
    // because `pen-origin` is the AIMBOT's origin walk, not this one. **If my_pos is not
    // near-zero while these calls are slow, the gate does nothing and is decorative.** So the
    // probe prints my_pos and the predicate as the CALL saw them, and those two lines either
    // vindicate the gate or refute it.
    //
    // CAPTURED BEFORE THE CALL, deliberately: the gate is evaluated inside the call's own
    // expression, so sampling afterwards would report the wrong instant.
    //
    // NOT per-frame. 24 Hz for five minutes is 7,200 lines and this repo has already paid for a
    // 16,964-line flood (59% of a log). So: the first slow call of a raid, then every 64th, plus
    // ALWAYS the first fast call after a slow one -- that recovery edge is what identifies what
    // actually changed when the cost stopped.
    //
    // Game-thread state only, like the accumulator in skeleton_visibility.h. The frequency is
    // fetched ONCE, not per call: it cannot change while the process runs.
    static const long long s_fp_freq = [] {
        LARGE_INTEGER f{};
        return (QueryPerformanceFrequency(&f) && f.QuadPart > 0) ? (long long)f.QuadPart : 1LL;
    }();
    static std::atomic<unsigned> s_fp_probe_slow{0};
        static ThreadLocalBox<bool> s_fp_probe_was_slow;
    static constexpr unsigned kFpProbeEveryNthSlow = 64;
    // 100 us: the healthy regime is ~1 us and the loading regime 30,000-38,000 us, so nothing
    // in between is miscounted and the first slow call of a raid always reports.
    static constexpr long long kFpProbeSlowNs = 100'000LL;

    const bool s_fp_rig_degenerate = skeleton_vis::is_degenerate_origin(my_pos);
    LARGE_INTEGER s_fp_t0{}, s_fp_t1{};
    QueryPerformanceCounter(&s_fp_t0);

    unity::vector3 vis_origin{};
    const bool has_vis_origin =
        (skeleton_vis_enabled || box_vis_enabled) &&
        skeleton_vis::try_get_visibility_origin(
            main_player.get_instance(), vis_origin, skeleton_vis::vis_origin_preference::camera_first, nullptr,
            // THE 234 s. `+12+raid+transit+crash(optic)` measured this call at 234.3 s
            // over 41,992 calls -- 91% of this function -- at 5,579 us mean, while the
            // SAME function from the aimbot's caller measured 0.5 us over 34,814 calls in
            // the same capture. 10,200x apart, same code: this is a fast function called at
            // the wrong time, and the two callers differ only in WHEN.
            //
            // Not transit, specifically. `fireport-cost` per window: raid 1 (factory4_day,
            // no transit) ran 41,022 us mean for 15.9 s starting 35 s after `Loading in at:`;
            // the transit to bigmap ran 32,652 us mean for 24.0 s x 5 windows starting 37 s
            // after its own. The shared variable is ~35-40 s of world streaming, i.e.
            // "not placed in the world yet", and 98.8% of all fireport time in the
            // session sits in that regime -- so it is essentially the whole cost.
            //
            // THE FLAG ALREADY EXISTS for this and the aimbot already passes it
            // (`!hands_not_firearm`, AimbotModule.cpp:502). The callee's own note at
            // skeleton_visibility.h:1782 calls this parameter "the ONE remaining path to
            // the 200 s, and it needs the caller to be able to say there is nothing to
            // read yet". So this is one missing argument at one call site, not a new
            // mechanism.
            //
            // `is_degenerate_origin(my_pos)` is the callee's own `has_rig` test
            // (skeleton_visibility.h:1814: the cost "is expensive exactly when has_rig
            // is false: an unpopulated rig IS the loading screen"). has_rig is computed
            // inside the callee, so it is recomputed here from the my_pos assigned at
            // :5598 -- deliberately the SAME predicate on the SAME value rather than a
            // second way of asking "is the rig populated".
            //
            // What it gives up, per the callee's note at :1817: with no reference point
            // `has_ref` stays false and the camera trust test cannot run, so the camera
            // stands unranked. That is the existing house rule for that case ("cannot
            // rank it, do not guess"), now reached deliberately instead of after a
            // 40-80 ms managed call whose answer was going to be discarded. On a
            // loading screen there is no camera to rank and no target to test.
            skeleton_vis::is_ready() && !skeleton_vis::is_degenerate_origin(my_pos));
    QueryPerformanceCounter(&s_fp_t1);
    {
        const long long s_fp_ns =
            ((s_fp_t1.QuadPart - s_fp_t0.QuadPart) * 1000000000LL) / (s_fp_freq > 0 ? s_fp_freq : 1);
        const bool s_fp_slow = s_fp_ns > kFpProbeSlowNs;
        const unsigned s_fp_n = s_fp_probe_slow.fetch_add(1, std::memory_order_relaxed);
        // Report the verdict the CALL actually used, not a recomputation of it. The call is only
        // reached when skeleton_vis_enabled || box_vis_enabled, so `has_vis_origin` already
        // carries that half of the truth.
        if (s_fp_slow ? (s_fp_n == 0 || (s_fp_n % kFpProbeEveryNthSlow) == 0) : (s_fp_probe_was_slow && !s_fp_slow))
        {
            logger::debug("esp fireport gate: {} | {:.1f} us | my_pos=({:.2f},{:.2f},{:.2f}) "
                                      "rig_degenerate={} allow_fireport_read={} | slow_calls={} vis_origin={}",
                                      s_fp_slow ? "SLOW" : "RECOVERED (fast after slow)",
                                      static_cast<double>(s_fp_ns) / 1000.0, static_cast<double>(my_pos.x),
                                      static_cast<double>(my_pos.y), static_cast<double>(my_pos.z), s_fp_rig_degenerate,
                                      !s_fp_rig_degenerate, s_fp_n, has_vis_origin ? "yes" : "no");
        }
        s_fp_probe_was_slow = s_fp_slow;
    }

    // Read ONCE per frame here and passed into collect_skeleton, rather than re-read per
    // player per frame inside it. Declared in gameworld_update, NOT next to the
    // `skel_max_dist` of the same name in draw_overlay -- two functions in this file carry
    // near-identical tail blocks, and an earlier attempt at this line landed in
    // draw_overlay and gave `C2065: vis_check_max_dist: undeclared identifier` at the call
    // site 400 lines away.
    const float vis_check_max_dist = skeleton_vis_distance->get_value();

    // ---- view-cone cull for skeleton work ----
    //
    // THE ASYMMETRY THIS FIXES. Every other ESP item projects and culls BEFORE doing its
    // per-item work -- exfils, transits, grenades, keycards, loot, quest POIs, bot corpses,
    // and the player label at EspModule.cpp:5313 all do
    //
    //     world_to_screen(cam, pos3d, ...); if (!is_visible(screen_pos)) continue;
    //
    // The skeleton was the exception. Its gate was 3D distance only, so a skeleton -- ~17
    // bone resolutions plus ~17.6 occlusion raycasts, ~0.22 ms of game-thread time -- was
    // built for every player inside a 200 m SPHERE, including players directly behind the
    // camera, and the screen-space cull happened afterwards and PER BONE on the render
    // thread (EspModule.cpp:1188). All of that work, for a figure that draws nothing.
    //
    // YAW-ONLY, DELIBERATELY. A cone that ignored pitch would keep a target directly
    // overhead or underfoot whenever it happens to be in front horizontally, which is the
    // generous direction; adding pitch would need the camera's full rotation and would
    // cull more for no measurable gain.
    //
    // WHY THE CAMERA AND NOT THE PLAYER BODY. `my_pos` is the player transform, but the
    // view can be an optic camera -- the log shows cam='BaseOpticCamera(Clone)', a
    // different object from the player while scoped, and it is what actually frames the
    // shot. Using the player's body yaw would be wrong precisely when scoped.
    //
    // FALLS BACK TO NO CULLING if the camera or its transform is unavailable, or if the
    // target is directly overhead (horizontal length ~0), where the angle is undefined.
    // A cull that cannot prove the target is off-screen must not fire.
    //
    // The cone half-angle is the CAMERA's real horizontal FOV edge, not a hard-coded angle.
    // The cone exists to skip work for targets past the left/right screen edge, so its
    // threshold must BE that edge: a point that is still on-screen (45 degrees off-axis
    // under a 60+ degree vertical FOV, for example) must stay drawn. It is computed below,
    // once the FPS camera is resolved; an unreadable FOV keeps the cone OFF (fail open).
    float cone_half_deg = 0.f;
    float cone_cos = 1.f; // recomputed below; only read while cone_active is true

    // ---- WHY THE CONE DECISION IS NOT A RAW ANGLE TEST ----
    //
    // Reported on 2026-10-04: "when looking in one direction the ESP-drawn skeletons can
    // drastically change their draw-status". That is the pop-in 5.7l predicted, and the
    // prediction understated it -- a bare instantaneous angle test has NO MEMORY, so a
    // target sitting a few degrees outside the edge flips on and off every time the player
    // breathes. Two independent mechanisms remove it, and both are needed because they cover
    // different motions:
    //
    // 1. THE EDGE IS THE CAMERA'S REAL FOV (derived from camera.fov and the aspect, not a
    //    hard-coded angle). The boundary crossing happens at the actual left/right screen
    //    edge, so it cannot be seen. This is the fix for SLOW rotation, and it is also why
    //    the saving now moves with the player's FOV instead of being a fixed fraction.
    // 2. A FRAME GRACE. A target that leaves the cone keeps being processed for
    //    kConeGraceFrames consecutive frames before it is dropped, which absorbs quick
    //    flicks and momentary corrections -- the overwhelming majority of what a player
    //    actually does. The memo is keyed on the player POINTER, so a recycled or freed
    //    player cannot inherit a previous entity's grace, and it is cleared when a player
    //    returns inside the cone.
    //
    // Both constants are named and both are reported in `esp-cone-init:` so a tuning change
    // is visible in the log rather than inferred from culledPct.
    constexpr int kConeGraceFrames = 30; // ~0.25 s at the ~118 updates/s measured

    // 3. A STALE SWEEP, which is a CORRECTNESS measure rather than hygiene. An entity that
    //    is freed and a new one allocated at the same address would inherit the previous
    //    occupant's grace and render with someone else's hysteresis for up to 0.25 s. Keying
    //    on the pointer alone does not prevent that, only a sweep does.
    //
    //    The threshold is deliberately far above kConeGraceFrames: dropping a memo early
    //    means the player gets a FRESH full grace next time it crosses the edge, which
    //    delays a cull by 0.25 s and never causes a pop. Dropping it late costs only map
    //    space. So this is set to be cheap rather than tight -- ~40 s at the measured rate.
    constexpr unsigned long long kConeStaleTicks = 4800;
    constexpr int kConePrunePeriodTicks = 240; // ~2 s between sweeps

    // Game-thread only, in gameworld_update, and only ever advanced there -- so this is a
    // plain local static with no atomic and no cross-thread reader. Deliberately NOT
    // vis_frame_serial_: that one is the visibility gate's draw-gate clock and borrowing it
    // here would couple two unrelated things under one name.
    static unsigned long long cone_tick = 0;
    ++cone_tick;

    if ((cone_tick % kConePrunePeriodTicks) == 0 && !cone_memo_.empty())
    {
        for (auto it = cone_memo_.begin(); it != cone_memo_.end();)
            it = (cone_tick - it->second.seen > kConeStaleTicks) ? cone_memo_.erase(it) : std::next(it);
    }

    // box_vis_memo_ sweeps on its own wall-clock, not on cone_tick: an entry is dead after
    // kBoxVisMemoMs regardless of frame rate, and borrowing the cone's tick clock would
    // couple two unrelated lifetimes under one name. Once per TTL is enough -- an entry
    // either refreshed itself since the last sweep or it is garbage -- and it bounds the
    // map at one sweep's worth of players however many scavs spawn and die.
    {
        static ULONGLONG box_vis_swept_ms = 0;
        const ULONGLONG now_sweep = GetTickCount64();
        if (now_sweep - box_vis_swept_ms >= kBoxVisMemoMs && !box_vis_memo_.empty())
        {
            box_vis_swept_ms = now_sweep;
            for (auto it = box_vis_memo_.begin(); it != box_vis_memo_.end();)
            {
                it = (now_sweep - it->second.ms > kBoxVisMemoMs) ? box_vis_memo_.erase(it)
                                                                 : std::next(it);
            }
        }
    }

    // player_identity_ sweeps on its own wall-clock for the same reason box_vis_memo_
    // does: an entry whose player has left AllAlivePlayersList is garbage and its pointer
    // is free to be reused by a different entity. kPlayerIdentityStaleMs equals the
    // slowest player-scan interval (250 ms / 0.05), so an entry that has not been
    // refreshed for that long has missed a full scan and is stale. Once per TTL is
    // enough, and it bounds the map at one sweep's worth of players.
    {
        static ULONGLONG player_identity_swept_ms = 0;
        const ULONGLONG now_sweep = GetTickCount64();
        if (now_sweep - player_identity_swept_ms >= kPlayerIdentityStaleMs && !player_identity_.empty())
        {
            player_identity_swept_ms = now_sweep;
            for (auto it = player_identity_.begin(); it != player_identity_.end();)
            {
                it = (now_sweep - it->second.last_ms > kPlayerIdentityStaleMs) ? player_identity_.erase(it)
                                                                               : std::next(it);
            }
        }
    }

    // THE CONE DIRECTION IS THE CAMERA'S FORWARD, NOT THE PLAYER BODY'S.
    //
    // The box and the skeleton are screen-space figures, so the cull must be relative to
    // what the CAMERA actually shows, not to where the player's body transform points. A
    // target 45 degrees off the camera's view but still on-screen must stay drawn even
    // while the body lags behind a turn, or is decoupled by free-look / a scope -- the
    // previous player-body yaw read "behind" for exactly those targets, which is the 45
    // degree over-cull this fixes.
    //
    // WHY NOT `Camera.current`: the first camera-based version took its yaw from
    // `unity::get_current_camera()` and that was wrong -- `Camera.current` is not the
    // object this module draws with, so on 2026-10-04 it pointed the cone wherever that
    // other camera happened to face (vis-cone culledPct=100% for the first ~90 s). The fix
    // is NOT the player body (the intermediate version); it is the camera the ESP already
    // resolves -- the FPS camera in the main-thread cache -- read here via
    // resolve_esp_camera(false), a pure cache read (no managed camera enumeration) that is
    // safe on the main thread.
    //
    // READ FAILURE MUST BE DISTINGUISHABLE, or a failed read becomes a confidently wrong
    // direction -- see try_get_transform_yaw_y, which exists only for this. `false` here
    // disables the cone for the frame (fail open) rather than defaulting to +Z; the same
    // applies to an unreadable FOV below (cone_half_deg stays 0 and cone_active stays false).
    float cone_yaw_deg = 0.f;
    bool cone_dir_ok = false;
    {
        Il2CppObject *cone_cam =
            eft_api::resolve_esp_camera(false, 1.f, nullptr, nullptr, nullptr, main_player_.load(std::memory_order_acquire));
        if (cone_cam)
        {
            Il2CppObject *cone_cam_go = unity::component_get_game_object(cone_cam);
            Il2CppObject *cone_cam_tr = cone_cam_go ? unity::gameobject_get_transform(cone_cam_go) : nullptr;
            cone_dir_ok = try_get_transform_yaw_y(cone_cam_tr, cone_yaw_deg);
        }

        // Unity's camera.fov is the VERTICAL field of view; the horizontal half-angle --
        // the left/right screen edge the cone approximates -- is
        //     atan(tan(vfov / 2) * aspect),
        // where aspect is the camera's own pixelWidth / pixelHeight. An unreadable FOV or
        // aspect leaves cone_half_deg at 0, which keeps cone_active false below (fail open)
        // rather than culling on a guessed angle.
        const float vfov = cone_cam ? unity::camera_fov(cone_cam) : 0.f;
        const float cam_w = static_cast<float>(unity::camera_pixel_width(cone_cam));
        const float cam_h = static_cast<float>(unity::camera_pixel_height(cone_cam));
        if (vfov > 1.f && cam_w > 1.f && cam_h > 1.f)
        {
            const float aspect = cam_w / cam_h;
            const float half_vfov_rad = vfov * 0.5f * (3.14159265f / 180.f);
            const float half_hfov_rad = std::atan(std::tan(half_vfov_rad) * aspect);
            cone_half_deg = half_hfov_rad * (180.f / 3.14159265f);
            cone_cos = std::cos(half_hfov_rad);
        }
    }

    // THE CONE ORIGIN, and the degenerate-read guard it needs.
    //
    // `my_pos` is `unity::transform_get_pos(main_player_transform)`, and that returns
    // exactly {0,0,0} for THREE distinct cases the caller cannot tell apart (unity.h:760):
    // a null transform, an unresolved `get_position`, and a rig that is still being placed.
    // The third is real and is raid start -- the same window in which CHANGELOG 0.9 records
    // Camera.current being independently reported to belong to a BOT.
    //
    // Left unguarded, the cone would be centred on the WORLD ORIGIN: every player's angle
    // measured from (0,0,0) somewhere arbitrary in the map, so legitimate players get
    // culled and illegitimate ones survive. A cull that cannot establish where the viewer
    // is must not fire.
    //
    // THE FIREPORT is the fallback, and it is the right one: it is resolved from
    // main_player.get_Fireport() and is therefore anchored to the local player BY
    // CONSTRUCTION, which is the property that matters here. try_get_fireport_position
    // already rejects a degenerate muzzle itself, so a `true` return is a real position.
    //
    // It is called ONLY on the degenerate path, because it performs an UNCACHED
    // resolve_method (il2utils::resolve_method has no cache, unlike resolve_field) and
    // would be a poor per-frame cost if paid every frame. Degenerate is a raid-start
    // transient, so this branch is close to never taken.
    //
    // If both fail, the cone is disabled for the frame (fail open) rather than guessing.
    unity::vector3 cone_origin = my_pos;
    bool cone_origin_ok = !skeleton_vis::is_degenerate_origin(my_pos);
    if (!cone_origin_ok)
    {
        unity::vector3 fp_pos{};
        // main_player_.load() yields an Il2CppObject*, NOT an Il2CppObjectInstance --
        // the cache is stored from main_player.get_instance() at the top of this function.
        FIREPORT_SITE("esp/view_cone_origin");
        if (skeleton_vis::try_get_fireport_position(main_player_.load(std::memory_order_acquire), fp_pos))
            cone_origin = fp_pos;
        else
            cone_origin_ok = false;
    }

    const bool cone_active = cone_dir_ok && cone_origin_ok && cone_half_deg > 1.f;
    // Unity yaw: forward is (sin(yaw), 0, cos(yaw)).
    const float fwd_x = std::sin(cone_yaw_deg * 3.14159265f / 180.f);
    const float fwd_z = std::cos(cone_yaw_deg * 3.14159265f / 180.f);

    // ONE-SHOT, so a wrong direction is VISIBLE in the log on the first frame instead of
    // having to be inferred from `culledPct=100%` a minute later. This is the line whose
    // absence would have made the 06:56 bug obvious immediately.
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            logger::info(std::format("esp-cone-init: dirOk={} originOk={} active={} yaw={:.1f}deg "
                                     "fwd=({:.2f},{:.2f}) origin=({:.1f},{:.1f},{:.1f}) halfAngle={:.1f}deg "
                                     "graceFrames={} source=fps-camera :: dirOk=false or unreadable fov means "
                                     "the cone is OFF for this frame and nothing is culled",
                                     cone_dir_ok, cone_origin_ok, cone_active, cone_yaw_deg, fwd_x, fwd_z,
                                     cone_origin.x, cone_origin.y, cone_origin.z, cone_half_deg,
                                     kConeGraceFrames));
        }
    }

    // TEMPORARY (slow_frame_probe): everything above this line is the per-frame setup.
    g_slow_frame.us_setup = slow_frame_probe::since_us(g_slow_frame.t_frame);
    const auto t_loop_begin = std::chrono::steady_clock::now();

    std::vector<exfil> &temp_exfils = exfil_pool_.build();
    std::vector<transit> &temp_transits = transits_pool_.build();
    std::vector<player> &temp_players = player_pool_.build();
    std::vector<loot_entry> temp_loots;
    std::vector<loot_entry> &temp_quest_items = quest_item_pool_.build();
    std::vector<container_esp_entry> &temp_containers = container_pool_.build();
    std::vector<container_esp_entry> &temp_corpses = corpse_pool_.build();
    std::vector<skeleton_entry> &temp_skeletons = skeleton_pool_.build();
    std::vector<quest_esp::poi_entry> temp_quest_poi;
    std::vector<grenade_entry> &temp_grenades = grenade_pool_.build();
    bool container_store_dirty = false;
    bool corpse_store_dirty = false;
    bool quest_poi_dirty = false;

    const bool radar_exfils_on = minimap_module_self && minimap_module_self->radar->get_value() &&
                                 minimap_module_self->radar_exfils->get_value();
    const bool big_map_on = map_module_self && map_module_self->big_map->get_value();
    const bool big_map_extracts_on = big_map_on && map_module_self->big_map_extracts->get_value();
    const bool big_map_transits_on = big_map_on && map_module_self->big_map_transits->get_value();
    const bool need_exfils = extracts->get_value() || radar_exfils_on || big_map_extracts_on;

    // ONE CLOCK FOR THE THREE SLOW LAYERS, read once so they cannot disagree by a
    // millisecond about which frame it is.
    const ULONGLONG now_layers = GetTickCount64();

    // SET/STATE SPLIT. An extract's position, name, kind and requirements are fixed
    // for the raid; what moves is its phase, its eligibility and its countdown, and
    // those move on the scale of seconds. Rebuilding the whole layer per frame paid
    // for a FindObjectOfType (the raid clock), a refresh_exfil_eligibility pass and a
    // label-parts rebuild per point, 60 times a second. When the scan is skipped the
    // previous snapshot is held (see the publish block), so a disabled layer keeps
    // its data instead of being replaced by an empty vector every frame.
    const bool exfil_state_due =
        need_exfils && (exfil_state_ms_ == 0 || now_layers - exfil_state_ms_ >= kExfilStateIntervalMs ||
                        eft_api::exfil_status_store::version() != exfil_status_seen_version_);
    bool exfil_scanned = false;

    if (exfil_state_due)
    {
        exfil_state_ms_ = now_layers;
        exfil_status_seen_version_ = eft_api::exfil_status_store::version();
        exfil_scanned = true;
        Il2CppObjectInstance exfiltration_controller(
            game_world_instance.get_field<Il2CppObject *>("<ExfiltrationController>k__BackingField"));

        // RAW ExfiltrationPoints array, not EligiblePoints(profile): the game's
        // filter hides requirement-gated/hidden points the user wants listed.
        // Hidden item-gated extracts are labelled via their TransferItemRequirement.
        Il2CppArray *exfils = nullptr;
        {
            Il2CppObject *controller_obj = exfiltration_controller.get_instance();
            if (eft_api::is_il2cpp_object_likely_valid(controller_obj))
            {
                // resolve_field_trusted, not resolve_field: the controller instance has
                // just been liveness-validated. The trusted variant still observes
                // `initialized` and never forces Class::Init (so it cannot drive the
                // 0x5D9121 freed-parent fault), but it is NOT memoised -- this slow clock
                // re-reads the field VALUE every pass anyway.
                if (const FieldInfo *pts_field =
                        il2utils::resolve_field_trusted(controller_obj->klass, "<ExfiltrationPoints>k__BackingField"))
                {
                    exfils = *reinterpret_cast<Il2CppArray **>(reinterpret_cast<uintptr_t>(controller_obj) +
                                                               pts_field->offset);
                }
            }
        }

        // Secret (hidden) exfils live in a SEPARATE controller array —
        // <SecretExfiltrationPoints>k__BackingField — never in EligiblePoints
        // or ExfiltrationPoints. Merge them: same status/requirement handling,
        // so item-gated secret extracts read "Available: need Item X".
        Il2CppArray *secret_exfils = nullptr;
        if (eft_api::is_il2cpp_object_likely_valid(exfiltration_controller.get_instance()))
        {
            if (const FieldInfo *sf = il2utils::resolve_field_trusted(exfiltration_controller.get_instance()->klass,
                                                                      "<SecretExfiltrationPoints>k__BackingField"))
            {
                secret_exfils = *reinterpret_cast<Il2CppArray **>(
                    reinterpret_cast<uintptr_t>(exfiltration_controller.get_instance()) + sf->offset);
            }
        }

        const size_t total_exfils = (exfils ? exfils->max_length : 0) + (secret_exfils ? secret_exfils->max_length : 0);

        // ONE LINE PER RAID when the trusted reads above still found nothing. The
        // controller instance was validated, so this splits the two remaining causes
        // the "exfil requirements:" line (only reached when total_exfils > 0) cannot:
        // klass_init=false => the observe-only gate WAS the false negative this fix
        // targets; klass_init=true + zero lengths => the arrays are genuinely empty.
        if (total_exfils == 0)
        {
            Il2CppObject *const empty_controller = exfiltration_controller.get_instance();
            const bool empty_live = eft_api::is_il2cpp_object_likely_valid(empty_controller);
            const bool empty_klass_init = empty_live && il2cpp::il2cpp_class_initialized(empty_controller->klass);
            const long long empty_raid_ms = eft_api::exfil_raid_started_ms().load(std::memory_order_relaxed);
            static long long s_empty_raid_ms = -1;
            static Il2CppObject *s_empty_controller = nullptr;
            if (s_empty_raid_ms != empty_raid_ms || s_empty_controller != empty_controller)
            {
                s_empty_raid_ms = empty_raid_ms;
                s_empty_controller = empty_controller;
                logger::info(std::format("exfil: scan found no points -- controller=0x{:x} live={} klass_init={} "
                                         "exfils_len={} secret_len={}",
                                         reinterpret_cast<uintptr_t>(empty_controller), empty_live, empty_klass_init,
                                         exfils ? static_cast<long long>(exfils->max_length) : -1LL,
                                         secret_exfils ? static_cast<long long>(secret_exfils->max_length) : -1LL));
            }
        }

        if (total_exfils > 0)
        {
            temp_exfils.reserve(total_exfils);
            // ONCE per frame here, ABOVE the loop -- both EligiblePoints(Profile) and
            // SecretEligiblePoints() build a filtered array, so calling either per exfil would
            // be quadratic in the number of extracts for no benefit. Previously this sat
            // inside the two-iteration loop below while a comment claimed it did not.
            //
            // `main_player_` supplies the Profile that `EligiblePoints` requires; without it
            // the regular list is not taken and eligibility stays `unknown`, so the labels
            // fall back to the status byte rather than reporting everything "Blocked".
            eft_api::refresh_exfil_eligibility(exfiltration_controller.get_instance(), main_player_.load(std::memory_order_acquire));

            // Raid clock once per scan, above the loops for the same reason the refresh is:
            // every timer-gated point in both arrays is measured against one reading, so two
            // points opening at the same StartTime cannot disagree by a frame.
            //
            // GAME THREAD, which is what makes this legal at all -- the clock resolves through
            // UnityEngine.Object.FindObjectOfType, documented main-thread-only (2026-09-28).
            const eft_api::exfil_raid_clock raid_clock = eft_api::exfil_raid_clock_now();

            // TA_DEBUG_EXFIL: opt-in, once per world, one line per point (plus a snapshot
            // header). The flag is read once and cached (GetEnvironmentVariableA is a
            // syscall); the fire latch is keyed on the same (raid-start-ms, controller) pair
            // the other once-per-raid exfil logs use, so it fires exactly once per world.
            const bool debug_exfil_on = exfil_debug_enabled();
            bool debug_exfil_fire = false;
            if (debug_exfil_on)
            {
                const eft_api::exfil_eligibility_snapshot &dbg_snap =
                    eft_api::exfil_eligibility_cache();
                // Spend the once-per-world shot only once the snapshot is meaningful:
                // have_regular needs a resolved Profile (the player has spawned), and before
                // that every membership read is "not in the (not-yet-taken) list".
                if (dbg_snap.valid && dbg_snap.have_regular)
                {
                    Il2CppObject *const dbg_controller = exfiltration_controller.get_instance();
                    const long long dbg_raid_ms =
                        eft_api::exfil_raid_started_ms().load(std::memory_order_relaxed);
                    static long long s_dbg_raid_ms = -2;
                    static Il2CppObject *s_dbg_controller = nullptr;
                    if (s_dbg_raid_ms != dbg_raid_ms || s_dbg_controller != dbg_controller)
                    {
                        s_dbg_raid_ms = dbg_raid_ms;
                        s_dbg_controller = dbg_controller;
                        debug_exfil_fire = true;
                        logger::info(std::format(
                            "exfil debug: snapshot valid={} have_regular={} have_secret={} "
                            "entry_point='{}' eligible={} secret_eligible={}",
                            dbg_snap.valid, dbg_snap.have_regular, dbg_snap.have_secret,
                            dbg_snap.entry_point_lower, dbg_snap.eligible.size(),
                            dbg_snap.secret_eligible.size()));
                    }
                }
            }

            for (size_t array_i = 0; array_i < 2; ++array_i)
            {
                Il2CppArray *arr = array_i == 0 ? exfils : secret_exfils;
                if (!arr)
                    continue;
                const auto exfil_elems = eft_api::il2cpp_array_range<Il2CppObject *>(arr);
                for (size_t i = 0; i < arr->max_length; ++i)
                {
                    Il2CppObject *exfil = exfil_elems[i];
                    if (!exfil)
                        continue;
                    // Feeds the staleness watchdog in refresh_exfil_eligibility: the
                    // eligible-list snapshot is frozen after 3 passes per raid, and
                    // event maps that rebuild the exits mid-raid would otherwise
                    // leave it pointing at dead objects (the "Active Extracts Only
                    // hides everything" report). See the watchdog for the rule.
                    eft_api::note_live_exfil_point(exfil);
                    Il2CppObjectInstance exfiltration_point(exfil);

                    // Status is a BYTE (ISIL: movzx eax,byte ptr [rcx+58h]) and, more
                    // importantly, status is not eligibility. `EligiblePoints()` is the game's
                    // own answer to "may this player leave by it right now"; see
                    // eft_api::exfil_eligibility_of for the full reasoning. One refresh here,
                    // because this is the only per-frame site that already holds the controller.
                    const int status = eft_api::get_exfil_status(exfil);
                    // ONE pass over the point for everything the label needs: name, kind,
                    // required item with amount, and both time gates. The raid clock is
                    // threaded in so the TimerRequirement countdown and the Armored train's
                    // TravelState schedule are resolved against ONE reading per scan, and so
                    // the two surfaces that draw them cannot disagree by a frame.
                    const eft_api::exfil_label_parts parts =
                        eft_api::try_get_exfil_label_parts(exfil, raid_clock);

                    const eft_api::exfil_eligibility eligibility = eft_api::exfil_eligibility_of(exfil);
                    if (debug_exfil_fire)
                        exfil_debug_dump_line(exfil, parts, status, eligibility);
                    Il2CppObject *game_object = unity::component_get_game_object(exfiltration_point.get_instance());
                    Il2CppObject *tranform = unity::gameobject_get_transform(game_object);

                    teleport_area::area zone{};
                    teleport_area::capture_trigger_area(game_object, zone);
                    temp_exfils.push_back({parts, status, eligibility,
                                           unity::transform_get_pos(tranform), zone});
                }
            }

            // ONE LINE PER RAID, so a log can answer "were there time-gated exits, and did the
            // clock work" without a per-frame trace. Two separate keys because the two states
            // are not mutually exclusive in time: the clock may resolve on a later frame than
            // the first one that had an exfil array, and the warning must not suppress the
            // measurement that follows it.
            {
                Il2CppObject *const controller_obj = exfiltration_controller.get_instance();
                const long long raid_ms_now =
                    eft_api::exfil_raid_started_ms().load(std::memory_order_relaxed);

                static long long s_clock_warn_raid_ms = -2;
                static Il2CppObject *s_clock_warn_controller = nullptr;
                static long long s_clock_info_raid_ms = -2;
                static Il2CppObject *s_clock_info_controller = nullptr;

                if (!raid_clock.valid())
                {
                    if (s_clock_warn_raid_ms != raid_ms_now || s_clock_warn_controller != controller_obj)
                    {
                        s_clock_warn_raid_ms = raid_ms_now;
                        s_clock_warn_controller = controller_obj;
                        logger::warn("exfil: raid clock still unavailable on this scan -- "
                                     "time-gated extracts are published with open_in_s=-1 and "
                                     "draw as \"Timer-gated\"");
                    }
                }
                else if (s_clock_info_raid_ms != raid_ms_now || s_clock_info_controller != controller_obj)
                {
                    s_clock_info_raid_ms = raid_ms_now;
                    s_clock_info_controller = controller_obj;

                    int timer_gated_count = 0;
                    int beyond_raid_count = 0;
                    std::string notes;
                    for (const exfil &e : temp_exfils)
                    {
                        const eft_api::exfil_label_parts &p = e.parts;
                        if (p.timer_gated)
                        {
                            ++timer_gated_count;
                            if (p.open_in_s > 0)
                            {
                                if (p.opens_after_raid) ++beyond_raid_count;
                                if (!notes.empty()) notes += ", ";
                                notes += std::format("{} in {}s", p.name, p.open_in_s);
                            }
                            else if (p.open_in_s < 0)
                            {
                                if (!notes.empty()) notes += ", ";
                                notes += std::format("{} (clock missing)", p.name);
                            }
                        }
                        if (p.train_gated)
                        {
                            if (!notes.empty()) notes += ", ";
                            notes += std::format("{} train state={} {} in {}s", p.name, p.train_state,
                                                 p.train_departs ? "departs" : "arrives", p.train_in_s);
                            if (p.train_after_raid) ++beyond_raid_count;
                        }
                    }
                    logger::info(std::format(
                        "exfil: raid clock {:.0f}s elapsed, {:.0f}s left; {} of {} points "
                        "time-gated{}, {} beyond the raid end",
                        raid_clock.past_s, raid_clock.left_s, timer_gated_count, temp_exfils.size(),
                        notes.empty() ? std::string{} : (": " + notes), beyond_raid_count));

                    // The requirement kinds behind every point, once per raid. A point that
                    // reads "not available" is otherwise indistinguishable from one whose
                    // gate this build cannot name -- the paid car extract is exactly that
                    // case, and this line is how the next report gets answered from a log
                    // instead of a guess.
                    std::string listing;
                    for (const exfil &e : temp_exfils)
                    {
                        if (!listing.empty()) listing += " | ";
                        listing += std::format("'{}' status={} elig={} [{}]", e.parts.name, e.status,
                                               static_cast<int>(e.eligibility),
                                               e.parts.requirement_kinds.empty()
                                                   ? std::string("no requirements")
                                                   : e.parts.requirement_kinds);
                    }
                    logger::info("exfil requirements: " + listing);
                }
            }
        }
    }

    // Switches (EFT.Interactive.Switch): scene objects whose DoorState controls
    // whether a map exit is usable. Scanned once per location (the 2 s rescan
    // was the 100-150 ms spike source), retried on a backoff timer only while
    // the scan has found nothing at all -- the scene may still be streaming.
    std::vector<switch_entry> temp_switches;
    const bool radar_switches_on = minimap_module_self && minimap_module_self->radar->get_value() &&
                                   minimap_module_self->radar_switches->get_value();
    const bool big_map_switches_on = big_map_on && map_module_self->big_map_switches->get_value();
    const bool need_switches = switches->get_value() || radar_switches_on || big_map_switches_on;
    if (need_switches)
    {
        const ULONGLONG now = GetTickCount64();
        // Outside a raid there are no exfils, so a scan can only find switches
        // that mean nothing -- and a hideout or menu session can sit still for
        // hours, where the retry ladder would otherwise fire every
        // kSwitchRetryCapMs forever. The scheduler state is left untouched, so
        // entering a raid still sees `location_flipped` or `!scanned_once`.
        const bool switch_in_raid = game_state::is_in_raid.load(std::memory_order_relaxed);
        const bool switch_location_flipped = current_location_id != last_switch_location_id_;
        // A retry is an EMPTY re-scan of a location that has already been scanned. The first
        // scan of a location is not one, and neither is the first after a location flip: a
        // stale interval from the previous map must not make either of those wait a stretched
        // interval or count against kSwitchEmptyScanRetries.
        const bool switch_retry_empty =
            switch_scanned_once_ && !switch_location_flipped && !switch_scan_found_any_ &&
            (now - switch_last_scan_ms_) > switch_retry_interval_ms_;
        const bool switch_retry_budget = switch_empty_scans_ < kSwitchEmptyScanRetries;
        bool switch_scanned = false;
        if (switch_in_raid && (switch_location_flipped || !switch_scanned_once_ ||
                               (switch_retry_empty && switch_retry_budget)))
        {
            TA_ZONE_N("esp_scan::switch_scan");
            switch_scanned = true;
            switch_last_scan_ms_ = now;
            switch_scanned_once_ = true;
            last_switch_location_id_ = current_location_id;
            // A new location gets its own streaming retries: found_any from the
            // previous map must not suppress them, nor may its stretched interval
            // or its spent retry budget carry over.
            if (switch_location_flipped)
            {
                switch_scan_found_any_ = false;
                switch_empty_scans_ = 0;
                switch_retry_interval_ms_ = kSwitchRetryBaseMs;
            }
            switch_objects_.clear();
            if (Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll"))
            {
                if (Il2CppObject* switch_type =
                        il2utils::get_system_type(image, "EFT.Interactive", "Switch"))
                {
                    {
                        // Shared walk (module/scene_search.h). The outer gate above already makes
                        // this scan coarse -- once per location plus the bounded empty-retry ladder
                        // -- so it asks with max_age_ms 0 ("search now"): every retry must re-walk
                        // the scene rather than reuse a cache that came up empty while the map was
                        // still streaming. The epoch check still ties the entry to the world, and
                        // any other consumer of (Switch, include_inactive) shares this one walk.
                        const scene_search::view view = scene_search::find_objects(switch_type, true, now, 0);
                        const size_t count = view.objects.size();
                        switch_objects_.reserve(count);
                        size_t dropped = 0;
                        for (size_t i = 0; i < count; ++i)
                        {
                            Il2CppObject* sw = view.objects[i];
                            if (!sw) continue;
                            if (!eft_api::is_live_object(sw)) {
                                static bool logged = false;
                                if (!logged) {
                                    logged = true;
                                    logger::info("liveness: switch scan skipped a dead Switch element");
                                }
                                continue;
                            }
                            // The game's own GetAvailableActions(owner, Switch)
                            // refuses switches whose Operatable flag is clear --
                            // they offer no interaction, so the ESP has nothing
                            // actionable to say about them either.
                            if (!Il2CppObjectInstance(sw).get_field<bool>("Operatable"))
                            {
                                ++dropped;
                                continue;
                            }
                            switch_objects_.push_back(sw);
                        }
                        if (count > 0)
                        {
                            switch_scan_found_any_ = true;
                            logger::info(std::format("esp: switch scan found {} switch(es), kept {} interactable, "
                                                     "dropped {} non-operatable",
                                                     count, switch_objects_.size(), dropped));
                        }
                        else
                        {
                            // A ZERO-RESULT SCAN STILL REPUBLISHES the snapshot below, and that
                            // replacement used to leave no trace at all -- which is why the
                            // 2026-11-05 crash could not be placed against a publish. One line
                            // per scan is cheap: scans happen once per location, and the empty
                            // retries are bounded.
                            logger::info(std::format(
                                "esp: switch scan found nothing on '{}' -- publishing an empty snapshot",
                                current_location_id));
                        }
                    }
                }
            }
            // A hit resets the ladder; an empty RETRY doubles it. The first scan
            // of a location is not a retry, so the first wait stays at the base
            // interval and a scene that streams in late still gets picked up
            // quickly. The retries themselves are bounded (kSwitchEmptyScanRetries):
            // a map with no switches must stop paying a walk at the cap forever.
            if (switch_scan_found_any_)
            {
                switch_retry_interval_ms_ = kSwitchRetryBaseMs;
                switch_empty_scans_ = 0;
            }
            else if (switch_retry_empty)
            {
                ++switch_empty_scans_;
                switch_retry_interval_ms_ = (std::min)(switch_retry_interval_ms_ * 2, kSwitchRetryCapMs);
                if (switch_empty_scans_ >= kSwitchEmptyScanRetries)
                    logger::info(std::format(
                        "esp: switch scan still empty after {} retries on '{}' -- treating the map as "
                        "switchless until the location changes",
                        switch_empty_scans_, current_location_id));
                else
                    logger::debug("esp: switch scan still empty, next retry in {} ms", switch_retry_interval_ms_);
            }
        }

        // THE SET: name and position, resolved with the scan and cached with the
        // pointers. `unity::get_name` is a managed string read per switch per frame;
        // a switch does not get renamed, so reading it once per location is enough.
        const bool switch_set_rebuilt = switch_scanned;
        if (switch_set_rebuilt)
        {
            switch_set_.clear();
            switch_set_.reserve(switch_objects_.size());
            for (Il2CppObject* sw : switch_objects_)
            {
                if (!sw || !sw->klass) continue;
                Il2CppObject* go = unity::component_get_game_object(sw);
                if (!go) continue;
                unity::vector3 pos{};
                if (Il2CppObject* tr = unity::gameobject_get_transform(go))
                    pos = unity::transform_get_pos(tr);
                std::string name = unity::get_name(go);
                if (name.empty()) name = "Switch";
                switch_set_.push_back({sw, std::move(name), pos});
            }
        }

        // THE STATE: `is_on`, on its own clock. Fresh after a scan (the pointers just
        // changed), on a switch_state store edge (the set_DoorState hook saw a
        // toggle), and otherwise once a second as the fallback heal -- a switch
        // marker whose ON/OFF lags further would be lying to the player. Between
        // ticks the snapshot is held.
        const bool switch_state_due =
            switch_state_ms_ == 0 || now - switch_state_ms_ >= kSwitchStateIntervalMs || switch_set_rebuilt ||
            eft_api::switch_state::version() != switch_state_seen_version_;
        if (switch_state_due)
        {
            switch_state_ms_ = now;
            temp_switches.reserve(switch_set_.size());
            for (const switch_set_entry& s : switch_set_)
            {
                // Re-checked per tick, not per scan: the budget above stops the SCAN from
                // repeating, not the object from dying with its scene.
                if (!s.object || !s.object->klass) continue;
                temp_switches.push_back({s.name, s.pos3d, eft_api::try_get_switch_is_on(s.object)});
            }
            // UNDER THE LOCK, like every other publish in this function (the 10336 block).
            // The render thread copies this snapshot at the top of draw_overlay and in
            // switch_snapshot_copy; an unlocked assignment here raced those copies and freed
            // the previous vector under them -- the 2026-11-05 crash.
            std::lock_guard<std::mutex> lock(data_mutex);
            switch_store = publish(std::move(temp_switches));
            switch_state_seen_version_ = eft_api::switch_state::version();
        }
    }

    // Independent of need_exfils: the two layers have separate switches now, so
    // "extracts off, transits on" must still collect the transit points.
    const bool need_transits = transits->get_value() || radar_exfils_on || big_map_transits_on;
    // The transit list has no state at all -- the points are known from raid start
    // and the +60 s rule gates ENABLING them, not spawning them -- so its clock is
    // purely about not paying a per-frame dictionary walk and name lookup.
    const bool transit_set_due =
        need_transits && (transit_set_ms_ == 0 || now_layers - transit_set_ms_ >= kTransitSetIntervalMs);
    bool transit_scanned = false;

    if (transit_set_due)
    {
        transit_set_ms_ = now_layers;
        transit_scanned = true;
        Il2CppObjectInstance transit_controller(
            game_world_instance.get_field<Il2CppObject *>("<TransitController>k__BackingField"));
        // Same trusted resolve as the exfil arrays: the controller instance is liveness-
        // validated below, and the trusted variant observes `initialized` (never forces
        // Class::Init) while skipping the memo table.
        unity::dict<int, Il2CppObject *> *transits_by_id = nullptr;
        if (Il2CppObject *transit_obj = transit_controller.get_instance();
            eft_api::is_il2cpp_object_likely_valid(transit_obj))
        {
            if (const FieldInfo *bid = il2utils::resolve_field_trusted(transit_obj->klass, "pointsById"))
                transits_by_id = *reinterpret_cast<unity::dict<int, Il2CppObject *> **>(
                    reinterpret_cast<uintptr_t>(transit_obj) + bid->offset);
        }

        if (transits_by_id && transits_by_id->m_i_count > 0)
        {
            temp_transits.reserve(transits_by_id->m_i_count);
            for (int i = 0; i < transits_by_id->m_i_count; ++i)
            {
                Il2CppObject *point = transits_by_id->get_value_by_index(i);
                if (!eft_api::is_il2cpp_object_likely_valid(point))
                    continue;

                // Same shape as TeleportModule::collect_transits: a point with no
                // GameObject or transform is skipped rather than dereferenced, and
                // an unnamed one still gets a row. The old version called
                // transform_get_pos() on whatever gameobject_get_transform returned,
                // which is null for a point whose scene object is not streamed yet.
                Il2CppObject *go = unity::component_get_game_object(point);
                Il2CppObject *transform = go ? unity::gameobject_get_transform(go) : nullptr;
                if (!transform)
                    continue;

                std::string name = eft_api::try_get_transit_display_name(point);
                if (name.empty())
                    name = "Transit " + std::to_string(i + 1);
                teleport_area::area zone{};
                teleport_area::capture_trigger_area(go, zone);
                temp_transits.push_back(
                    {std::move(name), unity::transform_get_pos(transform), zone});
            }
        }
    }

    // The BIG MAP is in this list for the same reason the radar is: it draws the
    // same player snapshot, and "the map shows no players" must not depend on an
    // ESP toggle the map's card does not even show.
    //
    // Gated on has_local_player: this is the player-label layer, and it both needs a
    // viewer origin (my_pos) and dereferences GameWorld.AllAlivePlayersList, which is
    // only safe once the local player exists. Without a player the enemy-label layer
    // is skipped and the world-object layers below still publish.
    const bool need_players = has_local_player && (players->get_value() || npc->get_value() || minimap_module_self->radar->get_value() ||
                              skeleton->get_value() || player_box->get_value() || player_health->get_value() ||
                              big_map_on);

    if (need_players)
    {
        // The per-frame source is now eft_api::alive_players -- the event-driven
        // store the RegisterPlayer/UnregisterPlayer hooks maintain. `maybe_heal`
        // re-reads GameWorld.AllAlivePlayersList on a 5 s cadence (not per frame)
        // and reconciles membership; the walk below is one weak-link get per player.
        eft_api::alive_players::maybe_heal(game_world_instance.get_instance(), now_layers);

        temp_players.reserve(eft_api::alive_players::live_count());
        // PLAYER-SCAN RATE. The identity/label/health work below is re-run at this
        // interval; the body/head POSITION stays on the frame clock so boxes track
        // smoothly. Base 250 ms matches the loot scan's cadence at rate 1.0.
        const ULONGLONG player_scan_interval =
            eft_api::esp_scaled_interval_ms(kPlayerScanBaseMs, game_state::esp_player_update_rate);
        eft_api::alive_players::for_each_live([&](Il2CppObject *player_object) {
            if (!player_object)
                return;
                Il2CppObjectInstance player_instance(player_object);

                // Do not use a nickname to identify the local player:
                // AI can share a generated name and new spawns may have an
                // empty name briefly, which used to hide them from ESP.
                if (player_object == main_player_.load(std::memory_order_acquire))
                    return;

                Il2CppObject *player_game_object = unity::component_get_game_object(player_instance.get_instance());
                if (!player_game_object)
                    return;
                Il2CppObject *player_transform = unity::gameobject_get_transform(player_game_object);
                if (!player_transform)
                    return;

                // PER-FRAME POSITION READ, kept off the throttle so the box tracks the
                // player smoothly. The expensive identity/label/health work below is gated
                // on the player-scan interval instead.
                const unity::vector3 player_pos = unity::transform_get_pos(player_transform);
                if (!is_valid_pos_counted(player_pos))
                    return;
                const float distance = my_pos.distance(player_pos);

                // TEMPORARY (slow_frame_probe): the per-player identity/label/health work
                // below is the largest unzoned block on this path and is what the 447 ms
                // self-time outlier most plausibly is.
                const auto t_row = std::chrono::steady_clock::now();

                const uintptr_t player_key = reinterpret_cast<uintptr_t>(player_object);
                player_identity_cache &ident = player_identity_[player_key];
                const bool identity_due =
                    !ident.valid || (now_layers - ident.last_ms >= player_scan_interval);

                if (identity_due)
                {
                    ident.last_ms = now_layers;

                    Il2CppObject *profile_ptr = profile_of(player_instance.get_instance());
                    if (!profile_ptr)
                    {
                        // No profile yet (a fresh spawn). Leave `valid` false so the next
                        // frame retries, matching the old every-frame profile read.
                        ident.valid = false;
                        ident.dead = false;
                        return;
                    }
                    Il2CppObjectInstance profile_instance(profile_ptr);

                    // THE LIST LIES FOR THE MACHINE-GUN SCAV. AllAlivePlayersList keeps
                    // a bot that was killed while manning a stationary weapon, so the
                    // killed Scav's box, name and prompt persisted on screen (measured
                    // 2026-11). Skip a body whose own HealthController.IsAlive says
                    // dead; the check fails open -- an unreadable controller keeps the
                    // entry, so a resolve failure cannot hide live players. Cached so the
                    // health re-check is throttled with the rest of the identity work.
                    ident.dead = eft_api::is_player_provably_dead(player_object);
                    if (ident.dead)
                    {
                        ident.valid = true;
                        return;
                    }

                    const bool is_pmc = eft_api::try_detect_is_pmc(player_object);
                    const int profile_side = eft_api::get_profile_side(profile_ptr);
                    const bool minimap_bot_names = minimap_module_self && minimap_module_self->radar->get_value() &&
                                                   minimap_module_self->radar_minimap_bot_names->get_value();
                    // The nickname is read ONLY when the label will actually show it.
                    // A bot whose names are off (and the minimap's too) paid a managed
                    // get_Nickname call plus a UTF-16 -> wstring conversion every frame
                    // for a string the label then discarded. A PMC's name is always
                    // shown, and `pmc_label` in build_player_label implies `is_pmc`, so
                    // gating on `is_pmc` covers every branch that reads it.
                    //
                    // Swept to the checked accessor 2026-10-14 -- the last of the
                    // audit's 96. A null Nickname resolve used to be a call to
                    // address 0x0 on the ESP's own draw path; the fail-closed value
                    // is an empty string, which build_player_label already tolerates.
                    const bool show_this_name =
                        show_bot_names->get_value() || minimap_bot_names || is_pmc;
                    const std::wstring nickname_wide = show_this_name
                        ? il2utils::conv_wstring(profile_instance.call_or<Il2CppString*>(
                            "get_Nickname", 0, nullptr))
                        : std::wstring{};
                    ident.label = eft_api::build_player_label(
                        is_pmc, nickname_wide, static_cast<int>(distance), show_bot_names->get_value() || minimap_bot_names,
                        profile_ptr, player_object, profile_side);

                    // The weapon the player is holding, drawn under the box.
                    //
                    // Resolved ONCE per player per refresh, and only for the players
                    // this card actually draws: two managed calls and a locale
                    // lookup is not free at ten players a frame, and a player past
                    // the distance slider is not on the screen to have a weapon
                    // under their name.
                    //
                    // NAMED by resolve_localized_item_name, not by the template's
                    // own ShortName field: that field holds the design name for
                    // these items ("weapon_izhmash_saiga_9_9x19"), which is what
                    // the label used to print. The resolver goes through the
                    // locale table and falls back to the field only when the table
                    // has nothing.
                    ident.weapon_utf8.clear();
                    if (show_player_weapon->get_value() && distance <= player_distance->get_value())
                    {
                        if (Il2CppObject *weapon_item = eft_api::try_get_equipped_weapon_item(player_object))
                        {
                            ident.weapon_utf8 = resolve_localized_item_name(weapon_item);
                            if (ident.weapon_utf8 == "item_mod")
                                ident.weapon_utf8.clear();
                        }
                    }

                    eft_api::health_value health{};
                    bool is_alive = true;
                    if (player_health->get_value() && distance <= box_distance->get_value())
                        eft_api::try_get_player_health(player_object, health, is_alive);
                    ident.health_current = health.current;
                    ident.health_max = health.maximum;
                    ident.is_alive = is_alive;

                    ident.valid = true;
                }

                if (!ident.valid || ident.dead)
                    return;

                unity::vector3 head_pos = player_pos;
                eft_api::try_get_head_position(player_object, head_pos);
                // The second position on this path, and a DIFFERENT failure: player_pos is
                // the box's floor, head_pos is its ceiling and the label's anchor. A garbage
                // head read therefore moves the name and the top of the box while the floor
                // stays put, which is a repair rather than a drop -- fall back to the body
                // so the label keeps its owner. Counted separately from a dropped entry
                // because the two say different things: "this entity had no position" and
                // "this entity's position was fine but its head was not".
                if (!is_valid_pos(head_pos))
                {
                    const unsigned long long n =
                        g_esp_head_rejected.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (n <= 3 || (n % 256) == 0)
                        logger::warn(std::format("esp: head position was not a place in this raid "
                                                 "({}, {}, {}); anchoring the label and box top to the "
                                                 "body instead -- total #{} (first 3, then every 256)",
                                                 head_pos.x, head_pos.y, head_pos.z, n));
                    head_pos = player_pos;
                }

                // The health as a percentage, for the label block's second line.
                //
                // It is unknown exactly when the health bar is not drawn -- the
                // same gate, the same read -- so the number and the bar can
                // never disagree about whether this player has a health reading.
                float hp_pct = -1.f;
                if (ident.health_max > 0.01f)
                    hp_pct = (std::max)(0.f, (std::min)(1.f, ident.health_current / ident.health_max)) * 100.f;

                // THE VIEW-CONE DECISION, made ONCE per player per frame and carried on the
                // entry (player::in_view_cone). Its consumers -- the skeleton build gate
                // below, the box-visibility work, and the two ESP draw loops in
                // draw_overlay -- read that flag instead of recomputing the angle, so they
                // cannot disagree. The flag is NOT applied to the published store: the
                // radar and the big map read that, and neither is the camera's view.
                bool in_cone = true;
                if (cone_active)
                {
                    const float dx = player_pos.x - cone_origin.x;
                    const float dz = player_pos.z - cone_origin.z;
                    const float horiz = std::sqrt(dx * dx + dz * dz);
                    // horiz ~0 means directly above or below: the horizontal angle is
                    // undefined, and a cull that cannot prove "off-screen" must not fire.
                    if (horiz > 0.01f)
                    {
                        const auto key = reinterpret_cast<uintptr_t>(player_object);
                        if (((fwd_x * dx + fwd_z * dz) / horiz) >= cone_cos)
                        {
                            in_cone = true;
                            // Back inside, so the grace is spent: DROP the entry rather than
                            // storing a zero. Most players are inside the cone most of the
                            // time, so this is the path that must not allocate -- an
                            // unconditional cone_memo_[key] here (the first version) inserts
                            // an entry for every player entity every tick and never releases
                            // one, which grows for the whole raid for no benefit.
                            if (auto it = cone_memo_.find(key); it != cone_memo_.end())
                                cone_memo_.erase(it);
                        }
                        else
                        {
                            // Outside: this is the only path that creates state. The entity
                            // stays in the map while it remains outside -- including after its
                            // grace is exhausted -- which is what makes cone_prune_stale()
                            // below necessary rather than optional.
                            auto &memo = cone_memo_[key];
                            memo.seen = cone_tick;
                            if (memo.outside_frames < kConeGraceFrames)
                            {
                                // Inside the grace window: keep processing a target that has
                                // only just left the cone, so a quick flick cannot make it
                                // vanish.
                                in_cone = true;
                                ++memo.outside_frames;
                            }
                            else
                            {
                                in_cone = false;
                            }
                        }
                    }
                }

                esp_bones::bone_points shared_bones;
                bool shared_bones_built = false;
                auto ensure_shared_bones = [&]() -> const esp_bones::bone_points & {
                    if (!shared_bones_built) {
                        esp_bones::collect_skeleton_bones(player_object, shared_bones);
                        shared_bones_built = true;
                    }
                    return shared_bones;
                };

                // Captured BEFORE the skeleton build, which now happens above the row: `us_row`
                // must keep meaning "row work", or the skeleton time would be double-counted.
                const long long row_us = slow_frame_probe::since_us(t_row);

                // SKELETON FIRST, because its ray batch already answers the box tint's
                // question ("is ANY part of this player visible"). Building it ahead of the
                // row is what lets one batch serve both consumers, instead of
                // is_player_any_part_visible raycasting the same bones a second time.
                skeleton_entry skel{};
                bool have_skel = false;
                if (skeleton->get_value() && distance <= skeleton_distance->get_value())
                {
                    if (in_cone)
                    {
                        ++skeleton_vis::g_vis_cone_built();
                        // TEMPORARY (slow_frame_probe)
                        const auto t_skel = std::chrono::steady_clock::now();
                        skel = collect_skeleton(player_object, ident.label.kind, distance,
                                                skeleton_vis_enabled && has_vis_origin, vis_origin, main_player_.load(std::memory_order_acquire),
                                                vis_check_max_dist,
                                                &ensure_shared_bones());
                        g_slow_frame.us_skel += slow_frame_probe::since_us(t_skel);
                        have_skel = !skel.bones.empty();
                    }
                    else
                    {
                        ++skeleton_vis::g_vis_cone_culled();
                    }
                }

                // `in_cone` FIRST: a cone-culled player's row is erased before publish
                // (the store-side filter reads the same flag), so its tint is computed and
                // then thrown away. The trace showed 50-65% of players off-cone on a
                // typical frame, which made this the largest avoidable slice of the box
                // pass. It is also the same flag the skeleton build above already obeys,
                // so the two consumers cannot disagree about who is worth processing.
                bool any_part_visible = true;
                if (in_cone && box_vis_enabled && has_vis_origin && distance <= box_distance->get_value())
                {
                    if (have_skel && skel.any_part_visible_known)
                    {
                        // Same origin, same shooter, same points: this IS the answer the
                        // standalone pass would have produced, already paid for.
                        any_part_visible = skel.any_part_visible;
                    }
                    else
                    {
                        // TEMPORARY (slow_frame_probe): timed apart from the row because it is
                        // the one part of the row that calls into the visibility raycaster.
                        const auto t_box = std::chrono::steady_clock::now();
                        any_part_visible = is_player_any_part_visible(vis_origin, player_object, main_player_.load(std::memory_order_acquire),
                                                                      &ensure_shared_bones());
                        g_slow_frame.us_box += slow_frame_probe::since_us(t_box);
                    }
                }

                g_slow_frame.add_row(row_us);

                temp_players.push_back({ident.label.prefix_utf8, ident.label.name_utf8, ident.label.text_utf8,
                                        ident.label.role_utf8, ident.label.dist_utf8, ident.label.nickname_utf8,
                                        hp_pct, ident.weapon_utf8, ident.label.show_name_line, ident.label.kind, player_pos,
                                        head_pos, distance, ident.health_current, ident.health_max, ident.is_alive,
                                        any_part_visible, in_cone});

                ++g_slow_frame.players;

                if (have_skel)
                    temp_skeletons.push_back(std::move(skel));
        });
    }

    // TEMPORARY (slow_frame_probe): the enumeration is done; everything after here is
    // the post-loop scan block, which has no zones on it either.
    g_slow_frame.us_loop = slow_frame_probe::since_us(t_loop_begin);

    // TEMPORARY (slow_frame_probe): t_misc brackets the small unzoned scans below, which
    // are candidates for the tail remainder that quest_poi_scan and
    // loot_and_container_scan did not explain. One bucket for all three because they are
    // individually cheap and separately uninteresting -- if this is not the answer, the
    // publish() group is.
    const auto t_misc = std::chrono::steady_clock::now();
    if (grenade_esp->get_value())
        scan_grenade_esp(game_world_instance, my_pos, temp_grenades);

    std::vector<tripwire_entry> &temp_tripwires = tripwire_pool_.build();
    if (tripwire_esp->get_value())
        scan_tripwire_esp(game_world_instance, my_pos, temp_tripwires);

    // Keycard/code panels: FindObjectsOfType once when enabled (no periodic rescan).
    // Passcode codes may arrive late — cheap label refresh only (no FOT).
    std::vector<keypanel_entry> &temp_keypanels = keypanel_pool_.build();
    bool keypanel_dirty = false;
    {
        TA_ZONE_N("esp_scan::keypanel_scan");
        if (keypanel_esp->get_value())
        {
            // Re-scan when the raid location changes. keypanel_scanned_once_ is no
            // longer reset by clear_runtime_cache() (game-world pointer instability
            // between frames made reset_raid_context() fire every frame, re-running
            // FindObjectsOfType and killing FPS while keypad ESP was on).
            if (!keypanel_scanned_once_ || current_location_id != last_keypanel_location_id_)
            {
                scan_keypanel_esp(game_world_instance, temp_keypanels);
                keypanel_scanned_once_ = true;
                last_keypanel_location_id_ = current_location_id;
                keypanel_dirty = true;
            }
            else
            {
                // Update Code labels from controller without re-scanning the scene.
                //
                // The lock is taken HERE and spans the whole call, because
                // refresh_passcode_labels reads and republishes keypanel_store and
                // no longer locks it itself. It used to lock internally as well,
                // which with this outer lock was a recursive acquisition of a
                // non-recursive std::mutex -- the crash of 2026-10-01 09:01, which
                // the probe reported as std::system_error thrown from this path.
                const ULONGLONG now_kp = GetTickCount64();
                if (now_kp - keypanel_label_refresh_ms_ >= 500)
                {
                    keypanel_label_refresh_ms_ = now_kp;
                    std::lock_guard<std::mutex> lock(data_mutex);
                    refresh_passcode_labels(game_world_instance);
                }
            }
        }
        else if (keypanel_scanned_once_ || !keypanel_store->empty())
        {
            temp_keypanels.clear();
            keypanel_scanned_once_ = false;
            last_keypanel_location_id_.clear();
            keypanel_dirty = true;
        }
    } // esp_scan::keypanel_scan
    // TEMPORARY (slow_frame_probe): closes the grenade/tripwire/keypanel bucket.
    g_slow_frame.us_misc += slow_frame_probe::since_us(t_misc);

    // ESP scan pacing (Configs → game_state). Manual mode freezes list rebuild until refresh.
    const ULONGLONG now_esp = GetTickCount64();
    const bool manual_esp = game_state::esp_manual_refresh_mode;
    const bool force_esp_refresh = game_state::esp_manual_refresh_request;
    if (force_esp_refresh)
        game_state::esp_manual_refresh_request = false;
    bool loot_scanned = false;
    bool quest_items_scanned = false;
    bool containers_scanned = false;

    // Dedicated quest-item list (HashSet<LootItem> QuestItemsList) — own toggle, not loot ESP.
    const ULONGLONG quest_items_interval = eft_api::esp_scaled_interval_ms(500, game_state::esp_loot_update_rate);
    const bool do_quest_items = quest_items->get_value() && (!manual_esp || force_esp_refresh) &&
                                (force_esp_refresh || quest_items_last_scan_ms_ == 0 ||
                                 now_esp - quest_items_last_scan_ms_ >= quest_items_interval);
    if (do_quest_items)
    {
        // Zoned with the rest of the unzoned post-loop blocks. The phase probe has left a
        // stable 209-214 us-per-ms remainder unattributed across three sessions, and the
        // candidates are exactly the blocks in this half of the function that carry no
        // zone: this one, the publish() group, scan_bot_corpses_for_minimap, and the
        // grenade/tripwire/keypanel scans. Naming them is cheaper than another guess.
        TA_ZONE_N("esp_scan::quest_items_scan");
        quest_items_last_scan_ms_ = now_esp;
        quest_items_scanned = true;
        static auto *qi_assembly = il2utils::resolve_image("Assembly-CSharp.dll");
        auto *qi_loc_class =
            qi_assembly ? il2utils::resolve_class(qi_assembly, "EFT", "LocalizationExtensions") : nullptr;

        auto *quest_set = game_world_instance.get_field<unity::hashset<Il2CppObject *> *>("QuestItemsList");
        if (quest_set && quest_set->m_p_slots)
        {
            const float qmax = quest_item_distance->get_value();
            const float qmax_sq = qmax * qmax;
            auto *slots = quest_set->get_slots();
            const int last = quest_set->m_i_last_index;
            if (last > 0)
                temp_quest_items.reserve(static_cast<size_t>(last));

            for (int i = 0; i < last; ++i)
            {
                if (slots[i].m_i_hash_code < 0)
                    continue;
                Il2CppObject *loot_obj = slots[i].m_t_value;
                if (!eft_api::is_il2cpp_object_likely_valid(loot_obj))
                    continue;

                Il2CppObject *game_object = unity::component_get_game_object(loot_obj);
                if (!game_object)
                    continue;
                Il2CppObject *transform = unity::gameobject_get_transform(game_object);
                if (!transform)
                    continue;

                const unity::vector3 pos = unity::transform_get_pos(transform);
                const float dx = my_pos.x - pos.x;
                const float dy = my_pos.y - pos.y;
                const float dz = my_pos.z - pos.z;
                const float dist_sq = dx * dx + dy * dy + dz * dz;
                if (dist_sq > qmax_sq)
                    continue;

                std::string name = "Quest Item";
                std::string item_template_id;
                Il2CppObjectInstance quest_loot_instance(loot_obj);
                Il2CppObject *item_obj = quest_loot_instance.get_field<Il2CppObject *>("_item");
                if (item_obj)
                {
                    item_template_id = eft_api::try_get_item_template_id(item_obj);
                    const std::string item_name =
                        eft_api::try_get_item_short_name_for_template_id(item_template_id);
                    if (!item_name.empty())
                        name = item_name;
                    else
                        name = "Quest Item";
                }

                // Named fields, not an aggregate: loot_entry has grown defaults
                // twice and a positional brace list silently mis-assigns the
                // moment a member is inserted.
                loot_entry qe{};
                qe.name = std::move(name);
                qe.pos3d = pos;
                qe.is_quest = true;
                qe.distance = sqrtf(dist_sq);
                qe.template_id = std::move(item_template_id);
                temp_quest_items.push_back(std::move(qe));
            }
        }
    }

    // EVENT-DRIVEN LOOT SCAN with a SLOW revalidation fallback. The list rebuilds immediately
    // when the game says loot changed (GameWorld.OnLootSpawn -> loot_spawn_dirty, read below),
    // and the FIRST full pass is gated on the camera-resolve edge instead of world_changed /
    // the zero timestamp: a first pass that fires on raid load races the load (loot not yet
    // placed), while the camera resolving means the player is alive and the scene is built.
    // Because a despawn is NOT signalled -- OnLootItemDestroyed is an Action<IKillable> event
    // whose native-delegate subscription was skipped as high-risk (no reverse-P/Invoke pattern
    // in the tree) -- a SLOW revalidation re-scan still runs on a timer, so a picked-up/
    // despawned item's label is eventually removed and loot the player has walked toward
    // reappears. That timer is scaled by esp_loot_update_rate against a ~5 s base (the slider
    // used to scale the removed 250 ms clock). Both the spawn fast-path and the slow re-scan
    // go through the same 8 ms/tick chunk budget below, so a big burst spreads across ticks
    // instead of stalling one frame.
    const bool loot_spawn_pending = game_state::loot_spawn_dirty_pending();
    const ULONGLONG loot_revalidate_interval =
        eft_api::esp_scaled_interval_ms(5000, game_state::esp_loot_update_rate);
    // True while there's loot-scan work to do this tick: either a fresh cycle is
    // due to start, or one is already in flight and must keep advancing (a cycle
    // spans multiple ticks — see the chunked loop below). The first pass is armed
    // once per epoch by the camera-resolve edge; before that edge (and once the
    // in-flight cycle drains) the scan is silent so it cannot race raid load.
    const bool loot_camera_edge_due = game_state::camera_resolved_for(world_epoch) &&
                                      loot_camera_edge_epoch_ != world_epoch;
    const bool do_loot_scan = loot_esp->get_value() && (!manual_esp || force_esp_refresh) &&
                              (loot_scan_active_ || force_esp_refresh || loot_camera_edge_due ||
                               loot_spawn_pending ||
                               (loot_esp_last_scan_ms_ != 0 &&
                                now_esp - loot_esp_last_scan_ms_ >= loot_revalidate_interval));

    const ULONGLONG container_tick_base = eft_api::esp_scaled_interval_ms(2000, game_state::esp_container_update_rate);
    const ULONGLONG container_discovery_base =
        eft_api::esp_scaled_interval_ms(30000, game_state::esp_container_update_rate);
    // Early-raid ramp for container discovery. `container_discovery_base` is 120 s, and the
    // registry is FROZEN between scans -- so at t=0 the first scan runs against a map whose
    // containers mostly have not had Init() called yet (is_container_actually_placed rejects
    // them as ghosts), and the ones the game initialises over the next two minutes stay
    // invisible until the 120 s rescan. That is the "containers appear late" report.
    //
    // So: scan fast while the registry is still filling, then back off to the steady state.
    // The first scan is NOT delayed -- it already runs on the first tick, because
    // `container_registry_.empty()` is one of the conditions below. Delaying it would make
    // this strictly worse, which is why the ramp shortens the WAIT rather than lengthening
    // the start.
    constexpr ULONGLONG kContainerRampWindowMs = 30000;
    // 2000 -> 3500 on 2026-10-09. Measured: `esp_scan::container_find_objects`
    // averages 85.8 ms over 12 calls and peaks at 95.8 ms, and it is 97.4% of
    // container_scan -- unity::find_objects_of_type is a scene-wide search
    // returning every LootableContainer prefab in the scene, ghosts included.
    // At 2 s over a 30 s window that is ~15 discoveries, so ~1.3 s of stalls
    // concentrated in the first 30 seconds of every raid, which is the worst
    // possible moment for one.
    //
    // This does NOT make the search cheaper, it makes it rarer, and that is a
    // straight trade: fewer discoveries inside the window means a later
    // registry. The window exists because a flat 120 s "froze the registry
    // while the game was still filling it" (AGENTS_TODO), so the interval
    // cannot simply go back up. 3.5 s still fires ~8 times inside the window.
    //
    // The structural fix is not available from here: find_objects_of_type is a
    // single atomic IL2CPP call returning the whole array, so it cannot be
    // chunked across frames the way the ground-loot scan is. A cheaper
    // discovery source would have to come from the game side.
    constexpr ULONGLONG kContainerRampIntervalMs = 3500;
    const ULONGLONG container_loot_refresh_base =
        eft_api::esp_scaled_interval_ms(60000, game_state::esp_container_update_rate);
    const bool do_container_scan =
        container_esp->get_value() && (!manual_esp || force_esp_refresh) &&
        (force_esp_refresh || container_last_tick_ms_ == 0 || now_esp - container_last_tick_ms_ >= container_tick_base);

    // TEMPORARY (slow_frame_probe): t_loot spans the loot/container scan below, the
    // only large block left in `tail` now that refresh_cache_stats is measured at 4 us.
    const auto t_loot = std::chrono::steady_clock::now();
    if (do_loot_scan || do_container_scan || (container_esp->get_value() && !do_container_scan))
    {
        // Zoned because this is the only large block in gameworld_update's post-loop
        // half that had no zone on it at all, and the phase probe put 514 of the frame's
        // 538 ms in `tail`. Its first candidate -- refresh_cache_stats -- was measured
        // at 4 us and is innocent (esp_scan::refresh_cache_stats: 14 calls, max 4.19 us),
        // which leaves this 573-line block as the only thing in `tail` big enough to
        // account for it. Whether it IS the cost is what this zone answers.
        TA_ZONE_N("esp_scan::loot_and_container_scan");
        const float loot_min = loot_min_distance->get_value();
        const float min_dist_sq = loot_min * loot_min;

        if (do_loot_scan)
        {
            // Re-bind every tick — the game may reallocate the backing array while
            // a multi-tick cycle is in flight (loot despawning/spawning mid-scan).
            Il2CppArray *loot_array = nullptr;
            Il2CppObject *loot_hydra_obj = game_world_instance.get_field<Il2CppObject *>("LootItems");
            if (loot_hydra_obj)
            {
                Il2CppObjectInstance loot_hydra(loot_hydra_obj);
                if (unity::list *loot_list = loot_hydra.get_field<unity::list *>("_iteration"))
                    loot_array = loot_list->m_p_list_array;
            }

            if (!loot_array)
            {
                // Matches the pre-chunking behavior: treat "no list yet" (e.g. not
                // in raid) as a completed empty scan and restart the interval clock.
                loot_scanned = true;
                loot_esp_last_scan_ms_ = now_esp;
                loot_scan_active_ = false;
                loot_scan_cursor_ = 0;
                loot_scan_accum_.clear();
            }
            else
            {
                if (!loot_scan_active_)
                {
                    loot_scan_active_ = true;
                    loot_scan_cursor_ = 0;
                    loot_cycle_start_seq_ = loot_sweep_seq_;
                    loot_scan_accum_.clear();
                    loot_scan_accum_.reserve(static_cast<size_t>(loot_array->max_length));
                    ensure_wishlist_sets(main_profile.get_instance(), force_esp_refresh);
                    // The rebuild has started: consume the spawn signal so a spawn that lands
                    // while this cycle is still chunking re-arms it for the next cycle.
                    game_state::clear_loot_spawn_dirty();
                    // Consume the camera-resolve edge too: the first pass for this epoch has
                    // begun, so the edge must not re-arm another cycle on the next tick.
                    loot_camera_edge_epoch_ = world_epoch;
                }

                const size_t bound = static_cast<size_t>(loot_array->max_length);
                if (loot_scan_cursor_ > bound)
                    loot_scan_cursor_ = bound;

                const float loot_normal_max = loot_distance->get_value();
                const float loot_normal_max_sq = loot_normal_max * loot_normal_max;
                const bool high_value_max_range = loot_high_value_max_range->get_value();
                const int high_value_threshold = loot_gradient_max->get_value();
                // When high-value max-range is on, scan up to slider max so expensive items beyond normal distance are
                // found.
                const float loot_scan_max = high_value_max_range ? k_loot_distance_slider_max : loot_normal_max;
                const float loot_max_dist_sq = loot_scan_max * loot_scan_max;
                const bool scan_corpse_loot = corpse_show_loot->get_value();

                // Background scans are spread over multiple ticks so a loot-dense map
                // never stalls a single frame. Force-refresh drains the whole list
                // this tick since the user explicitly asked for an immediate update
                // (same one-shot contract as the quest-item POI scan's force path).
                // Budgeted by wall-clock rather than a fixed item count: a 256-item
                // chunk was ~100 ms on a loot-dense raid entry, so spread the work
                // across frames instead. Force-refresh keeps the old one-shot
                // (whole-list) contract.
                const bool loot_scan_budgeted = !force_esp_refresh;
                const auto loot_scan_start = std::chrono::steady_clock::now();
                constexpr auto kLootScanBudget = std::chrono::milliseconds(8);
                const size_t chunk_end = bound;

                TA_ZONE_N("esp_scan::loot_scan");
                const uint64_t sweep_seq = ++loot_sweep_seq_;
                const auto loot_obj_elems = eft_api::il2cpp_array_range<Il2CppObject *>(loot_array);
                size_t i = loot_scan_cursor_;
                for (; i < chunk_end; ++i)
                {
                    if (loot_scan_budgeted && i != loot_scan_cursor_ &&
                        std::chrono::steady_clock::now() - loot_scan_start >= kLootScanBudget)
                        break;
                    Il2CppObject *loot_obj = loot_obj_elems[i];
                    if (!loot_obj)
                        continue;

                    // ------------------------------------------------------------------
                    // Cached pointer chain.
                    //
                    // THREE managed-side operations per item per cycle are cached
                    // here: class_name_contains, component_get_game_object and
                    // gameobject_get_transform. Their RESULTS are immutable for a
                    // given object -- only the POSITION moves, so it is deliberately
                    // NOT cached and is still re-read every cycle below. That is the
                    // distinction that makes this safe on a map where loot shifts:
                    // caching the position would need a staleness bound tied to
                    // player movement, and would be wrong whenever it guessed.
                    //
                    // gameobject_get_transform is GetComponent(Type), which walks the
                    // component list comparing types; it is the most expensive of the
                    // three and is now paid once per object rather than once per cycle.
                    // ------------------------------------------------------------------
                    auto &node = loot_node_cache_[loot_obj];
                    node.last_seen = sweep_seq;
                    Il2CppObject *transform = nullptr;
                    const bool cached = loot_node_cache_valid(node, loot_obj, scan_corpse_loot);
                    if (cached)
                    {
                        if (scan_corpse_loot && node.is_corpse)
                            continue;
                        transform = node.transform;
                    }
                    else
                    {
                        {
                            TA_ZONE_N("esp_scan::loot_chain_resolve");
                            const bool is_corpse = eft_api::class_name_contains(loot_obj, "Corpse");
                            node.is_corpse = is_corpse;
                            node.corpse_tested = scan_corpse_loot;
                            // A name resolved for a previous identity cannot be trusted
                            // once the object is re-resolved.
                            node.corpse_name.clear();
                            if (scan_corpse_loot && is_corpse)
                                continue;

                            Il2CppObject *game_object = unity::component_get_game_object(loot_obj);
                            if (!game_object)
                                continue;
                            transform = unity::gameobject_get_transform(game_object);
                            if (!transform)
                                continue;
                            node.klass = loot_obj->klass;
                            node.transform = transform;
                            node.chain_ok = true;
                        }
                    }

                    unity::vector3 pos;
                    {
                        TA_ZONE_N("esp_scan::loot_pos_read");
                        pos = unity::transform_get_pos(transform);
                    }

                    // THE KNOWN RIGGED SPAWN, refused here rather than labelled.
                    //
                    // NOT gated on logger::debug_enabled(), unlike the geometric
                    // probe below: this is three float compares against a table
                    // (module/honeypot_spawns.h), so the default build can afford
                    // it on every item. It has to -- the trap it names is one the
                    // geometric probe can be silent on, because a point in empty
                    // space below the map overlaps no collider.
                    //
                    // Before the distance gate, so the bait is refused at any
                    // range rather than only inside the ESP's draw radius.
                    if (honeypot_spawns::at(pos.x, pos.y, pos.z))
                    {
                        // Once per raid. A silent skip is how a dead filter reads
                        // as a clean raid, and this one removes a row the player
                        // would otherwise expect to see.
                        if (!loot_honeypot_logged_)
                        {
                            loot_honeypot_logged_ = true;
                            logger::info(std::format(
                                "loot ESP: skipped a known rigged spawn at ({:.3f}, {:.3f}, {:.3f})",
                                pos.x, pos.y, pos.z));
                        }
                        continue;
                    }

                    const float dx = my_pos.x - pos.x;
                    const float dy = my_pos.y - pos.y;
                    const float dz = my_pos.z - pos.z;
                    const float dist_sq = dx * dx + dy * dy + dz * dz;

                    if (dist_sq < min_dist_sq || dist_sq > loot_max_dist_sq)
                        continue;

                    // Only items that survived the distance gate reach here. Zoned
                    // separately because this is the only part of the scan that
                    // allocates and calls into managed localisation -- and because
                    // "the rejected items cost nothing" is a claim worth being able
                    // to check rather than assume.
                    TA_ZONE_N("esp_scan::loot_identify");
                    Il2CppObjectInstance loot_instance(loot_obj);
                    Il2CppObject *item_obj = loot_instance.get_field<Il2CppObject *>("_item");
                    if (!item_obj)
                        continue;

                    const bool is_corpse_loot = eft_api::is_bot_corpse_loot(loot_obj, item_obj);

                    std::string item_name = "item_mod";
                    int item_market_price = 0;
                    bool is_provision = false;

                    const bool is_money = eft_api::try_get_item_is_money(item_obj);
                    std::string item_template_id;

                    auto cache_it = item_info_cache.find(item_obj);
                    if (cache_it != item_info_cache.end())
                    {
                        item_name = cache_it->second.name;
                        item_market_price = cache_it->second.price;
                        is_provision = cache_it->second.is_provision;

                        // Reuse the cached template id; resolve+store once if absent.
                        item_template_id = cache_it->second.template_id;
                        if (item_template_id.empty())
                        {
                            item_template_id = eft_api::try_get_item_template_id(item_obj);
                            cache_it->second.template_id = item_template_id;
                        }

                        // A FAILED NAME IS NOT A NAME, and it is not final either.
                        // The old code cached "item_mod" on the first sighting and
                        // then only ever refreshed the price, so one lookup that
                        // could not run -- a locale table being rebuilt at raid
                        // start is exactly that -- painted every such label for the
                        // rest of the raid. Retried here, through the same resolver
                        // the container rows use, so a recovery heals the label on
                        // the next scan instead of on the next raid.
                        //
                        // Only a LOCALIZED answer is stored, so an unlocalized one
                        // leaves the slot empty and the next sweep asks again.
                        if (item_name.empty() || item_name == "item_mod")
                        {
                            bool is_localized = false;
                            item_name = resolve_localized_item_name(item_obj, item_template_id, &is_localized);
                            cache_it->second.name = is_localized ? item_name : std::string{};
                        }

                        // Money stacks can change — always re-resolve face*stack.
                        if (is_money || (item_market_price == 0 && item_pricing::has_prices()))
                        {
                            item_market_price = item_pricing::resolve_item_sell_price(item_obj, item_template_id, current_price_source());
                            cache_it->second.price = item_market_price;
                        }
                    }
                    else
                    {
                        // Cache the provision flag per class name to avoid strstr on every
                        // uncached item. Class names are the same for all items of the same type.
                        static std::unordered_map<std::string, bool> provision_class_cache;
                        if (item_obj->klass && item_obj->klass->name)
                        {
                            const char *cls_name = item_obj->klass->name;
                            auto it = provision_class_cache.find(cls_name);
                            if (it != provision_class_cache.end())
                            {
                                is_provision = it->second;
                            }
                            else
                            {
                                is_provision =
                                    (strstr(cls_name, "Food") != nullptr || strstr(cls_name, "Drink") != nullptr);
                                provision_class_cache.emplace(cls_name, is_provision);
                            }
                        }

                        // Resolve the template id ONCE per first encounter (audit 09-25 #3:
                        // it used to be resolved a second time below for classify/filter).
                        item_template_id = eft_api::try_get_item_template_id(item_obj);
                        // Money: always resolve (no flea). Others: only if price table loaded.
                        if (is_money || item_pricing::has_prices())
                            item_market_price = item_pricing::resolve_item_sell_price(item_obj, item_template_id, current_price_source());

                        // Same resolver as the container rows, not a bare key
                        // lookup: it carries the display-name fallback and its
                        // own failure retry, so a first sighting that lands in
                        // the raid-start locale rebuild cannot become this
                        // item's name for the rest of the raid.
                        //
                        // The row is drawn with whatever came back, but only a
                        // localized answer is CACHED -- this table outlives the
                        // frame by the whole raid. A stand-in leaves the slot
                        // empty, which is the retry path above.
                        bool name_is_localized = false;
                        item_name = resolve_localized_item_name(item_obj, item_template_id, &name_is_localized);
                        if (item_name.empty())
                            item_name = "item_mod";

                        item_info_cache[item_obj] = {name_is_localized ? item_name : std::string{},
                                                     item_market_price, is_provision, is_corpse_loot,
                                                     item_template_id};
                    }

                    // HONEYPOT DIAGNOSTIC (debug-only). A loose item outside the
                    // map's bounds box, or buried inside solid geometry, is one
                    // no player could legitimately reach -- so the ESP label and
                    // the teleporter must not act on it. Gated on
                    // logger::debug_enabled() because the probe is a managed call
                    // per item and the default build pays nothing, and once per
                    // item per raid via ItemCacheData::honeypot_checked: both
                    // signals are static for the raid, so re-probing an item
                    // repeats its first answer.
                    if (logger::debug_enabled())
                    {
                        playable_bounds::build();
                        if (!loot_oob_armed_logged_)
                        {
                            loot_oob_armed_logged_ = true;
                            logger::debug("loot-oob: scan armed (bounds={}, ready={})",
                                          playable_bounds::has_bounds(),
                                          playable_bounds::ready());
                        }
                        auto &item_entry = item_info_cache[item_obj];
                        if (!item_entry.honeypot_checked)
                        {
                            item_entry.honeypot_checked = true;
                            ++loot_oob_scanned_;
                            std::string oob_why;
                            if (playable_bounds::unreachable(pos, oob_why))
                            {
                                logger::debug("loot-oob: {} ({}) at ({:.2f}, {:.2f}, {:.2f}) [{}]",
                                              item_name, item_template_id, pos.x, pos.y, pos.z,
                                              oob_why);
                            }
                        }
                    }

                    // A BODY IS NAMED AFTER ITS OWNER, NOT AFTER ITS INVENTORY ROOT.
                    //
                    // A corpse's `_item` is the body's inventory ROOT -- the generic
                    // InventoryEquipment item whose locale name is "Default Inventory"
                    // -- so the name resolved above labels the CONTAINER. With the
                    // corpse loot list off, THIS loop is what draws the body (the
                    // corpse registry only runs when corpse_show_loot is set), which
                    // is why every body read "Default Inventory" with loot on.
                    //
                    // Resolved once per object and kept on the node cache: the lookup
                    // walks _allPlayersEverExistedByProfileId and allocates a string
                    // per key, and this loop runs on every loot cycle. A body whose
                    // owner has left the world reads "Corpse".
                    if (node.is_corpse)
                    {
                        if (node.corpse_name.empty())
                            node.corpse_name = eft_api::try_get_corpse_label(
                                loot_obj, game_world_instance.get_instance());
                        item_name = node.corpse_name;
                    }

                    // THE PICKED SIDEQUEST, resolved ONCE for the three thresholds
                    // below rather than asked three times: each question is an atomic
                    // load of a shared_ptr, and this is the hot side of a 256-item
                    // chunk.
                    //
                    // All three run BEFORE loot_ui_filter_allowed(), which is where the
                    // sidequest axis lives -- so a sidequest whose items were cheap, or
                    // edible, or past normal loot distance labelled NOTHING, silently.
                    // That is the same defect the category-4 OR just below was added
                    // for, on a different axis. Thresholds are clutter reduction, not
                    // intent, and an item the player named by quest is not clutter.
                    const bool in_sidequest = sidequest_wants(item_template_id);
                    // A quest-designated item no started quest wants any more
                    // -- finished, awaiting turn-in, never started -- is a
                    // ghost: the game keeps the object in the world but does
                    // not render it, so a label would mark nothing grabbable
                    // (2026-11-03 screenshot: quest documents across the
                    // ground in the quest colour). Decided before the price
                    // and distance thresholds, so no bypass can revive it.
                    if (eft_api::is_unwanted_quest_item(item_template_id, item_obj))
                        continue;
                    // The quest-required bit, resolved HERE rather than where
                    // le.is_quest reads it further down: the thresholds below
                    // need it too, and both want the same question answered.
                    const bool item_is_quest =
                        eft_api::is_quest_required_item(item_template_id, item_obj);
                    // The bypasses read the treatment's switch: labels off means
                    // ordinary thresholds, because the colour is off with them --
                    // a bypassed row would be an ordinary row shown for no
                    // reason. A QUEST-REQUIRED row bypasses without a pick: the
                    // magenta treatment is on by default for every document,
                    // instrument and handover item, and the min-value slider
                    // (the user's sits at 10k) would eat exactly those before
                    // the draw ever saw them.
                    const bool sidequest_bypass =
                        (in_sidequest || item_is_quest) &&
                        loot_sidequest_labels->get_value();

                    // "Food & Drink" (category index 4) is also filtered later by
                    // loot_ui_filter_allowed(), but this check runs first — without this
                    // OR, explicitly picking that category while Show Food & Water stays
                    // off (its default) always yielded zero results, silently, since every
                    // provision item was already skipped here before the category switch
                    // was ever reached.
                    bool wants_provisions = show_provisions->get_value() ||
                                            (loot_category_filter->get_value() == 4);

                    if (is_provision && !wants_provisions && !sidequest_bypass)
                        continue;
                    // Cash always shown; corpse loot / provisions bypass min-value.
                    bool bypass_filter = is_money || is_corpse_loot || sidequest_bypass ||
                                         (is_provision && wants_provisions);
                    // price==0 with flea loaded used to hide everything unlisted (incl. cash).
                    if (!bypass_filter && item_pricing::has_prices() && item_market_price > 0 &&
                        item_market_price < loot_min_value->get_value())
                        continue;

                    // Beyond normal loot distance: keep only high-value items (price >= gradient max).
                    // A sidequest item is kept at any price out here -- the player named
                    // it, and it is usually the cheap one that would never be seen.
                    if (dist_sq > loot_normal_max_sq && !sidequest_bypass)
                    {
                        if (!high_value_max_range || high_value_threshold <= 0 ||
                            item_market_price < high_value_threshold)
                            continue;
                    }

                    // Already resolved above (cache hit or first encounter) — no re-walk.
                    const std::string &template_id = item_template_id;
                    const item_categories::kind cat = classify_template(template_id);
                    // One more question asked of the same resolved set -- classify_template is
                    // a hash probe, so this costs no second walk of the wishlist.
                    const item_categories::wishlist_group wl_group =
                        item_categories::classify_group(template_id, wishlist_sets_);
                    if (!loot_category_allowed(cat, wl_group))
                        continue;
                    if (!loot_ui_filter_allowed(template_id, item_name))
                        continue;

                    loot_entry le;
                    le.name = std::move(item_name);
                    le.pos3d = pos;
                    le.is_container = false;
                    le.price = item_market_price;
                    // Membership OR flag, so a quest key reads as quest loot rather
                    // than plain gear. Pre-refresh this is the flag alone, unchanged.
                    le.is_quest = item_is_quest;
                    // THE HIDEOUT'S OUTSTANDING COUNT, for the world label.
                    //
                    // The OUTSTANDING one -- the requirement, less what the stash
                    // has, less what the player is CARRYING -- and not the raw
                    // requirement, because that is a number that does not move
                    // while the player is standing there picking things up. The
                    // report "the [need N] does not go down as I pick things up"
                    // was this line: the dig rows and the inventory list both read
                    // the outstanding count, and the world label read the raw map,
                    // so the two disagreed and the one the player watches did
                    // nothing.
                    //
                    // The same number the loot-window row shows and the same number the
                    // teleporter bounds the press by -- so the label and the press
                    // cannot disagree about it.
                    le.need_count = eft_api::hideout_outstanding_count(template_id);
                    le.distance = 0.f;
                    le.is_corpse_loot = is_corpse_loot;
                    le.in_sidequest = in_sidequest;
                    le.cat = cat;
                    le.wl = wl_group;
                    le.template_id = template_id;
                    loot_scan_accum_.push_back(std::move(le));
                }
                loot_scan_cursor_ = i;

                if (loot_scan_cursor_ >= bound)
                {
                    // Cycle complete: publish the accumulated results and start the
                    // interval countdown for the next cycle.
                    loot_scanned = true;

                    // Evict chain-cache entries for objects that did not appear ANYWHERE in
                    // the cycle that just finished. Without this the cache is a slow
                    // leak: looted, despawned and map-transitioned objects would stay
                    // resident for the life of the raid.
                    //
                    // The horizon is the cycle's starting sweep sequence, NOT a fixed
                    // number of chunks back. The first version used `sweep_seq - 2` and
                    // measured a 79% miss rate, because a cycle is a variable number of
                    // chunks: with an 80-per-chunk average against a ~417-item array a
                    // cycle is ~5 chunks, so a 2-chunk horizon evicted every item ~3
                    // chunks before its next scheduled visit. The cache could not hit
                    // even in principle.
                    for (auto it = loot_node_cache_.begin(); it != loot_node_cache_.end();)
                        it = (it->second.last_seen <= loot_cycle_start_seq_)
                                ? loot_node_cache_.erase(it)
                                : std::next(it);
                    temp_loots.insert(temp_loots.end(), std::make_move_iterator(loot_scan_accum_.begin()),
                                      std::make_move_iterator(loot_scan_accum_.end()));
                    loot_scan_accum_.clear();
                    loot_scan_active_ = false;
                    loot_scan_cursor_ = 0;
                    loot_esp_last_scan_ms_ = now_esp;

                    if (scan_corpse_loot)
                    {
                        ensure_wishlist_sets(main_profile.get_instance(), force_esp_refresh);
                        update_corpse_loot_esp(game_world_instance, temp_corpses, corpse_store_dirty,
                                               force_esp_refresh);
                    }
                }
            }
        }
        else if (!loot_esp->get_value() && corpse_show_loot->get_value())
        {
            // Only clear when loot ESP is fully off (not when rate/manual skipped a tick).
            loot_scan_active_ = false;
            loot_scan_cursor_ = 0;
            loot_scan_accum_.clear();
            corpse_registry_.clear();
            corpse_item_caches_.clear();
            corpse_loot_refresh_cursor_ = 0;
            corpse_last_tick_ms_ = 0;
            corpse_last_scan_ms_ = 0;
            if (!temp_corpses.empty())
            {
                temp_corpses.clear();
                corpse_store_dirty = true;
            }
        }

        if (container_esp->get_value())
        {
            const bool show_container_loot = container_show_loot->get_value();
            const float container_max_dist = container_distance->get_value();
            const float container_max_dist_sq = container_max_dist * container_max_dist;
            const ULONGLONG now = now_esp;
            constexpr int position_updates_far_per_tick = 24;
            constexpr int max_loot_refreshes_per_tick = 1;
            const ULONGLONG loot_refresh_interval_ms = container_loot_refresh_base;
            const ULONGLONG container_discovery_interval_ms = container_discovery_base;

            // Between container ticks (or manual freeze): reuse last snapshot markers.
            if (!do_container_scan)
            {
                temp_loots.insert(temp_loots.end(), container_marker_snapshot_.begin(),
                                  container_marker_snapshot_.end());
            }
            else
            {
                containers_scanned = true;
                container_last_tick_ms_ = now;
                if (show_container_loot || any_loot_category_filter())
                    ensure_wishlist_sets(main_profile.get_instance(), force_esp_refresh);

                static auto *container_assembly = il2utils::resolve_image("Assembly-CSharp.dll");
                static Il2CppObject *lootable_container_type = nullptr;
                if (!lootable_container_type)
                {
                    lootable_container_type =
                        il2utils::get_system_type(container_assembly, "EFT.Interactive", "LootableContainer");
                }

                // Manual refresh always rediscovers containers so new boxes appear too.
                // 3.5 s while the first 30 s of the raid are still filling the registry,
                // the update-rate's steady interval after that, and 5 min once the map has
                // settled (scene_search::settling_max_age_ms -- container membership is fixed
                // by then, and a re-walk is a ~52 ms scene-wide call either way).
                // `container_first_scan_ms_` is 0 only before the very first scan, in which
                // case the ramp window reads as already elapsed and the steady state applies
                // -- which is right, because the condition below already fires on an empty
                // registry anyway.
                //
                // CAMERA-RESOLVE EDGE. Once the FPS camera resolves for this epoch every
                // container's Init() has run, so ONE discovery finds the whole set.
                // `container_camera_edge_due` forces that single walk (max_age_ms 0 below) and
                // `container_camera_edge_epoch_` then suppresses the 3.5 s early ramp, because
                // the registry no longer needs to be filled incrementally.
                const bool container_camera_edge_due = game_state::camera_resolved_for(world_epoch) &&
                                                       container_camera_edge_epoch_ != world_epoch;
                const ULONGLONG into_raid_ms =
                    container_first_scan_ms_ == 0 ? container_discovery_interval_ms : (now - container_first_scan_ms_);
                const ULONGLONG discovery_interval_ms =
                    (container_camera_edge_epoch_ == world_epoch || into_raid_ms >= kContainerRampWindowMs)
                        ? scene_search::settling_max_age_ms(into_raid_ms, container_discovery_interval_ms)
                        : kContainerRampIntervalMs;

                TA_ZONE_N("esp_scan::container_scan");
                if (lootable_container_type &&
                    (force_esp_refresh || container_camera_edge_due ||
                     now - container_registry_scan_ms_ >= discovery_interval_ms ||
                     container_registry_.empty()))
                {
                    std::unordered_map<uintptr_t, container_registry_entry> existing;
                    existing.reserve(container_registry_.size());
                    for (auto &entry : container_registry_)
                        existing.emplace(entry.obj_key, std::move(entry));

                    // SHARED WALK (module/scene_search.h). This LootableContainer search used
                    // to run here AND in chams, on two independent clocks -- 10 calls at
                    // 108.4 ms and 63 at 128.5 ms in final_3.4_trace. The cache is asked with
                    // this pass's own interval as the maximum age, so a chams discovery that
                    // already ran one is reused. An empty registry, a manual refresh, or the
                    // camera-resolve edge passes 0 and forces a real search, which is the
                    // streaming retry this pass has always had.
                    const ULONGLONG container_max_age_ms =
                        (force_esp_refresh || container_registry_.empty() || container_camera_edge_due)
                            ? 0 : discovery_interval_ms;
                    const scene_search::view container_view = scene_search::find_objects(
                        lootable_container_type, false, now, container_max_age_ms);

                    std::vector<container_registry_entry> merged;
                    merged.reserve(container_view.objects.size());

                    TA_ZONE_N("esp_scan::container_filter");
                    for (size_t i = 0; i < container_view.objects.size(); ++i)
                    {
                        Il2CppObject *obj = container_view.objects[i];
                        if (!eft_api::is_live_object(obj)) {
                            static bool logged = false;
                            if (!logged) {
                                logged = true;
                                logger::info("liveness: container scan skipped a dead LootableContainer element");
                            }
                            continue;
                        }
                        if (!eft_api::is_il2cpp_object_likely_valid(obj))
                            continue;

                        // GHOST FILTER. find_objects_of_type sees every container prefab in the
                        // scene, including the many the loot spawner did not roll this raid.
                        // They are indistinguishable from real ones by position or renderer, so
                        // without this they draw as boxes on empty floor.
                        //
                        // This sits ABOVE the reuse branch on purpose: a ghost that was admitted
                        // by an earlier scan is carried in `existing`, and dropping it only on
                        // the new-object path would let the registry keep it for the whole raid.
                        if (!eft_api::is_container_actually_placed(obj))
                            continue;

                        const uintptr_t obj_key = reinterpret_cast<uintptr_t>(obj);
                        const auto prev = existing.find(obj_key);
                        if (prev != existing.end())
                        {
                            container_registry_entry entry = std::move(prev->second);
                            existing.erase(prev);
                            if (entry.name.empty() || entry.name == "LootableContainer" || entry.name == "Container")
                            {
                                // A body's LOOTABLE carries the CorpseItemController, and
                                // the same rule as the ground-loot row applies: its root
                                // item is the "Default Inventory" equipment. Empty for a
                                // real container, which keeps the ordinary naming below.
                                entry.name = eft_api::try_get_corpse_label(
                                    obj, game_world_instance.get_instance());
                                if (entry.name.empty())
                                    entry.name = eft_api::try_get_lootable_container_display_name(obj);
                            }
                            merged.push_back(std::move(entry));
                            continue;
                        }

                        // Same owner rule as the ground-loot row: a corpse's LOOTABLE is
                        // named after who died, not after the equipment root item it
                        // owns. Empty for a real container, which falls through to the
                        // ordinary display-name chain.
                        std::string name = eft_api::try_get_corpse_label(
                            obj, game_world_instance.get_instance());
                        if (name.empty())
                            name = eft_api::try_get_lootable_container_display_name(obj);
                        if (name.empty())
                            name = obj->klass->name ? obj->klass->name : "Container";
                        merged.push_back({obj_key, std::move(name), {}, 0.f, 0.f, false, false});
                    }

                    container_registry_ = std::move(merged);
                    container_registry_scan_ms_ = now;
                    // Set once. Every later scan must leave it alone or the ramp never ends.
                    if (container_first_scan_ms_ == 0)
                        container_first_scan_ms_ = now;
                    // Consume the camera-resolve edge only when it was what forced this walk;
                    // an unrelated pre-edge scan (empty registry) must not arm the suppress
                    // before the camera has actually resolved.
                    if (container_camera_edge_due)
                        container_camera_edge_epoch_ = world_epoch;
                    container_position_cursor_ = 0;

                    for (auto &entry : container_registry_)
                    {
                        if (!entry.has_pos)
                            update_container_registry_position(entry);
                    }
                }

                {
                    int bootstrapped = 0;
                    for (auto &entry : container_registry_)
                    {
                        if (entry.has_pos)
                            continue;
                        // Manual: resolve every missing position; auto: cap cost.
                        if (!force_esp_refresh && bootstrapped >= 32)
                            break;
                        update_container_registry_position(entry);
                        ++bootstrapped;
                    }
                }

                refresh_container_registry_distances(my_pos, min_dist_sq, container_max_dist_sq);

                std::vector<size_t> in_range_indices;
                in_range_indices.reserve(32);
                for (size_t i = 0; i < container_registry_.size(); ++i)
                {
                    if (container_registry_[i].in_range)
                        in_range_indices.push_back(i);
                }

                for (const size_t index : in_range_indices)
                    update_container_registry_position(container_registry_[index]);

                refresh_container_registry_distances(my_pos, min_dist_sq, container_max_dist_sq);

                if (!container_registry_.empty())
                {
                    const size_t registry_size = container_registry_.size();
                    if (force_esp_refresh)
                    {
                        for (size_t index = 0; index < registry_size; ++index)
                        {
                            if (container_registry_[index].in_range)
                                continue;
                            update_container_registry_position(container_registry_[index]);
                        }
                    }
                    else
                    {
                        for (int updated = 0; updated < position_updates_far_per_tick && registry_size > 0; ++updated)
                        {
                            container_position_cursor_ %= registry_size;
                            const size_t index = container_position_cursor_++;
                            if (container_registry_[index].in_range)
                                continue;

                            update_container_registry_position(container_registry_[index]);
                        }
                    }

                    refresh_container_registry_distances(my_pos, min_dist_sq, container_max_dist_sq);
                }

                std::vector<const container_registry_entry *> nearby;
                nearby.reserve(in_range_indices.size());
                for (const auto &entry : container_registry_)
                {
                    if (!entry.has_pos || !entry.in_range)
                        continue;
                    nearby.push_back(&entry);
                }

                if (show_container_loot && !nearby.empty())
                {
                    if (force_esp_refresh)
                    {
                        // One button press: rebuild loot lists for ALL nearby containers.
                        for (const container_registry_entry *nearby_entry : nearby)
                        {
                            Il2CppObject *obj = reinterpret_cast<Il2CppObject *>(nearby_entry->obj_key);
                            if (!eft_api::is_il2cpp_object_likely_valid(obj))
                                continue;

                            container_item_cache &cache = container_item_caches_[nearby_entry->obj_key];
                            cache.obj_key = nearby_entry->obj_key;
                            cache.name = nearby_entry->name;
                            refresh_container_item_cache(cache, obj);
                        }
                    }
                    else
                    {
                        int refreshed = 0;
                        for (size_t n = 0; n < nearby.size() && refreshed < max_loot_refreshes_per_tick; ++n)
                        {
                            const size_t idx = (container_loot_refresh_cursor_ + n) % nearby.size();
                            const container_registry_entry &nearby_entry = *nearby[idx];
                            Il2CppObject *obj = reinterpret_cast<Il2CppObject *>(nearby_entry.obj_key);
                            if (!eft_api::is_il2cpp_object_likely_valid(obj))
                                continue;

                            container_item_cache &cache = container_item_caches_[nearby_entry.obj_key];
                            cache.obj_key = nearby_entry.obj_key;
                            if (cache.name.empty())
                                cache.name = nearby_entry.name;

                            const bool stale =
                                cache.last_refresh == 0 || now - cache.last_refresh >= loot_refresh_interval_ms;
                            if (!stale)
                                continue;

                            cache.name = nearby_entry.name;
                            refresh_container_item_cache(cache, obj);
                            ++refreshed;
                        }
                        container_loot_refresh_cursor_ = (container_loot_refresh_cursor_ + 1) % nearby.size();
                    }

                    std::unordered_set<uintptr_t> live_keys;
                    live_keys.reserve(nearby.size());
                    for (const container_registry_entry *entry : nearby)
                        live_keys.insert(entry->obj_key);

                    for (auto it = container_item_caches_.begin(); it != container_item_caches_.end();)
                    {
                        if (live_keys.find(it->first) == live_keys.end())
                            it = container_item_caches_.erase(it);
                        else
                            ++it;
                    }
                }
                else if (!show_container_loot)
                {
                    container_item_caches_.clear();
                }

                container_marker_snapshot_.clear();
                container_marker_snapshot_.reserve(nearby.size());
                temp_containers.clear();
                temp_containers.reserve(nearby.size());

                for (const container_registry_entry *entry : nearby)
                {
                    if (show_container_loot)
                    {
                        container_esp_entry visible{};
                        visible.container_name = entry->name;
                        visible.pos3d = entry->pos3d;
                        visible.distance = entry->distance;

                        if (container_item_cache *cache_ptr = find_container_item_cache(entry->obj_key))
                        {
                            visible.total_price = cache_ptr->total_price;
                            visible.items = cache_ptr->items_ptr;
                            if (!cache_ptr->name.empty())
                                visible.container_name = cache_ptr->name;
                        }

                        // Wishlist/hideout filter: only keep boxes that still show matching items.
                        if (any_loot_category_filter())
                        {
                            bool any_match = false;
                            if (visible.items)
                            {
                                for (const auto &it : *visible.items)
                                {
                                    if (should_show_container_item(it))
                                    {
                                        any_match = true;
                                        break;
                                    }
                                }
                            }
                            if (!any_match)
                                continue;
                        }

                        temp_containers.push_back(std::move(visible));
                    }
                    else
                    {
                        // Marker-only mode: if category filter on, require cache hit with match.
                        if (any_loot_category_filter())
                        {
                            container_item_cache *cache_ptr = find_container_item_cache(entry->obj_key);
                            if (!cache_ptr)
                                continue;
                            bool any_match = false;
                            for (const auto &it : cache_ptr->items)
                            {
                                if (should_show_container_item(it))
                                {
                                    any_match = true;
                                    break;
                                }
                            }
                            if (!any_match)
                                continue;
                        }

                        loot_entry marker{};
                        marker.name = entry->name;
                        marker.pos3d = entry->pos3d;
                        marker.is_container = true;
                        marker.price = 0;
                        marker.is_quest = false;
                        marker.distance = entry->distance;
                        marker.is_corpse_loot = false;
                        container_marker_snapshot_.push_back(std::move(marker));
                    }
                }

                // Drawers/cash registers share one origin — one stable marker (no fan-out jump).
                if (show_container_loot && temp_containers.size() >= 2)
                    merge_colocated_container_lists_offload(temp_containers);
                else if (!show_container_loot && container_marker_snapshot_.size() >= 2)
                    merge_colocated_container_markers_offload(container_marker_snapshot_);

                temp_loots.insert(temp_loots.end(), container_marker_snapshot_.begin(),
                                  container_marker_snapshot_.end());
                container_store_dirty = true;
            }
        }
        else
        {
            container_registry_.clear();
            container_item_caches_.clear();
            container_marker_snapshot_.clear();
            container_position_cursor_ = 0;
            container_loot_refresh_cursor_ = 0;
            container_registry_scan_ms_ = 0;
            container_first_scan_ms_ = 0;
            container_last_tick_ms_ = 0;
            container_store_dirty = true;
            temp_containers.clear();
        }
    }

    // TEMPORARY (slow_frame_probe): closes the loot/container bucket placed above the
    // `if`, because the scan is conditional and this runs whether or not it entered.
    g_slow_frame.us_loot += slow_frame_probe::since_us(t_loot);

    // Quest ESP pipeline from Icebreaker Test (full collect + authoritative publish).
    const bool need_quest_poi =
        quest_esp_enabled->get_value() || (minimap_module_self && minimap_module_self->radar->get_value() &&
                                           minimap_module_self->radar_minimap_quest_esp->get_value());

    const auto t_poi = std::chrono::steady_clock::now(); // TEMPORARY (slow_frame_probe)
    if (need_quest_poi)
    {
        // Same reasoning as esp_scan::loot_and_container_scan above: a second sizeable
        // unzoned block in the post-loop half, and the other candidate for `tail`.
        TA_ZONE_N("esp_scan::quest_poi_scan");
        const ULONGLONG now = now_esp;
        constexpr ULONGLONG quest_collect_timeout_ms = 12000;
        constexpr size_t quest_loot_per_tick = 64;
        Il2CppObject *game_world_obj = game_world_instance.get_instance();

        const bool allow_quest_auto = !manual_esp || force_esp_refresh;

        if (quest_esp::is_collect_stale(now, quest_collect_timeout_ms))
            quest_esp::force_collect_ready();

        // One full collect until cache clear / manual refresh (no periodic rescan).
        // force_esp_refresh or first enable (quest_esp_last_refresh_ms_ == 0).
        //
        // The condition walk is spread across frames: the first call ARMS the
        // collect, and while it is building every subsequent frame re-enters
        // start_collect_cycle to advance the walk a bounded number of quests. A
        // forced refresh drains the whole walk this frame instead (one press =
        // full update), matching the loot drain below.
        const bool collect_starting =
            quest_esp::is_collect_idle() && (force_esp_refresh || quest_esp_last_refresh_ms_ == 0);
        if (allow_quest_auto && (collect_starting || quest_esp::is_collect_building()))
        {
            // Zoned because this is a FULL collect, not a step. It fires once on
            // first enable (quest_esp_last_refresh_ms_ == 0) and on force refresh,
            // and it walks every quest spawn in the location -- which is the
            // remaining candidate for quest_poi_scan's 213 ms max, now that
            // quest_poi_force_drain turned out never to fire at all.
            TA_ZONE_N("esp_scan::quest_collect_start");
            quest_esp::start_collect_cycle(game_world_obj, main_player_.load(std::memory_order_acquire), my_pos, current_location_id);

            if (force_esp_refresh)
            {
                // One press = full update: drain the whole condition walk this frame.
                // Bounded so a wedged walk cannot spin forever.
                int guard = 0;
                while (quest_esp::is_collect_building() && guard++ < 400)
                    quest_esp::start_collect_cycle(game_world_obj, main_player_.load(std::memory_order_acquire), my_pos, current_location_id);
            }

            // Mark as scanned even if collect immediately idle (no quests / fail).
            if (collect_starting)
                quest_esp_last_refresh_ms_ = now ? now : 1;
        }

        // Always advance an in-flight collect (started before manual freeze or by force).
        // Manual refresh: drain the whole quest loot scan this frame (one press = full update).
        if (quest_esp::is_collect_scanning_loot())
        {
            if (force_esp_refresh)
            {
                // Zoned apart from the steady-state path because it is a
                // different shape of work, not a bigger version of the same:
                // this drains the ENTIRE quest-loot scan into one frame
                // (up to 400 x 512 items) on an explicit user refresh.
                //
                // CORRECTION 2026-10-09: this was asserted to be the source of
                // quest_poi_scan's 213 ms max on the strength of the zone's 1.88 us
                // mean. It is wrong -- the zone recorded ZERO entries across a full
                // capture while the parent still maxed at 213 ms. Kept because the
                // path is real and one press of manual refresh does drain 400x512
                // items into one frame; but it is not what was measured.
                TA_ZONE_N("esp_scan::quest_poi_force_drain");
                int guard = 0;
                while (quest_esp::is_collect_scanning_loot() && guard++ < 400)
                    quest_esp::advance_collect(game_world_obj, 512);
            }
            else
            {
                // The steady-state path: 64 items per tick. Zoned separately from
                // the drain because the two have nothing in common but a callee.
                TA_ZONE_N("esp_scan::quest_poi_advance");
                const auto poi_loot_start = std::chrono::steady_clock::now();
                constexpr auto kPoiLootBudget = std::chrono::milliseconds(8);
                while (quest_esp::is_collect_scanning_loot() &&
                       std::chrono::steady_clock::now() - poi_loot_start < kPoiLootBudget)
                    quest_esp::advance_collect(game_world_obj, quest_loot_per_tick);
            }
        }

        // Descriptions ON → next collect fills on game thread (never from ImGui draw).
        {
            static bool was_descriptions = false;
            const bool want_desc = quest_esp_descriptions->get_value();
            if (want_desc && !was_descriptions)
            {
                quest_esp_last_refresh_ms_ = 0;
                quest_esp::persistent_desc_cache().clear();
            }
            was_descriptions = want_desc;
        }

        if (quest_esp::is_collect_ready())
        {
            bool authoritative = false;
            std::vector<quest_esp::poi_entry> fresh = quest_esp::take_collect_result(&authoritative);
            // Authoritative: always publish (incl. empty after complete).
            // Partial/timeout empty: keep previous store.
            if (authoritative || !fresh.empty() || quest_poi_store->empty())
            {
                if (quest_esp_descriptions->get_value() && !fresh.empty())
                    quest_esp::fill_poi_descriptions(fresh);
                temp_quest_poi = std::move(fresh);
                quest_poi_dirty = true;
                // The set has just been filtered against live completion state, so the
                // sweep below has nothing to learn until an objective finishes. Stamping
                // here rather than letting quest_poi_sweep_ms_ sit at 0 is what makes the
                // interval mean "since the last known-clean reading" instead of "since the
                // collect", which would otherwise sweep again on the very next frame.
                quest_poi_sweep_ms_ = now ? now : 1;
            }
        }

        // RE-FILTER THE PUBLISHED MARKERS. The collect above runs once per raid and says
        // so, which leaves every marker on screen for the rest of the raid whatever happens
        // to its objective — clear the kill counter, place the beacon, find the item, hand
        // the quest in at a trader — so "Quest ESP shows tasks that are already completed"
        // was a property of the design rather than a bug in one of the probes. This asks
        // the game again and retires the markers it says are finished.
        //
        // The interval is 5 s because the work is O(markers), not O(profile):
        // quest_esp::drop_completed_pois looks up the owners table the collect recorded
        // and runs its completion probes only on conditions a published marker names.
        // It must never re-walk the quest book — see what that cost on the comment above
        // quest_esp::foreach_outstanding_condition. Compare
        // refresh_active_quest_item_ids, which walks every condition of every started
        // quest and is on a 10 s clock (eft_api.h) — this is strictly cheaper.
        //
        // GATED ON A COLLECT HAVING RUN. `owners.empty()` inside the sweep already
        // returns 0, but the frame's copy of the store is also only meaningful if the
        // collect finished; a collect that died part-way leaves a stale set behind it,
        // and this is the second gate that stops it. The first is the store being
        // empty, which is what it was when a raid-2 collect wedged on 2026-10-15.
        {
            constexpr ULONGLONG quest_poi_sweep_interval_ms = 5000;
            const bool sweep_due = quest_poi_sweep_ms_ == 0
                || now == 0
                || now - quest_poi_sweep_ms_ >= quest_poi_sweep_interval_ms;

            if (sweep_due && main_player_.load(std::memory_order_acquire) && !quest_poi_store->empty())
            {
                TA_ZONE_N("esp_scan::quest_poi_completed_sweep");
                quest_poi_sweep_ms_ = now ? now : 1;

                // Stage into the SAME buffer the publish reads, and only when there is no
                // fresh collect already staged in it — otherwise this would publish last
                // frame's set over the collect that is landing this frame. Order matters:
                // the collect runs first above, and an empty `temp_quest_poi` here means
                // no collect claimed the slot this frame, so copying the live set in is
                // correct rather than a resurrection of something the collect just
                // legitimately emptied.
                if (temp_quest_poi.empty())
                    temp_quest_poi = *quest_poi_store;

                if (quest_esp::drop_completed_pois(temp_quest_poi) > 0)
                    quest_poi_dirty = true;
            }
        }
    }
    else
    {
        quest_esp::reset_incremental();
        if (!quest_poi_store->empty())
        {
            temp_quest_poi.clear();
            quest_poi_dirty = true;
        }
        quest_esp_last_refresh_ms_ = 0;
        quest_poi_sweep_ms_ = 0;
    }
    g_slow_frame.us_poi += slow_frame_probe::since_us(t_poi); // TEMPORARY (slow_frame_probe)

    // TEMPORARY (slow_frame_probe): t_corpse brackets the bot-corpse scan. `t_publish` is
    // deliberately NOT aliased to it -- doing that made us_publish span the corpse scan
    // as well, so the two buckets overlapped and the log line could not be read.
    const auto t_corpse = std::chrono::steady_clock::now();
    std::vector<bot_corpse_marker> &temp_bot_corpses = bot_corpse_pool_.build();
    bool bot_corpse_dirty = false;
    if (minimap_module_self && minimap_module_self->radar->get_value() &&
        minimap_module_self->radar_minimap_bot_corpses->get_value())
    {
        const ULONGLONG now = GetTickCount64();
        constexpr ULONGLONG bot_corpse_scan_interval_ms = 1500;
        if (now - bot_corpse_last_scan_ms_ >= bot_corpse_scan_interval_ms)
        {
            scan_bot_corpses_for_minimap(game_world_instance, temp_bot_corpses);
            bot_corpse_last_scan_ms_ = now;
            bot_corpse_dirty = true;
        }
    }
    else if (!bot_corpse_store_->empty() || bot_corpse_last_scan_ms_ != 0)
    {
        temp_bot_corpses.clear();
        bot_corpse_ai_profiles_.clear();
        bot_corpse_last_scan_ms_ = 0;
        bot_corpse_ai_profiles_ms_ = 0;
        bot_corpse_dirty = true;
    }
    g_slow_frame.us_corpse += slow_frame_probe::since_us(t_corpse); // TEMPORARY
    // Declared out here, assigned immediately before the lock below. A `const auto`
    // declared inside the publish block would be scoped to it, and the accumulation
    // happens after the closing brace -- which is exactly the mistake this comment is
    // here to prevent.
    std::chrono::steady_clock::time_point t_publish{};

    {
        // Zoned, and separately worth watching for a reason the others are not: this is
        // the one block in gameworld_update's tail that takes a CROSS-THREAD lock. The
        // render thread reads the same mutex to publish its snapshot, so a stall here is
        // contention, not work -- and contention would look exactly like the stable
        // 209-214 us remainder that quest_poi_scan and loot_and_container_scan did not
        // explain. The zone covers the wait as well as the publishes, which is the point:
        // if this shows ~200 ms with almost no self time, the answer is the lock.
        TA_ZONE_N("esp_scan::publish_group");
        // TEMPORARY (slow_frame_probe): stamped HERE, immediately before the lock, so the
        // bucket measures the lock wait and not the preceding corpse scan.
        t_publish = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(data_mutex);
        // HOLD, DO NOT BLANK. A layer that was not collected on this frame keeps its
        // last snapshot: the unconditional publish replaced N entries with an empty
        // vector both for a disabled layer and for one on a slower clock, which
        // allocated a snapshot and made consumers see the data vanish and reappear.
        // Every consumer gates on its own switch, so held data is never drawn by a
        // surface the user turned off.
        if (exfil_scanned)
            exfil_store = exfil_pool_.publish();
        if (transit_scanned)
            transits_store = transits_pool_.publish();
        if (grenade_esp->get_value())
            grenade_store = grenade_pool_.publish();
        if (tripwire_esp->get_value())
            tripwire_store = tripwire_pool_.publish();
        if (keypanel_dirty)
            keypanel_store = keypanel_pool_.publish();
        // THE VIEW CONE IS NOT APPLIED HERE, and that is deliberate. It is an ESP
        // performance cull ("do not build a skeleton for something behind me"), not a
        // statement about who exists: the radar and the big map read this same store,
        // and erasing off-cone entries here made both of them show only the slice of
        // the raid the camera happened to face. The cull now lives where it is needed
        // -- the skeleton build gate, the box/label draw loops -- and those read
        // `entry.in_view_cone`, DECIDED ONCE per frame in the loop above so they cannot
        // disagree about which side of the edge a player is on.
        if (need_players)
            player_store = player_pool_.publish();
        // Keep previous loot/quest-item lists when scan was skipped (rate limit / manual).
        if (loot_scanned || containers_scanned)
        {
            // When only containers scanned, still rebuild loot_store from ground loot cache + markers.
            // If ground loot was not scanned this frame, re-append previous ground loot entries.
            if (!loot_scanned && loot_esp->get_value())
            {
                // Preserve non-container ground loot from previous frame.
                std::vector<loot_entry> merged;
                merged.reserve(loot_store->size() + temp_loots.size());
                for (const auto &e : *loot_store)
                {
                    if (!e.is_container)
                        merged.push_back(e);
                }
                for (auto &e : temp_loots)
                    merged.push_back(std::move(e));
                loot_store = publish(std::move(merged));
            }
            else
            {
                loot_store = publish(std::move(temp_loots));
            }
        }
        if (quest_items_scanned)
            quest_item_store = quest_item_pool_.publish();
        if (container_store_dirty)
        {
            container_store_ = container_pool_.publish();
        }
        if (corpse_store_dirty)
        {
            corpse_store_ = corpse_pool_.publish();
        }
        // The store that faulted. Published, never mutated in place, so the
        // render thread's snapshot stays valid for the whole frame.
        if (skeleton->get_value())
            skeleton_store = skeleton_pool_.publish();
        if (quest_poi_dirty)
            quest_poi_store = publish(std::move(temp_quest_poi));
        if (bot_corpse_dirty)
            bot_corpse_store_ = bot_corpse_pool_.publish();
    }
    // TEMPORARY (slow_frame_probe): closes the publish bucket. Placed after the closing
    // brace on purpose -- the timer must include the data_mutex WAIT, not just the
    // publishes, or a contention stall would be attributed to whatever ran next.
    g_slow_frame.us_publish += slow_frame_probe::since_us(t_publish);

    // Walking every cache is O(entries), so once a second is plenty for a
    // diagnostics panel -- and it keeps the work off the render thread.
    {
        const ULONGLONG stats_now = GetTickCount64();
        if (stats_now - stats_last_computed_ms_ >= 1000)
        {
            // TEMPORARY (slow_frame_probe): timed separately from `tail`, because the
            // first run of the phase probe put 457 of the 485 ms in the tail and this
            // is the only O(entries) walk in it. One more bucket either confirms it or
            // points at the publish()/loot-scan work instead.
            const auto t_stats = std::chrono::steady_clock::now();
            refresh_cache_stats();
            g_slow_frame.us_stats += slow_frame_probe::since_us(t_stats);
        }
    }

    // TEMPORARY (slow_frame_probe): tail = everything after the enumeration, and
    // `unaccounted` is the residual inside the loop that the named phases do not
    // explain -- which is the whole point. If unaccounted dominates, the cost is in
    // code this probe does not name and the zones will; if `row` or `tail` dominates,
    // this line already says which one, without needing a capture at all.
    //
    // refresh_cache_stats() above is the reason `tail` is worth a bucket of its own:
    // it is documented as walking EVERY cache and is throttled to once per second, so
    // it is the single most plausible source of a lone 400 ms+ frame in a function
    // whose mean is 1.64 ms -- and it has no zone, which is why nothing in the profile
    // could name it.
    g_slow_frame.us_tail = slow_frame_probe::since_us(t_loop_begin) - g_slow_frame.us_loop;
    g_slow_frame.report(g_slow_frame.us_loop - g_slow_frame.us_row - g_slow_frame.us_box - g_slow_frame.us_skel);
}
