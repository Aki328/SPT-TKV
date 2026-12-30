#pragma once

// READ-ONLY probe of the player's grenade throw vector. 2026-10-04, refreshed
// 2026-10-20.
//
// WHAT THIS IS FOR
//   The goal is "throw at the enemy instead of at the eye line", i.e. rewrite the
//   vector the throw force is applied along -- the same shape as
//   `hk_initiate_shot`, which re-derives `shot_direction` from the fireport.
//
//   The game already hands us that vector as an explicit parameter.  From the
//   ISIL dump (Assembly-CSharp/EFT/Player_NestedType_BaseGrenadeHandsController):
//
//     Player+GrenadeHandsController.HighThrow() / .LowThrow()
//       -> BaseGrenadeHandsController.Throw(timeSinceSafetyLevelRemoved, low)
//            branches on Player.get_IsAI; the player branch reads
//            Skills.StrengthBuffThrowDistanceInc / ThrowingEliteBuff and
//            EFTHardSettings, the AI branch reads BotGrenadeController.ToThrowDirection
//          -> ThrowGrenadeInner(throwPosition, timeSinceSafetyLevelRemoved,
//                                lowHighThrow, direction, forcePower,
//                                lowThrow, withVelocity)
//            computes the launch vector as Quaternion.op_Multiply(<grenade
//            transform rotation>, <direction>), runs CheckHandsToBodyObstacles,
//          -> ThrowGrenade(timeSinceSafetyLevelRemoved, position, rotation, force, lowThrow)
//               which calls Player.ThrowGrenade(...) for the authoritative result
//                 AND CreateAndRegisterGrenade(position, rotation, force) ->
//                   GrenadeFactory.Create(settings, position, rotation, force)
//
//   So `force` as it reaches `ThrowGrenade` IS the launch vector.  That is the
//   thing to rewrite.
//
// WHY THIS IS A POLL AND NOT A HOOK
//   `ThrowGrenade` takes (float, Vector3, Quaternion, Vector3, bool).  A hook needs
//   its x64 ABI exactly right, and the two reconstructions available here disagree
//   with each other:
//
//     - the MSVC layout this codebase already uses successfully for
//       `initiate_shot_sig` (three `unity::vector3` BY VALUE in xmm0..xmm5) would
//       put position in xmm1/xmm2, rotation in xmm3/xmm4, force in xmm5/xmm6, and
//       lowThrow in rdx;
//     - the callee's own prologue reads position from r8, rotation from r9, and
//       force and lowThrow from the stack ([rsp+0A0h] / [rsp+0A8h]) -- i.e. the
//       structs arrive as POINTERS, not by value.
//
//   Both cannot be true.  Getting it wrong is not a safe failure: even a
//   read-only hook re-emits its arguments to the trampoline, so a wrong
//   declaration corrupts the outgoing call rather than merely logging nonsense.
//   We already have one unattributed ACCESS_VIOLATION in this codebase and I am
//   not adding a second by guessing.
//
//   The controller caches the same values in plain fields, which the game's own
//   `ClientGrenadeHandsController.ThrowGrenade` writes immediately before calling
//   the base.  Reading them needs no ABI at all and cannot corrupt anything.
//
// FIELD OFFSETS
//   Taken from the stores in `ClientGrenadeHandsController.ThrowGrenade`
//   (r14 = this):
//       mov      byte [r14+10Ch], 1        ; throw-issued flag
//       movups   [r14+110h], xmm0         ; ROTATION -- all 16 bytes of the Quaternion
//       movsd    [r14+120h], xmm0         ; position.x/.y
//       mov      [r14+128h], eax          ; position.z
//       movsd    [r14+12Ch], xmm0         ; FORCE.x/.y
//       mov      [r14+134h], eax          ; force.z
//       mov      [r14+138h], bl           ; lowThrow
//
//   WHICH ARGUMENT IS WHICH follows from the signature
//   `ThrowGrenade(float timeSinceSafetyLevelRemoved, Vector3 position,
//   Quaternion rotation, Vector3 force, bool lowThrow)` and the prologue that
//   consumes it: r8 = position, r9 = rotation, the first stack argument
//   ([rsp+0A0h] once the frame is built) = force, [rsp+0A8h] = lowThrow.  The
//   +0x110 store takes xmm0 from `[rdi]`, and rdi is r9 -- the ROTATION.  The
//   force is rbp, loaded from the stack.
//
//   THE TWO LABELS WERE THE OTHER WAY ROUND until 2026-10-30, and the error
//   was in that argument map, not in the offsets: the store listing was right
//   and the note claiming r9 was the force was wrong, so `force` was read as
//   the quaternion's xyz and `rotation` as the launch vector.  Both cleared a
//   plausibility band loose enough to accept them, which is why the swap was
//   found by reading the dump and not by reading the tally.
//
//   +0x110 is a full Quaternion -- x,y,z at 0x110/0x114/0x118 and w at 0x11C.
//   The vector3 read there is the xyz part, whose length is |sin(theta/2)| and
//   therefore <= 1; rotation_plausible() below allows for that.  +0x12C holds
//   the three force floats.
//
//   RE-VERIFIED against build 130048484 (1.3.0.0.48484) on 2026-10-30, from
//   the raw disassembly in
//   ISIL-references/130048484/IsilDump/Assembly-CSharp/EFT/ClientGrenadeHandsController.txt
//   (ThrowGrenade, ops 34-45).  Those stores are byte for byte the same as the
//   2026-10-04 reading and as 125048146's.  A claim nobody re-measured decays
//   into a lie, and an offset that moved would be a wrong read rather than a
//   missing one.
//
// THE FIELDS ARE A POST-THROW RECORD, AND THAT IS THE PART THAT CHANGED
//   The stores are at instructions 36-47 of the method and the call to
//   `BaseGrenadeHandsController.ThrowGrenade` is at instruction 31.  The base call
//   -- the one that actually throws, and the one whose arguments are the
//   position, the rotation, the force and the lowThrow flag -- happens FIRST,
//   and the fields are written AFTER it.
//
//   So the cached fields are a record of a throw that has already happened, and
//   WRITING them cannot change a throw.  The earlier plan in this file -- read
//   the fields, then rewrite them to aim the throw -- does not work, and the
//   reason is the ordering above rather than the ABI.
//
//   What is left is the hook the file always said it would need: a shim on the
//   base call itself, which reads the force out of the callee's own prologue
//   and rewrites that argument.  The ballistics below computes the argument it
//   would rewrite TO; the shim is still not written, because the ABI is still
//   the thing that has to be exact.
//
// SELF-VALIDATING
//   Nothing here trusts the offsets.  A position is metres in world space, a throw
//   force is a speed, a rotation axis is unit-ish and lowThrow is a bool.  Every
//   sample is classified into plausible / not, and `report()` prints the tally, so a
//   wrong offset shows up as "0 of N plausible" rather than as plausible-looking
//   nonsense that gets built on.
//
// Aimbot-flavour guarded, same reasoning as AimbotModule.h: this reads the throw
// vector, which is exploit surface, so a "no aimbot" build must not be able to
// reach it at all rather than merely not call it.
#ifdef INCLUDE_AIMBOT

