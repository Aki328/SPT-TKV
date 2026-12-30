#pragma once

// Everything in this file is aimbot-only, and the aimbot is a build flavour
// ("Prod no aimbot" defines nothing, every other config defines
// INCLUDE_AIMBOT). The guard used to exist on exactly two things --
// ModuleManager's instantiation of the module and the hotkey panel's heading --
// so a no-aimbot build still compiled and linked the whole thing: the bone
// resolver, the shared target/fireport state, the InitiateShot hook and its
// trampoline slot. That is the opposite of what the flavour promises, and it
// is why AimbotModule.cpp appears in the no-aimbot compile list.
//
// The guard belongs HERE rather than only on the two .cpp files so that no
// translation unit can reach the type or its shared state at all. It costs the
// no-aimbot build one empty AimbotModule.cpp; dropping that file from the
// project per-configuration would need the define promoted from a
// PreprocessorDefinitions entry to a project property, which is a larger change
// than the one empty translation unit it saves.
#ifdef INCLUDE_AIMBOT

#include "../../config/CheckboxValue.h"
#include "../../config/ColorpickerValue.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../config/MenuSectionValue.h"
#include "../../config/PublishedSelectValue.h"
#include "../../config/SelectValue.h"
#include "../../config/SeparatorValue.h"
#include "../../gui/menu/menu.h"
#include "../../il2cpp/Il2CppObjectInstance.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/libil2cpp/il2cpp-class-internals.h"
#include "../../il2cpp/libil2cpp/il2cpp-object-internals.h"
// The shot hook re-solves the trajectory at the moment of the shot, from the
// origin the game hands it, so the answer is not anchored to a fireport read
// that is up to half a second old.
#include "../ballistics.h"
#include "../ballistics_game.h"
#include "../../il2cpp/unity.h"
#include "../../util/logger.h"
#include "target_registry.h"
// For TA_ZONE_N, used by the bone resolvers below. Also reachable through
// ../eft_api.h, but stated explicitly rather than relied on transitively: these
// zones are load-bearing for answering "is the aimbot expensive", and a future
// edit to eft_api.h's include list should not silently uninstrument them.
#include "../../util/tracy_bridge.h"
#include "../Module.h"
#include "../ModuleCategory.h"
#include "../eft_api.h"
// For eft_api::g_cached_fps_camera (the main-thread FPS camera cache), which the
// shot-hook identity debug below reads to confirm the camera's owner. Not
// reachable through eft_api.h, which includes eft_memory.h but not eft_camera.h.
#include "../eft_camera.h"
#include "../game_state.h"
#include "../skeleton_visibility.h"
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <imgui.h>
#include <map>
#include <string>
#include <string_view>
#include <Windows.h>
#include <atomic>
#include <format>

// Aimbot bone resolution utilities for targeting
// These functions help resolve player body parts for aim assistance
namespace aimbot_bones {

    /**
     * Gets the position of a bifacial transform object
     * @param bifacial The bifacial transform object
     * @param out Output vector for the position
     * @return true if successful, false otherwise
     */
    inline bool get_bifacial_pos(Il2CppObject *bifacial, unity::vector3 &out) {
        // Was a fourth copy of this resolve+call+isfinite sequence. It now delegates to the
        // one in eft_api, which is the same function with the same checks -- see the note on
        // eft_api::try_get_managed_position for why there is exactly one.
        return eft_api::try_get_managed_position(bifacial, out);
    }

    /**
     * Gets the position of a skeleton bone by suffix
     * @param player_obj The player object
     * @param suffix The bone suffix to search for
     * @param out Output vector for the position
     * @return true if successful, false otherwise
     */
    inline bool get_skeleton_suffix_pos(Il2CppObject *player_obj,
        const char *suffix, unity::vector3 &out) {
        TA_ZONE_N("aimbot::get_skeleton_suffix_pos");
        if (!player_obj || !suffix)
            return false;
        Il2CppObjectInstance player(player_obj);
        Il2CppObject *body = player.get_field<Il2CppObject *>("_playerBody");
        if (!body)
            return false;
        Il2CppObjectInstance body_inst(body);
        // 1.3.5.1.48982 renamed PlayerBody's skeleton field: the full body
        // skeleton (which holds the lower-body bones searched below) is now
        // `SkeletonRootJoint`, and the hand-IK skeleton is `SkeletonHands`.
        // Neither `Skeleton` nor `_skeleton` exists on PlayerBody any more, so
        // those two lookups resolve nothing and calf/foot aim silently failed.
        // Resolve the new name; the older names stay as harmless fallbacks.
        Il2CppObject *skel = body_inst.get_field<Il2CppObject *>("Skeleton");
        if (!skel)
            skel = body_inst.get_field<Il2CppObject *>("_skeleton");
        if (!skel)
            skel = body_inst.get_field<Il2CppObject *>("SkeletonRootJoint");
        if (!skel)
            return false;
        Il2CppObjectInstance sk(skel);
        unity::list *keys = sk.get_field<unity::list *>("_keys");
        unity::list *values = sk.get_field<unity::list *>("_values");
        if (!keys || !values || !keys->m_p_list_array || !values->m_p_list_array)
            return false;
        Il2CppArray *ka = keys->m_p_list_array;
        Il2CppArray *va = values->m_p_list_array;
        const size_t n =
            ka->max_length < va->max_length ? ka->max_length : va->max_length;

        // The needle is widened ONCE, here, instead of per entry below. It is a
        // compile-time literal at all four call sites ("Base HumanLCalf" and
        // friends), so the buffer cannot overflow in practice; it is bounded
        // anyway, and a suffix too long to fit returns false rather than
        // truncating into a match that is not the bone being asked for.
        constexpr size_t needle_max = 63;
        wchar_t needle_buf[needle_max + 1]{};
        size_t needle_len = 0;
        for (; suffix[needle_len] != '\0' && needle_len < needle_max; ++needle_len)
            needle_buf[needle_len] = static_cast<unsigned char>(suffix[needle_len]);
        if (suffix[needle_len] != '\0')
            return false;
        const std::wstring_view needle(needle_buf, needle_len);

        const auto key_str_elems = eft_api::il2cpp_array_range<Il2CppString *>(ka);
        for (size_t i = 0; i < n; ++i)
        {
            Il2CppString *key_str = key_str_elems[i];
            if (!key_str || key_str->length <= 0)
                continue;
            // Matched in place as UTF-16, with no conversion at all.
            //
            // This was `const std::string key = il2utils::conv_string(key_str)`,
            // and conv_string is conv_wstring followed by wide_to_utf8 -- so it cost
            // TWO heap allocations and a WideCharToMultiByte() call pair for every
            // entry in the Skeleton dictionary, per target, per frame, purely to do a
            // substring test. That is an unbounded allocation rate on a per-frame
            // path, which is worth removing on its own terms.
            //
            // What it is NOT worth is overstated, so the measurement is here: over a
            // 67-entry dictionary modelled on EFT's rig, the old path cost 1.40-1.51
            // us per call against 0.24-0.26 us now, so 5.8x. At ~122 calls/s and a
            // candidate or two per frame that is roughly 17 ms/s -- about 0.03% of a
            // core. The 2026-10-01 capture put the whole aimbot wall check at 0.18%,
            // so this was never the CPU sink, and claiming otherwise after reading
            // the code alone would have been wrong. It is an allocation removed from
            // a hot loop, not a fix for a frame-rate problem.
            //
            // Il2CppString already carries length + chars, so a wstring_view over it
            // is the same search with nothing allocated and nothing converted. A
            // UTF-16 needle finds exactly what the UTF-8 one did: the suffixes are
            // ASCII, and UTF-8 encodes ASCII as single bytes, so the two searches
            // agree on every input this can see.
            const std::wstring_view key(key_str->chars,
                static_cast<size_t>(key_str->length));
            if (key.find(needle) == std::wstring_view::npos)
                continue;
            Il2CppObject *transform = eft_api::il2cpp_array_elements<Il2CppObject *>(va, va->max_length)[i];
            if (!transform)
                return false;
            out = unity::transform_get_pos(transform);
            return std::isfinite(out.x);
        }
        return false;
    }

    /**
     * Gets a player bone field by name
     * @param pb The player bones object
     * @param field_name The name of the field to get
     * @param as_transform Whether to treat as transform
     * @param out Output vector for the position
     * @return true if successful, false otherwise
     */
    inline bool get_player_bone_field(Il2CppObject *pb, const char *field_name,
        const bool as_transform,
        unity::vector3 &out) {
        if (!pb || !pb->klass || !field_name)
            return false;
        const FieldInfo *field = il2utils::resolve_field(pb->klass, field_name);
        if (!field || field->offset <= 0)
            return false;
        Il2CppObject *bone_obj = nullptr;
        if (!il2utils::try_read_field<Il2CppObject *>(pb, field, bone_obj))
            return false;
        if (!bone_obj)
            return false;
        if (as_transform || std::strcmp(field_name, "Neck") == 0 || std::strcmp(field_name, "LeftPalm") == 0 || std::strcmp(field_name, "RightPalm") == 0)
        {
            out = unity::transform_get_pos(bone_obj);
            return std::isfinite(out.x);
        }
        return get_bifacial_pos(bone_obj, out);
    }

