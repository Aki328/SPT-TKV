#pragma once
// Consolidated game-derived MANAGED FIELD OFFSETS, one C++ struct per procured
// IL2CPP type. The structs were derived for game build 1.3.5.1.48982
// (GameDump/135148982/dump.cs); each field carries a one-line
// `// dump.cs:<line> TypeDefIndex N` provenance pointer so a future audit
// can re-verify every offset in one place instead of re-grepping the tree
// for magic numbers. Overlapping layouts were verified unchanged in
// 1.3.5.1.49322 (donated-constants validation of 2026-12-15 against
// GameDump/135149322 DiffableCs + PDB; see docs/DONATED_OFFSETS_STATUS.md).
//
// PURE: <cstdint> only. No IL2CPP, no Windows, no project headers, so this can
// be included by any TU -- the pure decision headers as well as the
// Aimbot-gated probe headers -- without pulling the runtime in.
//
// VALUES ARE THE CONTRACT. Every member is an OBJECT-RELATIVE INSTANCE field
// offset -- the byte offset from the start of a live managed object to the
// field, exactly what `*(T*)((uintptr_t)obj + off)` uses. They come straight
// from the dump.cs `// Fields:` list, which is authoritative for FIELD offsets.
// The +0x1600 method-RVA/file-offset correction applies to the METHOD
// `Offset:` column only and is NOT used here; it cannot shift a field offset.
//
// ONE GOTCHA the dump.cs `// Fields:` list has, and how it is handled here: a
// CLASS lists OBJECT-RELATIVE offsets directly, but a STRUCT (value type) that
// is itself a field of another struct lists STRUCT-RELATIVE offsets. The
// ClientGrenadeHandsController offsets below are the object-relative form the
// probe actually reads, so the containment chain (GrenadePacket@0x100 ->
// GrenadeThrowData@0xC) is spelled out and the per-field struct-relative value
// is shown beside the object-relative one.

#include <cstdint>
// The donated 1.3.5.1.49322 constants were validated against
// GameDump/135149322 on 2026-12-15 and then stripped as unused (see
// docs/DONATED_OFFSETS_STATUS.md); recover from git history if needed.

namespace game_structs {

    // EFT.ClientGrenadeHandsController. dump.cs:332923 TypeDefIndex 8439.
    //
    // The throw record the grenade probe reads is the controller's
    // `GrenadePacket` struct at +0x100 (dump.cs:332926), specifically its
    // `GrenadeThrowData` member at +0xC inside that packet (GrenadePacket
    // dump.cs:1609504 TypeDefIndex 32518). The five offsets below are
    // CONTROLLER-OBJECT-RELATIVE: GrenadeThrowData's own `// Fields:` list
    // (dump.cs:1609536 TypeDefIndex 32519) gives struct-relative offsets --
    // HasThrowData 0x0, ThrowGrenadeRotation 0x4, ThrowGreanadePosition 0x14,
    // ThrowForce 0x20, LowThrow 0x2C -- and 0x100 + 0xC = 0x10C is the base
    // added to each.
    //
    // ISIL Assembly-CSharp/EFT/ClientGrenadeHandsController.txt:963-974
    // (ThrowGrenade) stores the same five slots: `mov byte [r14+10Ch],1`,
    // `movups [r14+110h],xmm0`, `movsd [r14+120h],xmm0` / `mov [r14+128h],eax`,
    // `movsd [r14+12Ch],xmm0` / `mov [r14+134h],eax`, `mov [r14+138h],bl`.
    struct ClientGrenadeHandsController {
        static constexpr std::uintptr_t has_throw_data = 0x10C; // = GrenadeThrowData.HasThrowData (0x0); dump.cs:1609539 TypeDefIndex 32519
        static constexpr std::uintptr_t throw_rotation  = 0x110; // = GrenadeThrowData.ThrowGrenadeRotation (0x4, Quaternion 16 B); dump.cs:1609540 TypeDefIndex 32519
        static constexpr std::uintptr_t throw_position  = 0x120; // = GrenadeThrowData.ThrowGreanadePosition (0x14, Vector3); dump.cs:1609541 TypeDefIndex 32519
        static constexpr std::uintptr_t throw_force     = 0x12C; // = GrenadeThrowData.ThrowForce (0x20, Vector3); dump.cs:1609542 TypeDefIndex 32519
        static constexpr std::uintptr_t low_throw       = 0x138; // = GrenadeThrowData.LowThrow (0x2C); dump.cs:1609543 TypeDefIndex 32519
    };

    // LookSensor (global namespace, Assembly-CSharp). dump.cs:69610
    // TypeDefIndex 1560. LayerMask is a one-int struct, so the backing field is
    // a plain int at this offset. ISIL Assembly-CSharp/LookSensor.txt:64/74
    // (get_Mask / set_Mask) reads/writes `[rcx+0B8h]`.
    struct LookSensor {
        static constexpr std::uintptr_t mask = 0xB8; // <Mask>k__BackingField (LayerMask); dump.cs:69639 TypeDefIndex 1560
    };

