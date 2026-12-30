#pragma once

#include <imgui.h>

// One table for every colour the Appearance card can apply, and the defaults
// the pickers start from.
//
// WHY THIS EXISTS. The colours used to live in two places that had to agree:
// the ColorpickerValue literals in EspModule/ChamsModule (the defaults) and the
// two `r|g|b|a` strings in AppearanceModule::apply_color_preset (the palettes).
// They did not agree about anything except being vivid, and the palettes
// collapsed thirty roles into two colours, so "apply a palette" threw away the
// per-role distinction the defaults had.
//
// ACCESSIBILITY. Each scheme is chosen so the pairs a player has to tell apart
// at a glance -- visible/occluded, health high/low, enemy player/scav/boss --
// stay separated by LIGHTNESS, not by hue alone. Lightness survives every form
// of colour-vision deficiency, including monochromacy, whereas a red/green
// distinction does not survive protanopia or deuteranopia and a blue/yellow one
// does not survive tritanopia. `tools/tests/test_color_schemes.py` simulates all
// four and fails if a critical pair collapses.
//
// The schemes differ in character, not in safety, and each name says which:
//   Blue / orange (vivid)  -- the default: warm hostiles against cool world
//                             markings, saturated so they read at distance.
//   Purple / teal (vivid)  -- a violet-led alternative for people who
//                             routinely use blue/orange markings elsewhere.
//   Natural (muted)        -- desaturated earth tones, for long sessions
//                             where saturated neon becomes tiring.
//   High contrast          -- white against black, a luminance ladder with the
//                             strongest separation the table can express. For
//                             achromatopsia and for playing on a bright or
//                             washed-out display.
//
// PRICE COLOURING IS PART OF THE TABLE. Both loot price modes -- the two-stop
// gradient and the six bands -- are luminance ladders here: a brighter row is
// worth more, in every scheme and under every simulated vision model. They
// used to be a grey/green/yellow/orange/red/purple rainbow that no palette
// could reach, so applying a scheme still left every loot and corpse row (and
// every container's item list) in colours the scheme had never heard of.

namespace color_schemes {

    enum class Role : int {
        Extracts = 0,
        Transits,
        // World objects a player walks past rather than fights.
        Grenade,
        Tripwire,
        TripwireDanger,
        Keypanel,
        Player,
        Scav,
        Boss,
        Guard,
        Cultist,
        Raider,
        Defector,
        Civilian,
        Infected,
        BlackDivision,
        Btr,
        Box,
        BoxVisible,
        BoxOccluded,
        Health,
        HealthLow,
        Skeleton,
        SkeletonVisible,
        SkeletonOccluded,
        Loot,
        LootHideout,
        LootWishlist,
        LootSidequest,
        // Price colouring. The three gradient stops are the ends of the ramp;
        // the six bands are the same ramp split into tiers, so both modes read
        // "brighter means worth more" in every scheme.
        LootPriceCheap,
        LootPriceExpensive,
        LootPriceAboveMax,
        LootBand1,
        LootBand2,
        LootBand3,
        LootBand4,
        LootBand5,
        LootBand6,
        Container,
        Corpse,
        QuestItem,
        QuestVisit,
        QuestFind,
        QuestPlace,
        ChamsVisible,
        ChamsInvisible,
        ChamsItemVisible,
        ChamsItemOccluded,
        ChamsContainerVisible,
        ChamsContainerOccluded,
        Count
    };

    enum class Scheme : int {
        BlueOrange = 0,
        PurpleTeal,
        Natural,
        HighContrast,
        Count
    };

    struct Rgba {
        float r, g, b, a;
    };

    inline constexpr int kRoleCount = static_cast<int>(Role::Count);
    inline constexpr int kSchemeCount = static_cast<int>(Scheme::Count);