    /**
     * Resolves an aim bone position for a player
     * @param player_obj The player object
     * @param bone_idx The bone index to resolve
     * @param out Output vector for the position
     * @return true if successful, false otherwise
     */
    inline bool resolve_aim_bone(Il2CppObject *player_obj, const int bone_idx,
        unity::vector3 &out) {
        TA_ZONE_N("aimbot::resolve_aim_bone");
        if (!player_obj)
            return false;
        Il2CppObjectInstance player(player_obj);
        Il2CppObject *body = player.get_field<Il2CppObject *>("_playerBody");
        if (!body)
            return false;
        Il2CppObjectInstance body_inst(body);
        Il2CppObject *pb = body_inst.get_field<Il2CppObject *>("PlayerBones");
        if (!pb || !pb->klass)
            return false;

        bool ok = false;
        switch (bone_idx)
        {
        case 0:
            ok = get_player_bone_field(pb, "Head", false, out);
            break;
        case 1:
            ok = get_player_bone_field(pb, "Neck", true, out);
            break;
        case 2:
            ok = get_player_bone_field(pb, "Spine3", false, out);
            break;
        case 3:
            ok = get_player_bone_field(pb, "Pelvis", false, out);
            break;
        case 4:
            ok = get_player_bone_field(pb, "LeftShoulder", false, out);
            break;
        case 5:
            ok = get_player_bone_field(pb, "RightShoulder", false, out);
            break;
        case 6:
            ok = get_player_bone_field(pb, "LeftPalm", true, out);
            break;
        case 7:
            ok = get_player_bone_field(pb, "RightPalm", true, out);
            break;
        case 8:
            ok = get_player_bone_field(pb, "LeftThigh2", false, out);
            break;
        case 9:
            ok = get_player_bone_field(pb, "RightThigh2", false, out);
            break;
        case 10:
            ok = get_skeleton_suffix_pos(player_obj, "Base HumanLCalf", out);
            break;
        case 11:
            ok = get_skeleton_suffix_pos(player_obj, "Base HumanRCalf", out);
            break;
        case 12:
            ok = get_skeleton_suffix_pos(player_obj, "Base HumanLFoot", out);
            break;
        case 13:
            ok = get_skeleton_suffix_pos(player_obj, "Base HumanRFoot", out);
            break;
        default:
            ok = get_player_bone_field(pb, "Head", false, out);
            break;
        }
        return ok;
    }

    /**
     * Moves the mouse by specified delta values
     * @param dx Horizontal delta
     * @param dy Vertical delta
     */
    inline void move_mouse(int dx, int dy) {
        INPUT input = {0};
        input.type = INPUT_MOUSE;
        input.mi.dx = dx;
        input.mi.dy = dy;
        input.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &input, sizeof(INPUT));
    }

    /**
     * Performs aim assistance by moving mouse towards target
     * @param target Target screen position
     * @param screen_center Screen center position
     * @param smoothing Smoothing factor
     */
    inline void aimbot(unity::vector2 target, unity::vector2 screen_center, float smoothing) {
        float dx = (target.x - screen_center.x) / smoothing;
        float dy = (target.y - screen_center.y) / smoothing;

        if (fabsf(dx) < 0.5f && fabsf(dy) < 0.5f) return;

        move_mouse((int)dx, (int)dy);
    }
} // namespace aimbot_bones

/// THE AIM STATE, as one value.
///
/// It was four loose globals -- `target_store`, `target_valid`,
/// `shot_aim_point`, `shot_aim_valid` -- carrying ONE contract between
/// them:
///
///     if (shot_aim_valid) then shot_aim_point is the ballistic point for
///     the CURRENT target_store, in the CURRENT frame.
///
/// The contract was maintained in FIVE separate places, and they did not all
/// agree. The `aim_type == 0` branch cleared `target_store` and
/// `target_valid` but NOT `shot_aim_valid` -- which was safe only because
/// the hook's `if (target_valid)` gate happened to cover it. That is a
/// second, implicit invariant, and it is exactly the kind that breaks when
/// someone adds a third reader.
///
/// So it is one value now, and the contract is a value rather than a
/// convention. The two points are still separate FIELDS, because they mean
/// different things -- the marker goes on the target, the shot is aimed at
/// the ballistic point -- but they are cleared together, so they cannot
/// disagree.
///
/// `player_pos` and `fireport_pos` are NOT in here, and that is a scoping
/// decision rather than an oversight. Neither carries the contract:
/// `player_pos` is a world observation that four modules read (EspModule
/// alone has 47 references), so folding it into the aimbot's aim state
/// would make every one of them depend on the aimbot; and `fireport_pos`
/// is a position, published by the frame path and read by the wall check,
/// with no validity flag of its own to keep in step.
struct aim_state {
    /// Stores the target position for aimbot.
    unity::vector3 target = {};
    /// Where the SHOT has to be aimed, which is not where the target is.
    ///
    /// The bullet is a projectile: it leaves the muzzle along the shot
    /// direction and then falls, so the direction that puts it on the target
    /// is raised above the line to the target. This is that raised point.
    ///
    /// It is a SEPARATE field from `target` because that one means "the
    /// target": the aim marker is drawn there, and magic-bullet mode
    /// teleports the bullet there. Pointing either of those at the ballistic
    /// point would float the marker above the enemy and put a teleported
    /// bullet in the air.
    unity::vector3 shot_aim = {};
    /// True when there is a target at all.
    bool target_valid = false;
    /// False means "no solve": the shot is aimed at `target`, which is what
    /// the aimbot did before the trajectory solve existed.
    bool shot_aim_valid = false;
    /// The frame this state was published in.
    ///
    /// The hook runs on a DIFFERENT TICK from the frame path that filled
    /// this (see the note at the hook: "computed in gameworld_update (a
    /// different tick)"), so the aim point is at least one frame old by the
    /// time the shot uses it. That is inherent -- the shot happens when the
    /// player pulls the trigger -- and the stamp makes it CHECKABLE rather
    /// than assumed: a reader can see how old the answer it is aiming with
    /// is, and a publisher can see that it published at all.
    ///
    /// Zero means "never published", which is what the state reads as
    /// before the first frame.
    ///
    /// AND IT CANNOT ANSWER THE QUESTION IT WAS ADDED FOR, which was measured
    /// rather than assumed: the counter is advanced on the same update that
    /// publishes this state, so this stamp is always equal to the counter at
    /// the next shot and the difference is zero every time. `published_ms`
    /// below is the stamp that actually moves, and that is the one the shot
    /// line prints.
    unsigned int frame = 0;

    // WHAT THE HOOK NEEDS TO SOLVE THE TRAJECTORY AGAIN, AT THE MOMENT OF
    // THE SHOT.
    //
    // The published aim point is anchored to the fireport the FRAME solve
    // used, and that fireport is a CACHED read -- the cache's TTL is 500 ms,
    // and a shooter moving at 10 m/s is five metres from where the solve
    // thinks it is. The bullet starts at the game's own shot position, so a
    // trajectory solved from a stale origin lands metres from the target.
    //
    // So the hook re-solves, from the origin the game hands it, and these
    // are the inputs that solve needs. They are published rather than passed
    // because the hook runs on a different tick, on a different call path,
    // and a published value is the only thing that can cross that.
    ///
    // `shot_tof` is the frame solve's flight time, and it is in the per-shot
    // log line so the time of flight can be compared with the range.
    float shot_tof = 0.f;
    /// The round's muzzle velocity and ballistic coefficient: the two numbers
    /// the trajectory solve cannot do without.
    float muzzle_velocity = 0.f;
    float bullet_bc = 0.f;

    /// When `shot_aim` was published, in GetTickCount64 milliseconds.
    ///
    /// This is what the shot line reports as `age`, and it exists because
    /// `frame` cannot do the job it was documented to do: the frame counter is
    /// advanced on the SAME update that publishes this state, so
    /// `frame_counter_ - frame` is zero on every shot by construction. Time
    /// moves between the publish and the trigger; a frame count taken from the
    /// publishing frame does not.
    unsigned long long published_ms = 0;

    /// The lead the pick phase applied, and the target velocity it came from.
    ///
    /// Published for the shot line because "the shot missed" and "the shot
    /// missed because no lead was applied to a moving target" are different
    /// bugs, and only the second one is fixed by a knob. Velocity tracking is
    /// OFF by default, so the common case on a running target is a lead of
    /// zero -- and until it is printed, that is invisible.
    unity::vector3 lead = {};
    unity::vector3 target_velocity = {};

    /// The target's horizontal speed, in m/s: the magnitude the lead was
    /// computed from, so the log can be read without the vector.
    float target_speed = 0.f;
};

/// The aim state. One instance, because a second would be a second thing
/// that can disagree with the first.
inline aim_state aim = {};

/// The shot hook's own counters: the shots it re-solved, and the ones it
/// could not.
///
/// They are in the per-shot log line, because "the re-solve never ran" and
/// "the re-solve ran and its answer was unusable" are different bugs with
/// the same symptom.
inline unsigned long long g_shot_resolved = 0;
inline unsigned long long g_shot_resolve_failed = 0;

// ---- the impact trace -------------------------------------------------------
//
// WHAT THIS IS FOR. "The shots miss at long range" is a claim the existing log
// cannot settle: it prints the INTENTION (origin, target, direction) and never
// the outcome. So a fired shot is traced from the moment the game is handed a
// direction until its own bullet reports where it went, and one line per shot
// carries both -- the aim point we chose and the point the bullet reached.
//
// WHY THE BULLET IS TRACED RATHER THAN PREDICTED. EFT.Ballistics.Shot is the
// game's own bullet: it integrates the trajectory itself, it is the thing that
// raycasts each step, and it is the only object that knows where the bullet
// stopped. Reading it means the log reports what happened rather than what our
// model says should have happened.