    // EFT.PhysicalBase. dump.cs:100357 TypeDefIndex 2350.
    // ISIL Assembly-CSharp/PhysicalBase.txt:8491 (`movsd [rbx+0B4h],xmm9` for
    // BaseInertiaLimits) and :4622 (`mov [rcx+128h],dl` in set_EncumberDisabled)
    // corroborate both.
    struct PhysicalBase {
        static constexpr std::uintptr_t base_inertia_limits = 0xB4;  // BaseInertiaLimits (Vector3); dump.cs:100391 TypeDefIndex 2350
        static constexpr std::uintptr_t encumber_disabled   = 0x128; // _encumberDisabled (bool); dump.cs:100419 TypeDefIndex 2350
    };

    // EFT.JumpPlayerState. dump.cs:283079 TypeDefIndex 7122.
    // ISIL Assembly-CSharp/EFT/JumpPlayerState.txt corroborates all four:
    // `movss [rbx+0B4h],xmm0` (:361, _currentMagnitude), `[rbx+0B8h],xmm0`
    // (:360, _initialMagnitude), `[rbx+0DCh],xmm0` (:149, _skilledBoost),
    // `[rbx+0F4h],xmm0` (:427, _potentialH).
    struct JumpPlayerState {
        static constexpr std::uintptr_t current_magnitude = 0xB4; // _currentMagnitude (float); dump.cs:283084 TypeDefIndex 7122
        static constexpr std::uintptr_t initial_magnitude = 0xB8; // _initialMagnitude (float); dump.cs:283085 TypeDefIndex 7122
        static constexpr std::uintptr_t skilled_boost     = 0xDC; // _skilledBoost (float); dump.cs:283092 TypeDefIndex 7122
        static constexpr std::uintptr_t potential_h       = 0xF4; // _potentialH (float); dump.cs:283100 TypeDefIndex 7122
    };

    // EFT.Player. dump.cs:266783 TypeDefIndex 6791.
    //
    // The get_* getter sweep collapsed each pure field-return managed getter
    // (`mov rax,[rcx+OFF]; ret`) to a direct offset read below. Every one of
    // these offsets is the object-relative instance-field offset on Player, so
    // it also holds for subclasses (ClientPlayer/ObservedPlayer) -- the IL2CPP
    // instance layout is inherited unchanged.
    struct Player {
        // 1.4.0.0.49581 runtime FieldInfo dump (2026-12-28):
        //   <Profile>k__BackingField 0xAD0, _questController 0xB58,
        //   <MovementContext>k__BackingField 0x60, _playerBody 0x1A8,
        //   <CameraPosition>k__BackingField 0x3C0, <Loyalty>k__BackingField 0xB18,
        //   _handsController 0xB50, <ProceduralWeaponAnimation>k__BackingField 0x3C8.
        // get_Profile/get_QuestController/get_MovementContext bodies were also
        // read and confirmed (`mov rax,[rcx+0xAD0/B58/60]; ret`).
        static constexpr std::uintptr_t movement_context = 0x60;  // MovementContext <MovementContext>k__BackingField
        static constexpr std::uintptr_t player_body      = 0x1A8; // PlayerBody _playerBody
        static constexpr std::uintptr_t camera_position  = 0x3C0; // Transform <CameraPosition>k__BackingField
        static constexpr std::uintptr_t profile          = 0xAD0; // Profile <Profile>k__BackingField
        static constexpr std::uintptr_t loyalty          = 0xB18; // PlayerLoyaltyData <Loyalty>k__BackingField
        static constexpr std::uintptr_t hands_controller = 0xB50; // Player.AbstractHandsController _handsController
        static constexpr std::uintptr_t procedural_weapon_animation = 0x3C8; // ProceduralWeaponAnimation <ProceduralWeaponAnimation>k__BackingField
        static constexpr std::uintptr_t quest_controller = 0xB58; // QuestController _questController
    };

    // EFT.InventoryLogic.SightComponent. DiffableCs 49322 SightComponent.cs:
    // ISightComponentTemplate _template @0x20. get_AdjustableOpticData is a
    // pure field return (ISIL 49322: mov rax,[rcx+20h]; ret).
    struct SightComponent {
        static constexpr std::uintptr_t adjustable_optic_data = 0x20; // ISightComponentTemplate _template; DiffableCs 49322 SightComponent.cs
    };

