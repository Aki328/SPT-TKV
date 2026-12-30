#include <cstdio>

#include "../../TarkovAddons/module/auto_pve_policy.h"

namespace {
int checks = 0;
int failures = 0;

void check(const bool condition, const char* message) {
    ++checks;
    if (condition) return;
    ++failures;
    std::printf("FAIL: %s\n", message);
}
}

int main() {
    using auto_pve::GameMode;
    using auto_pve::ProfileStatus;

    check(auto_pve::kDefaultEnabled, "the feature defaults to on");
    check(auto_pve::should_select(true, true, ProfileStatus::Empty),
        "an empty PvE slot is selected so character creation can continue");
    check(auto_pve::should_select(true, true, ProfileStatus::Available),
        "an available PvE profile is selected");
    check(auto_pve::should_select(true, true, ProfileStatus::InRaid),
        "an in-raid PvE profile is selected for reconnect");
    check(!auto_pve::should_select(false, true, ProfileStatus::Available),
        "the setting disables automatic selection");
    check(!auto_pve::should_select(true, false, ProfileStatus::Available),
        "automatic startup submission does not run during manual selection");
    check(!auto_pve::should_select(true, true, ProfileStatus::Locked),
        "a locked PvE slot is not submitted");
    check(!auto_pve::should_select(true, true, ProfileStatus::AvailableForPurchase),
        "a purchasable PvE slot is not submitted");
    check(!auto_pve::should_select(true, true, ProfileStatus::Unknown),
        "an unknown status fails closed");
    check(auto_pve::locked_mode(true, GameMode::Regular) == GameMode::Pve,
        "the lock redirects the regular PvP mode to PvE");
    check(auto_pve::locked_mode(true, GameMode::PvpSeason) == GameMode::Pve,
        "the lock redirects the seasonal PvP mode to PvE");
    check(auto_pve::locked_mode(true, GameMode::Pve) == GameMode::Pve,
        "the lock leaves PvE unchanged");
    check(auto_pve::locked_mode(false, GameMode::Regular) == GameMode::Regular,
        "disabling the lock restores the requested mode");
    check(auto_pve::allow_submission(true, ProfileStatus::Available),
        "the lock permits a usable PvE profile");
    check(!auto_pve::allow_submission(true, ProfileStatus::Locked),
        "the lock blocks submission when PvE is locked");
    check(auto_pve::allow_submission(false, ProfileStatus::Locked),
        "disabling the lock leaves submission to the game");

    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
