#pragma once

// The sidebar groups cards by the task a player is trying to complete. Module
// categories remain the source of truth for card ownership and column layout.
// Keeping this mapping separate stops the navigation labels from becoming a
// second module-category enum inside menu.cpp.

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "../../module/ModuleCategory.h"

namespace navigation_layout {

    enum class Area : uint8_t {
        Home,
        Combat,
        VisualsAndMap,
        Gear,
        Progression,
    };

    struct TabList {
        const ModuleCategory* data = nullptr;
        std::size_t size = 0;
    };

    inline constexpr ModuleCategory kHomeTabs[] = {RaidDashboard};
    inline constexpr ModuleCategory kCombatTabs[] = {Exploit, BotSpawner};
    inline constexpr ModuleCategory kVisualsAndMapTabs[] = {Visuals, MapStuff, Teleport};
    inline constexpr ModuleCategory kGearTabs[] = {ItemSpawnerEditor, WeaponBuilder};
    inline constexpr ModuleCategory kProgressionTabs[] = {ProfileEditor};

    inline constexpr Area area_for(const ModuleCategory category) {
        switch (category) {
        case RaidDashboard:
        case Config:
            return Area::Home;
        case Exploit:
        case BotSpawner:
            return Area::Combat;
        case Visuals:
        case MapStuff:
        case Teleport:
            return Area::VisualsAndMap;
        case ItemSpawnerEditor:
        case WeaponBuilder:
            return Area::Gear;
        case ProfileEditor:
            return Area::Progression;
        default:
            return Area::Home;
        }
    }

    inline constexpr std::string_view label(const Area area) {
        switch (area) {
        case Area::Home: return "Home";
        case Area::Combat: return "Combat & world";
        case Area::VisualsAndMap: return "Visuals & map";
        case Area::Gear: return "Gear & items";
        case Area::Progression: return "Profile";
        }
        return {};
    }

    inline constexpr TabList tabs(const Area area) {
        switch (area) {
        case Area::Home: return {kHomeTabs, sizeof(kHomeTabs) / sizeof(kHomeTabs[0])};
        case Area::Combat: return {kCombatTabs, sizeof(kCombatTabs) / sizeof(kCombatTabs[0])};
        case Area::VisualsAndMap:
            return {kVisualsAndMapTabs, sizeof(kVisualsAndMapTabs) / sizeof(kVisualsAndMapTabs[0])};
        case Area::Gear: return {kGearTabs, sizeof(kGearTabs) / sizeof(kGearTabs[0])};
        case Area::Progression:
            return {kProgressionTabs, sizeof(kProgressionTabs) / sizeof(kProgressionTabs[0])};
        }
        return {nullptr, 0};
    }

    inline constexpr ModuleCategory default_tab(const Area area) {
        return tabs(area).data[0];
    }

    inline constexpr bool contains(const Area area, const ModuleCategory category) {
        const TabList list = tabs(area);
        for (std::size_t index = 0; index < list.size; ++index)
            if (list.data[index] == category)
                return true;
        return false;
    }
}