/// How long a fired shot has to show up before the trace gives up on it.
///
/// A trace that never matched must not stay armed: the next bullet to come
/// along would be compared against the previous shot's aim point and logged
/// under it. One second is many frames and a whole flight for a rifle round.
inline constexpr unsigned long long kShotMatchWindowMs = 1000;

/// How long a MATCHED shot may fly before the trace gives up. AmmoLifeTime is
/// in the same units as Shot.GetTimeSinceShot (seconds) and is single-digit,
/// so 20 s is past any round's life plus slack for a stalled frame.
inline constexpr unsigned long long kShotTraceLifeMs = 20000;

/// The one shot currently being traced.
///
/// The match is by GEOMETRY because InitiateShot does not hand back the Shot
/// object -- the game creates it inside its own call -- so our bullet has to be
/// recognised among the ones in flight. Direction alone would be ambiguous (a
/// bot can fire the same way); direction PLUS "it left from here" is not, and
/// it is checked at the bullet's first tick, where it has moved one step.
struct shot_trace_state {
    bool armed = false;
    /// The Shot instance this arm matched, or null while still looking.
    Il2CppObject *shot = nullptr;
    /// The position the game was handed as the shot's own -- the one magic
    /// bullet mode rewrites to put a bullet on a target, which is how we know
    /// it is the origin rather than a reference point.
    unity::vector3 origin = {};
    /// The fireport the SAME call carried. Printed beside `origin` because the
    /// two are 0.3-0.5 m apart, and that distance is the parallax the re-solve
    /// used to carry: it solved from this point until 2026-11-08, while the
    /// bullet starts at `origin`. The log keeps both so the offset stays
    /// measurable, and a re-solve that slipped back to the fireport would show
    /// the miss it used to.
    unity::vector3 fireport = {};
    /// The aim point at the moment of the shot: `aim.target`, the led point.
    unity::vector3 aim = {};
    /// The direction the bullet was actually given.
    unity::vector3 direction = {};
    /// The round's law, copied. It is two floats and a pointer to the table
    /// read once from Shot.G1, so the copy is cheap and stays valid.
    ballistics::drag_law law = {};
    float velocity = 0.f;
    float bc = 0.f;
    /// GetTickCount64 at the arm. The game's bullet tick runs on the same
    /// thread as this hook, so a wall clock is enough to bound the search.
    unsigned long long armed_ms = 0;
    /// How old the aim point was when the shot used it, in milliseconds. The
    /// frame stamp cannot answer this: the frame counter advances on the same
    /// update that publishes the aim, so the difference is structurally zero.
    unsigned long long aim_age_ms = 0;
};
inline shot_trace_state trace = {};

// The Shot object's own readback, resolved once in init(). Function pointers
// rather than a per-tick method lookup: this runs for every bullet in the air,
// bot ones included.
using shot_vec3_getter = unity::vector3* (*)(unity::vector3*, Il2CppObject *);
using shot_bool_getter = bool (*)(Il2CppObject *);
using shot_float_getter = float (*)(Il2CppObject *);
using shot_int_getter = int (*)(Il2CppObject *);
using shot_object_getter = Il2CppObject *(*)(Il2CppObject *);

inline il2utils::resolved_method<shot_vec3_getter> shot_position;    // get_CurrentPosition
inline il2utils::resolved_method<shot_vec3_getter> shot_direction;   // get_CurrentDirection
inline il2utils::resolved_method<shot_vec3_getter> shot_hit_point;   // get_HitPoint
inline shot_bool_getter shot_has_target = nullptr;  // get_HasAchievedTarget
inline shot_bool_getter shot_finished = nullptr;    // get_IsShotFinished
inline shot_float_getter shot_time = nullptr;       // get_GetTimeSinceShot
inline shot_int_getter shot_state = nullptr;        // get_BulletState
inline shot_object_getter shot_collider = nullptr;  // get_HitCollider

// The Shot getters return Unity Vector3 through IL2CPP's hidden sret buffer
// (RCX = buffer, RDX = this), not by value. read_shot_vector keeps the by-value
// public shape the call sites read, while the resolved_method appends the
// trailing MethodInfo* and writes the buffer.
inline unity::vector3 read_shot_vector(const il2utils::resolved_method<shot_vec3_getter>& fn,
    Il2CppObject *shot) {
    unity::vector3 v{};
    if (fn.get()) fn(&v, shot);
    return v;
}

/// Field offsets on Shot, resolved once in init(); 0 means "not resolved".
///
/// `HittedBallisticCollider` is the game's OWN answer to "what did this bullet
/// hit" -- the value HandleCollision stores before the round is degraded and
/// fragmented. Reading the field is one load; asking GetComponent again for a
/// hit that has already happened is a managed call for the same answer.
/// `PenetrationPower` is read at the same moment so the round's own number sits
/// beside the cover's, which is the comparison the penetration rule makes.
/// `Parent` is the Shot this round continued AS after its first contact was
/// survived -- set in Init, so a child carries it from the moment it exists.
/// It is what makes the continuation findable: the child's own object is
/// created inside the game's Tick, not handed back through any call we make.
inline size_t shot_hitted_offset = 0;
inline size_t shot_power_offset = 0;
inline size_t shot_parent_offset = 0;

/// One load off a resolved offset. The offset is validated at resolve time and
/// by the 0 sentinel here; there is nothing else to get wrong.
inline Il2CppObject *shot_read_object(Il2CppObject *shot, size_t offset) {
    if (!shot || offset == 0)
        return nullptr;
    return *reinterpret_cast<Il2CppObject **>(reinterpret_cast<char *>(shot) + offset);
}

inline float shot_read_float(Il2CppObject *shot, size_t offset) {
    if (!shot || offset == 0)
        return 0.f;
    return *reinterpret_cast<float *>(reinterpret_cast<char *>(shot) + offset);
}

/// EFT.Ballistics.Shot.EBulletState, by value. The state is the game's verdict
/// on the FIRST collider the round met: StopHit means it did not get through,
/// and the other three name what it turned into instead.
inline const char *shot_state_name(int state) {
    switch (state) {
    case 0: return "flying";
    case 1: return "deviation";
    case 2: return "ricochet";
    case 3: return "fragmentation";
    case 4: return "stop";
    default: return "?";
    }
}

inline Il2CppObject *shot_parent_of(Il2CppObject *shot) {
    return shot_read_object(shot, shot_parent_offset);
}

/// What a round met when it stopped, read once and used by both reports: the
/// parent's first contact and the child's own end answer the same question
/// about the same kind of event.
///
/// The collider name is read only for a real hit: HitCollider is the pooled
/// RaycastHit's collider, and a round that expired by lifetime never wrote one,
/// so asking there would name whatever the previous round left in it.
struct contact_info {
    std::string hit_on = "?";
    float level = 0.f;
    float chance = 0.f;
    float power = 0.f;
};

inline contact_info read_contact(Il2CppObject *shot, bool hit) {
    contact_info out;
    if (hit && shot_collider) {
        if (Il2CppObject *collider = shot_collider(shot); collider != nullptr) {
            if (Il2CppObject *go = unity::component_get_game_object(collider))
                out.hit_on = unity::get_name(go);
        }
    }
    if (Il2CppObject *ballistic = shot_read_object(shot, shot_hitted_offset);
        ballistic != nullptr) {
        skeleton_vis::ballistic_penetration pen;
        if (skeleton_vis::try_read_ballistic_penetration(ballistic, pen)) {
            out.level = pen.penetration_level;
            out.chance = pen.penetration_chance;
        }
    }
    out.power = shot_read_float(shot, shot_power_offset);
    return out;
}

/// THE CHILD-SHOT FOLLOWER.
///
/// A Shot ends at its FIRST non-ignored collider; the round's continuation is a
/// CHILD Shot created in CreateFragments, starting at the parent's HitPoint with
/// `Parent = this`. So a round that went through a tent and reached a man is two
/// objects, and the trace above reports only the first of them -- "hit a tent,
/// state=deviation" is the same line whether the round then struck the target
/// or died in the dirt ten metres later. Following the link is the only way to
/// tell those apart, and it is the question the long-range misses left open.
///
/// A small fixed ring rather than one slot, because rounds overlap: the measured
/// cadence bottoms out at 0.11 s while a child lives a whole flight, so one slot
/// would drop the earlier answer as soon as the next shot was fired.
///
/// Shot objects are POOLED. A slot that waits too long could be pointed at a
/// recycled object that happens to look like a continuation, so two guards ride
/// along: the child must still be the object handed to Tick, and its
/// GetTimeSinceShot must never go backwards.
inline constexpr unsigned long long kChildWaitMs = 150;

/// A child starts at the parent's HitPoint and has already taken one step by the
/// time it is first ticked. Twelve metres covers a step at rifle speed even
/// through a long frame, and is far smaller than the distance to any other
/// bullet's start.
inline constexpr float kChildJoinRadius = 12.f;
inline constexpr int kChildSlots = 4;

struct child_watch {
    /// -1 free, 0 waiting for the child, 1 following it.
    int phase = -1;
    Il2CppObject *parent = nullptr;
    Il2CppObject *child = nullptr;
    int parent_state = -1;
    unity::vector3 contact = {};
    unity::vector3 origin = {};
    unity::vector3 aim = {};
    float last_tof = -1.f;
    unsigned long long contact_ms = 0;
};
inline child_watch child_watches[kChildSlots] = {};
inline bool child_watching = false;

