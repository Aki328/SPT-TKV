#pragma once
#include "../Module.h"
#include "../ModuleCategory.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../config/MenuSectionValue.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/gchandle.h"
#include "../eft_api.h"
#include "../fast_actions.h"
#include "../../util/logger.h"

// Player action acceleration (the "Player Actions" card). Six multipliers over the
// game's own speed knobs; the arithmetic and the on/off decision live in
// module/fast_actions.h (harness-tested), the hook plumbing lives here, next to the
// combat_feel pattern in WeaponModule.h it is modelled on.
//
// What is hooked, and why these targets (build 1.3.0.1.48588-era dump 130148558):  // ABI-ATTR(E): stale provenance (build 130148558 -> live 135148982)
//
//   hands actions -- the game paces reloads, weapon swaps, med use, draw/holster and
//   jam repair through four animator speed parameters it already drives with skill
//   bonuses. Multiplying the parameter at the setter multiplies the action, animation
//   and gameplay completion together:
//
//     FirearmsAnimator.SetSpeedParameters(reload, draw)      -- weapon equip + holster
//     PlayerAnimator.SetSpeedParameters(reload, draw)        -- body-side mirror of it
//     FirearmsAnimator.SetUseTimeMultiplier(speed)           -- MedsController per heal
//     ObjectInHandsAnimator.SetAnimationSpeed(speed)         -- per-operation show/hide
//     FirearmsAnimator.SetMalfRepairSpeed(fix)               -- pushed, never set by game
//
//   inventory magazine load/unload -- the per-round delay is
//   Task.Delay((int)(loadOneAmmoSpeed * skill * 1000)) inside LoadMagazineProcess /
//   UnloadMagazineProcess; both take loadOneAmmoSpeed as a ctor argument, so the ctor
//   hook divides it by the multiplier. PlayerInventoryController is the LOCAL player's
//   raid controller -- observed players have no client-side inventory processes -- so
//   the ctor hooks need no local-player guard.
//
//   quest plant / marker timer -- EFT.GameTriggers.HandlerPlantAction.OnTriggerEvent
//   is the "place the item or marker here" zone. Its declared signature is
//   OnTriggerEvent(TriggerEvent) -- one managed pointer -- and the hook only
//   touches `this`. The zone's own _plantingTime field is read
//   twice INSIDE that one call: once for the on-screen countdown
//   (BattleUITimerPanel.ShowCountdownPanel) and once as the duration of the plant
//   state whose timer completes the objective (the state compares elapsed against it
//   in PlantPlayerState.ManualAnimatorMoveUpdate). Scaling the FIELD for the duration
//   of the call therefore scales the countdown and the action together. The field is
//   a level-authored value on a MonoBehaviour, so the write is temporary and restored
//   when the call returns -- leaving it divided would compound on the next use of the
//   same zone. Measured on build 125048146 (OnTriggerEvent 0x1217DF0 reads
//   [this+0x3C] for both consumers; PlantTime is compared at PlantPlayerState
//   0x8D1E70); the field offset is resolved by name, never spelled.
//
//   Two hooks, on purpose. The zone above is the only one that can scale the
//   COUNTDOWN, but it is one caller of many: the multi-tool plants
//   (InteractionContextHelper) call MovementState.Plant directly. EFT.IdlePlayerState.Plant
//   is where the duration LANDS -- it stores plantTime into the plant state's
//   PlantTime -- and every plant path goes through it, so it is hooked as well and
//   scales the argument. The zone hook divides the field, which means the value the
//   state hook then sees is ALREADY divided; s_plant_scaled_in_trigger suppresses the
//   second divide for the duration of that one call, so the two never compound.
//
//   A MARKER (beacon) uses none of that. The quick use that puts the marker in hands
//   is only the placement animation; the time a marker objective waits out starts
//   AFTER the beacon exists, as a countdown plus a scheduled trigger whose duration
//   is the quest condition's own ConditionPlaceBeacon.plantTime -- the movement state
//   never sees it. A third hook divides that field inside the one game call that reads
//   it twice; see hk_beacon_timer.
//
// The animator setters on FirearmsAnimator are shared with observed players:
// ObservedPlayerHandsController and its Spawn/Remove operations call
// SetSpeedParameters/SetAnimationSpeed on their own FirearmsAnimator instances with
// network-command speeds. Accelerating those would play remote players' animations
// faster than their real state changes, so the shared-method hooks forward
// unmodified unless the call targets the local player's current hands-controller
// animator (g_local_animator, refreshed every gameworld_update; on a mismatch the
// chain is re-walked once against g_main_player, which catches the weapon-switch
// frame before the next refresh). PlayerAnimator.SetSpeedParameters has one caller
// in this build -- the local FirearmController -- and its hook still checks the
// Player field identity in case a future caller appears.