    // Row order is Role's order, in every scheme. Alpha is carried per row
    // because the chams entries keep the transparency their shaders rely on.
    inline constexpr Rgba kSwatches[kSchemeCount][kRoleCount] = {
        // Scheme 0: Blue / orange (vivid)
        {
            {0.45f, 0.88f, 1.00f, 1.f}, // Extracts
            {0.30f, 0.58f, 0.95f, 1.f}, // Transits
            {1.00f, 0.45f, 0.15f, 1.f}, // Grenade
            {1.00f, 0.75f, 0.25f, 1.f}, // Tripwire
            {0.95f, 0.20f, 0.15f, 1.f}, // TripwireDanger
            {0.40f, 0.85f, 1.00f, 1.f}, // Keypanel
            {1.00f, 0.58f, 0.22f, 1.f}, // Player
            {1.00f, 0.86f, 0.45f, 1.f}, // Scav
            {0.80f, 0.28f, 0.60f, 1.f}, // Boss
            {0.95f, 0.50f, 0.15f, 1.f}, // Guard
            {0.72f, 0.48f, 0.95f, 1.f}, // Cultist
            {0.30f, 0.72f, 1.00f, 1.f}, // Raider
            {0.60f, 0.62f, 1.00f, 1.f}, // Defector
            {0.60f, 0.92f, 0.78f, 1.f}, // Civilian
            {0.15f, 0.82f, 0.70f, 1.f}, // Infected
            {0.65f, 0.20f, 0.45f, 1.f}, // BlackDivision
            {0.75f, 0.68f, 0.55f, 1.f}, // Btr
            {0.98f, 0.92f, 0.40f, 1.f}, // Box
            {0.45f, 1.00f, 0.55f, 1.f}, // BoxVisible
            {0.72f, 0.16f, 0.14f, 1.f}, // BoxOccluded
            {0.40f, 1.00f, 0.85f, 1.f}, // Health
            {0.92f, 0.28f, 0.10f, 1.f}, // HealthLow
            {0.70f, 0.70f, 0.70f, 1.f}, // Skeleton
            {0.65f, 1.00f, 0.60f, 1.f}, // SkeletonVisible
            {0.60f, 0.12f, 0.12f, 1.f}, // SkeletonOccluded
            {0.25f, 1.00f, 1.00f, 1.f}, // Loot
            {0.45f, 0.90f, 0.50f, 1.f}, // LootHideout
            {1.00f, 0.78f, 0.25f, 1.f}, // LootWishlist
            {1.00f, 0.50f, 0.80f, 1.f}, // LootSidequest
            {0.30f, 0.35f, 0.45f, 0.85f}, // LootPriceCheap
            {1.00f, 0.87f, 0.50f, 1.f}, // LootPriceExpensive
            {1.00f, 0.98f, 0.92f, 1.f}, // LootPriceAboveMax
            {0.30f, 0.35f, 0.45f, 0.85f}, // LootBand1
            {0.18f, 0.45f, 0.88f, 1.f}, // LootBand2
            {0.15f, 0.65f, 0.75f, 1.f}, // LootBand3
            {0.95f, 0.70f, 0.28f, 1.f}, // LootBand4
            {1.00f, 0.87f, 0.50f, 1.f}, // LootBand5
            {1.00f, 0.98f, 0.92f, 1.f}, // LootBand6
            {0.78f, 0.60f, 1.00f, 1.f}, // Container
            {0.62f, 0.66f, 0.70f, 1.f}, // Corpse
            {0.82f, 0.62f, 1.00f, 1.f}, // QuestItem
            {108.f / 255.f, 110.f / 255.f, 110.f / 255.f, 1.f}, // QuestVisit #6C6E6EFF
            {1.00f, 0.92f, 0.50f, 1.f}, // QuestFind
            {0.98f, 0.60f, 0.85f, 1.f}, // QuestPlace
            {0.25f, 1.00f, 0.90f, 0.75f}, // ChamsVisible
            {0.25f, 0.40f, 1.00f, 0.75f}, // ChamsInvisible
            {1.00f, 0.85f, 0.20f, 1.f}, // ChamsItemVisible
            {0.70f, 0.15f, 0.15f, 1.f}, // ChamsItemOccluded
            {0.30f, 1.00f, 0.45f, 0.85f}, // ChamsContainerVisible
            {0.08f, 0.45f, 0.18f, 0.60f}, // ChamsContainerOccluded
        },
        // Scheme 1: Purple / teal (vivid)
        {
            {0.35f, 0.95f, 0.85f, 1.f}, // Extracts
            {0.35f, 0.62f, 1.00f, 1.f}, // Transits
            {1.00f, 0.60f, 0.30f, 1.f}, // Grenade
            {1.00f, 0.80f, 0.45f, 1.f}, // Tripwire
            {0.95f, 0.25f, 0.45f, 1.f}, // TripwireDanger
            {0.45f, 0.95f, 1.00f, 1.f}, // Keypanel
            {0.85f, 0.55f, 1.00f, 1.f}, // Player
            {0.55f, 0.92f, 1.00f, 1.f}, // Scav
            {0.66f, 0.20f, 0.58f, 1.f}, // Boss
            {0.72f, 0.48f, 1.00f, 1.f}, // Guard
            {0.88f, 0.32f, 0.75f, 1.f}, // Cultist
            {0.25f, 0.80f, 1.00f, 1.f}, // Raider
            {0.62f, 0.70f, 1.00f, 1.f}, // Defector
            {0.48f, 0.98f, 0.82f, 1.f}, // Civilian
            {0.20f, 0.78f, 0.95f, 1.f}, // Infected
            {0.60f, 0.20f, 0.65f, 1.f}, // BlackDivision
            {0.55f, 0.60f, 0.90f, 1.f}, // Btr
            {0.92f, 0.78f, 1.00f, 1.f}, // Box
            {0.42f, 1.00f, 0.88f, 1.f}, // BoxVisible
            {0.55f, 0.20f, 0.60f, 1.f}, // BoxOccluded
            {0.42f, 1.00f, 0.82f, 1.f}, // Health
            {0.88f, 0.28f, 0.48f, 1.f}, // HealthLow
            {0.72f, 0.72f, 0.80f, 1.f}, // Skeleton
            {0.58f, 1.00f, 0.90f, 1.f}, // SkeletonVisible
            {0.58f, 0.22f, 0.62f, 1.f}, // SkeletonOccluded
            {0.35f, 1.00f, 0.95f, 1.f}, // Loot
            {0.55f, 0.95f, 0.70f, 1.f}, // LootHideout
            {1.00f, 0.68f, 0.92f, 1.f}, // LootWishlist
            {1.00f, 0.48f, 0.68f, 1.f}, // LootSidequest
            {0.32f, 0.32f, 0.44f, 0.85f}, // LootPriceCheap
            {1.00f, 0.82f, 0.93f, 1.f}, // LootPriceExpensive
            {1.00f, 0.98f, 1.00f, 1.f}, // LootPriceAboveMax
            {0.32f, 0.32f, 0.44f, 0.85f}, // LootBand1
            {0.35f, 0.42f, 0.95f, 1.f}, // LootBand2
            {0.22f, 0.70f, 0.78f, 1.f}, // LootBand3
            {0.80f, 0.72f, 1.00f, 1.f}, // LootBand4
            {1.00f, 0.82f, 0.93f, 1.f}, // LootBand5
            {1.00f, 0.98f, 1.00f, 1.f}, // LootBand6
            {0.72f, 0.58f, 1.00f, 1.f}, // Container
            {0.65f, 0.62f, 0.75f, 1.f}, // Corpse
            {0.78f, 0.58f, 1.00f, 1.f}, // QuestItem
            {0.35f, 0.90f, 1.00f, 1.f}, // QuestVisit
            {1.00f, 0.82f, 0.55f, 1.f}, // QuestFind
            {1.00f, 0.58f, 0.92f, 1.f}, // QuestPlace
            {0.28f, 1.00f, 0.85f, 0.75f}, // ChamsVisible
            {0.30f, 0.42f, 1.00f, 0.75f}, // ChamsInvisible
            {1.00f, 0.76f, 0.55f, 1.f}, // ChamsItemVisible
            {0.78f, 0.22f, 0.50f, 1.f}, // ChamsItemOccluded
            {0.45f, 1.00f, 0.72f, 0.85f}, // ChamsContainerVisible
            {0.12f, 0.48f, 0.40f, 0.60f}, // ChamsContainerOccluded
        },
        // Scheme 2: Natural (muted)
        {
            {0.58f, 0.82f, 0.72f, 1.f}, // Extracts
            {0.48f, 0.66f, 0.78f, 1.f}, // Transits
            {0.78f, 0.50f, 0.32f, 1.f}, // Grenade
            {0.86f, 0.72f, 0.42f, 1.f}, // Tripwire
            {0.78f, 0.32f, 0.26f, 1.f}, // TripwireDanger
            {0.56f, 0.74f, 0.80f, 1.f}, // Keypanel
            {0.88f, 0.62f, 0.38f, 1.f}, // Player
            {0.84f, 0.82f, 0.60f, 1.f}, // Scav
            {0.62f, 0.38f, 0.46f, 1.f}, // Boss
            {0.78f, 0.54f, 0.36f, 1.f}, // Guard
            {0.62f, 0.54f, 0.72f, 1.f}, // Cultist
            {0.48f, 0.64f, 0.76f, 1.f}, // Raider
            {0.62f, 0.64f, 0.78f, 1.f}, // Defector
            {0.58f, 0.76f, 0.62f, 1.f}, // Civilian
            {0.46f, 0.74f, 0.66f, 1.f}, // Infected
            {0.56f, 0.36f, 0.44f, 1.f}, // BlackDivision
            {0.66f, 0.62f, 0.50f, 1.f}, // Btr
            {0.86f, 0.82f, 0.56f, 1.f}, // Box
            {0.56f, 0.80f, 0.56f, 1.f}, // BoxVisible
            {0.66f, 0.40f, 0.34f, 1.f}, // BoxOccluded
            {0.58f, 0.90f, 0.72f, 1.f}, // Health
            {0.80f, 0.46f, 0.36f, 1.f}, // HealthLow
            {0.70f, 0.70f, 0.70f, 1.f}, // Skeleton
            {0.62f, 0.82f, 0.56f, 1.f}, // SkeletonVisible
            {0.68f, 0.44f, 0.38f, 1.f}, // SkeletonOccluded
            {0.60f, 0.82f, 0.78f, 1.f}, // Loot
            {0.58f, 0.76f, 0.56f, 1.f}, // LootHideout
            {0.88f, 0.70f, 0.42f, 1.f}, // LootWishlist
            {0.80f, 0.58f, 0.62f, 1.f}, // LootSidequest
            {0.34f, 0.32f, 0.30f, 0.85f}, // LootPriceCheap
            {0.88f, 0.80f, 0.62f, 1.f}, // LootPriceExpensive
            {0.95f, 0.92f, 0.82f, 1.f}, // LootPriceAboveMax
            {0.34f, 0.32f, 0.30f, 0.85f}, // LootBand1
            {0.38f, 0.46f, 0.38f, 1.f}, // LootBand2
            {0.52f, 0.60f, 0.48f, 1.f}, // LootBand3
            {0.72f, 0.66f, 0.48f, 1.f}, // LootBand4
            {0.88f, 0.80f, 0.62f, 1.f}, // LootBand5
            {0.95f, 0.92f, 0.82f, 1.f}, // LootBand6
            {0.68f, 0.60f, 0.74f, 1.f}, // Container
            {0.62f, 0.62f, 0.58f, 1.f}, // Corpse
            {0.72f, 0.60f, 0.80f, 1.f}, // QuestItem
            {0.52f, 0.76f, 0.78f, 1.f}, // QuestVisit
            {0.86f, 0.78f, 0.48f, 1.f}, // QuestFind
            {0.78f, 0.62f, 0.70f, 1.f}, // QuestPlace
            {0.52f, 0.82f, 0.74f, 0.75f}, // ChamsVisible
            {0.42f, 0.54f, 0.70f, 0.75f}, // ChamsInvisible
            {0.84f, 0.72f, 0.44f, 1.f}, // ChamsItemVisible
            {0.62f, 0.40f, 0.34f, 1.f}, // ChamsItemOccluded
            {0.56f, 0.76f, 0.54f, 0.85f}, // ChamsContainerVisible
            {0.34f, 0.50f, 0.40f, 0.60f}, // ChamsContainerOccluded
        },
        // Scheme 3: High contrast
        {
            {1.00f, 1.00f, 1.00f, 1.f}, // Extracts
            {0.62f, 0.64f, 0.66f, 1.f}, // Transits
            {0.95f, 0.88f, 0.70f, 1.f}, // Grenade
            {0.68f, 0.68f, 0.68f, 1.f}, // Tripwire
            {1.00f, 1.00f, 1.00f, 1.f}, // TripwireDanger
            {0.85f, 0.90f, 1.00f, 1.f}, // Keypanel
            {1.00f, 0.98f, 0.94f, 1.f}, // Player
            {0.74f, 0.74f, 0.72f, 1.f}, // Scav
            {0.14f, 0.12f, 0.16f, 1.f}, // Boss
            {0.48f, 0.48f, 0.50f, 1.f}, // Guard
            {0.86f, 0.82f, 0.94f, 1.f}, // Cultist
            {0.66f, 0.74f, 0.86f, 1.f}, // Raider
            {0.55f, 0.60f, 0.72f, 1.f}, // Defector
            {0.80f, 0.88f, 0.80f, 1.f}, // Civilian
            {0.42f, 0.70f, 0.55f, 1.f}, // Infected
            {0.18f, 0.16f, 0.20f, 1.f}, // BlackDivision
            {0.60f, 0.58f, 0.54f, 1.f}, // Btr
            {0.95f, 0.95f, 0.95f, 1.f}, // Box
            {1.00f, 1.00f, 1.00f, 1.f}, // BoxVisible
            {0.10f, 0.10f, 0.10f, 1.f}, // BoxOccluded
            {0.98f, 0.98f, 0.98f, 1.f}, // Health
            {0.12f, 0.10f, 0.10f, 1.f}, // HealthLow
            {0.70f, 0.70f, 0.70f, 1.f}, // Skeleton
            {1.00f, 1.00f, 1.00f, 1.f}, // SkeletonVisible
            {0.16f, 0.14f, 0.14f, 1.f}, // SkeletonOccluded
            {0.92f, 0.98f, 0.98f, 1.f}, // Loot
            {0.85f, 0.92f, 0.85f, 1.f}, // LootHideout
            {1.00f, 0.88f, 0.70f, 1.f}, // LootWishlist
            {1.00f, 0.78f, 0.88f, 1.f}, // LootSidequest
            {0.10f, 0.10f, 0.10f, 0.85f}, // LootPriceCheap
            {0.80f, 0.80f, 0.80f, 1.f}, // LootPriceExpensive
            {0.97f, 0.97f, 0.97f, 1.f}, // LootPriceAboveMax
            {0.10f, 0.10f, 0.10f, 0.85f}, // LootBand1
            {0.25f, 0.25f, 0.25f, 1.f}, // LootBand2
            {0.42f, 0.42f, 0.42f, 1.f}, // LootBand3
            {0.60f, 0.60f, 0.60f, 1.f}, // LootBand4
            {0.80f, 0.80f, 0.80f, 1.f}, // LootBand5
            {0.97f, 0.97f, 0.97f, 1.f}, // LootBand6
            {0.72f, 0.72f, 0.76f, 1.f}, // Container
            {0.55f, 0.55f, 0.58f, 1.f}, // Corpse
            {0.94f, 0.88f, 1.00f, 1.f}, // QuestItem
            {0.80f, 0.94f, 1.00f, 1.f}, // QuestVisit
            {1.00f, 0.96f, 0.75f, 1.f}, // QuestFind
            {1.00f, 0.84f, 0.94f, 1.f}, // QuestPlace
            {1.00f, 1.00f, 1.00f, 0.75f}, // ChamsVisible
            {0.08f, 0.08f, 0.10f, 0.75f}, // ChamsInvisible
            {1.00f, 0.96f, 0.86f, 1.f}, // ChamsItemVisible
            {0.12f, 0.10f, 0.10f, 1.f}, // ChamsItemOccluded
            {0.95f, 1.00f, 0.95f, 0.85f}, // ChamsContainerVisible
            {0.14f, 0.12f, 0.12f, 0.60f}, // ChamsContainerOccluded
        },
    };

    inline constexpr Rgba swatch(const Scheme scheme, const Role role) {
        return kSwatches[static_cast<int>(scheme)][static_cast<int>(role)];
    }

    inline constexpr ImVec4 to_imvec4(const Rgba c) {
        return ImVec4(c.r, c.g, c.b, c.a);
    }

    // The pickers' compiled-in defaults are the first scheme, so "Restore
    // default colours" and "Apply -> Blue / orange (vivid)" cannot disagree.
    inline constexpr ImVec4 default_color(const Role role) {
        return to_imvec4(swatch(Scheme::BlueOrange, role));
    }

    // SelectValue stores an index. A config from a newer build (or a hand-edit)
    // could name a scheme this build does not have; fall back rather than read
    // past the table.
    inline constexpr Scheme scheme_for_index(const int index) {
        if (index < 0 || index >= kSchemeCount) return Scheme::BlueOrange;
        return static_cast<Scheme>(index);
    }

} // namespace color_schemes