/// Arms the follower for a parent whose contact spawned a continuation. Only
/// states 1/2/3 do -- CreateFragments sets them in its three branches -- while
/// StopHit is the game saying the round did not get through, so waiting on it
/// would only buy one timeout line per wall hit.
///
/// `w.parent` stays readable after the trace is cleared because the game keeps a
/// parent alive until its fragments finish (AreAllFragmentsFinished gates the
/// pool return), which is exactly as long as this slot needs it.
inline void begin_child_watch(Il2CppObject *shot, int state,
                              const unity::vector3 &contact) {
    if (state < 1 || state > 3)
        return;
    // With no Parent offset every lookup would answer "no parent", and that
    // would print "none within" about a round we simply cannot follow. Arm
    // nothing; init() has already warned.
    if (shot_parent_offset == 0)
        return;
    child_watch *slot = nullptr;
    for (child_watch &w : child_watches)
        if (w.phase < 0) {
            slot = &w;
            break;
        }
    if (!slot) {
        // Every slot busy: take the one that has waited longest.
        slot = &child_watches[0];
        for (child_watch &w : child_watches)
            if (w.contact_ms < slot->contact_ms)
                slot = &w;
    }
    *slot = child_watch{};
    slot->phase = 0;
    slot->parent = shot;
    slot->parent_state = state;
    slot->contact = contact;
    slot->origin = trace.origin;
    slot->aim = trace.aim;
    slot->contact_ms = GetTickCount64();
    child_watching = true;
}

/// Ticked for every bullet in the air, like the trace, and for the same reason:
/// the child is one of them and nothing else knows where it went.
inline void child_watch_tick(Il2CppObject *shot) {
    if (!child_watching)
        return;
    // The parent report is gated on the log being on, so a watch only exists
    // while it was. If the toggle is flipped mid-flight, drop them rather than
    // hold a watch nobody will print.
    if (!logger::debug_enabled()) {
        for (child_watch &w : child_watches)
            w.phase = -1;
        child_watching = false;
        return;
    }
    const unsigned long long now_ms = GetTickCount64();
    bool busy = false;

    for (child_watch &w : child_watches) {
        if (w.phase < 0)
            continue;
        busy = true;

        if (w.phase == 0) {
            if (now_ms - w.contact_ms > kChildWaitMs) {
                logger::debug(
                    "shot continued: none within {} ms after a {}-state contact "
                    "at ({:.2f}, {:.2f}, {:.2f})",
                    kChildWaitMs, shot_state_name(w.parent_state), w.contact.x,
                    w.contact.y, w.contact.z);
                w.phase = -1;
                continue;
            }
            if (shot == w.parent || shot_parent_of == nullptr ||
                shot_position.get() == nullptr)
                continue;
            if (shot_parent_of(shot) != w.parent)
                continue;
            if (!(unity::length(read_shot_vector(shot_position, shot) - w.contact) <= kChildJoinRadius))
                continue;
            w.child = shot;
            w.phase = 1;
            w.last_tof = shot_time != nullptr ? shot_time(shot) : -1.f;
            continue;
        }

        if (shot != w.child)
            continue;
        if (shot_has_target == nullptr || shot_finished == nullptr ||
            shot_time == nullptr || shot_hit_point.get() == nullptr ||
            shot_position.get() == nullptr) {
            w.phase = -1;
            continue;
        }
        const float tof = shot_time(shot);
        if (tof < w.last_tof) {
            // The object was recycled: this is a different round wearing the
            // same address, and its flight is not ours to report.
            w.phase = -1;
            continue;
        }
        w.last_tof = tof;

        const bool hit = shot_has_target(shot);
        if (!hit && !shot_finished(shot))
            continue;

        const unity::vector3 point = hit ? read_shot_vector(shot_hit_point, shot) : read_shot_vector(shot_position, shot);
        const int state = shot_state ? shot_state(shot) : -1;
        const contact_info c = read_contact(shot, hit);
        logger::debug(
            "shot continued: parent_state={} after={} ms "
            "from=({:.2f}, {:.2f}, {:.2f}) point=({:.2f}, {:.2f}, {:.2f}) "
            "moved={:.1f} from_muzzle={:.1f} aim_gap={:.2f} tof={:.3f} "
            "hit={} state={} hit_on=\"{}\" level={:.0f} chance={:.2f} power={:.0f}",
            shot_state_name(w.parent_state), now_ms - w.contact_ms, w.contact.x,
            w.contact.y, w.contact.z, point.x, point.y, point.z,
            unity::length(point - w.contact), unity::length(point - w.origin),
            unity::length(point - w.aim), tof, hit, shot_state_name(state),
            c.hit_on, c.level, c.chance, c.power);
        w.phase = -1;
    }

    if (!busy)
        child_watching = false;
}

/// The frame counter the aim state's stamp comes from.
///
/// It counts FRAMES, not time: the question the stamp answers is "how many
/// frames old is the answer I am aiming with", and that is a frame count.
/// It advances once per gameworld_update, on the game thread, which is the
/// only thread that writes the aim state.
inline unsigned int frame_counter_ = 0;

/// Stores the player's position
inline unity::vector3 player_pos = {};
/// Stores the local player's fireport (muzzle) position, refreshed per world tick
inline unity::vector3 fireport_pos = {};
/// counter for dumping player pos
inline int counter = 0;
/// Stores the local player object (stable during raid). PINNED (il2cpp::gchandle_owner)
/// so the Unity 6 GC cannot collect the local player while the aimbot's per-frame reads
/// (fireport, visibility origin, ammo cache) still hold it. Release-on-change:
/// gameworld_update re-pins when the player changes and application_update releases it
/// on !is_in_raid, so it is not a permanent leak.
inline il2cpp::gchandle_owner local_player_store;
/// The LIVE aim type, published atomically by PublishedSelectValue and read by
/// hk_initiate_shot: 0 = none, 1 = magic bullet (teleport), 2 = magic aim,
/// 3 = aimbot. It replaces the per-tick `should_tp_bullet` bool, which was
/// written only in gameworld_update and therefore lagged the render thread's
/// toggle by a full tick: a shot fired in that window teleported while the
/// marker had already disappeared (draw_overlay reads aim_type directly).
inline std::atomic<int> g_aim_type{0};

// The local-player identity the SHOT hook redirects on: the game's own
// MainPlayer read LIVE from the world being ticked, plus the stable
// server-assigned raid id so a recycled pointer cannot pass.
//
// `local_player_store` is now PINNED (il2cpp::gchandle_owner), so the GC cannot
// collect it out from under the per-frame reads -- but it is still written every
// world tick and never bound to the world it came from. Across a raid/transit
// boundary the game tears the old world down while `is_in_raid` can still read
// true (a transit never clears it, and application_update only clears the cache
// on !is_in_raid), so the pointer can still be stale -- just not GC-freed.
// Caching the WORLD with the player was not enough either: gameworld_update
// republished the OLD world with the NEW world_epoch before the old world was
// torn down, so the epoch check passed while MainPlayer was read from a torn-down
// -- and later recycled -- world. live_local_player() below therefore reads
// MainPlayer from game_state::live_game_world (the world the CURRENT tick belongs
// to, published at the top of hk_game_world_do_world_tick before any shot can
// fire), and the shot gate confirms the pointer with the raid id.

// EFT.Player.get_RaidId, resolved once in init(). Both the local player and any
// FirearmController's _player are Player objects, so this is the same
// server-assigned id space for both; unlike a raw pointer it survives recycling.
// Game-thread-only like local_player_store: written by gameworld_update and read
// by hk_initiate_shot, both on the game thread.
using player_raid_id_getter = int (*)(Il2CppObject *, const MethodInfo *);
inline player_raid_id_getter player_raid_id = nullptr;
inline const MethodInfo *player_raid_id_mi = nullptr;
inline int local_player_raid_id = 0;
// Cache for local_player_raid_id: the raid id is constant per gameworld (and the
// local player object does not change within a raid), so it is re-read only when
// game_state::world_epoch changes, not every tick. Game-thread-only, like
// local_player_raid_id itself.
inline unsigned long long local_player_raid_id_world_epoch = 0;

/// Function signature for the original initiate_shot method.
///
/// The three Vector3 parameters are passed BY REFERENCE on x64: the caller
/// hands the callee POINTERS, not 12-byte values. Verified against the ISIL
/// dump of `EFT.Player+FirearmController.InitiateShot` for build
/// 1.3.5.1.48982 -- the callee's own prologue reads `shotPosition` from r9 and
/// `shotDirection`/`fireportPosition` from the stack, all three as pointers it
/// dereferences (`movsd xmm0, qword ptr [r9]` etc.). The hook therefore takes
/// them as pointers and writes its redirect back through those same pointers,
/// so the shot the game actually fires is the shot the redirect produced.
///
/// The trailing `const MethodInfo*` is the hidden argument every IL2CPP-managed
/// method receives (see il2utils.h). The trampoline must be handed the SAME one
/// the game passed in, not a leftover register/stack slot: a callee that
/// tail-reaches a shared-generic wrapper dereferences that slot as its own
/// MethodInfo*, which is the 2026-10-08 AV shape.
using initiate_shot_sig = void (*)(Il2CppObject *, Il2CppObject *,
    Il2CppObject *, unity::vector3 *, unity::vector3 *, unity::vector3 *, int,
    float, const MethodInfo *);
/// Original initiate_shot function pointer
inline initiate_shot_sig o_initiate_shot;