    // EFT.Quests.Conditional<T>. <ProgressCheckers>k__BackingField at 0x40:
    // get_ProgressCheckers is a pure field return (ISIL mov rax,[rcx+40h];
    // ret, measured in quest_objectives.h; 49322 PDB 0x7397A0 capstone same).
    // NOTE: EFT.FinalConditionChecks.TempConditional is a DIFFERENT class
    // whose same-named getter reads +0x28 -- receiver must be Conditional/Quest.
    struct Conditional {
        static constexpr std::uintptr_t progress_checkers = 0x40; // Dictionary<Condition,ConditionProgressChecker> <ProgressCheckers>k__BackingField; ISIL/PDB pure field return (DiffableCs generic definition lists 0x0)
    };

    // EFT.SpawnDelayModel<T> (generic base of Boss/SimpleBotSpawnDelayModel).
    // DiffableCs lists the generic definition at 0x0; the instantiated offsets
    // are proven by 49322 PDB bodies: get_Count mov eax,[rcx+20h]; ret
    // (0x8093C0), get_CreatedTime movss xmm0,[rcx+34h]; ret (0xCE5970).
    // Base-class field offsets are inheritance-fixed across instantiations.
    struct SpawnDelayModel {
        static constexpr std::uintptr_t count        = 0x20; // int <Count>k__BackingField; PDB get_Count pure field return (DiffableCs generic definition lists 0x0)
        static constexpr std::uintptr_t created_time = 0x34; // float <CreatedTime>k__BackingField; PDB get_CreatedTime pure field return (DiffableCs generic definition lists 0x0)
    };

    // EFT.Grenade. dump.cs:279400 TypeDefIndex 7039.
    struct Grenade {
        static constexpr std::uintptr_t weapon_source = 0x98; // ThrowWeap <WeaponSource>k__BackingField; dump.cs:279412 TypeDefIndex 7039
    };

    // EFT.TripwireSynchronizableObject. dump.cs:390542 TypeDefIndex 10212.
    //
    // FromPosition/ToPosition are Vector3 (12 B) auto-properties. NOTE: the
    // reads are done through il2utils::resolve_field (name-based type guard) at
    // EspModule.cpp rather than through these constants, because the tripwire
    // scan hands try_tripwire_world_pos a generic SynchronizableObject and only
    // a TripwireSynchronizableObject carries these fields. The constants remain
    // the verified offsets for that read.
    struct TripwireSynchronizableObject {
        static constexpr std::uintptr_t from_position = 0x14C; // Vector3 <FromPosition>k__BackingField; dump.cs:390588 TypeDefIndex 10212
        static constexpr std::uintptr_t to_position   = 0x158; // Vector3 <ToPosition>k__BackingField; dump.cs:390590 TypeDefIndex 10212
    };

    // EFT.GameWorld. dump.cs:236536 TypeDefIndex 5938 (abstract; concrete
    // ClientGameWorld/others inherit the layout unchanged).
    struct GameWorld {
        static constexpr std::uintptr_t passcode_controller                     = 0x48;  // PasscodeController <PasscodeController>k__BackingField; dump.cs:236550 TypeDefIndex 5938
        static constexpr std::uintptr_t synchronizable_object_logic_processor = 0x278; // SynchronizableObjectLogicProcessor <SynchronizableObjectLogicProcessor>k__BackingField; dump.cs:236648 TypeDefIndex 5938
    };

    // EFT.Passcodes.PasscodeTerminal. dump.cs:478230 TypeDefIndex 12916 (sealed).
    struct PasscodeTerminal {
        static constexpr std::uintptr_t passcode_id = 0x58; // string _passcodeId; dump.cs:478234 TypeDefIndex 12916
    };

    // Tier-1 getter -> offset conversions, verified against dump.cs 135148982
    // (build 1.3.5.1.48982). Each field below backs a [CompilerGenerated]
    // auto-property, so the managed getter is a pure field return and the
    // object-relative dump.cs offset is all the read needs. See
    // docs/DONATED_OFFSETS_STATUS.md for the classification and the policy
    // that excludes virtual/computed/Unity-native getters. None of these came
    // from the staged 49322 donation.
    struct QuestController {
        static constexpr std::uintptr_t quests = 0x68; // QuestBook <Quests>k__BackingField; dump.cs:638062 TypeDefIndex 16973 (EFT.Quests.QuestController, abstract; base field inherited unchanged)
    };

    struct QuestTemplate {
        static constexpr std::uintptr_t id = 0x10; // string <Id>k__BackingField; dump.cs:639129 TypeDefIndex 17003 (EFT.Quests.QuestTemplate)
    };

    struct SpawnDelaysService {
        static constexpr std::uintptr_t delays_models = 0x28; // List<ISpawnDelayModel> <DelaysModels>k__BackingField; dump.cs:247747 TypeDefIndex 6285 (EFT.SpawnDelaysService)
    };

    struct InventoryController {
        static constexpr std::uintptr_t inventory = 0x100; // Inventory <Inventory>k__BackingField; dump.cs:456803 TypeDefIndex 12251 (EFT.InventoryLogic.InventoryController)
    };

} // namespace game_structs
