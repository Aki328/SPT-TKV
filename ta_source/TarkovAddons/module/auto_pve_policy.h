#pragma once

#include "game_enums.h"

namespace auto_pve {

inline constexpr bool kDefaultEnabled = true;

// GameMode (EGameMode) and ProfileStatus (ECharacterSelectionProfileStatus)
// live in module/game_enums.h with their dump.cs provenance.

[[nodiscard]] constexpr bool usable(const ProfileStatus status) {
    return status == ProfileStatus::Empty
        || status == ProfileStatus::Available
        || status == ProfileStatus::InRaid;
}

[[nodiscard]] constexpr bool should_select(const bool enabled, const bool startup_flow,
    const ProfileStatus status) {
    return enabled && startup_flow && usable(status);
}

[[nodiscard]] constexpr GameMode locked_mode(const bool enabled, const GameMode requested) {
    return enabled ? GameMode::Pve : requested;
}

[[nodiscard]] constexpr bool allow_submission(const bool enabled, const ProfileStatus pve_status) {
    return !enabled || usable(pve_status);
}

} // namespace auto_pve