/// The live local player (GameWorld.MainPlayer), or nullptr when that cannot be
/// proven this shot.
///
/// This is the single correct source for the local-player identity on the shot
/// path. Other local-player stores exist -- `main_player_` in EspModule,
/// `g_local_player` in the optics pipeline and the grenade probe, and the
/// `MainPlayer` read in common_hooks.cpp -- and are aliases of the same object
/// that should migrate here (or to a shared eft_api accessor) rather than add a
/// second world/liveness rule.
///
/// MainPlayer is read from game_state::live_game_world, which
/// hk_game_world_do_world_tick sets to the world it is about to tick BEFORE the
/// game's own DoWorldTick runs. A shot fires inside that tick, so this is the
/// world the shot belongs to -- never a cached world left stale across a
/// raid/transit boundary. Returns null (fail closed) the moment the world or the
/// player is not provably live.
inline il2cpp::weak_link& live_local_player_link() {
    static il2cpp::weak_link link;
    return link;
}
// Strong pin for the live MainPlayer. The weak link above is the GC's own
// "collected?" oracle; this pin is the lifetime guarantee -- while it is held the
// collector cannot free (or move) the object, so the pointer the weak link resolves
// to stays valid for the duration of the shot. Re-acquired (old pin released, new
// pin taken) only when the player changes, and released on !is_in_raid by
// application_update -- never a permanent leak.
inline il2cpp::gchandle_owner& live_local_player_pin() {
    static il2cpp::gchandle_owner pin;
    return pin;
}
inline Il2CppObject *live_local_player() {
    Il2CppObject *world = game_state::live_game_world;
    if (!world) return nullptr;
    // The world is the one being ticked, but still observe-only check it: a shot
    // that somehow fires outside a tick sees a null or a torn-down world here,
    // and is_live_object refuses both without faulting on a poisoned object.
    if (!eft_api::is_live_object(world)) return nullptr;

    // MainPlayer fresh from that world (observe-only: a memoised resolve_field
    // plus one managed field read). The weak link gives the GC's own "collected?"
    // answer, and is_live_object is applied unconditionally so a recycled address
    // is still rejected.
    Il2CppObjectInstance world_instance(world);
    Il2CppObject *mp = world_instance.get_field<Il2CppObject *>("MainPlayer");
    if (!mp) return nullptr;
    // Re-acquire the weak link only when the MainPlayer pointer changed or the
    // current link is dead (collected): compare against get(), the GC's own
    // authoritative "still alive?" answer, NOT a cached raw pointer (a recycled
    // address would false-match and skip the re-acquire). On the steady state --
    // the same live MainPlayer shot after shot -- this is a single get_target
    // read with no il2cpp_gchandle_new_weakref / gchandle_free churn.
    il2cpp::weak_link &link = live_local_player_link();
    Il2CppObject *linked = link.get();
    if (linked != mp) {
        link = mp;
        linked = link.get();
    }
    if (!linked) return nullptr;
    if (!eft_api::is_live_object(linked)) return nullptr;
    // Pin the live MainPlayer so the GC cannot collect it out from under the
    // shot's managed reads. acquire() frees the old pin and takes a new one only
    // when the object differs, and no-ops on the steady state, so this is one
    // plain pointer compare per shot.
    live_local_player_pin() = linked;
    return linked;
}

/**
 * Hook function for initiate_shot that modifies shot behavior
 * @param instance The FirearmController instance
 * @param weapon The weapon object
 * @param ammo The ammo object
 * @param shot_position The shot position (by reference)
 * @param shot_direction The shot direction (by reference)
 * @param fireport_position The fireport position (by reference)
 * @param chamber_index The chamber index
 * @param overheat The overheat value
 * @param method_info The hidden trailing MethodInfo*, forwarded to the original
 */
