#pragma once
#include <cstdint>
#include <mutex>

#include "../../config/InfoDrawValue.h"
#include "../../config/PublishedCheckboxValue.h"
#include "../Module.h"

// ---------------------------------------------------------------------------
// SEASONAL PERKS -- apply the season's personal modifiers to the local player.
//
// THE MODEL, READ FROM BUILD 130148558 (eft 1.3.0.1.48558)  // ABI-ATTR(E): stale provenance (build 130148558 -> live 135148982)
//
// Profile.Perks (+0xC0) is a PerkManager; its _runtimeState (+0x38) holds a
// Values array (+0x10) indexed by EPerkRuntimeStatId. A numeric entry is a
// NumericPerkRuntimeValue: Id +0x10, DefaultValue +0x18, Value +0x1C. A boolean
// entry is a BoolPerkRuntimeValue: DefaultValue +0x18, Value +0x19.
//
// Perk effects write those entries; gameplay code reads them through
// PerkRuntimeState.GetNumericValue / GetBoolValue. docs/SEASONAL_PERKS.md has
// the full stat -> consumer table.
//
// WHAT THIS MODULE DOES
//
// One checkbox per season-one PERSONAL modifier. Checking one forces that
// perk's effect onto the local player: the two getters are hooked, and for the
// local runtime state only, the hook recomputes the stat from the entry's own
// DefaultValue -- the product of the checked perks' multipliers, the sum of
// their offsets, or true for a boolean -- and writes it over Value.
//
// THE STAT ID IS ONE BYTE. `GetNumericValue(EPerkRuntimeStatId valueId)` is
// generated with a `uint8_t` parameter and the game's callers set only DL, so
// the detour takes `std::uint8_t`. An `int` detour reads undefined upper bits
// and skips the override, which is what made every checked perk a no-op until
// 2026-11-09. The install gate still refuses a widened enum, but it reads the
// width off the enum's own `value__` field (IL2CPP_TYPE_U1): in the metadata
// signature an enum is a VALUETYPE, never IL2CPP_TYPE_U1 -- the `uint8_t` is
// the codegen lowering, not the signature type. Checking the parameter for U1
// refused every install (2026-11-13); so did checking the class's actualSize,
// which this runtime stamps 0x11 on every valuetype as a marker, not a width
// (measured 2026-11-18 on build 1.3.0.2.48779).
//
// The numbers are carried here rather than read from the game, because the
// effect classes take them from backend season data this client never stores
// (SprintSpeedMultiplierPerkEffect reads its multiplier from its own data
// object). They are the wiki's percentages, with the capacity offsets in the
// flat units the wiki states.
//
// Deriving from DefaultValue is what makes a stat, rather than a perk, the unit
// of composition: two checked perks on one statistic compose exactly as the
// game's own aggregate would compose them (Sprinter x1.05 and Third Leg x0.99
// give x1.0395 run speed), and unchecking everything leaves the profile's own
// value in place.
//
// A check change runs, in this order: PerkManager.BuildAggregateState with the
// override suppressed (so unchecking restores the profile's real values and
// the rebuild never reads an override), the checked statistics written into the
// state's Values array, then PerkManager.OnChanged raised. The order is the
// contract -- `Physical.OnPerksChanged` and `MovementContext` take COPIES of
// the statistics when notified, so a hook that only fires on the next read
// never reaches them.
//
// The readout prints each entry's actual Value, and appends "applied locally"
// only when that value is the checked set's target. It reports what the game
// will read, not what the checkboxes ask for.
//
// WHAT THIS MODULE CANNOT APPLY
//
// Lucky and Unlucky have no client representation at all: no stat, no effect
// class, no reader. Their outcome is decided on the backend --
// docs/SEASONAL_PERKS.md section 7.
//
// Neither can it apply the server's half of a perk: Third Leg's Therapist
// discount, XP and craft completion, insurance, flea-market offers, skill
// levels, rewards and container grants. The client statistic is forced; the
// server is not asked. Common modifiers are server-enforced for the same
// reason and get no checkbox.
//
// Either way the change is local. Observers receive bush/run-speed parameters
// from the server (PerksParamsCommandMessage), so other players keep the truth.
// ---------------------------------------------------------------------------
class SeasonalPerksModule final : public Module
{
  public:
    // EPerkRuntimeStatId has 22 members, and PerkRuntimeState.Values is indexed
    // by it. Public because the .cpp's hook and readout size their arrays with
    // it.
    static constexpr int k_stat_count = 22;

    SeasonalPerksModule();

    void init() override;
    void application_update() override;
    void gameworld_update(const Il2CppClass*, Il2CppObjectInstance, Il2CppObjectInstance) override;
    void draw_menu_extra() override;

  private:
    struct stat_row
    {
        int id = 0;
        float value = 0.f;
        bool is_bool = false;
        bool bool_value = false;
        // The entry actually holds the value the checked set defines. A row is
        // shown when a checked perk targets the statistic OR its value differs
        // from the default, so this flag is what distinguishes "the card did
        // this" from "the profile's own perks did".
        bool applied = false;
    };

    // Written on the game thread, read on the render thread under the mutex.
    struct snapshot
    {
        bool have_state = false;
        int common_perks = 0;
        int personal_perks = 0;
        int row_count = 0;
        stat_row rows[k_stat_count];
    };

    void capture(Il2CppObject* state, Il2CppObject* manager);
    void debug_readout(const char* why) const;
    void draw_status() const;
    bool try_install();

    PublishedCheckboxValue* apply_bushborne_cb_;
    PublishedCheckboxValue* apply_sprinter_cb_;
    PublishedCheckboxValue* apply_third_leg_cb_;
    PublishedCheckboxValue* apply_marathon_cb_;
    PublishedCheckboxValue* apply_exhaustion_cb_;
    PublishedCheckboxValue* apply_youth_cb_;
    PublishedCheckboxValue* apply_thrombophilia_cb_;
    PublishedCheckboxValue* apply_hemophilia_cb_;
    PublishedCheckboxValue* apply_polyphagia_cb_;
    PublishedCheckboxValue* apply_chronic_fatigue_cb_;
    PublishedCheckboxValue* apply_hypodipsia_cb_;
    PublishedCheckboxValue* apply_polydipsia_cb_;
    PublishedCheckboxValue* apply_sturdy_bones_cb_;
    PublishedCheckboxValue* apply_osteoporosis_cb_;
    PublishedCheckboxValue* apply_dr_jekyll_cb_;
    PublishedCheckboxValue* apply_safecracker_cb_;
    InfoDrawValue* status_info_;

    // Game-thread only: the checkbox set the runtime state was last
    // recomputed for.
    std::uint32_t applied_bits_ = 0;

    // Game-thread only: the previous frame's hideout_open, so the second
    // install attempt fires on the open EDGE, not every frame in the hideout.
    bool hideout_was_open_ = false;

    mutable std::mutex snapshot_mutex_;
    snapshot snapshot_;
    bool available_ = false;
};
