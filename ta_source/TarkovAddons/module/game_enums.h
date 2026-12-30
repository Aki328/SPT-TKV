#pragma once
// Consolidated game-derived enums, one per procured IL2CPP enum for game build
// 1.3.5.1.48982 (GameDump/135148982/dump.cs). Each carries a one-line
// `// dump.cs:<line> TypeDefIndex N` provenance pointer so a future audit can
// re-verify every value in one place instead of re-grepping the tree.
//
// PURE: <cstdint> only. No IL2CPP, no Windows, no project headers, so this can
// be included by the pure decision headers (bundle_state.h, hideout_area_status.h,
// asset_pool_state.h, auto_pve_policy.h) without breaking their standalone /
// harness compilations.
//
// VALUES ARE THE CONTRACT. These enums are read from live managed fields as raw
// ints/bytes and compared by number. dump.cs lists `// Fields:` in token order,
// which is the authoritative source for enum VALUES; the ISIL disassembly does
// NOT carry an enum-value table (EAreaStatus is the documented example of an
// enum the ISIL cannot recover at all), so an ISIL file is cited only where it
// corroborates a value at a call site.

#include <cstdint>

namespace eft_api {

    // EExfiltrationStatus. dump.cs:504864 TypeDefIndex 13550 (EFT.Interactive);
    // byte enum (value__ is `public byte`), ISIL EFT/Interactive/ExfiltrationPoint.txt
    // (get_Status reads ONE byte at +0x58). Values are NotPresent..Hidden; 2 is
    // UncompleteRequirements, NOT "Available".
    enum class exfil_status : int {
        not_present = 1,
        uncomplete_requirements = 2,
        countdown = 3,
        regular_mode = 4,
        pending = 5,
        awaits_manual_activation = 6,
        hidden = 7,
    };

    // EDoorState. dump.cs:512996 TypeDefIndex 13755 (EFT.Interactive); byte
    // [Flags] enum (value__ is `public byte`). 2 is Shut, NOT "Closed"; the
    // [Flags] bits are the field's raw byte values.
    enum class door_state : std::uint8_t {
        none = 0,
        locked = 1,
        shut = 2,
        open = 4,
        interacting = 8,
        breaching = 16,
        sealed = 32,
        sealing_interaction = 64,
        unsealing_interaction = 128,
    };

} // namespace eft_api

namespace bundle_state {

    // ELoadState. dump.cs:1603132 TypeDefIndex 32295 (Diz.DependencyManager);
    // ISIL EasyAssetsExtensions.txt:3679 (IsAssetLoaded compares the state == 0).
    enum class load_state : int {
        loaded = 0,
        loading = 1,
        unloading = 2,
        unloaded = 3,
        failed = 4,
    };

} // namespace bundle_state

namespace hideout_area {

    // EAreaStatus. dump.cs:372104 TypeDefIndex 9676 (EFT.Hideout). No ISIL copy.
    enum class area_status : int {
        not_set = 0,
        locked_to_construct = 1,
        ready_to_construct = 2,
        constructing = 3,
        ready_to_install_construct = 4,
        locked_to_upgrade = 5,
        ready_to_upgrade = 6,
        upgrading = 7,
        ready_to_install_upgrade = 8,
        no_future_upgrades = 9,
        auto_upgrading = 10,
    };

} // namespace hideout_area

namespace asset_pool_state {

    // System.Threading.Tasks.TaskStatus. dump.cs:754134 TypeDefIndex 17823 (mscorlib).
    enum class task_status : int32_t {
        created = 0,
        waiting_for_activation = 1,
        waiting_to_run = 2,
        running = 3,
        waiting_for_children_to_complete = 4,
        ran_to_completion = 5,
        canceled = 6,
        faulted = 7,
    };

} // namespace asset_pool_state

namespace auto_pve {

    // EGameMode. dump.cs:79397 TypeDefIndex 1797 (EFT).
    enum class GameMode : int {
        Regular = 0,
        Pve = 1,
        PvpSeason = 2,
    };

    // ECharacterSelectionProfileStatus. dump.cs:340581 TypeDefIndex 8657 (EFT).
    // `Unknown = -1` is the mod's own "not read" sentinel, not a game value.
    enum class ProfileStatus : int {
        Unknown = -1,
        Locked = 0,
        Empty = 1,
        Available = 2,
        InRaid = 3,
        AvailableForPurchase = 4,
    };

} // namespace auto_pve

namespace always_on {

    // ELocalMode. dump.cs:249392 TypeDefIndex 6330 (EFT).
    enum class local_mode : int {
        training = 0,
        pve_offline = 1,
        narrate = 2,
        tutorial = 3,
    };

} // namespace always_on

// EFT.ExitStatus. dump.cs:248618 TypeDefIndex 6312 (EFT).
// Global scope, exactly as it was declared in PlayerModule.h; the enumerators
// are referenced unqualified (kExitStatusSurvived, ...).
enum EExitStatus : int {
    kExitStatusSurvived = 0,
    kExitStatusKilled = 1,
    kExitStatusLeft = 2,
    kExitStatusRunner = 3,
    kExitStatusMissingInAction = 4,
    kExitStatusTransit = 5,
};

namespace game_state {

    // EGameType. dump.cs:246550 TypeDefIndex 6254 (EFT).
    inline constexpr int k_game_type_offline = 0;
    inline constexpr int k_game_type_online  = 1;
    inline constexpr int k_game_type_hideout = 2;
    inline constexpr int k_game_type_narrate = 3;

    // GameStatus. dump.cs:246536 TypeDefIndex 6253 (EFT). Only the three states a
    // live raid can be in are pinned; the rest (Stopped=0, Starting=3, Stopping=5,
    // SoftStopping=6) is unused here.
    inline constexpr int k_game_status_running = 1;
    inline constexpr int k_game_status_runned  = 2;
    inline constexpr int k_game_status_started = 4;

} // namespace game_state

namespace quest_esp {

    // EQuestStatus. dump.cs:638981 TypeDefIndex 16996 (EFT.Quests). Only the two
    // statuses the walk visits are pinned (Started=2, AvailableForFinish=3).
    inline constexpr int quest_status_started = 2;
    inline constexpr int quest_status_available_for_finish = 3;

} // namespace quest_esp

namespace game_items {

    // NodeType. dump.cs:460241 TypeDefIndex 12341 (EFT.InventoryLogic):
    // Item = 0, Preset = 1, Node = 2.
    enum class NodeType : std::uint8_t {
        item = 0,
        preset = 1,
        node = 2,
    };

} // namespace game_items
