#pragma once

#include "../game_state.h"
#include "../Module.h"
#include "../ModuleCategory.h"
#include "../QueuedAction.h"
#include "../skeleton_visibility.h"
#include "../../config/ActionRowValue.h"
#include "../../config/CheckboxValue.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../config/MenuSectionValue.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/gchandle.h"
#include "../../il2cpp/unity.h"
#include "../../util/globals.h"
#include "../../util/logger.h"
#include "WeaponModule.h"

#include <format>
#include <string>
#include <unordered_set>

class DoorsModule : public Module
{
  public:
    DoorsModule();

    MenuSectionValue* section_doors_;
    ActionRowValue* unlock_doors;
    CheckboxValue* always_breach_door;
    // Interactable opener (Magical Hand L2b): the locked WorldInteractiveObject the
    // crosshair rests on is force-unlocked (Locked(1) -> Shut(2)) so the game offers
    // the normal F interaction — doors unlock as you look at them. Lives here next to
    // the bulk unlock button per user request (verified working in-game 2026-09-24).
    // Config keys kept from the old PlayerModule "Magical Hand" section so existing
    // settings persist.
    CheckboxValue* bypass_interaction_check;
    FloatSliderEditableValue* unlock_ray_range;

    void application_update() override;

    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance,
        Il2CppObjectInstance) override;


  private:
    QueuedAction unlock_doors_action_;
    static inline ULONGLONG g_last_unlock_ray_ms = 0;
    // L2b CardReader unlock: the local player for raid-id attribution, and the
    // readers already emitted this raid so a held crosshair cannot re-fire.
    // g_main_player_ is dereferenced (get_RaidId) on the unlock path, so it is a
    // weak_object_handle: the GC's own "collected?" answer replaces the klass check,
    // which a recycled player address passes.
    static inline il2cpp::weak_object_handle g_main_player_;
    static inline std::unordered_set<uintptr_t> g_emitted_readers_;
    static inline unsigned long long g_emitted_readers_epoch_ = 0;

    void unlock_doors_impl();

    // A CardReader "unlock" is a trigger emission, not a DoorState write: the
    // compartment it reveals is subscribed to the trigger via TriggersEmitter,
    // not to the reader's _doorState. Emits each grant trigger once per raid.
    void unlock_card_reader(Il2CppObject* reader, const std::string& go_name);

    // L2b raycast unlock. ISIL-verified context (Workstream #11 / SOLVED #18):
    // EDoorState 1 = Locked, 2 = Shut, 4 = Open, 8 = interaction-busy;
    // CanStartInteraction is only on the network-sync path; the real local gate
    // is InteractionContextHelper.GetAvailableActions, which demands a key only
    // when DoorState == 1. So: raycast -> WIO -> Locked(1) -> set_DoorState(Shut)
    // and the game itself offers the plain F Open. BTR/vehicle doors are outside
    // WorldInteractiveObject entirely — out of scope.
    void apply_interaction_unlock();
};