inline void hk_initiate_shot(Il2CppObject *instance, Il2CppObject *weapon,
    Il2CppObject *ammo, unity::vector3 *shot_position_ptr,
    unity::vector3 *shot_direction_ptr,
    unity::vector3 *fireport_position_ptr,
    int chamber_index, float overheat, const MethodInfo *method_info) {
    // ZONED 2026-10-04, and this function had NO zone at all until now.
    //
    // Why that mattered: it is the only aimbot path that runs on the game's shot
    // rather than on our frame, so it is invisible in every capture taken so far.
    // A capture that showed the aimbot costing nothing and the game hitching could
    // not distinguish "the aimbot did not cause it" from "the aimbot caused it here".
    //
    // It also re-derives the fireport at `:initiate_shot:fireport` below, and that
    // call is **NOT** covered by the `hands_not_firearm` gate added to
    // `gameworld_update` -- the gate is local to that function. So the one call
    // measured at 40-72 ms per invocation during a loading screen is still
    // reachable from here. That is deliberate for now: a shot during a load is not
    // a thing a player does, and the gate's evidence is about the per-frame path.
    // Zoned rather than changed, so a capture can say how often this is actually
    // hit before anyone decides whether it needs one.
    TA_ZONE_N("aimbot::initiate_shot");

    // The three Vector3 arguments arrive as POINTERS (see initiate_shot_sig
    // above). The redirect below works on value copies and then writes the
    // result back through those pointers, so a rewritten shot is handed to the
    // game's own argument memory rather than dropped on a stack temporary.
    unity::vector3 shot_position = *shot_position_ptr;
    unity::vector3 shot_direction = *shot_direction_ptr;
    unity::vector3 fireport_position = *fireport_position_ptr;

    // THE LIVE AIM TYPE, read once and atomically. The teleport/redirect choice
    // must be the user's setting at the moment of the shot, not a per-tick
    // cache: gameworld_update publishes AFTER the game tick (common_hooks.cpp
    // calls o_game_world_do_world_tick before dispatching the module updates),
    // so a cached copy lags the render thread's toggle by a full tick -- while
    // draw_overlay reads aim_type directly and drops the marker on the very
    // next frame. A shot in that window teleported with no marker on screen.
    //
    // `g_aim_type` is published by PublishedSelectValue on every path that can
    // change the dropdown (draw / set / set_value), so this read is the LIVE
    // toggle, atomically, and the same value the marker was gated on.
    const int live_aim_type = g_aim_type.load(std::memory_order_relaxed);

    // The whole redirect -- teleport AND re-aim -- is gated on "a mode is
    // selected", not merely on the stale `aim.target_valid`. A target picked
    // while magic bullet was on must not keep redirecting shots after the mode
    // is set back to None.
    //
    // AND it fails closed on a target that is not a real point. `aim.target`
    // is cleared to {0,0,0} whenever no target is picked, so a zero (or
    // non-finite) target with `target_valid` still set is a stale publish, not
    // an aim point: teleporting to it puts the bullet at the world origin and
    // re-aiming at it normalises garbage, and either way the shot disappears.
    const bool target_present = aim.target_valid
        && !(aim.target.x == 0.f && aim.target.y == 0.f && aim.target.z == 0.f)
        && std::isfinite(aim.target.x)
        && std::isfinite(aim.target.y)
        && std::isfinite(aim.target.z);

    if (target_present && live_aim_type != 0)
    {
        // Only redirect the LOCAL player's shots. The identity is the game's own
        // MainPlayer, read live and fail-closed (see live_local_player), never the
        // per-frame `local_player_store` cache, which a world transition can leave
        // pointing at a freed -- and later recycled -- object.
        Il2CppObject *player_obj = nullptr;
        {
            // `get_field("_player")` is a memoised resolve_field plus one managed
            // read. Its own zone because this is the only place the shot path
            // resolves anything at all, and "the redirect never fired" and "the
            // redirect fired and was slow" are different bugs with the same symptom.
            TA_ZONE_N("aimbot::initiate_shot:player_field");
            Il2CppObjectInstance hands_controller_instance(instance);
            player_obj = hands_controller_instance.get_field<Il2CppObject *>("_player");
        }
        Il2CppObject *live_player = live_local_player();

        // Pointer agreement alone is not enough: a recycled pointer can coincide
        // with MainPlayer while naming a different Player. Confirm with the stable
        // server-assigned raid id when it is resolvable; disagreeing ids fail
        // closed. When the id cannot be read, the live-world pointer match above
        // is the answer.
        bool is_local_shot = player_obj != nullptr && live_player != nullptr
            && player_obj == live_player;
        if (is_local_shot && player_raid_id != nullptr && local_player_raid_id > 0)
        {
            const int shooter_id = player_raid_id(player_obj, player_raid_id_mi);
            if (shooter_id > 0 && shooter_id != local_player_raid_id)
                is_local_shot = false;
        }

        if (is_local_shot)
        {
            // A round left the gun: the weapon snapshot's counts are stale.
            // Dirties the store so the next try_read heals instead of serving.
            eft_api::weapon_state::note_shot();
            if (live_aim_type == 1)
            {
                {
                    // Spawn slightly above aim point, fire downward through the body part.
                    TA_ZONE_N("aimbot::initiate_shot:tp_bullet");
                    shot_position = aim.target;
                    shot_position.y += 0.08f;
                    shot_direction = {0.f, -1.f, 0.f};
                    fireport_position = aim.target;
                }
            }
            else
            {
                // AdjustShotVectors runs BEFORE this hook, not after it: the
                // caller FirearmController.Shot (and LauncherShot) invoke
                // AdjustShotVectors and only THEN call InitiateShot. It already
                // moved `shot_position` back by `direction * WeaponLn/5` -- and,
                // when ShotNeedsFovAdjustments && RibcageScaleCurrent < 1, applied
                // FovShotCompensation.SkewPosition/SkewDirection -- using the
                // ORIGINAL weapon direction. The direction written below is
                // therefore NOT re-processed by AdjustShotVectors; it flows
                // straight to BallisticsCalculator.CreateShot -> Shot.Init, which
                // stores _velocity = direction * speed. A unit vector from
                // shot_position is exactly what the game consumes, so the plain
                // normalize() below (and the re-solve from shot_position) needs no
                // pre-compensation for AdjustShotVectors.
                //
                // THE SHOT LEAVES FROM `shot_position`, NOT FROM THE FIREPORT.
                //
                // `InitiateShot` carries two positions and they are 0.3-0.5 m
                // apart: `shot_position`, which `Shot.Init` uses as the bullet's
                // start, and `fireport_position`, the muzzle the tracer and the
                // shot report use. The direction below is a ray from the START,
                // so it is built from `shot_position`.
                //
                // This was solved from the fireport until 2026-11-08, and the
                // 2026-11-07 log measured what that cost. The bullet was aimed
                // along the fireport's line, which is parallel to the correct
                // line but offset by the perpendicular part of the origin
                // difference -- 0.1-0.25 m. At head height that is the width of
                // a head, so a marginal shot passed beside it and hit the wall
                // behind: 41 stopped shots with the target within 0.25 m of the
                // aim ray and the impact 2-30 m past it.
                //
                // The 0.4 m is not a guess. The game's own time of flight equals
                // the model integrated from `shot_position` to 0.000 ms over 461
                // shots at 5-15 m; from the fireport the model would be
                // 0.4/v = 0.4-0.6 ms long, which is 4-6x the printed resolution.
                // The bullet starts where `Shot.Init` puts it, and that is
                // `shot_position`.
                const unity::vector3& aim_at =
                    aim.shot_aim_valid ? aim.shot_aim : aim.target;
                const unity::vector3 to_target = aim_at - shot_position;
                {
                    TA_ZONE_N("aimbot::initiate_shot:direction");
                    // NB: use the free length()/normalize() — the free functions are
                    // the convention; the member length() was historically squared and
                    // member normalize() divided by it (both now return true length).
                    if (unity::length(to_target) > 1e-4f
                        && std::isfinite(to_target.x) && std::isfinite(to_target.y)
                        && std::isfinite(to_target.z))
                    {
                        // must be unit length: Shot.Init does _velocity = direction * speed
                        shot_direction = unity::normalize(to_target);
                    }
                }

                // THE RE-SOLVE, from the origin the bullet actually starts at.
                //
                // The aim point above is anchored to the fireport the FRAME
                // solve used, and that fireport is a CACHED read: the cache's
                // TTL is 500 ms, and a shooter moving at 10 m/s is five metres
                // from where the solve thinks it is. The bullet leaves the
                // game's own shot position, so a trajectory solved from a stale
                // origin lands metres from the target -- which is what "it
                // shot somewhere else" is.
                //
                // `shot_position` is that origin, and it is exact: it is the
                // argument the game itself is about to hand `Shot.Init`, at the
                // moment of the shot, with no managed read and no cache.
                //
                // And it is the SAME solve on the SAME inputs, so the frame
                // path's answer is not thrown away -- it is the reachability
                // check and the lead's time of flight, and this is that answer
                // taken from the right origin.
                if (aim.shot_aim_valid && aim.bullet_bc > 0.f
                    && aim.muzzle_velocity > 1.f)
                {
                    TA_ZONE_N("aimbot::initiate_shot:resolve");
                    const auto& g1 = ballistics_game::g1_table();
                    if (!g1.empty())
                    {
                        ballistics::bullet round;
                        round.ballistic_coefficient = aim.bullet_bc;
                        round.valid = true;

                        const ballistics::vec3 muzzle{
                            shot_position.x, shot_position.y, shot_position.z};
                        // The TARGET, which is the LED one: the frame path
                        // already shifted it by the target's own velocity
                        // times the time of flight, and the shot has to go
                        // where the target WILL be.
                        //
                        // (The frame path applies the same lead to the aim
                        // POINT, so this is the same intent with the lead and
                        // the drop taken together instead of one after the
                        // other.)
                        const ballistics::vec3 target{aim.target.x, aim.target.y, aim.target.z};
                        const auto sol = ballistics::solve(
                            muzzle, target, aim.muzzle_velocity,
                            ballistics::bullet_law(round, g1),
                            ballistics_game::gravity());
                        if (sol.valid)
                        {
                            shot_direction = unity::vector3{
                                sol.direction.x, sol.direction.y, sol.direction.z};
                            ++g_shot_resolved;
                        }
                        else
                        {
                            ++g_shot_resolve_failed;
                        }
                    }
                }
            }

            // ARM THE IMPACT TRACE.
            //
            // The game will not hand the Shot object back -- it creates it
            // inside its own call -- so what can be done here is to record what
            // the bullet was told, and let `hk_shot_tick` find the bullet that
            // matches and report where it went.
            //
            // ARMED WITH `shot_position`, not `fireport_position`: magic-bullet
            // mode rewrites `shot_position` to the target and the bullet appears
            // there, so that is the argument `Shot.Init` starts the bullet from.
            // Both are recorded, because the two are 0.3-0.5 m apart and the
            // per-shot line has to keep showing that apartness -- it is what made
            // the fireport-anchored solve wrong, and what a future change would
            // silently reintroduce.
            //
            // Not armed in magic-bullet mode: that shot is teleported to the
            // target and fired straight down, so it has no trajectory to
            // measure and its aim point is the target itself.
            //
            // Not armed with the log off either, and that is a cost rule, not a
            // style one: the trace exists only to print, and the search for its
            // bullet makes two managed calls on EVERY bullet tick while it is
            // armed -- bot bullets included. Nobody pays that for a line that
            // would be discarded.
            if (live_aim_type != 1 && logger::debug_enabled())
            {
                TA_ZONE_N("aimbot::initiate_shot:arm_trace");
                trace.armed = true;
                trace.shot = nullptr;
                trace.origin = shot_position;
                trace.fireport = fireport_position;
                trace.aim = aim.target;
                trace.direction = shot_direction;
                trace.velocity = aim.muzzle_velocity;
                trace.bc = aim.bullet_bc;
                trace.armed_ms = GetTickCount64();
                trace.aim_age_ms = aim.published_ms != 0
                    ? trace.armed_ms - aim.published_ms
                    : 0;
                const auto& g1 = ballistics_game::g1_table();
                if (!g1.empty() && aim.bullet_bc > 0.f)
                {
                    ballistics::bullet round;
                    round.ballistic_coefficient = aim.bullet_bc;
                    round.valid = true;
                    trace.law = ballistics::bullet_law(round, g1);
                }
                else
                {
                    trace.law = ballistics::drag_law{};
                }
            }

            // ONE LINE PER SHOT, and it is the line a miss can be judged
            // against.
            //
            // The frame path prints the INTENDED direction -- from the frame's
            // fireport -- and the bullet leaves along a different one, because
            // the origin the game fires from is not the origin the solve used.
            // A log that only prints the intention cannot show a miss, and
            // that is how a five-metre error in the ORIGIN stayed invisible.
            //
            // So this prints what the bullet actually does: the origin it
            // leaves from, the target, the direction, the range and the
            // round's speed. One line per shot is free; the frame path's line
            // is the one that had to be throttled.
            if (logger::debug_enabled())
            {
                const unity::vector3 to = aim.target - shot_position;
                logger::debug(
                    "shot: origin=({:.2f}, {:.2f}, {:.2f}) "
                    "fireport=({:.2f}, {:.2f}, {:.2f}) "
                    "target=({:.2f}, {:.2f}, {:.2f}) "
                    "dir=({:.4f}, {:.4f}, {:.4f}) range={:.1f} m v={:.0f} m/s "
                    "tof={:.3f} s age={} ms lead=({:+.2f}, {:+.2f}) tv={:.1f} m/s "
                    "resolved={}/{}",
                    shot_position.x, shot_position.y, shot_position.z,
                    fireport_position.x, fireport_position.y, fireport_position.z,
                    aim.target.x, aim.target.y, aim.target.z,
                    shot_direction.x, shot_direction.y, shot_direction.z,
                    unity::length(to), aim.muzzle_velocity, aim.shot_tof,
                    trace.aim_age_ms,
                    aim.lead.x, aim.lead.z, aim.target_speed,
                    g_shot_resolved, g_shot_resolve_failed);
            }

            // Persist the (possibly redirected) values back through the
            // by-reference arguments, then hand the game's own call the SAME
            // pointers it handed us.
            //
            // Gated on is_local_shot -- the exact condition under which a
            // redirect happened -- so a bot/NPC shot that reaches this hook
            // while a target is picked is a pure pass-through: its three
            // Vector3 arguments are left byte-for-byte as the game handed them
            // and the hook writes nothing to them. Writing the (unchanged)
            // values back on that pass-through was the only runtime store to
            // the game's shot memory outside a real redirect, and removing it
            // is what keeps the aimbot read-only toward every shooter but the
            // local player.
            *shot_position_ptr = shot_position;
            *shot_direction_ptr = shot_direction;
            *fireport_position_ptr = fireport_position;
        }
    }

    {
        // The game's own call. Zoned so the redirect above can be read as a
        // fraction of the hook rather than of the frame: this is where the time
        // goes when we are not the problem, and without it the hook's own cost and
        // the work it wraps are one number.
        TA_ZONE_N("aimbot::initiate_shot:game_call");
        o_initiate_shot(instance, weapon, ammo, shot_position_ptr,
            shot_direction_ptr, fireport_position_ptr, chamber_index, overheat,
            method_info);
    }
}