#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/libil2cpp/il2cpp-object-internals.h"
#include "../../il2cpp/unity.h"
#include "../../util/logger.h"
#include "../../util/tracy_bridge.h"
#include "ballistics.h"
#include "eft_api.h"
#include "game_structs.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace grenade_probe {

    // ---------------------------------------------------------------- offsets
    // The five object-relative field offsets are consolidated in
    // module/game_structs.h (game_structs::ClientGrenadeHandsController); the
    // store listing above is the provenance they were derived from.

    // The exact class the offsets above were read out of.  Anything else is
    // counted and reported but NOT read, because the layout is a different one
    // and reading it would produce garbage attributed to a real vector.
    inline constexpr const char* kExpectedClass = "ClientGrenadeHandsController";

    // ---------------------------------------------------------------- resolved
    //
    // The MethodInfo is passed as the hidden trailing argument, because a bare
    // methodPointer call that omits it leaves the slot as a leftover -- the
    // 2026-10-08 access violation inside Dictionary<object,object>::Add was
    // exactly that (see il2utils::with_methodinfo). The first version of this
    // file called the pointers without it.
    using get_hands_controller_sig = Il2CppObject* (*)(Il2CppObject*, const MethodInfo*);
    using get_is_ai_sig             = bool (*)(Il2CppObject*, const MethodInfo*);
    using get_raid_id_sig           = int (*)(Il2CppObject*, const MethodInfo*);

    inline get_hands_controller_sig g_get_hands_controller = nullptr;
    inline get_is_ai_sig             g_get_is_ai             = nullptr;
    inline get_raid_id_sig           g_get_raid_id           = nullptr;
    inline const MethodInfo*         g_get_hands_controller_mi = nullptr;
    inline const MethodInfo*         g_get_is_ai_mi             = nullptr;
    inline const MethodInfo*         g_get_raid_id_mi           = nullptr;
    inline bool g_resolved = false;

    // ---------------------------------------------------------------- counters
    inline unsigned long long g_calls          = 0;  // probe() invocations
    inline unsigned long long g_armed          = 0;  // hands WAS a grenade controller
    inline unsigned long long g_samples        = 0;  // fields actually read
    inline unsigned long long g_plausible      = 0;  // ... and looked physical
    inline unsigned long long g_high           = 0;  // lowThrow == 0
    inline unsigned long long g_low            = 0;  // lowThrow == 1
    inline unsigned long long g_badlow         = 0;  // neither: layout surprise
    inline unsigned long long g_player         = 0;  // Player.get_IsAI == false
    inline unsigned long long g_ai             = 0;  // Player.get_IsAI == true
    inline unsigned long long g_other_class    = 0;  // grenade controller, wrong class
    inline unsigned long long g_no_controller  = 0;  // hands was null
    inline unsigned long long g_throws         = 0;  // a throw was seen

    // Last sample, kept so a periodic report can print it without having caught it
    // inside the frame it happened.
    inline unity::vector3 g_last_force    = {};
    inline unity::vector3 g_last_position = {};
    inline unity::vector3 g_last_rotation = {};
    inline float          g_last_mag      = 0.f;
    inline float          g_last_issued   = -1.f;
    inline float          g_last_low      = -1.f;

    // The throw-issued flag as the last frame saw it, so a throw is detected as
    // the 0 -> 1 transition rather than on a timer.
    inline unsigned char g_last_issued_flag = 0;

    inline unsigned long long g_first_report_ms = 0;
    inline unsigned long long g_last_report_ms  = 0;
    inline unsigned long long g_reports         = 0;

    inline unsigned long long now_ms() {
        return GetTickCount64();
    }

    template <typename T>
    inline T field(Il2CppObject* o, uintptr_t off) {
        return *reinterpret_cast<const T*>(reinterpret_cast<uintptr_t>(o) + off);
    }

    inline void resolve() {
        if (g_resolved) return;
        g_resolved = true;  // once only, even on failure: a missing method is not
                            // going to appear by next frame, and the counters say so

        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image)
        {
            logger::warn("grenade-probe: Assembly-CSharp.dll not found; probe is off");
            return;
        }

        const Il2CppClass* player_class = il2utils::resolve_class(image, "EFT", "Player");
        if (player_class)
        {
            g_get_hands_controller = il2utils::get_method<get_hands_controller_sig>(
                player_class, "get_HandsController", 0, true, true, &g_get_hands_controller_mi);
            g_get_is_ai = il2utils::get_method<get_is_ai_sig>(
                player_class, "get_IsAI", 0, true, true, &g_get_is_ai_mi);
            g_get_raid_id = il2utils::get_method<get_raid_id_sig>(
                player_class, "get_RaidId", 0, true, true, &g_get_raid_id_mi);
        }

        if (!g_get_hands_controller)
            logger::warn("grenade-probe: Player.get_HandsController unresolved; probe is off");
        else if (!g_get_is_ai)
            logger::warn("grenade-probe: Player.get_IsAI unresolved; the AI/player split "
                         "will read as player-only");

        logger::info(std::string("grenade-probe: throw-aim active. Offsets ") +
                     "issued=0x10C rotation=0x110 position=0x120 force=0x12C lowThrow=0x138, "
                     "class=" + kExpectedClass +
                     ". Re-verified against build 130048484 (1.3.0.0.48484) on 2026-10-30. "
                     "Thrown grenades are redirected in flight toward the aimbot's target.");
    }

    // A force is a launch speed.  Unity grenades leave the hand at roughly
    // single-digit to low-tens m/s; anything outside this is a misread offset.
    inline bool force_plausible(float m) {
        return std::isfinite(m) && m > 0.05f && m < 200.f;
    }
    // A world position in metres.  Raid maps are a few km across at most.
    inline bool position_plausible(const unity::vector3& p) {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)
            && std::fabs(p.x) < 5000.f && std::fabs(p.y) < 5000.f && std::fabs(p.z) < 5000.f;
    }
    // A rotation is the xyz part of a Quaternion, so its length is |sin(theta/2)|
    // and can be anything from 0 (identity) up to 1. There is deliberately no
    // lower bound: a throw that does not rotate the hand is legitimate, and a
    // misread is still caught by the force and position beside it.
    inline bool rotation_plausible(const unity::vector3& r) {
        return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.z)
            && unity::length(r) <= 1.05f;
    }

    // ---------------------------------------------------------------- the flight
    //
    // The throw's OWN flight, and the launch vector that would hit a target
    // instead. Both come from the shared ballistics module
    // (module/ballistics.h), which is the point of the reuse: a grenade is a
    // projectile exactly as a bullet is, and the arithmetic for "where does this
    // launch vector land" and "what launch vector lands on that target" is the
    // same arithmetic.
    //
    // The grenade's own flight is computed as a VACUUM parabola, and the reason
    // is the size of the numbers: the drag on a 0.3 kg sphere at 12 m/s is
    // about 0.6 m/s^2, against 9.81 of gravity, so over a throw the drag moves
    // the landing point by a few per cent. A few per cent is the honest answer
    // for a diagnostic, and claiming more would be claiming a model this
    // module does not have -- a grenade's drag is a sphere's constant
    // coefficient, not the G1 curve a bullet uses.
    struct flight {
        float seconds = 0.f;        // back to the launch height
        float horizontal_m = 0.f;    // how far it went
        bool valid = false;
    };

    inline flight flight_of(const unity::vector3& force, const float gravity) {
        flight out;
        const float speed = unity::length(force);
        if (!(speed > 0.05f) || !(gravity > 0.f)) return out;
        // Back to the launch height: the vertical velocity is symmetric.
        const float t = 2.f * force.y / gravity;
        if (!(t > 0.f)) return out;   // thrown downward: it never comes back up
        out.seconds = t;
        out.horizontal_m = std::sqrt(force.x * force.x + force.z * force.z) * t;
        out.valid = true;
        return out;
    }

    // The launch vector that would put the grenade on `target`, at the same
    // speed the game is going to throw it at. The magnitude is the game's: only
    // the DIRECTION is the thing to change, because the throw distance is a
    // player stat (StrengthBuffThrowDistanceInc) and not a decoration.
    inline bool solve_for_target(const unity::vector3& from,
                                 const unity::vector3& target,
                                 const float speed,
                                 const float gravity,
                                 unity::vector3& out_vector) {
        const ballistics::vec3 muzzle{from.x, from.y, from.z};
        const ballistics::vec3 aim{target.x, target.y, target.z};
        // A vacuum: the grenade's drag is a few per cent of the flight, and the
        // G1 table is a bullet's.
        const auto sol = ballistics::solve(muzzle, aim, speed,
                                           ballistics::vacuum_law(), gravity);
        if (!sol.valid) return false;
        out_vector = unity::vector3{
            sol.direction.x * speed,
            sol.direction.y * speed,
            sol.direction.z * speed};
        return true;
    }

    inline void report() {
        ++g_reports;
        std::string s;
        s.reserve(320);
        char buf[320];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE,
            "grenade-probe: armed=%llu samples=%llu plausible=%llu | high=%llu low=%llu badlow=%llu "
            "| player=%llu ai=%llu | other_class=%llu no_controller=%llu throws=%llu",
            g_armed, g_samples, g_plausible, g_high, g_low, g_badlow, g_player, g_ai,
            g_other_class, g_no_controller, g_throws);
        s += buf;
        _snprintf_s(buf, sizeof(buf), _TRUNCATE,
            " || last force=(%.3f,%.3f,%.3f)|v|=%.3f  pos=(%.2f,%.2f,%.2f) "
            "rot=(%.3f,%.3f,%.3f) issued=%.0f low=%.0f",
            g_last_force.x, g_last_force.y, g_last_force.z, g_last_mag,
            g_last_position.x, g_last_position.y, g_last_position.z,
            g_last_rotation.x, g_last_rotation.y, g_last_rotation.z,
            g_last_issued, g_last_low);
        s += buf;
        logger::info(s);
    }

    /// Called once per frame from the aimbot's gameworld_update. Read-only.
    ///
    /// `target` is the aimbot's current target position, and it is OPTIONAL:
    /// without it the probe reports the throw's own flight, and with it the
    /// report also carries the launch vector that would hit that target -- the
    /// input the phase-2 shim would rewrite.
    ///
    /// The CALLER decides whether to call this at all. The probe's own class
    /// check is exact, but the cheap gate is the ammo read's
    /// `hands_not_firearm`: the hands are a grenade controller only when they
    /// are not a firearm, and a firearm is what they are almost always. On the
    /// firearm path this probe used to cost a managed call and a string scan
    /// EVERY frame, for a diagnostic that had never produced a sample.
    inline void probe(Il2CppObject* player, const unity::vector3* target = nullptr) {
        TA_ZONE_N("grenade::throw_probe");
        if (!player) return;
        resolve();

        ++g_calls;
        if (!g_get_hands_controller)
        {
            report();
            return;
        }

        Il2CppObject* hands = g_get_hands_controller(player, g_get_hands_controller_mi);
        if (!hands || !hands->klass || !hands->klass->name)
        {
            ++g_no_controller;
            return;
        }

        const char* cls = hands->klass->name;
        if (!std::strstr(cls, "Grenade"))
            return;  // a firearm in hands: not our business, and not an error

        // The offsets are only valid for the class they were read from.
        if (std::strcmp(cls, kExpectedClass) != 0)
        {
            ++g_other_class;
            if (g_other_class == 1)
                logger::warn(std::string("grenade-probe: hands are a '") + cls
                             + "', not " + kExpectedClass
                             + "; offsets NOT valid for it, so nothing is read. "
                               "Phase 2 needs this class's layout.");
            return;
        }

        ++g_armed;

        if (g_get_is_ai)
            g_get_is_ai(player, g_get_is_ai_mi) ? ++g_ai : ++g_player;

        const unity::vector3 force    = field<unity::vector3>(hands,
            game_structs::ClientGrenadeHandsController::throw_force);
        const unity::vector3 position = field<unity::vector3>(hands,
            game_structs::ClientGrenadeHandsController::throw_position);
        const unity::vector3 rotation = field<unity::vector3>(hands,
            game_structs::ClientGrenadeHandsController::throw_rotation);
        // BYTE reads, deliberately. The game stores `mov byte [r14+10Ch],1` and
        // `mov [r14+138h],bl` -- one byte each. Reading four bytes there would pick
        // up whatever the next three bytes of padding or adjacent field hold, and a
        // 1 followed by three zero bytes is 1.4e-45, not 1.0f. So the `low == 0.f` /
        // `low == 1.f` classification below would match neither arm and both tallies
        // would read 0 while looking like they had run.
        const std::uint8_t    issued   = field<std::uint8_t>(hands,
            game_structs::ClientGrenadeHandsController::has_throw_data);
        const std::uint8_t    low      = field<std::uint8_t>(hands,
            game_structs::ClientGrenadeHandsController::low_throw);

        ++g_samples;
        const float mag = unity::length(force);
        const bool ok = force_plausible(mag) && position_plausible(position)
                        && rotation_plausible(rotation);
        if (ok) ++g_plausible;

        if (low == 0)      ++g_high;
        else if (low == 1) ++g_low;
        // Anything else is a layout surprise, not a throw type. Counted so the
        // report can say so instead of quietly dropping it.
        else               ++g_badlow;

        g_last_force    = force;
        g_last_position = position;
        g_last_rotation = rotation;
        g_last_mag      = mag;
        g_last_issued   = static_cast<float>(issued);
        g_last_low      = static_cast<float>(low);

        // A THROW is the moment the vector matters, so the report fires on the
        // throw-issued flag's 0 -> 1 transition rather than on a timer. The
        // flag and the values are written in the same block, immediately after
        // the throw, so a frame that sees the flag sees the whole record.
        const bool threw = (issued != 0) && (g_last_issued_flag == 0);
        g_last_issued_flag = issued;

        if (threw)
        {
            ++g_throws;
            const float gravity = 9.81f;
            const flight f = flight_of(force, gravity);
            unity::vector3 wanted{};
            const bool have_wanted = target
                && solve_for_target(position, *target, mag, gravity, wanted);

            char buf[320];
            _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                "grenade-probe: throw #%llu force=(%.3f,%.3f,%.3f)|v|=%.3f "
                "from=(%.2f,%.2f,%.2f) low=%d"
                " || flight: %.2f s, %.2f m horizontal (vacuum: the grenade's drag "
                "is a few per cent of the flight)",
                g_throws, force.x, force.y, force.z, mag,
                position.x, position.y, position.z, (int)low,
                f.seconds, f.horizontal_m);
            std::string s(buf);
            if (have_wanted)
            {
                _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                    " || to hit the target: (%.3f,%.3f,%.3f)  (aim error %.2f deg)",
                    wanted.x, wanted.y, wanted.z,
                    std::acos((std::max)(-1.f, (std::min)(1.f,
                        (force.x * wanted.x + force.y * wanted.y + force.z * wanted.z)
                        / (mag * mag)))) * 57.2957795f);
                s += buf;
            }
            logger::info(s);
        }

        // 30 s, and always the first one so a raid that only ever throws once still
        // produces output.
        const unsigned long long now = now_ms();
        if (!g_first_report_ms || !g_last_report_ms || now - g_last_report_ms >= 30000ULL)
        {
            g_first_report_ms = now;
            g_last_report_ms  = now;
            report();
        }
    }

    // ------------------------------------------------------------ whose grenade
    //
    // The knobs are the PLAYER's. "Throw At Enemy" means the player's throw,
    // "Fuse Multiplier" the player's nade's fuse, and "Explode On Landing" the
    // player's nade. Scoped to the world instead, they change the AI's
    // grenades as well, and that is not a smaller version of the same thing:
    // the steer sends the AI's grenades at the AI's enemy, which is the
    // PLAYER; the fuse scales the AI's fuse; and the contact knob detonates
    // the AI's nades when they land.
    //
    // That is what the counters were saying. They grew because the world
    // grew, not because the player threw anything.
    //
    // The identification is a COMPARISON, not a guess. Every grenade in the
    // raid carries the raid id of whoever threw it -- EFT.Grenade
    // .get_PlayerRaidId, a field read at offset 0x90 -- and so does the local
    // player (EFT.Player.get_RaidId, offset 0x998). Both ids come from the
    // same server-assigned space, so "is this mine" is `owner == mine`.
    //
    // When the ids are not usable (the local player has no raid id yet, or a
    // grenade carries none) the thrower's AI flag is the fallback: in a client
    // raid the only non-AI thrower is the player, because another human's
    // grenades arrive as OBSERVED grenades, which are a different class.
    //
    // A grenade that cannot be identified is NOT touched. The knobs are the
    // player's, and "I could not tell whose this was" is not a licence.
    enum class ownership { ours, theirs, unknown };

    inline int g_local_raid_id = 0;

    // The two ownership fields, resolved FOR THE CLASS AT HAND.
    //
    // The live list holds THROWABLES, not grenades: another human's grenades
    // arrive as ObservedGrenade, which is a different class with its own
    // layout. Reading EFT.Grenade's offsets on an ObservedGrenade would read
    // whatever happens to be at 0x90 in a different object, so the offsets are
    // resolved per class and a class that does not carry the field is simply
    // not identified.
    //
    // The class at hand is nearly always the same one, so the last class seen
    // is kept and the resolution happens once per class rather than once per
    // grenade per frame.
    inline const Il2CppClass* g_own_class = nullptr;
    inline uint32_t g_own_raid_offset = 0;
    inline uint32_t g_own_player_offset = 0;

    // The thrower bridge's get_IsAI and get_iPlayer, resolved on the bridge's
    // own class.
    inline const Il2CppClass* g_bridge_class = nullptr;
    inline bool (*g_bridge_is_ai)(Il2CppObject*, const MethodInfo*) = nullptr;
    inline const MethodInfo* g_bridge_is_ai_mi = nullptr;
    inline Il2CppObject* (*g_bridge_i_player)(Il2CppObject*, const MethodInfo*) = nullptr;
    inline const MethodInfo* g_bridge_i_player_mi = nullptr;

    // The local player, published by the aimbot once per frame, for the
    // fallback comparison.
    inline Il2CppObject* g_local_player = nullptr;

    // The classification, counted.
    inline unsigned long long g_own_ours = 0;     // identified as the player's
    inline unsigned long long g_own_theirs = 0;   // identified as somebody else's
    inline unsigned long long g_own_unknown = 0;  // not identifiable

    // Resolve the ownership fields for a class. False when the class does not
    // carry a raid id, which means "cannot be identified".
    inline bool resolve_ownership_fields(const Il2CppClass* klass) {
        if (!klass) return false;
        if (klass == g_own_class) return g_own_raid_offset != 0;
        const FieldInfo* raid =
            il2utils::resolve_field(klass, "<PlayerRaidId>k__BackingField");
        const FieldInfo* player =
            il2utils::resolve_field(klass, "<Player>k__BackingField");
        g_own_class = klass;
        g_own_raid_offset = raid ? static_cast<uint32_t>(raid->offset) : 0;
        g_own_player_offset = player ? static_cast<uint32_t>(player->offset) : 0;
        return g_own_raid_offset != 0;
    }

    // The grenade's thrower's raid id, or 0 when it has none.
    inline int grenade_raid_id(Il2CppObject* grenade) {
        if (!grenade || !grenade->klass) return 0;
        if (!resolve_ownership_fields(grenade->klass)) return 0;
        const int id = *reinterpret_cast<const int*>(
            reinterpret_cast<UINT64>(grenade) + g_own_raid_offset);
        return id > 0 ? id : 0;
    }

    // The local player's raid id and object, published by the aimbot once per
    // frame.
    inline void publish_local_player(Il2CppObject* player) {
        g_local_player = player;
        if (!player || !g_get_raid_id) return;
        g_local_raid_id = g_get_raid_id(player, g_get_raid_id_mi);
    }

    // The grenade's thrower, or null.
    inline Il2CppObject* grenade_thrower(Il2CppObject* grenade) {
        if (!grenade || !grenade->klass) return nullptr;
        if (!resolve_ownership_fields(grenade->klass)) return nullptr;
        if (!g_own_player_offset) return nullptr;
        Il2CppObject* bridge = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<UINT64>(grenade) + g_own_player_offset);
        if (!il2utils::is_plausible_managed_pointer(bridge) || !bridge->klass)
            return nullptr;
        return bridge;
    }

    // The thrower bridge's methods, resolved on the bridge's own class. The
    // class is the same for every grenade, so the resolution is kept for the
    // last class seen.
    inline void resolve_bridge_class(const Il2CppClass* klass) {
        if (!klass || klass == g_bridge_class) return;
        const MethodInfo* mi = nullptr;
        const auto is_ai = il2utils::get_method<bool (*)(Il2CppObject*, const MethodInfo*)>(
            klass, "get_IsAI", 0, true, false, &mi);
        g_bridge_is_ai = (is_ai && mi) ? is_ai : nullptr;
        g_bridge_is_ai_mi = mi;
        const MethodInfo* mi2 = nullptr;
        const auto i_player = il2utils::get_method<
            Il2CppObject* (*)(Il2CppObject*, const MethodInfo*)>(
            klass, "get_iPlayer", 0, true, false, &mi2);
        g_bridge_i_player = (i_player && mi2) ? i_player : nullptr;
        g_bridge_i_player_mi = mi2;
        g_bridge_class = klass;
    }

    // Is the thrower an AI? The bridge's class is the same for every grenade,
    // so the resolution is kept for the last class seen.
    inline bool thrower_is_ai(Il2CppObject* grenade) {
        Il2CppObject* bridge = grenade_thrower(grenade);
        if (!bridge) return false;   // not the same as "is not an AI"
        resolve_bridge_class(bridge->klass);
        if (!g_bridge_is_ai) return false;
        return g_bridge_is_ai(bridge, g_bridge_is_ai_mi);
    }

    // Is the thrower the LOCAL player? The bridge is not the player -- it is
    // a wrapper around one (EFT.Player does not implement
    // IObserverToPlayerBridge; the nested bridge classes do) -- so the
    // comparison goes through the bridge's own get_iPlayer.
    inline bool thrower_is_local_player(Il2CppObject* grenade) {
        if (!g_local_player) return false;
        Il2CppObject* bridge = grenade_thrower(grenade);
        if (!bridge) return false;
        resolve_bridge_class(bridge->klass);
        if (!g_bridge_i_player) return false;
        Il2CppObject* player = g_bridge_i_player(bridge, g_bridge_i_player_mi);
        if (!il2utils::is_plausible_managed_pointer(player)) return false;
        return player == g_local_player;
    }

    // Whose grenade is this?
    //
    // The raid id decides it: both ids come from the same server-assigned
    // space, so `owner == mine` is the answer, and it is exact.
    //
    // Without usable ids the fallback is the bridge, and it is deliberately
    // one-sided. The bridge's get_iPlayer is compared with the local player,
    // which is exact in both directions. The AI flag may only EXCLUDE: a
    // thrower that is not an AI is not necessarily the player, because in a
    // raid with other humans their grenades arrive as OBSERVED grenades.
    // So a grenade the fallback cannot name is UNKNOWN, and an unknown
    // grenade is not touched.
    inline ownership classify_grenade(Il2CppObject* grenade) {
        const int owner = grenade_raid_id(grenade);
        if (g_local_raid_id > 0 && owner > 0) {
            return (owner == g_local_raid_id) ? ownership::ours : ownership::theirs;
        }
        if (thrower_is_local_player(grenade)) return ownership::ours;
        if (thrower_is_ai(grenade)) return ownership::theirs;
        return ownership::unknown;
    }

    // Classify, and count the answer. The counts are in the log because a
    // knob that touches the world's grenades is invisible until the world
    // throws something.
    inline ownership classify_counted(Il2CppObject* grenade) {
        const ownership own = classify_grenade(grenade);
        switch (own) {
            case ownership::ours: ++g_own_ours; break;
            case ownership::theirs: ++g_own_theirs; break;
            default: ++g_own_unknown; break;
        }
        return own;
    }

