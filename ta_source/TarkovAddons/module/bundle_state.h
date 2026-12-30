#pragma once
//
// bundle_state -- the pure decision logic of the on-demand bundle loader.
//
// PURE: no IL2CPP, no logger, no Windows headers. Only <cstdint>. That is
// deliberate -- the thing that was WRONG in the first version of this feature
// was the ELoadState comparison, and a comparison is exactly the kind of thing
// a harness case can hold and a log line cannot.
//
// EVERY CONSTANT HERE IS DERIVED, NOT REMEMBERED. The source is
// GameDump/120047965/dump.cs:1509398-1509407:
//
//     public enum ELoadState
//     {
//         public const ELoadState Loaded    = 0;
//         public const ELoadState Loading   = 1;
//         public const ELoadState Unloading = 2;
//         public const ELoadState Unloaded  = 3;
//         public const ELoadState Failed    = 4;
//     }
//
// The first version of the loader tested `load_state == 4`, which is FAILED.
// It was in the code for a whole session, and it made a successful load look
// like a failure and a failure look like a load.
//
// The corroboration is the game's own check: EasyAssetsExtensions.IsAssetLoaded
// compares the state against 0 (EasyAssetsExtensions.txt:3679,
// `CheckEqual v140 @ ZF_v10, v246 @ rax_v8, 0`), which is Loaded.

#include <cstdint>

#include "game_enums.h"

namespace bundle_state {

// load_state (Diz.DependencyManager.ELoadState) lives in module/game_enums.h
// with its dump.cs provenance; this header keeps only the decision logic.

enum class load_action
{
    none,       // nothing to do -- already loaded, or already loading
    start_load, // call EasyBundle.Load()
    wait,       // a load is in flight; poll again
    give_up,    // unloading right now; the bundle cannot be loaded this frame
};

// What to do about a bundle we want.
//
// The mapping is the game's, not ours: EasyBundle.Load() (EasyBundle.txt:337)
// proceeds ONLY when the state is Unloaded(3) or Failed(4) -- it re-checks the
// state itself and returns without doing anything otherwise. So `start_load`
// is exactly the set of states in which Load() is not a no-op.
//
// Failed(4) is included because Load() handles it specially: it sets
// _shouldBeLoaded, resets Progress to 0, moves the state to Loading(1) and
// starts the coroutine (EasyBundle.txt ISIL 60/61/77).
inline constexpr load_action decide(const load_state s)
{
    switch (s)
    {
        case load_state::loaded:
            return load_action::none;
        case load_state::loading:
            return load_action::wait;
        case load_state::unloading:
            return load_action::give_up;
        case load_state::unloaded:
        case load_state::failed:
            return load_action::start_load;
    }
    return load_action::give_up;
}

inline constexpr bool is_loaded(const load_state s)
{
    return s == load_state::loaded;
}

inline constexpr const char* name(const load_state s)
{
    switch (s)
    {
        case load_state::loaded:
            return "Loaded";
        case load_state::loading:
            return "Loading";
        case load_state::unloading:
            return "Unloading";
        case load_state::unloaded:
            return "Unloaded";
        case load_state::failed:
            return "Failed";
    }
    return "Unknown";
}

// How long to keep waiting for a bundle before giving up on the retry.
//
// The game's own bundle loads are not instant: Player.log shows the whole
// prefab build taking ~265 ms (a nested JobScheduler pump), and a cold bundle
// from disk is slower than that. 20 s is long enough for a disk-backed load
// and short enough that a bundle which will never load does not leave a retry
// pending for the rest of the raid.
inline constexpr int kMaxWaitMs = 20000;

} // namespace bundle_state