/// Original EFT.Ballistics.Shot.Tick(float).
using shot_tick_sig = void (*)(Il2CppObject *, float, const MethodInfo *);
inline shot_tick_sig o_shot_tick = nullptr;

/**
 * Where the traced bullet went.
 *
 * The game ticks every bullet in the air through this, bot bullets included, so
 * the first job is to recognise ours and the second is to do nothing at all for
 * anything else. The common case -- nothing armed -- is one branch, and there is
 * deliberately no Tracy zone on it: a zone here would be one per bullet per
 * frame, which is a row that measures the tracer rather than the game.
 *
 * The original is called FIRST and the state is read afterwards. Tick returns
 * early once a shot is finished, so the tick that finishes a bullet is the last
 * one it ever gets -- reading before the call would mean the finish is never
 * observed, and the trace would expire instead of reporting the hit.
 */
inline void hk_shot_tick(Il2CppObject *shot, float delta_time, const MethodInfo *method_info) {
    o_shot_tick(shot, delta_time, method_info);

    // Before the trace's own gate: a child belongs to a shot the trace has
    // already finished with, so this must run for every bullet regardless.
    child_watch_tick(shot);

    if (!trace.armed)
        return;
    // A matched bullet is the only one this arm will ever read.
    if (trace.shot != nullptr && shot != trace.shot)
        return;

    const unsigned long long now_ms = GetTickCount64();

    if (trace.shot == nullptr)
    {
        if (now_ms - trace.armed_ms > kShotMatchWindowMs)
        {
            logger::debug("shot trace: no bullet matched within {} ms "
                          "(dir=({:.3f}, {:.3f}, {:.3f}))",
                          kShotMatchWindowMs, trace.direction.x, trace.direction.y,
                          trace.direction.z);
            trace = {};
            return;
        }
        if (!shot_direction.get() || !shot_position.get())
        {
            trace = {};
            return;
        }
        // The bullet's first tick puts it one step (about 9 m at rifle speed)
        // along the launch direction, so both tests are loose on purpose: the
        // direction is the DIRECTION THE BULLET HAS, which already includes the
        // game's own dispersion, and that is exactly the quantity being
        // measured. A tight cone here would reject the shots worth reporting.
        const unity::vector3 d = read_shot_vector(shot_direction, shot);
        const unity::vector3 p = read_shot_vector(shot_position, shot);
        // get_CurrentDirection returns the launch direction (unit) only on the
        // first tick; from the second tick on it returns the step DISPLACEMENT
        // (a non-unit vector), so a raw dot against the armed unit direction is
        // a distance-scaled quantity, not a cosine. Normalise so `dot >= 0.99`
        // keeps meaning "within ~8 degrees of the launch ray" on every tick.
        const float dlen = unity::length(d);
        const float dot = dlen > 1e-6f
            ? (d.x * trace.direction.x + d.y * trace.direction.y
               + d.z * trace.direction.z) / dlen
            : 0.f;
        const float off = unity::length(p - trace.origin);
        if (!(dot >= 0.99f) || !(off <= 30.f))
            return;
        trace.shot = shot;
    }

    if (now_ms - trace.armed_ms > kShotTraceLifeMs)
    {
        logger::debug("shot trace: matched bullet never finished within {} ms",
                      kShotTraceLifeMs);
        trace = {};
        return;
    }

    if (!shot_has_target || !shot_finished || !shot_hit_point.get() || !shot_time)
        return;

    // A shot is reported once it is FINISHED, which is either a hit
    // (HasAchievedTarget) or the round's own lifetime running out. Until then
    // the bullet is still flying and there is nothing to say about it.
    const bool hit = shot_has_target(shot);
    if (!hit && !shot_finished(shot))
        return;

    if (!logger::debug_enabled())
    {
        trace = {};
        return;
    }

    // The impact point: the raycast hit when there was one, and the bullet's
    // last position when the round simply expired. HitPoint is a RaycastHit's
    // `point`, which is (0,0,0) until something is hit -- hence the split.
    const unity::vector3 point = hit ? read_shot_vector(shot_hit_point, shot) : read_shot_vector(shot_position, shot);
    const float tof = shot_time(shot);

    // WHAT THE ROUND MET, and whether the game let it through.
    //
    // `range` alone cannot separate a round that stopped in cover from one that
    // went through it and was never watched again: Tick ends this Shot at its
    // FIRST collider, and the continuation is a child Shot this trace does not
    // follow. BulletState is the game's own verdict on that first contact --
    // StopHit means it did not get through, the other three name what it
    // turned into -- and the collider's name with its own penetration numbers
    // says what it was and why.
    const int state = shot_state ? shot_state(shot) : -1;
    const contact_info c = read_contact(shot, hit);

    const ballistics::vec3 muzzle{trace.origin.x, trace.origin.y, trace.origin.z};
    const ballistics::vec3 aim_point{trace.aim.x, trace.aim.y, trace.aim.z};
    const ballistics::vec3 impact{point.x, point.y, point.z};
    const ballistics::vec3 dir{
        trace.direction.x, trace.direction.y, trace.direction.z};
    const auto rep = ballistics::describe_impact(muzzle, aim_point, impact, dir,
                                                 trace.velocity, trace.law,
                                                 ballistics_game::gravity());
    logger::debug(
        "shot landed: hit={} origin=({:.2f}, {:.2f}, {:.2f}) "
        "aim=({:.2f}, {:.2f}, {:.2f}) point=({:.2f}, {:.2f}, {:.2f}) "
        "range={:.1f} aim_range={:.1f} dy={:+.2f} dlat={:+.2f} miss={:.2f} "
        "model={} model_dy={:+.3f} impact_model_dy={:+.3f} "
        "tof={:.3f} model_tof={:.3f} v={:.0f} bc={:.3f} age={} ms "
        "state={} hit_on=\"{}\" level={:.0f} chance={:.2f} power={:.0f}",
        hit,
        trace.origin.x, trace.origin.y, trace.origin.z,
        trace.aim.x, trace.aim.y, trace.aim.z,
        point.x, point.y, point.z,
        rep.range_m, rep.aim_range_m, rep.dy, rep.dlat, rep.miss,
        // The model columns are the G1 flight only when there is a law. With no
        // table or no BC they are a vacuum parabola, which looks plausible and
        // is not the round's flight -- so the line says which it is rather than
        // letting a reader assume.
        trace.law.k > 0.f ? "g1" : "none",
        rep.model_dy, rep.impact_model_dy,
        tof, rep.model_tof, trace.velocity, trace.bc, trace.aim_age_ms,
        shot_state_name(state), c.hit_on, c.level, c.chance, c.power);

    // The round's own continuation, if it had one, so the line above is not the
    // last word on a penetrated shot.
    begin_child_watch(shot, state, point);
    trace = {};
}

class AimbotModule : public Module
{
  public:
    /// Constructor for AimbotModule
    AimbotModule();

    // Every config value below is a raw pointer owned by this object and created
    // in the constructor's member-init list, nowhere else. They carry `= nullptr`
    // defaults DELIBERATELY, and the reason is a crash rather than a style rule.
    //
    // On 2026-10-03 12:38:03 `show_cone` was declared here and dereferenced in
    // draw_overlay, but was missing from the constructor's init list. The i18n
    // key was already in every lang/*.json, the member was documented, and
    // draw_overlay and aim_cone_radius() were written -- everything except that
    // one line shipped. With no default initializer the member held INDETERMINATE
    // memory, and the first render frame in a raid read through it:
    // ACCESS_VIOLATION, READ of 0x50, AimbotModule::draw_overlay+0xCA, render
    // thread, via dxPresent11 -> draw_imgui -> menu::draw -> ModuleManager::apply.
    //
    // Two mistakes are separable here and both matter. The missing line is the
    // bug; the missing initializer is why the failure was undefined rather than
    // merely wrong. A raw pointer with no initializer is not null -- it is
    // whatever the allocator handed back -- so the same omission would next time
    // read through a wild address instead of faulting at 0x0. With `= nullptr`,
    // an omission is a deterministic null dereference at a known line.
    //
    // This is the lesson of the hook_method trap in docs/AGENTS_TODO.md §0, and it is
    // the same shape as §3.7's duplicate "Info" config id: fix the call site AND
    // make the mistake impossible to express. The init list in the .cpp is now
    // the single place these can be set and it names every one of them.

    /// Persistent, eviction-aware view of AllAlivePlayersList. Replaces the
    /// per-frame std::map<float, Il2CppObject*> that was cleared and rebuilt
    /// every frame (one node alloc/free per surviving player per frame). See
    /// target_registry.h for the eviction contract.
    aimbot::target_registry target_registry_;