namespace player_actions_hooks {

    using void_ff_sig = void (*)(Il2CppObject*, float, float);
    using void_f_sig = void (*)(Il2CppObject*, float);
    using void_obj_sig = void (*)(Il2CppObject*, Il2CppObject*);
    // LoadMagazineProcess.ctor(InventoryController, Magazine, Ammo, int count, bool elite,
    //                          float loadOneAmmoSpeed): the two ints are stack-passed, the
    //                          float lands in xmm0 -- the declaration order IS the ABI order.
    using load_ctor_sig = void (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*, Il2CppObject*, int, bool, float);
    // UnloadMagazineProcess.ctor(InventoryController, Magazine, float loadOneAmmoSpeed, bool elite).
    using unload_ctor_sig = void (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*, float, bool);

    inline void_ff_sig o_set_speed_params = nullptr;
    inline void_ff_sig o_player_animator_speed_params = nullptr;
    inline void_f_sig o_set_use_time = nullptr;
    inline void_f_sig o_set_anim_speed = nullptr;
    inline load_ctor_sig o_load_ctor = nullptr;
    inline unload_ctor_sig o_unload_ctor = nullptr;
    inline void_obj_sig o_plant_trigger = nullptr;

    inline bool installed_speed_params = false;
    inline bool installed_player_animator = false;
    inline bool installed_use_time = false;
    inline bool installed_anim_speed = false;
    inline bool installed_load_ctor = false;
    inline bool installed_unload_ctor = false;
    inline bool installed_plant_trigger = false;

    // Current multipliers, written by sync() (called every frame from the module) and
    // read by the hooks. Main thread on both sides, like combat_feel's flags.
    inline float g_reload = 1.0f;
    inline float g_draw = 1.0f;
    inline float g_med = 1.0f;
    inline float g_malf = 1.0f;
    inline float g_magload = 1.0f;
    inline float g_plant = 1.0f;

    // Plant-hook coordination, both explained at the hooks themselves:
    // s_plant_scaled_in_trigger keeps the zone hook and the state hook from dividing
    // the same duration twice, and s_plant_field_missing_warned turns a renamed
    // _plantingTime from a silent no-op into one line in the log.
    inline bool s_plant_scaled_in_trigger = false;
    inline bool s_plant_field_missing_warned = false;

    // Local-player identity for the shared-setter guard. gameworld_update keeps all
    // three current; the mismatch paths re-walk the chain so the weapon-switch frame
    // is covered before the next refresh. g_local_animator is the FirearmsAnimator of
    // the current hands controller; g_local_body_animator is the PlayerAnimator FIELD
    // of the local player (dump.cs 1.3.0.1.48558: EFT.Player.PlayerAnimator @ 0x890) --
    // a different object from the FirearmsAnimator, which is why the two setters need
    // two identities. PlayerAnimator.SetSpeedParameters has exactly one caller in this
    // build (Player/FirearmController), so observed players never reach it; the guard
    // is cheap insurance against a future caller, not a hot-path filter.
    //
    // g_main_player is DEREFERENCED by the two mismatch fallbacks below, so it is a
    // weak_object_handle (weak-link oracle + pin): the fallback reads the GC's own
    // "collected?" answer instead of the klass heuristic, which a recycled player
    // address passes. g_local_animator / g_local_body_animator stay RAW: they are only
    // COMPARED (self == g_local_animator), never dereferenced, and the fast path must
    // stay a bare pointer compare -- a weak link's get_target lock there would sit on
    // a per-shared-setter path.
    inline il2cpp::weak_object_handle g_main_player;
    inline Il2CppObject* g_local_animator = nullptr;
    inline Il2CppObject* g_local_body_animator = nullptr;