// ---------------------------------------------------------------- the hider
//
// Hiding a grenade is TWO jobs, and only one of them is about pixels.
//
// 1. THE MESH. A grenade whose renderers are off is a grenade nobody can see,
//    the player included. That is `hide_grenades` below, and it is read-only
//    with respect to the game's logic: it walks GameWorld.Grenades and turns
//    Renderer.enabled off.
//
// 2. THE AI. This is NOT a visibility check, and this file used to say it was.
//    EFT.Grenade.GetVisibilityCheckerForObserved has exactly one caller in the
//    whole dump -- ObservedGrenade.GetVisibilityChecker, the networked copy of
//    ANOTHER player's grenade -- and its job is network culling
//    (ApplicationConfig.PhysicsSettings.CullingForGrenade). No bot code calls
//    it: BotBewareGrenade's own disassembly contains no Renderer, IsVisible or
//    GetVisibility reference at all.
//
//    The AI is TOLD about a throw instead, at throw time:
//
//      GlobalEventDispatcher.ThrowGrenade(grenade, position, force, mass)
//        -> the OnGrenadeThrow delegate, which BotsController subscribes to
//           in its own .ctor (BotsController.txt:7035)
//        -> EFT.BotsController.OnGrenadeThrow(grenade, position, force, mass)
//             predicts the danger point from the throw itself:
//             AIGrenadeHelper.ResultTarget, AIGrenadeHelper.CheckThreePoints
//        -> for every bot that survives the distance filter:
//             BotBewareGrenade.AddGrenadeDanger(danger, grenade)
//        -> a delayed callback compares distToGrenade with RUN_AWAY and
//           ADD_GRENADE_AS_DANGER (65 m -- BotGlobalsGrenadeSettings' own
//           default) and, if it passes, SubAddGrenade -> GrenadeDangerPoint,
//           which is what makes the bot run.
//
//    So the mesh changes none of the four things the bot is handed -- grenade,
//    position, force, mass -- and the grenade keeps being "noticed" in flight.
//    The renderer half was never able to stop that.
//
//    WHAT DOES STOP IT is the last link: the hook on AddGrenadeDanger, further
//    down this file, which drops the call for the player's own grenades while
//    the toggle is on. The bot then never learns the grenade exists.
//
// The live grenades are the game world's own list, with no ABI and no hook:
// EFT.GameWorld.Grenades is a public readonly
// DictionaryListHydra<int, Throwable>, and the hydra has a public
// GetByIndex(int). The hydra's CLASS comes from the field's own type, so the
// generic instantiation never has to be named.
//
// WHAT IT COSTS: the player cannot see their own grenade either. The
// invisibility is per-renderer, not per-observer, so this is the price of the
// mesh half and it is why the whole thing is behind a toggle.
//
// WHAT IT IS NOT: it does not change where the grenade goes. It changes
// whether the player sees it, and whether the AI hears about it.

    inline unsigned long long g_hide_calls    = 0;  // hide_grenades() calls
    inline unsigned long long g_hide_grenades = 0;  // live grenades found
    inline unsigned long long g_hide_ours    = 0;  // ... that were the player's
    inline unsigned long long g_hide_foreign = 0;  // ... that were not
    inline unsigned long long g_hide_renderers = 0;  // renderers disabled
    inline unsigned long long g_hide_failed   = 0;  // a read did not work out

    // The Renderer class and its System.Type, resolved once. The Type is what
    // GameObject.GetComponents(Type) and .GetComponentInChildren(Type, bool)
    // take, and it is the only way to reach the renderers that does not need a
    // GENERIC method: the metadata has no GetComponentsInChildren<Renderer>
    // instantiation to resolve, and the non-generic GetComponents(Type) and
    // GetComponentInChildren(Type, bool) are both there.
    //
    // The Type object is PINNED (il2cpp::gchandle_owner), so the Unity 6 GC
    // cannot collect the cached System.Type out from under us between frames.
    inline const Il2CppClass* g_renderer_class = nullptr;
    inline il2cpp::gchandle_owner g_renderer_type;

    inline void resolve_renderer() {
        if (g_renderer_class) return;
        Il2CppImage* image = il2utils::resolve_image("UnityEngine.CoreModule.dll");
        if (!image) image = il2utils::resolve_image("UnityEngine.dll");
        if (!image) return;
        g_renderer_class = il2utils::resolve_class(image, "UnityEngine", "Renderer");
        if (!g_renderer_class) return;
        const Il2CppType* type = il2cpp::il2cpp_class_get_type(
            const_cast<Il2CppClass*>(g_renderer_class));
        if (type) g_renderer_type = il2cpp::il2cpp_type_get_object(type);
    }

    // Is this component a Renderer? The same hierarchy walk resolve_field does.
    inline bool is_renderer(const Il2CppClass* klass) {
        for (const Il2CppClass* c = klass; c; c = c->parent)
            if (c->name && std::strcmp(c->name, "Renderer") == 0) return true;
        return false;
    }

    // Disable one renderer's `enabled`. The property is `public bool enabled
    // { get; set; }` on UnityEngine.Renderer, so this is set_enabled(bool).
    inline bool disable_renderer(Il2CppObject* renderer) {
        if (!renderer || !renderer->klass) return false;
        const MethodInfo* mi = nullptr;
        const auto set_enabled = il2utils::get_method<
            void (*)(Il2CppObject*, bool, const MethodInfo*)>(
            renderer->klass, "set_enabled", 1, true, true, &mi);
        if (!set_enabled || !mi) return false;
        set_enabled(renderer, false, mi);
        return true;
    }

    // The grenade's GameObject. The grenade's own `_collider` is a component on
    // it, and a component's gameObject is the object it lives on.
    inline Il2CppObject* grenade_game_object(Il2CppObject* grenade) {
        if (!grenade || !grenade->klass) return nullptr;
        const FieldInfo* collider_field = il2utils::resolve_field(grenade->klass, "_collider");
        if (!collider_field) return nullptr;
        Il2CppObject* collider = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<UINT64>(grenade) + collider_field->offset);
        if (!il2utils::is_plausible_managed_pointer(collider)) return nullptr;
        Il2CppObject* go = unity::component_get_game_object(collider);
        if (!il2utils::is_plausible_managed_pointer(go)) return nullptr;
        return go;
    }

    // Disable every renderer on the object, and on its first child that has
    // one. The second is the grenade's visual: the prefab's mesh is usually a
    // CHILD of the object the collider is on, and GetComponents(Type) only
    // looks at the object itself.
    inline int disable_renderers(Il2CppObject* go) {
        if (!go || !go->klass) return 0;
        int disabled = 0;

        // The components on this object.
        {
            const MethodInfo* mi = nullptr;
            const auto get_components = il2utils::get_method<
                Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, const MethodInfo*)>(
                go->klass, "GetComponents", 1, true, true, &mi);
            if (get_components && mi && g_renderer_type) {
                Il2CppObject* array_obj = get_components(go, g_renderer_type, mi);
                if (il2utils::is_plausible_managed_pointer(array_obj)) {
                    Il2CppArray* array = reinterpret_cast<Il2CppArray*>(array_obj);
                    const size_t len = array->max_length;
                    const auto* items = eft_api::il2cpp_array_elements<Il2CppObject*>(array, len);
                    if (items) {
                        for (size_t i = 0; i < len; ++i) {
                            Il2CppObject* c = items[i];
                            if (!il2utils::is_plausible_managed_pointer(c)) continue;
                            if (!is_renderer(c->klass)) continue;
                            if (disable_renderer(c)) ++disabled;
                        }
                    }
                }
            }
        }

        // And the first renderer on a child, which is where the visual usually
        // is. GetComponentInChildren finds ONE, which is all a grenade's visual
        // needs -- it is a single mesh.
        if (disabled == 0 && g_renderer_type) {
            const MethodInfo* mi = nullptr;
            const auto get_in_child = il2utils::get_method<
                Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, bool, const MethodInfo*)>(
                go->klass, "GetComponentInChildren", 2, true, true, &mi);
            if (get_in_child && mi) {
                Il2CppObject* c = get_in_child(go, g_renderer_type, true, mi);
                if (il2utils::is_plausible_managed_pointer(c) && is_renderer(c->klass)) {
                    if (disable_renderer(c)) ++disabled;
                }
            }
        }
        return disabled;
    }

    /// Walk the live grenades, calling `fn` with each one. Returns how many
    /// were seen.
    ///
    /// The live grenades are the game world's own list, with no ABI and no
    /// hook: EFT.GameWorld.Grenades is a public readonly
    /// DictionaryListHydra<int, Throwable>, and the hydra has a public
    /// GetByIndex(int). The hydra's CLASS comes from the field's own type, so
    /// the generic instantiation never has to be named.
    template <typename F>
    inline int for_each_live_grenade(Il2CppObject* game_world, F&& fn) {
        if (!game_world || !game_world->klass) return 0;

        const FieldInfo* grenades_field = il2utils::resolve_field(game_world->klass, "Grenades");
        if (!grenades_field) return 0;
        Il2CppObject* hydra = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<UINT64>(game_world) + grenades_field->offset);
        if (!il2utils::is_plausible_managed_pointer(hydra) || !hydra->klass) return 0;

        const MethodInfo* mi_count = nullptr;
        const MethodInfo* mi_index = nullptr;
        const auto get_count = il2utils::get_method<
            int (*)(Il2CppObject*, const MethodInfo*)>(
            hydra->klass, "get_Count", 0, true, true, &mi_count);
        const auto get_by_index = il2utils::get_method<
            Il2CppObject* (*)(Il2CppObject*, int, const MethodInfo*)>(
            hydra->klass, "GetByIndex", 1, true, true, &mi_index);
        if (!get_count || !mi_count || !get_by_index || !mi_index) return 0;

        const int count = get_count(hydra, mi_count);
        if (count <= 0) return 0;
        int seen = 0;
        for (int i = 0; i < count; ++i) {
            Il2CppObject* grenade = get_by_index(hydra, i, mi_index);
            if (!il2utils::is_plausible_managed_pointer(grenade)) continue;
            ++seen;
            fn(grenade);
        }
        return seen;
    }

    /// Hide every live grenade's MESH. Read the live grenades, disable their
    /// renderers, and report. Called once per frame from the aimbot's
    /// gameworld_update, and only when the toggle is on.
    ///
    /// This is the visual half, and it is NOT scoped to the player's own
    /// grenades, deliberately: the knob hides grenades, and a mesh nobody can
    /// render is a mesh nobody can be shot by. The AI half is separate and IS
    /// scoped -- see the AddGrenadeDanger hook below, which the same toggle
    /// arms. The counters say how many of the grenades this saw were the
    /// player's, so the report does not read as "the player threw twelve".
    inline void hide_grenades(Il2CppObject* game_world) {
        ++g_hide_calls;
        if (!game_world || !game_world->klass) return;
        resolve_renderer();
        if (!g_renderer_class || !g_renderer_type) {
            ++g_hide_failed;
            return;
        }
        g_hide_grenades += for_each_live_grenade(game_world, [](Il2CppObject* grenade) {
            Il2CppObject* go = grenade_game_object(grenade);
            if (!go) {
                ++g_hide_failed;
                return;
            }
            if (classify_counted(grenade) == ownership::ours) ++g_hide_ours;
            else ++g_hide_foreign;
            g_hide_renderers += disable_renderers(go);
        });
    }

    // ------------------------------------------------- the hider, the AI side
    //
    // THE LAST LINK IN THE CHAIN ABOVE is BotBewareGrenade.AddGrenadeDanger.
    // BotsController.OnGrenadeThrow calls it once per bot that passed the
    // distance filter, and that call is what creates the danger point which
    // makes the bot run. Dropping it for the player's own grenade removes the
    // bot's knowledge of the grenade at the one place every reacting bot
    // passes through.
    //
    // THE ABI, MEASURED, because a hook with the wrong one does not merely
    // fail: it re-emits the caller's arguments to the original, so a wrong
    // declaration corrupts the outgoing call rather than logging nonsense.
    //
    // The IL2CPP method is
    //     System.Void AddGrenadeDanger(UnityEngine.Vector3 danger, EFT.Grenade grenade)
    // and its 12-byte Vector3 is passed BY REFERENCE. The raw disassembly of
    // the call, in BotsController.OnGrenadeThrow (BotsController.txt:12665):
    //
    //     movsd qword ptr [rsp+70h],xmm6    ; danger.x, danger.y
    //     mov   [rsp+78h],r14d              ; danger.z
    //     xor   r9d,r9d                     ; MethodInfo* -- null on a direct call
    //     mov   r8,rsi                      ; grenade
    //     lea   rdx,[rsp+70h]               ; &danger, the reference
    //     call  0000000182442BB0h
    //
    // with rcx holding [rax+1C8h], the BotBewareGrenade. The callee's own
    // prologue reads exactly those three:
    //
    //     mov r14,r8      ; grenade
    //     mov rsi,rdx     ; &danger
    //     mov rbx,rcx     ; this
    //
    // The ISIL annotation for the same instruction says "grenade @ rdx", which
    // is WRONG: the ISIL guesses at argument positions and drops the ones it
    // cannot name. The raw disassembly is the authority, as everywhere else in
    // this tree.
    //
    // ONE CALL PER BOT, not one per throw. That is what the method is, so the
    // decision is asked once per bot -- and the answer is the same every time,
    // because it is a question about the grenade and not about the bot.
    using add_grenade_danger_sig =
        void (*)(Il2CppObject*, const unity::vector3*, Il2CppObject*, const MethodInfo*);
    inline add_grenade_danger_sig o_add_grenade_danger = nullptr;

    // Published by the aimbot once per frame from the toggle, the same way the
    // fuse multiplier is: the hook runs on the game's thread at the game's
    // moment, so a value it can read is the only thing it can have.
    inline bool g_hider_ai = false;

    inline unsigned long long g_hide_ai_calls   = 0;  // hook invocations
    inline unsigned long long g_hide_ai_muted   = 0;  // ... the player's, dropped
    inline unsigned long long g_hide_ai_relayed = 0;  // ... forwarded to the game

    inline void hk_add_grenade_danger(Il2CppObject* self, const unity::vector3* danger,
                                      Il2CppObject* grenade, const MethodInfo* mi) {
        ++g_hide_ai_calls;
        // ONLY THE PLAYER'S OWN THROW. BotsController calls this for the AI's
        // grenades too, and those are exactly the ones the toggle must not
        // touch: an AI's grenade that the AI does not react to is a different
        // feature and a worse one.
        //
        // An unidentifiable grenade is RELAYED, not muted -- the same rule as
        // every other grenade knob in this file. "I could not tell whose this
        // was" is not a licence.
        //
        // The classification is the per-frame walk's own, and it runs on the
        // same thread that walk does. The common case resolves nothing:
        // EFT.Grenade's ownership offsets are resolved at install time.
        if (g_hider_ai && grenade) {
            const ownership own = classify_counted(grenade);
            if (own == ownership::ours) {
                ++g_hide_ai_muted;
                return;
            }
        }
        ++g_hide_ai_relayed;
        if (o_add_grenade_danger) o_add_grenade_danger(self, danger, grenade, mi);
    }

    inline void report_hider() {
        if (!logger::debug_enabled()) return;
        char buf[320];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE,
            "grenade-hider: frames=%llu grenades=%llu ours=%llu foreign=%llu "
            "renderers_off=%llu failed=%llu | ai=%d calls=%llu muted=%llu relayed=%llu",
            g_hide_calls, g_hide_grenades, g_hide_ours, g_hide_foreign,
            g_hide_renderers, g_hide_failed,
            g_hider_ai ? 1 : 0, g_hide_ai_calls, g_hide_ai_muted, g_hide_ai_relayed);
        logger::debug(buf);
    }

    // ------------------------------------------------------------ the rigidbody
    //
    // The Rigidbody class and its System.Type, resolved once. The Type is what
    // GameObject.GetComponent(Type) takes, and it is the only way to reach the
    // rigidbody without naming a generic instantiation.
    //
    // It is here because TWO things need it: the contact knob reads the
    // grenade's velocity to tell a landing from a flight, and the throw aim
    // rewrites it.
    //
    // The Type object is PINNED (il2cpp::gchandle_owner), so the Unity 6 GC
    // cannot collect the cached System.Type out from under us between frames.
    inline const Il2CppClass* g_rigidbody_class = nullptr;
    inline il2cpp::gchandle_owner g_rigidbody_type;

    inline void resolve_rigidbody() {
        if (g_rigidbody_class) return;
        Il2CppImage* image = il2utils::resolve_image("UnityEngine.PhysicsModule.dll");
        if (!image) image = il2utils::resolve_image("UnityEngine.CoreModule.dll");
        if (!image) image = il2utils::resolve_image("UnityEngine.dll");
        if (!image) return;
        g_rigidbody_class = il2utils::resolve_class(image, "UnityEngine", "Rigidbody");
        if (!g_rigidbody_class) return;
        const Il2CppType* type = il2cpp::il2cpp_class_get_type(
            const_cast<Il2CppClass*>(g_rigidbody_class));
        if (type) g_rigidbody_type = il2cpp::il2cpp_type_get_object(type);
    }

    // The grenade's Rigidbody, or null.
    inline Il2CppObject* grenade_rigidbody(Il2CppObject* go) {
        if (!go || !go->klass || !g_rigidbody_type) return nullptr;
        const MethodInfo* mi = nullptr;
        const auto get_component = il2utils::get_method<
            Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, const MethodInfo*)>(
            go->klass, "GetComponent", 1, true, true, &mi);
        if (!get_component || !mi) return nullptr;
        Il2CppObject* rb = get_component(go, g_rigidbody_type, mi);
        if (!il2utils::is_plausible_managed_pointer(rb)) return nullptr;
        return rb;
    }
    // ---------------------------------------------------------------- the fuse
    //
    // Two knobs, and both of them use the game's OWN mechanism rather than one
    // of ours sitting next to it.
    //
    // EXPLODE ON CONTACT: EFT.Grenade._needExplodeByContact is a bool the game
    // READS in its contact handler -- and the disassembly of build 125048146
    // says exactly where it is WRITTEN, which is the whole answer:
    //
    //   OnCollisionEnter(Collision)
    //     -> the collision impulse is compared against a threshold, and
    //        ProcessContactExplodeCollision(impulse) is called when it passes
    //     -> ProcessContactExplodeCollision checks the settings'
    //        MinTimeToContactExplode against the grenade's own
    //        _contactExplodeTimer, and STOPS the fuse coroutine
    //        (MonoBehaviourExtensions.StopBehaviourTimer) when the contact
    //        counts
    //     -> and only THEN does it set _needExplodeByContact = 1
    //
    // So the flag is the game's LAST step, not its first. It says "this
    // contact counted, blow it up" -- it is an OUTPUT of the game's own
    // decision, not an input to it.
    //
    // The first version of this knob wrote the flag on every live grenade
    // every frame. That is not "arm the feature", it is "the contact already
    // counted": the grenade explodes on the next LateUpdate, in mid-air, with
    // no contact at all. That is the "the nade explodes immediately" report,
    // and it is why the fuse knob could never be tested.
    //
    // What the knob has to do instead is make the game's own contact handler
    // fire, and the flag is not how that works -- the flag is set BY the
    // handler. So the knob hooks the handler instead: the hook runs where the
    // game's own decision runs, and it detonates the grenade through the
    // game's own blow-up path, so the fuse is stopped and the explosion is
    // the game's, with the game's own effects.
    //
    // THE FUSE MULTIPLIER: the game's own countdown, read off
    // EFT.Grenade.StartTimer:
    //
    //     remaining = weapon.GetExplDelay() - this._timeSpent
    //     MonoBehaviourExtensions.StartBehaviourTimer(this, remaining, InvokeBlowUpEvent)
    //
    // `remaining` is computed ONCE, when the timer starts, and handed to a
    // coroutine. Writing `_timeSpent` AFTER the throw therefore does nothing
    // at all -- the timer has already been given its duration. The first
    // version of this knob did exactly that, and it was a counter nobody
    // measured: the grenade went off on the game's own schedule and the
    // slider did nothing.
    //
    // The lever that works is `_timeSpent` itself, written BEFORE the game
    // does its own subtraction -- which means inside StartTimer, one
    // instruction before the game's arithmetic. So StartTimer is hooked: the
    // hook rewrites the age and then calls the original, and the game's own
    // countdown runs with the duration that was asked for.
    //
    //     remaining' = M * ExplDelay   =>   _timeSpent = ExplDelay * (1 - M)
    //
    // A multiplier above one makes `_timeSpent` NEGATIVE, which is a lie the
    // game never checks: it only ever subtracts the age from the fuse
    // length. A multiplier below one makes it positive, which the game reads
    // as "this grenade was held for a long time" -- which, as far as the
    // countdown is concerned, is exactly what it is.
    //
    // The fuse length comes from the throwable item's own
    // `get_GetExplDelay()`: a zero-argument float getter, so there is no
    // argument ABI to get wrong. The one thing that can go wrong is that the
    // throw path never calls StartTimer, in which case the hook never fires
    // and the knob does nothing -- so the hook counts its own hits, and the
    // count is in the log, because a knob that does nothing and says nothing
    // is the worst of both.

    inline unsigned long long g_fuse_calls   = 0;  // tune_grenades() calls
    inline unsigned long long g_fuse_grenades = 0;  // live grenades seen
    inline unsigned long long g_fuse_failed  = 0;
    inline unsigned long long g_fuse_hook_calls   = 0;  // StartTimer hook hits
    inline unsigned long long g_fuse_hook_applied = 0;  // ... that found a fuse
    inline unsigned long long g_fuse_hook_foreign = 0;  // ... that were not ours
    inline unsigned long long g_fuse_contacts = 0;  // landings seen
    inline unsigned long long g_fuse_detonated = 0;  // ... that were detonated
    inline unsigned long long g_fuse_foreign = 0;  // live grenades that were not ours

    // The multiplier the knob asks for. 1.0 is the game's own fuse.
    inline float g_fuse_multiplier = 1.f;

    using grenade_start_timer_sig = void (*)(Il2CppObject*, const MethodInfo*);
    inline grenade_start_timer_sig o_grenade_start_timer = nullptr;

    // The offsets and the getter, resolved ONCE, on the setup thread.
    //
    // The hook fires on the game's thread, and the metadata memo is not
    // thread-safe: a concurrent insert into it is a corrupted map, not a
    // stale answer. So the hook resolves NOTHING at the moment it fires --
    // everything it needs was resolved when the module was installed, and the
    // hook is a read and a write.
    inline uint32_t g_off_time_spent    = 0;
    inline uint32_t g_off_weapon_source = 0;
    inline const FieldInfo* g_fi_time_spent = nullptr; // retained so try_write_field applies its klass-liveness + bounds gate
    inline float (*g_fuse_delay_getter)(Il2CppObject*, const MethodInfo*) = nullptr;
    inline const MethodInfo* g_fuse_delay_mi = nullptr;

    inline void resolve_fuse_fields(const Il2CppClass* grenade_class) {
        if (!grenade_class || g_off_time_spent) return;
        const FieldInfo* age = il2utils::resolve_field(grenade_class, "_timeSpent");
        const FieldInfo* weapon =
            il2utils::resolve_field(grenade_class, "<WeaponSource>k__BackingField");
        if (!age || !weapon) return;
        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        const Il2CppClass* weapon_class =
            il2utils::resolve_class(image, "EFT.InventoryLogic", "ThrowWeap");
        if (!weapon_class) return;
        const MethodInfo* mi = nullptr;
        const auto get_delay = il2utils::get_method<
            float (*)(Il2CppObject*, const MethodInfo*)>(
            weapon_class, "get_GetExplDelay", 0, true, true, &mi);
        if (!get_delay || !mi) return;
        g_off_time_spent    = static_cast<uint32_t>(age->offset);
        g_off_weapon_source = static_cast<uint32_t>(weapon->offset);
        g_fi_time_spent     = age;
        g_fuse_delay_getter = get_delay;
        g_fuse_delay_mi     = mi;
    }

    // The grenade's OWNERSHIP fields are resolved for the class at hand, in
    // `resolve_ownership_fields` -- not here, because the live list holds
    // THROWABLES and another human's grenades are a different class with
    // their own layout.
    //
    // The offsets themselves are from the game's own disassembly of build
    // 125048146: the thrower's raid id at 0x90 (EFT.Grenade.get_PlayerRaidId
    // is `mov eax,[rcx+90h]`) and the thrower bridge at 0x88
    // (EFT.Grenade.get_Player is `mov rax,[rcx+88h]`).

    // The grenade's own fuse length, in seconds: the throwable item's
    // GetExplDelay, which is a zero-argument float getter -- so there is no
    // argument ABI to get wrong either.
    inline float grenade_fuse_length(Il2CppObject* grenade) {
        if (!grenade || !g_off_weapon_source || !g_fuse_delay_getter) return 0.f;
        Il2CppObject* weapon = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<UINT64>(grenade) + g_off_weapon_source);
        if (!il2utils::is_plausible_managed_pointer(weapon) || !weapon->klass) return 0.f;
        const float delay = g_fuse_delay_getter(weapon, g_fuse_delay_mi);
        return std::isfinite(delay) && delay > 0.f ? delay : 0.f;
    }

    // The grenade's age, which is what the game's countdown subtracts from
    // the fuse length.
    inline void set_grenade_age(Il2CppObject* grenade, float age) {
        if (!grenade || !g_off_time_spent) return;
        // Hardened base: `grenade` is a live EFT.Grenade (GC-managed). The OFFSET
        // is constant; the base can be recycled mid-raid, so route the store through
        // try_write_field (klass-liveness + bounds + __try) instead of the raw offset.
        il2utils::try_write_field(grenade, g_fi_time_spent, age); // ABI-ATTR(D): resolve_field()->offset write, hardened via try_write_field
    }

    inline bool set_grenade_field_bool(Il2CppObject* grenade, const char* name, bool value) {
        if (!grenade || !grenade->klass) return false;
        const FieldInfo* f = il2utils::resolve_field(grenade->klass, name);
        if (!f) return false;
        return il2utils::try_write_field(grenade, f, value);  // ABI-ATTR(D): resolve_field()->offset write — hardened via try_write_field
    }

    // ------------------------------------------------- the contact explode
    //
    // WHAT THE FLAG IS, MEASURED
    // ==========================
    //
    // EFT.Grenade._needExplodeByContact is a BYTE at offset 0xB0 of the
    // grenade. The game's own disassembly (build 125048146) touches it in
    // exactly three places:
    //
    //   Grenade.txt:1110  mov byte ptr [rbx+0B0h],1
    //                    -- a WRITE, at the end of
    //                    ProcessContactExplodeCollision(System.Single impulse)
    //   Grenade.txt:4711  cmp byte ptr [rbx+0B0h],0
    //                    -- a READ, in LateUpdate
    //   Grenade.txt:1493  mov rax,[rax+0B0h] / mov [rcx+0B0h],rax
    //                    -- a field copy
    //
    // There is no other write. So the flag is not a switch that arms a
    // feature: it is the game's own LAST step, and the routine that writes
    // it is the game's contact-explosion DECISION. The sequence the game
    // runs, read out of that routine:
    //
    //   OnCollisionEnter(Collision)
    //     -> the collision's impulse is compared against a threshold, and
    //        ProcessContactExplodeCollision(impulse) is called when it passes
    //     -> the routine compares the settings' MinTimeToContactExplode with
    //        the grenade's own _contactExplodeTimer, and STOPS the fuse
    //        coroutine (MonoBehaviourExtensions.StopBehaviourTimer) when the
    //        contact counts
    //     -> and only then does it set _needExplodeByContact = 1
    //
    // LateUpdate reads the flag and takes the explosion path. So the flag
    // says "the contact already counted, blow it up".
    //
    // WHICH IS THE BUG
    // ================
    //
    // The first version of this knob wrote the flag on every live grenade
    // every frame. That is not "arm the feature" -- it is "the contact
    // already counted", so the grenade is gone on the next LateUpdate, in
    // mid-air, with no contact at all. That is the report of "the nade
    // explodes immediately", and it is why the fuse could never be tested:
    // the two knobs fight over the same grenade.
    //
    // So the flag is written ONCE, at the moment the grenade actually
    // touches something, and never again.
    //
    // HOW A CONTACT IS DETECTED
    // =========================
    //
    // Not by hooking the game's contact handler: OnCollisionEnter takes a
    // UnityEngine.Collision BY VALUE, and the layout of that struct is not
    // something to guess at -- a hook with the wrong argument ABI is an
    // access violation inside the game's own physics callback.
    //
    // The signal used instead is the grenade's own rigidbody, which the
    // throw aim already reads: a grenade that has LANDED had its downward
    // motion arrested. That is a physical question, and it answers itself:
    //
    //   floor     falling, and now it is not      -> it landed
    //   wall      falling, and still falling       -> it hit a wall
    //   ceiling   rising, and now it is not        -> it hit a ceiling
    //
    // Only the vertical component is used, and only "downward motion
    // arrested" counts, so a wall and a ceiling are both left alone and the
    // knob does what it says: it explodes the grenade when it touches the
    // ground.
    //
    // The threshold is one metre per second. A grenade moving slower than
    // that downwards is resting, not falling, and a change of less than
    // that is the physics solver's business rather than a landing.
    inline constexpr float kContactFallSpeed = 1.0f;

    inline bool contact_arrested(const float prev_vy, const float vy) {
        if (!(prev_vy < -kContactFallSpeed)) return false;  // it was not falling
        return (vy - prev_vy) > kContactFallSpeed;          // the fall was stopped
    }

    // The rigidbody's velocity getter, resolved once. Unity 6 renamed
    // Rigidbody.velocity to linearVelocity (get_linearVelocity / set_linearVelocity).
    // The 12-byte Vector3 return uses IL2CPP's hidden result buffer (RCX = buffer,
    // RDX = this) -- the stable IL2CPP x64 ABI, already the Unity 2022 convention,
    // not a Unity 6 change; the same struct-return shape the ItemModule Option<bool>
    // hooks document in module/impl/ItemModule.h.
    inline unity::vector3* (*g_rigidbody_velocity)(unity::vector3*, Il2CppObject*, const MethodInfo*) = nullptr;
    inline const MethodInfo* g_rigidbody_velocity_mi = nullptr;

    inline bool resolve_rigidbody_velocity(const Il2CppClass* rb_class) {
        if (g_rigidbody_velocity) return true;
        if (!rb_class) return false;
        const MethodInfo* mi = nullptr;
        const auto get_velocity = il2utils::get_method<
            unity::vector3* (*)(unity::vector3*, Il2CppObject*, const MethodInfo*)>(
            rb_class, "get_linearVelocity", 0, true, true, &mi);
        if (!get_velocity || !mi) return false;
        g_rigidbody_velocity = get_velocity;
        g_rigidbody_velocity_mi = mi;
        return true;
    }

    // What we know about one grenade, for the contact knob.
    struct contact_state {
        Il2CppObject* grenade = nullptr;
        float prev_vy = 0.f;   // the vertical velocity last time we looked
        bool armed = false;    // it has been detonated; do not do it twice
    };
    inline std::vector<contact_state> g_contact_states;

    // The game's own fuse-stop, resolved on demand: a zero-argument method,
    // so there is no argument ABI to get wrong.
    inline void (*g_stop_timer)(Il2CppObject*, const MethodInfo*) = nullptr;
    inline const MethodInfo* g_stop_timer_mi = nullptr;

    inline bool resolve_stop_timer(const Il2CppClass* grenade_class) {
        if (g_stop_timer) return true;
        if (!grenade_class) return false;
        const MethodInfo* mi = nullptr;
        const auto stop = il2utils::get_method<
            void (*)(Il2CppObject*, const MethodInfo*)>(
            grenade_class, "StopTimer", 0, true, false, &mi);
        if (!stop || !mi) return false;
        g_stop_timer = stop;
        g_stop_timer_mi = mi;
        return true;
    }

    // Detonate one grenade the way the game's own contact path does: stop the
    // fuse first, so the timer does not also blow it up, and then set the
    // flag, which is what LateUpdate reads.
    inline bool detonate_on_contact(Il2CppObject* grenade) {
        if (!grenade || !grenade->klass) return false;
        if (resolve_stop_timer(grenade->klass)) g_stop_timer(grenade, g_stop_timer_mi);
        return set_grenade_field_bool(grenade, "_needExplodeByContact", true);
    }

    /// Apply the contact knob to every live grenade.
    ///
    /// The flag is written when the grenade LANDS, and once per grenade. It
    /// is not written on every frame: the game reads that byte and detonates
    /// the grenade when it sees it, so writing it every frame is the same as
    /// saying "the contact already counted" for a grenade that has not
    /// touched anything.
    inline void tune_grenades(Il2CppObject* game_world, const bool explode_on_landing) {
        if (!explode_on_landing) {
            // The knob is off: forget what we knew, so turning it on later
            // does not detonate a grenade that was already on its way down.
            g_contact_states.clear();
            return;
        }
        ++g_fuse_calls;
        if (!game_world || !game_world->klass) return;
        resolve_rigidbody();
        if (!g_rigidbody_class || !g_rigidbody_type) {
            ++g_fuse_failed;
            return;
        }

        std::vector<Il2CppObject*> live;
        for_each_live_grenade(game_world, [&live](Il2CppObject* grenade) {
            live.push_back(grenade);
        });
        g_fuse_grenades += live.size();

        // Forget the grenades that are gone, so a reused address reads as a
        // new grenade rather than as one already detonated.
        g_contact_states.erase(
            std::remove_if(g_contact_states.begin(), g_contact_states.end(),
                [&live](const contact_state& s) {
                    return std::find(live.begin(), live.end(), s.grenade) == live.end();
                }),
            g_contact_states.end());

        for (Il2CppObject* grenade : live) {
            contact_state* state = nullptr;
            for (contact_state& s : g_contact_states) {
                if (s.grenade == grenade) {
                    state = &s;
                    break;
                }
            }
            if (state && state->armed) continue;

            // ONLY THE PLAYER'S OWN GRENADES. A world-scoped contact knob
            // detonates the AI's nades when THEY land, which changes the
            // fight rather than the player's own throw.
            if (classify_counted(grenade) != ownership::ours) {
                ++g_fuse_foreign;
                continue;
            }

            Il2CppObject* go = grenade_game_object(grenade);
            if (!go) continue;
            Il2CppObject* rb = grenade_rigidbody(go);
            if (!rb) continue;
            if (!resolve_rigidbody_velocity(rb->klass)) {
                ++g_fuse_failed;
                continue;
            }
            unity::vector3 velocity{};
            g_rigidbody_velocity(&velocity, rb, g_rigidbody_velocity_mi);
            const float vy = velocity.y;
            if (!std::isfinite(vy)) continue;

            if (!state) {
                // The first sight of this grenade: remember where it is going,
                // so the next sample can tell a landing from a flight.
                g_contact_states.push_back(contact_state{grenade, vy, false});
                continue;
            }
            if (contact_arrested(state->prev_vy, vy)) {
                state->armed = true;
                ++g_fuse_contacts;
                if (detonate_on_contact(grenade)) ++g_fuse_detonated;
                else ++g_fuse_failed;
                continue;
            }
            state->prev_vy = vy;
        }
    }

    inline void report_fuse() {
        if (!logger::debug_enabled()) return;
        char buf[320];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE,
            "grenade-fuse: frames=%llu grenades=%llu ours=%llu foreign=%llu "
            "contacts=%llu detonated=%llu failed=%llu hook=%llu applied=%llu "
            "hookforeign=%llu raidid=%d mult=%.2f",
            g_fuse_calls, g_fuse_grenades, g_own_ours, g_own_theirs + g_own_unknown,
            g_fuse_contacts, g_fuse_detonated,
            g_fuse_failed, g_fuse_hook_calls, g_fuse_hook_applied, g_fuse_hook_foreign,
            g_local_raid_id, g_fuse_multiplier);
        logger::debug(buf);
    }

    // THE KNOB REPORTS, ONCE PER RAID -- see report_knobs() at the end of this
    // namespace, which is where it lives because it calls the three reports
    // and they are defined further down.
    //
    // report_fuse, report_steer and report_hider all existed and were all
    // never called, so every counter in this file stayed at zero and the log
    // said nothing about any of the grenade knobs. A knob that does nothing
    // and says nothing is the worst of both: from the log it is
    // indistinguishable from a knob that works.
    //
    // They used to print on a 5 s clock, which filled a long session with the
    // same three cumulative tallies over and over (3615 grenade lines in one
    // 3.5 h log). The counters never reset, so the repeating clock added no
    // information -- the tally only moves when a grenade is thrown. They are
    // now emitted once, at the raid-end edge (game_state::set_in_raid(false)),
    // the same free edge final_ending_map::reset() uses. A human reads the
    // grenade activity once, at the boundary, instead of every 5 s.

    // The hook on EFT.Grenade.StartTimer.
    //
    // The MethodInfo is taken as a parameter and handed on unchanged, so the
    // original sees exactly what the game gave it.
    //
    // ONLY THE PLAYER'S OWN GRENADES. The hook is on EFT.Grenade, which is
    // the class the AI's grenades are too, so a world-scoped multiplier
    // scales the AI's fuses as well -- and the knob says "Fuse Multiplier",
    // not "Fuse Multiplier, for the AI as well".
    inline void hk_grenade_start_timer(Il2CppObject* instance, const MethodInfo* mi) {
        ++g_fuse_hook_calls;
        if (instance && g_fuse_multiplier > 0.f && g_fuse_multiplier != 1.f) {
            if (classify_counted(instance) == ownership::ours) {
                const float delay = grenade_fuse_length(instance);
                if (delay > 0.f) {
                    // The game computes remaining = ExplDelay - _timeSpent, so
                    // this age is the one that makes the game's own arithmetic
                    // land on M * ExplDelay.
                    set_grenade_age(instance, delay * (1.f - g_fuse_multiplier));
                    ++g_fuse_hook_applied;
                }
            } else {
                ++g_fuse_hook_foreign;
            }
        }
        if (o_grenade_start_timer) o_grenade_start_timer(instance, mi);
    }

    // -------------------------------------------------------------- the throw aim
    //
    // "Throw the grenade closer to the enemy."
    //
    // The throw cannot be re-aimed from here. The direction and the power are
    // arguments of a call the game makes, and the fields the controller keeps
    // afterwards -- 0x110 the rotation, 0x120 the position, 0x12C the force --
    // are a RECORD of a throw that has already happened: writing them changes
    // nothing that has not already been thrown.
    //
    // What CAN be changed is the grenade's own motion once it is in the air:
    // it is a Rigidbody, and a Rigidbody's velocity is a property. So the
    // grenade is redirected once, on the frame it appears in the live list,
    // toward the nearest enemy: the SPEED is kept and only the direction
    // changes, so it is the same throw, aimed somewhere else.
    //
    // It is a throw-time correction and not a magnet. The grenade does not
    // home in afterwards, and one that misses keeps flying the way it was
    // aimed -- which is also why this cannot be used to pull a grenade back
    // from wherever it landed.
    //
    // The direction needs the enemy's position, which the aimbot has; it is
    // published here rather than passed in, because the hook and the
    // per-frame walk live in different places and the value is one point.

    inline unsigned long long g_steer_calls    = 0;  // steer_new_grenades() calls
    inline unsigned long long g_steer_grenades = 0;  // live grenades seen
    inline unsigned long long g_steer_new      = 0;  // grenades not seen before
    inline unsigned long long g_steer_applied  = 0;  // velocities actually rewritten
    inline unsigned long long g_steer_failed   = 0;
    inline unsigned long long g_steer_foreign  = 0;  // not the player's own

    // Where to throw: the nearest enemy's position, published by the aimbot.
    inline unity::vector3 g_throw_target      = {};
    inline bool           g_throw_target_valid = false;

    // Point one grenade at the target, keeping the speed it was thrown with.
    inline bool steer_grenade(Il2CppObject* grenade, const unity::vector3& target) {
        Il2CppObject* go = grenade_game_object(grenade);
        if (!go) return false;
        Il2CppObject* rb = grenade_rigidbody(go);
        if (!rb) return false;

        Il2CppObject* transform = unity::gameobject_get_transform(go);
        if (!transform) return false;
        const unity::vector3 pos = unity::transform_get_pos(transform);

        // The velocity it was thrown with. get_linearVelocity returns the Vector3
        // through IL2CPP's hidden result buffer (RCX = buffer, RDX = this) -- the
        // stable IL2CPP x64 ABI, not a Unity 6 change -- so it is read into a
        // local rather than returned by value.
        const MethodInfo* mi_get = nullptr;
        const auto get_velocity = il2utils::get_method<
            unity::vector3* (*)(unity::vector3*, Il2CppObject*, const MethodInfo*)>(
            rb->klass, "get_linearVelocity", 0, true, true, &mi_get);
        if (!get_velocity || !mi_get) return false;
        unity::vector3 velocity{};
        get_velocity(&velocity, rb, mi_get);

        const float speed = unity::length(velocity);
        if (!(speed > 0.f)) return false;
        const unity::vector3 direction =
            unity::normalize(target - pos, unity::vector3{0.f, 0.f, 0.f});
        if (!(unity::length(direction) > 0.f)) return false;

        const MethodInfo* mi_set = nullptr;
        const auto set_velocity = il2utils::get_method<
            void (*)(Il2CppObject*, unity::vector3*, const MethodInfo*)>(
            rb->klass, "set_linearVelocity", 1, true, true, &mi_set);
        if (!set_velocity || !mi_set) return false;
        // The 12-byte Vector3 argument is passed by reference (RDX = &value) --
        // the stable IL2CPP x64 ABI, already the Unity 2022 convention.
        unity::vector3 desired = direction * speed;
        set_velocity(rb, &desired, mi_set);
        return true;
    }

    // The grenades we have already steered, so a grenade is redirected once
    // and not on every frame.
    inline std::vector<Il2CppObject*> g_steered;

    /// Redirect every grenade we have not seen before, toward the published
    /// target.
    inline void steer_new_grenades(Il2CppObject* game_world) {
        ++g_steer_calls;
        if (!g_throw_target_valid) return;
        resolve_rigidbody();
        if (!g_rigidbody_class || !g_rigidbody_type) {
            ++g_steer_failed;
            return;
        }

        std::vector<Il2CppObject*> live;
        for_each_live_grenade(game_world, [&live](Il2CppObject* grenade) {
            live.push_back(grenade);
        });
        g_steer_grenades += live.size();

        // Prune the ones that are gone, so a reused address reads as a new
        // grenade rather than as one already redirected.
        g_steered.erase(
            std::remove_if(g_steered.begin(), g_steered.end(),
                [&live](Il2CppObject* g) {
                    return std::find(live.begin(), live.end(), g) == live.end();
                }),
            g_steered.end());

        for (Il2CppObject* grenade : live) {
            if (std::find(g_steered.begin(), g_steered.end(), grenade) != g_steered.end())
                continue;
            g_steered.push_back(grenade);
            ++g_steer_new;
            // ONLY THE PLAYER'S OWN THROW. The steer aims a grenade at the
            // aimbot's target, which is the player's enemy -- and the AI's
            // enemy is the PLAYER. A world-scoped steer therefore throws the
            // AI's grenades at the player, which is the opposite of the knob.
            if (classify_counted(grenade) != ownership::ours) {
                ++g_steer_foreign;
                continue;
            }
            if (steer_grenade(grenade, g_throw_target)) ++g_steer_applied;
            else ++g_steer_failed;
        }
    }

    inline void report_steer() {
        if (!logger::debug_enabled()) return;
        char buf[256];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE,
            "grenade-steer: frames=%llu grenades=%llu new=%llu applied=%llu failed=%llu foreign=%llu",
            g_steer_calls, g_steer_grenades, g_steer_new, g_steer_applied, g_steer_failed,
            g_steer_foreign);
        logger::debug(buf);
    }

    // The three knob reports, once per raid. Called from the raid-end edge
    // (game_state::set_in_raid(false)); see the note above report_fuse for why
    // they exist and why the 5 s clock was dropped. The activity gate keeps a
    // process that never touched a grenade knob from printing three zero lines
    // at every raid end. The counters are cumulative, so once any knob has run
    // the tally prints at each subsequent boundary.
    inline void report_knobs() {
        if (!g_fuse_calls && !g_steer_calls && !g_hide_calls) return;
        report_fuse();
        report_steer();
        report_hider();
    }

}  // namespace grenade_probe

#endif  // INCLUDE_AIMBOT