    /// Select value for aim feature
    /// None / Magic Bullet / Aim Assist
    PublishedSelectValue *aim_type = nullptr;
    /**
     * Draw the filled dot on the locked target.
     *
     * SEPARATE from show_cone on purpose, and the two answer different questions:
     *
     *   show_cone  -> WHERE am I allowed to lock. A large outline marking the eligible
     *                 region around the reticle. It is a calibration aid, off by default,
     *                 and says nothing about whether anything is currently selected.
     *   show_target-> WHAT am I aiming at. One small marker on the chosen bone, inside
     *                 or outside that region, moving as the pick changes.
     *
     * Conflating them would make the common case unreadable: with the cone on and a
     * target locked, you want to see BOTH -- the circle to know your limits, the dot to
     * know your choice. Turning the cone off must not hide the dot, which is the one
     * that matters in a fight, and turning the dot off must not remove the circle, since
     * the circle is what tells you why a target is not being picked.
     */
    CheckboxValue *show_target = nullptr;
    /// Slider for target size
    FloatSliderEditableValue *target_size = nullptr;
    /**
     * Opacity multiplier for BOTH the target dot and the selection cone, 0..1.
     *
     * A separate control from target_color's own alpha, which does work -- the shared
     * picker is a ColorEdit4 with AlphaPreviewHalf and GetColorU32 packs the alpha
     * byte -- but it is buried in a popup with no numeric readout, which is a poor way
     * to dial an overlay you are trying to see through. This is the slider form of the
     * same idea and it MULTIPLIES the picker's alpha, so the two compose rather than
     * fight: picker 0.5 x this 0.5 = 0.25.
     *
     * Deliberately a multiplier and not a second absolute alpha. Two absolute values
     * for one property is a control that lies about its own state.
     */
    FloatSliderEditableValue *target_opacity = nullptr;
    /// Slider for maximum distance
    FloatSliderEditableValue *max_distance = nullptr;
    /**
     * Radius of the selection cone around the screen centre, as a percentage of
     * screen height. 0 disables it (whole screen eligible, the old behaviour).
     *
     * Percent-of-height rather than raw pixels so the covered FIELD OF VIEW is
     * the same on a 1080p and a 1440p screen: pixels are square, so a pixel
     * radius is a circle on screen either way, but the fraction of the view it
     * spans would otherwise double with resolution.
     */
    FloatSliderEditableValue *aim_cone = nullptr;
    /// Checkbox for drawing the selection cone on screen. Default off: it is a
    /// calibration aid, and a large circle around the crosshair is not something
    /// to have on by default in an overlay.
    CheckboxValue *show_cone = nullptr;

    /**
     * The cone's OWN colour and opacity, separate from the target dot's.
     *
     * These two existed as an omission, not a decision: aim_cone and show_cone were
     * added without a colour, and the outline inherited target_color. So a user who
     * wanted the cone legible but the target dot subtle -- or the reverse, which is
     * the more common ask, since the cone covers the middle of the screen where every
     * target's head is -- had one knob for two things drawn at very different sizes.
     *
     * The cone is also the only element that is purely a calibration aid, so it earns
     * its own settings: it defaults to a dim cyan rather than the target magenta so
     * that turning it on does not immediately recolour the thing you are aiming at.
     */
    ColorpickerValue *cone_color = nullptr;
    /// Opacity multiplier for the cone outline, 0..1. Same multiply-not-replace
    /// relationship with the picker's own alpha as target_opacity has.
    FloatSliderEditableValue *cone_opacity = nullptr;

    /**
     * Selection-cone radius in pixels: aim_cone as a percentage of screen height.
     * 0 means disabled, and the whole screen is eligible.
     *
     * Defined once and called from BOTH the gate in gameworld_update and the
     * outline in draw_overlay, because those two must agree exactly. Written
     * twice they would drift, and a circle that does not line up with the region
     * it claims to show is worse than not drawing it at all.
     */
    [[nodiscard]] float aim_cone_radius() const {
        // Shared by the render thread (draw_overlay) and the gameworld thread
        // (gameworld_update), so it is read from both. The null guard is cheap
        // and turns a future omission from a crash on either thread into "cone
        // disabled", which is the correct answer for a calibration aid anyway.
        if (!aim_cone)
            return 0.f;
        const float pct = aim_cone->get_value();
        return pct > 0.f
            ? (pct / 100.f) * static_cast<float>(menu::get_height())
            : 0.f;
    }
    /// Slider for aim smoothness
    FloatSliderEditableValue *aim_smoothness = nullptr;
    /// Checkbox for ballistic prediction (lead + drop)
    CheckboxValue *velocity_tracking = nullptr;
    /// Checkbox for wall check
    CheckboxValue *wall_check = nullptr;
    /// Color picker for target color
    ColorpickerValue *target_color = nullptr;

    /**
     * The target DOT's colour, opacity applied.
     *
     * Only the filled dot reads this now. It previously also drove the cone outline,
     * which is why the cone had no colour of its own.
     */
    [[nodiscard]] ImVec4 target_tint() const {
        ImVec4 c = target_color ? target_color->get_value() : ImVec4(1.f, 0.f, 1.f, 1.f);
        if (target_opacity)
            c.w *= target_opacity->get_value();
        return c;
    }

    /**
     * The cone outline's colour, opacity applied. Deliberately a separate function
     * from target_tint() rather than a parameter: the two are configured
     * independently, and folding them back together is exactly the bug this replaced.
     */
    [[nodiscard]] ImVec4 cone_tint() const {
        ImVec4 c = cone_color ? cone_color->get_value() : ImVec4(0.f, 1.f, 1.f, 1.f);
        if (cone_opacity)
            c.w *= cone_opacity->get_value();
        return c;
    }
    /// Select value for aim bone selection
    SelectValue *aim_bone = nullptr;

    // ---- the grenade group, LAST in the card --------------------------------
    //
    // A separator and a heading, then the grenade controls, and nothing after
    // them: the grenade knobs are a different subject from the aiming knobs and
    // they read better as their own group at the end of the card than mixed
    // in among them.
    //
    // THE ORDER HERE IS THE ORDER IN THE CARD. The card is a walk over the
    // module's config values in the order the members are DECLARED -- not the
    // order the constructor's initialiser list happens to be written in, which
    // C++ ignores. So "the grenade knobs go last" is a statement about this
    // block being last, and aim_bone has to be above it rather than below.
    SeparatorValue *sep_grenade = nullptr;
    MenuSectionValue *section_grenade = nullptr;
    /// Checkbox for hiding live grenades: the mesh, and the AI's knowledge of it
    ///
    /// The AI does not see a grenade -- BotsController is TOLD about the throw
    /// -- so turning the renderers off is not enough on its own. The knob does
    /// both: the renderers for the eyes, and a hook that drops
    /// BotBewareGrenade.AddGrenadeDanger for the player's own grenades. The
    /// price is that the player cannot see their own grenade either.
    CheckboxValue *grenade_hider = nullptr;
    /// Checkbox for detonating a grenade the moment it touches something
    ///
    /// The game has the field for it -- EFT.Grenade._needExplodeByContact -- and
    /// a minimum time before the contact counts, so this is the game's own
    /// behaviour with its own timer, not a new mechanism.
    CheckboxValue *grenade_explode_on_landing = nullptr;
    /// The fuse, as a MULTIPLE of the grenade's own timer. One is the game's own
    /// fuse; a tenth is a grenade nobody has time to walk away from.
    ///
    /// The game's countdown is `ExplDelay - _timeSpent`, computed once when the
    /// timer starts, so the knob works by rewriting the age inside
    /// EFT.Grenade.StartTimer rather than by touching the grenade afterwards.
    FloatSliderEditableValue *grenade_fuse = nullptr;
    /// Checkbox for throwing grenades at the nearest enemy
    ///
    /// The throw itself cannot be re-aimed -- the direction and the power are
    /// arguments of a call the game makes. What can be re-aimed is the grenade's
    /// own motion once it is in the air, so the grenade is redirected once, at
    /// the speed it was thrown with, toward the nearest enemy.
    CheckboxValue *grenade_throw_at_enemy = nullptr;

    /**
     * Draws the aimbot overlay on screen
     * @param draw_list The ImGui draw list
     */
    void draw_overlay(ImDrawList *draw_list) override;

    /**
     * Updates application state
     */
    void application_update() override;

    /**
     * Updates game world state
     * @param game_world_class The game world class
     * @param game_world_instance The game world instance
     * @param main_player The main player instance
     */
    void gameworld_update(const Il2CppClass *game_world_class,
        Il2CppObjectInstance game_world_instance,
        Il2CppObjectInstance main_player) override;

    /**
     * Initializes the aimbot module
     */
    void init() override;

  private:
    eft_api::weapon_ammo_state cached_{};

    // ---- AllAlivePlayersList read throttle --------------------------------
    //
    // The gather phase reads every alive player's transform + distance every
    // frame to build the candidate list. Only the aimbot's CURRENT target needs
    // those per-frame (its distance feeds the ballistic solve and the wall
    // check); every other player only needs a distance good enough for
    // nearest-first ordering, so those reads are throttled to ~60 Hz and served
    // from this cache between refreshes.
    //
    // Keyed on the player object pointer, which is stable within a raid; the
    // cache is cleared on !is_in_raid (application_update), the same edge that
    // clears target_registry_, so a recycled pointer across a raid/transit can
    // never inherit a previous occupant's distance.
    //
    // Game thread only -- written and read inside gameworld_update, like
    // target_registry_ itself.
    struct player_read_cache
    {
        void *object = nullptr;              // the Player object pointer
        float distance = 0.f;                // last-read distance from the local player
        unsigned long long last_read_ms = 0; // GetTickCount64 of the last transform walk
    };
    std::vector<player_read_cache> player_read_cache_;

    /// ~60 Hz (16.7 ms) window for non-target per-player reads. The current
    /// target always reads fresh; everyone else refreshes at most this often.
    static constexpr ULONGLONG kPlayerReadThrottleMs = 16;

    /// The object the pick phase selected last frame (nullptr when none). The
    /// gather phase runs BEFORE the pick, so this is the previous frame's
    /// target -- which is the "current valid target" whose reads stay
    /// per-frame. Set where `picked` is set and cleared on !picked and on
    /// !is_in_raid.
    void *current_target_object_ = nullptr;
};

#endif // INCLUDE_AIMBOT