    // Raw pointer for the chained SetMalfRepairSpeed push -- the game never calls it
    // (zero callers in this build), so there is no orig trampoline; we call the body
    // directly. Resolved once, memoised by resolve_method.
    inline void_f_sig s_set_malf_repair = nullptr;

    inline const Il2CppClass* find_class(const char* namespaze, const char* name) {
        const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!img) return nullptr;
        return il2utils::resolve_class(img, namespaze, name);
    }

    // FirearmsAnimator and ObjectInHandsAnimator live in the global namespace; Player
    // classes are namespaced. Mirrors combat_feel::find_class's two-pass fallback.
    inline const Il2CppClass* find_animator_class(const char* name) {
        if (const Il2CppClass* c = find_class("EFT.Animations", name)) return c;
        return find_class("", name);
    }

    // Player -> PlayerInventoryController -> <process>. Observe-only: never force
    // Class::Init (its recursive parent walk faults on a GC-freed -1 parent
    // mid-raid); skip until the game has initialised Player itself.
    inline const Il2CppClass* find_process_class(const char* process) {
        const Il2CppClass* player = find_class("EFT", "Player");
        if (!player) return nullptr;
        if (!il2cpp::il2cpp_class_initialized(player)) return nullptr;
        const Il2CppClass* inventory_controller =
            il2utils::resolve_class_nested(player, "PlayerInventoryController");
        if (!inventory_controller) return nullptr;
        return il2utils::resolve_class_nested(inventory_controller, process);
    }

    inline bool is_local_animator(Il2CppObject* self) {
        if (self == g_local_animator) return true;
        // The fast path is a bare pointer compare and safe on a stale value; the
        // fallback DEREFERENCES g_main_player, and a transit tears the world down
        // while is_in_raid stays true, so the refresh in gameworld_update can lag
        // behind the destruction. Revalidate before the walk: the weak link is the
        // GC's own "collected?" answer, so a recycled player address reads as
        // "not local", never as something to call get_HandsController on.
        if (!self) return false;
        Il2CppObject* main_player = g_main_player.live();
        if (!main_player) return false;
        if (!g_main_player.gc_tracked()
            && !eft_api::is_il2cpp_object_likely_valid(main_player))
            return false;
        return eft_api::hands_state::live_firearms_animator(main_player) == self;
    }

    // PlayerAnimator is a public field ON EFT.Player, not a hands-controller
    // property, so the mismatch fallback reads the field directly.
    inline bool is_local_body_animator(Il2CppObject* self) {
        if (self == g_local_body_animator) return true;
        if (!self) return false;
        Il2CppObject* main_player = g_main_player.live();
        if (!main_player) return false;
        if (!g_main_player.gc_tracked()
            && !eft_api::is_il2cpp_object_likely_valid(main_player))
            return false;
        Il2CppObjectInstance player(main_player);
        return player.get_field<Il2CppObject*>("PlayerAnimator") == self;
    }

    // Raid-edge teardown: the three identity pointers are raw managed pointers and
    // must not outlive the world they name. Called from the module's out-of-raid
    // branch (and never in-raid); defined in the .cpp, not here, because the world-
    // cache audit reads clearing statements out of .cpp bodies.
    void reset_local_identity();

    // Pushed wherever the game re-applies speed parameters (see the namespace header
    // comment): SetMalfRepairSpeed has no game callers in this build, and the repair
    // state's speed parameter keeps whatever value it was last given.
    inline void push_malf_repair_speed(Il2CppObject* firearms_animator) {
        if (!fast_actions::active(g_malf) || !firearms_animator) return;
        if (!s_set_malf_repair) {
            if (const Il2CppClass* fa = find_animator_class("FirearmsAnimator")) {
                if (const MethodInfo* m = il2utils::resolve_method(fa, "SetMalfRepairSpeed", 1))
                    s_set_malf_repair = reinterpret_cast<void_f_sig>(m->methodPointer);
            }
            if (!s_set_malf_repair)
                logger::warn("player_actions: SetMalfRepairSpeed unresolved; jam repair speed will not change");
        }
        if (s_set_malf_repair) s_set_malf_repair(firearms_animator, fast_actions::clamp_mult(g_malf));
    }

    inline void hk_set_speed_params(Il2CppObject* self, float reload, float draw) {
        if (!is_local_animator(self)) {
            if (o_set_speed_params) o_set_speed_params(self, reload, draw);
            return;
        }
        if (o_set_speed_params)
            o_set_speed_params(self, fast_actions::scale_param(reload, g_reload),
                fast_actions::scale_param(draw, g_draw));
        push_malf_repair_speed(self);
    }

    inline void hk_player_animator_speed_params(Il2CppObject* self, float reload, float draw) {
        if (!is_local_body_animator(self)) {
            if (o_player_animator_speed_params) o_player_animator_speed_params(self, reload, draw);
            return;
        }
        if (o_player_animator_speed_params)
            o_player_animator_speed_params(self, fast_actions::scale_param(reload, g_reload),
                fast_actions::scale_param(draw, g_draw));
    }

    inline void hk_set_use_time(Il2CppObject* self, float speed) {
        if (o_set_use_time) o_set_use_time(self, fast_actions::scale_param(speed, g_med));
    }

    inline void hk_set_anim_speed(Il2CppObject* self, float speed) {
        if (!is_local_animator(self)) {
            if (o_set_anim_speed) o_set_anim_speed(self, speed);
            return;
        }
        if (o_set_anim_speed)
            o_set_anim_speed(self, fast_actions::scale_param(speed, g_draw));
    }

    inline void hk_load_ctor(Il2CppObject* self, Il2CppObject* inventory_controller, Il2CppObject* magazine,
        Il2CppObject* ammo, int count, bool elite, float load_one_ammo_speed) {
        if (o_load_ctor)
            o_load_ctor(self, inventory_controller, magazine, ammo, count, elite,
                fast_actions::scale_duration(load_one_ammo_speed, g_magload));
    }

    inline void hk_unload_ctor(Il2CppObject* self, Il2CppObject* inventory_controller, Il2CppObject* magazine,
        float load_one_ammo_speed, bool elite) {
        if (o_unload_ctor)
            o_unload_ctor(self, inventory_controller, magazine,
                fast_actions::scale_duration(load_one_ammo_speed, g_magload), elite);
    }

    // Restores an authored float the hook divided for the span of one game call, even
    // if the game throws out of it (IL2CPP propagates managed exceptions as C++
    // ones): a field left divided would compound on the next use of the same zone or
    // the same quest condition.
    struct float_field_restore
    {
        Il2CppObjectInstance* object = nullptr;
        const char* field = nullptr;
        float original = 0.f;
        bool needed = false;
        ~float_field_restore() {
            if (needed) object->set_field<float>(field, original);
        }
    };

    // True for exactly the span of one game OnTriggerEvent call, so the state hook
    // below knows the duration it is handed has already been divided. A scope guard
    // rather than a manual reset, because IL2CPP propagates managed exceptions as
    // C++ ones and a missed reset would divide the NEXT plant twice.
    struct plant_scaled_scope
    {
        bool previous = false;
        explicit plant_scaled_scope(const bool value) : previous(s_plant_scaled_in_trigger) {
            s_plant_scaled_in_trigger = value;
        }
        ~plant_scaled_scope() { s_plant_scaled_in_trigger = previous; }
    };

    // EFT.IdlePlayerState.Plant(bool enabled, bool multitool, float plantTime,
    // Action<bool> action) is where the duration LANDS: its body writes plantTime into
    // the plant state's PlantTime (PlantPlayerState+0x58), which
    // PlantPlayerState.ManualAnimatorMoveUpdate compares elapsed against. Every plant
    // path reaches it -- the quest zone through MovementState.Plant, the multi-tool
    // plants through the same virtual call -- so this hook makes the ACTION faster even
    // when a caller never touches HandlerPlantAction.
    //
    // ABI, from the 1.3.0.1.48558 disassembly: this in rcx, enabled in rdx, multitool
    // in r8 (`movzx edi,r8b`), plantTime in xmm3 (`movaps xmm6,xmm3`), and action as
    // the fifth argument ON THE STACK (MS x64 assigns the integer and SSE register
    // files by argument POSITION, so slot 3 is xmm3 and slot 4 is stack; the body
    // reads it from [rsp+60h]).
    using plant_state_sig = void (*)(Il2CppObject*, bool, bool, float, Il2CppObject*);
    inline plant_state_sig o_state_plant = nullptr;
    inline bool installed_state_plant = false;

    inline void hk_state_plant(Il2CppObject* self, bool enabled, bool multitool, float plant_time,
        Il2CppObject* action) {
        if (!o_state_plant) return;
        const float scaled = s_plant_scaled_in_trigger
            ? plant_time
            : fast_actions::scale_duration(plant_time, g_plant);
        if (scaled != plant_time)
            logger::debug("player_actions: plant duration {} s -> {} s", plant_time, scaled);
        o_state_plant(self, enabled, multitool, scaled, action);
    }

    // A MARKER (beacon) uses neither of the above. The quick use that puts the marker
    // in hands is only the placement ANIMATION; the time a marker objective actually
    // waits out starts AFTER the beacon exists, as a countdown plus a scheduled
    // trigger whose duration is the quest condition's own
    // ConditionPlaceBeacon.plantTime. Nothing in the movement state ever sees it.
    //
    // That timer is started by the beacon closure
    // InteractionContextHelper.<>c__DisplayClass8_3.<GetAvailableActions>b__7(IResult):
    // it reads this.resultBeacon.plantTime twice in one call -- once for the
    // "Protect objective" countdown panel and once as the duration it schedules -- and
    // the objective completes when that trigger fires. Same shape as the quest zone
    // above, so the same trick: divide the field for the span of the call and restore
    // it, which scales the countdown and the trigger together.
    //
    // The closure index (8_3) and the lambda number (b__7) are compiler-generated and
    // move when the game's InteractionContextHelper changes; a miss here fails open
    // (the marker keeps its authored timer) and warns once, so a game update shows up
    // as one log line rather than as a silent regression.
    // (the closure runs on one managed pointer, so void_obj_sig covers it)
    inline void_obj_sig o_beacon_timer = nullptr;
    inline bool installed_beacon_timer = false;
    inline bool s_beacon_field_missing_warned = false;

    inline const Il2CppClass* find_beacon_closure_class() {
        // Memoised on success and retried on a miss, but it does its OWN nested-type
        // scan instead of resolve_class_nested: that one logs a warning on every
        // failure and sync() runs every frame, so a renamed closure would flood the
        // log at 60 lines a second. One warning, then silent retries.
        static const Il2CppClass* cached = nullptr;
        static bool warned = false;
        if (cached) return cached;
        const Il2CppClass* helper = find_class("EFT", "InteractionContextHelper");
        if (!helper) return nullptr;
        // Observe-only: never force Class::Init (recursive parent walk faults on a
        // GC-freed -1 parent mid-raid). nestedTypes is built lazily by the iterator.
        if (!il2cpp::il2cpp_class_initialized(helper)) return nullptr;
        void* iter = nullptr;
        while (const Il2CppClass* nested =
                   il2cpp::il2cpp_class_get_nested_types(const_cast<Il2CppClass*>(helper), &iter)) {
            if (nested->name && std::strcmp(nested->name, "<>c__DisplayClass8_3") == 0) {
                cached = nested;
                return cached;
            }
        }
        if (!warned) {
            warned = true;
            logger::warn("player_actions: InteractionContextHelper.<>c__DisplayClass8_3 was not found; "
                         "the marker timer will not be scaled on this build");
        }
        return nullptr;
    }

    inline void hk_beacon_timer(Il2CppObject* self, Il2CppObject* result) {
        if (!o_beacon_timer) return;
        if (!self || !fast_actions::active(g_plant)) {
            o_beacon_timer(self, result);
            return;
        }
        Il2CppObjectInstance closure(self);
        Il2CppObject* beacon = closure.get_field<Il2CppObject*>("resultBeacon");
        if (!beacon) {
            if (!s_beacon_field_missing_warned) {
                s_beacon_field_missing_warned = true;
                logger::warn("player_actions: the beacon closure has no resultBeacon; the marker timer "
                             "cannot be scaled on this build");
            }
            o_beacon_timer(self, result);
            return;
        }
        // Weak oracle + pin for the beacon write target, mirroring
        // always_on::force_local_raid_mode: `beacon` is a raw managed pointer read
        // from the closure, and the set_field writes below (plus the
        // float_field_restore write-back after o_beacon_timer) dereference it.
        // Attach at obtain time (while alive), pin for the writes. Untracked
        // degrade -> pin() returns the raw pointer and the set_field klass gate
        // stays the liveness check.
        il2cpp::weak_object_handle beacon_held;
        beacon_held.attach(beacon);
        Il2CppObject* held_beacon = beacon_held.pin();
        if (held_beacon == nullptr) {
            o_beacon_timer(self, result);
            return;
        }
        Il2CppObjectInstance condition(held_beacon);
        if (!il2utils::resolve_field(held_beacon->klass, "plantTime")) {
            if (!s_beacon_field_missing_warned) {
                s_beacon_field_missing_warned = true;
                logger::warn("player_actions: ConditionPlaceBeacon.plantTime did not resolve; the "
                             "marker timer cannot be scaled on this build");
            }
            o_beacon_timer(self, result);
            return;
        }
        const float original = condition.get_field<float>("plantTime");
        const float scaled = fast_actions::scale_duration(original, g_plant);
        float_field_restore restore{&condition, "plantTime", original, scaled != original};
        if (restore.needed) condition.set_field<float>("plantTime", scaled);
        logger::debug("player_actions: beacon timer {} s -> {} s (x{})", original, scaled, g_plant);
        o_beacon_timer(self, result);
    }

    inline void hk_plant_trigger(Il2CppObject* self, Il2CppObject* trigger_event) {
        if (!o_plant_trigger) return;
        if (!self || !fast_actions::active(g_plant)) {
            o_plant_trigger(self, trigger_event);
            return;
        }
        // Weak oracle + pin for the handler write target, mirroring
        // always_on::force_local_raid_mode: `self` is the game's `this`, and the
        // set_field writes below (plus the float_field_restore write-back after
        // o_plant_trigger) dereference it. Attach at obtain time, pin for the
        // writes. Untracked degrade -> pin() returns the raw pointer.
        il2cpp::weak_object_handle handler_held;
        handler_held.attach(self);
        Il2CppObject* held_self = handler_held.pin();
        if (held_self == nullptr) {
            o_plant_trigger(self, trigger_event);
            return;
        }
        Il2CppObjectInstance handler(held_self);
        if (!il2utils::resolve_field(held_self->klass, "_plantingTime")) {
            // A MISS used to be silent -- get_field returned 0, scale_duration passed
            // 0 through, and the zone ran at its authored time with nothing said,
            // indistinguishable from a hook that never fired. Say it once; the state
            // hook above still shortens the action, only the countdown text is stuck.
            if (!s_plant_field_missing_warned) {
                s_plant_field_missing_warned = true;
                logger::warn("player_actions: HandlerPlantAction._plantingTime did not resolve; the "
                             "plant countdown cannot be scaled on this build (the action's own timer is)");
            }
            o_plant_trigger(self, trigger_event);
            return;
        }
        // _plantingTime is a DURATION, so this DIVIDES it: 5x turns a 5 s plant
        // into 1 s. It never lengthens -- scale_param (which multiplies) is for
        // the animator SPEED parameters, not for a wait.
        const float original = handler.get_field<float>("_plantingTime");
        const float scaled = fast_actions::scale_duration(original, g_plant);
        float_field_restore restore{&handler, "_plantingTime", original, scaled != original};
        if (restore.needed) handler.set_field<float>("_plantingTime", scaled);
        logger::debug("player_actions: plant zone _plantingTime {} s -> {} s (x{})", original, scaled, g_plant);
        // The value the game is about to pass to Plant() is the field it just read,
        // i.e. already divided -- tell the state hook not to divide it again.
        const plant_scaled_scope scaled_scope(restore.needed);
        o_plant_trigger(self, trigger_event);
    }

    inline void sync(const float reload, const float draw, const float med, const float malf,
        const float magload, const float plant) {
        g_reload = reload;
        g_draw = draw;
        g_med = med;
        g_malf = malf;
        g_magload = magload;
        g_plant = plant;

        // SetSpeedParameters also carries the chained jam-repair push, so it stays
        // hooked while EITHER reload/draw is boosted or the repair push is wanted.
        const bool want_reload = fast_actions::active(reload) || fast_actions::active(draw) ||
            fast_actions::active(malf);
        const bool want_draw = fast_actions::active(draw);
        const bool want_med = fast_actions::active(med);
        const bool want_magload = fast_actions::active(magload);
        const bool want_plant = fast_actions::active(plant);

        il2utils::set_method_hook(find_animator_class("FirearmsAnimator"), "SetSpeedParameters", 2,
            hk_set_speed_params, &o_set_speed_params, &installed_speed_params, want_reload);
        il2utils::set_method_hook(find_class("EFT", "PlayerAnimator"), "SetSpeedParameters", 2,
            hk_player_animator_speed_params, &o_player_animator_speed_params, &installed_player_animator,
            want_reload);
        il2utils::set_method_hook(find_animator_class("FirearmsAnimator"), "SetUseTimeMultiplier", 1,
            hk_set_use_time, &o_set_use_time, &installed_use_time, want_med);
        il2utils::set_method_hook(find_animator_class("ObjectInHandsAnimator"), "SetAnimationSpeed", 1,
            hk_set_anim_speed, &o_set_anim_speed, &installed_anim_speed, want_draw);
        il2utils::set_method_hook(find_process_class("LoadMagazineProcess"), ".ctor", 6,
            hk_load_ctor, &o_load_ctor, &installed_load_ctor, want_magload);
        il2utils::set_method_hook(find_process_class("UnloadMagazineProcess"), ".ctor", 4,
            hk_unload_ctor, &o_unload_ctor, &installed_unload_ctor, want_magload);

        // Both plant hooks are installed together and both log the transition: a
        // hook that never installed and a hook that fired on nothing look identical
        // from in front of the game, and the first report of the plant timer not
        // applying could not tell them apart.
        {
            const bool was = installed_state_plant;
            il2utils::set_method_hook(find_class("EFT", "IdlePlayerState"), "Plant", 4,
                hk_state_plant, &o_state_plant, &installed_state_plant, want_plant);
            if (installed_state_plant != was)
                logger::info(std::format("player_actions: IdlePlayerState::Plant hook {} (x{:.2f})",
                    installed_state_plant ? "installed" : "removed", plant));
        }
        {
            const bool was = installed_plant_trigger;
            il2utils::set_method_hook(find_class("EFT.GameTriggers", "HandlerPlantAction"), "OnTriggerEvent", 1,
                hk_plant_trigger, &o_plant_trigger, &installed_plant_trigger, want_plant);
            if (installed_plant_trigger != was)
                logger::info(std::format("player_actions: HandlerPlantAction::OnTriggerEvent hook {} (x{:.2f})",
                    installed_plant_trigger ? "installed" : "removed", plant));
        }
        // Guarded on the class: set_method_hook warns on a null class on EVERY call,
        // and this closure is the one target whose name is compiler-generated, so a
        // game update would otherwise turn a missing closure into a 60 Hz log flood.
        if (const Il2CppClass* closure = find_beacon_closure_class()) {
            const bool was = installed_beacon_timer;
            il2utils::set_method_hook(closure, "<GetAvailableActions>b__7", 1,
                hk_beacon_timer, &o_beacon_timer, &installed_beacon_timer, want_plant);
            if (installed_beacon_timer != was)
                logger::info(std::format("player_actions: beacon timer hook {} (x{:.2f}, marker)",
                    installed_beacon_timer ? "installed" : "removed", plant));
        }
    }

    inline void force_unhook_all() {
        sync(1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
    }
} // namespace player_actions_hooks

class PlayerActionsModule : public Module
{
  public:
    PlayerActionsModule();

    MenuSectionValue* section_;
    FloatSliderEditableValue* reload_speed;
    FloatSliderEditableValue* draw_holster_speed;
    FloatSliderEditableValue* med_use_speed;
    FloatSliderEditableValue* jam_repair_speed;
    FloatSliderEditableValue* mag_load_speed;
    FloatSliderEditableValue* plant_speed;

    void draw_overlay(ImDrawList* draw_list) override;

    void application_update() override;

    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world_instance,
        Il2CppObjectInstance main_player) override;

};
