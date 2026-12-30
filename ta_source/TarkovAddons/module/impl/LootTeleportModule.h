#pragma once

#include <Windows.h>
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

#include "../Module.h"
#include "../../config/HandbookCategorySelectValue.h"
#include "WorldModule.h"
#include "../eft_api.h"
#include "../game_item_db.h"
#include "../item_categories.h"
#include "../production_panel_probe.h"
#include "../../config/ActionRowValue.h"
#include "../../config/CountedActionRowValue.h"
#include "../../config/HandbookCategorySelectValue.h"
#include "../../config/CheckboxValue.h"
#include "../../config/ItemSearchValue.h"
#include "../../config/SelectValue.h"
#include "../../config/SidequestSelectValue.h"
#include "../../il2cpp/Il2CppObjectInstance.h"
#include "../../gui/menu/imgui_addons.h"

// UI bridge: WorldModule continues to own the runtime teleport logic and the shared
// map/ring settings. This module presents the Loot TP controls in Teleport and owns a
// self-contained copy of the item-selection filter logic (wishlist / selected item /
// handbook category) that previously lived behind EspModule::matches_loot_teleport_filter.
// The card must not depend on the ESP renderer module, so the selection logic and its
// settings are duplicated here instead (config keys prefixed "ltp_*").
class LootTeleportModule final : public Module
{
  public:
    explicit LootTeleportModule(WorldModule* world);

    [[nodiscard]] bool draw_menu_extra_before_values() const override;

    void draw_menu_extra() override;

  private:
    WorldModule* world_ = nullptr;

    // --- Item-selection settings (self-contained; no EspModule dependency) ---
    ItemSearchValue* loot_selected_item_;
    SelectValue* loot_category_filter_;
    // The HANDBOOK CATEGORY axis: the game's own 90 categories, against the
    // template-class taxonomy above. A cross-cut, not a replacement.
    HandbookCategorySelectValue* loot_handbook_category_;
    // THE SIDEQUEST axis: the player's own quests that name items, by name,
   // and the items of the one they picked.
    SidequestSelectValue* loot_sidequest_;
    SelectValue* loot_wl_filter_;
    item_categories::wishlist_mask wishlist_mask() const;
    item_categories::filter_sets wishlist_sets_{};
    ULONGLONG wishlist_sets_refresh_ms_ = 0;
    // eft_api::exfil_raid_started_ms() when wishlist_sets_ was last built. See
    // ensure_wishlist_sets(): a new raid means a new Profile.
    long long wishlist_sets_raid_ms_ = 0;

    // Drops the cached wishlist/hideout sets. ModuleManager calls this on raid
    // transitions and config loads; this card's own generation check in
    // ensure_wishlist_sets() is the belt to that braces, because this module is
    // not an EspModule and so never saw reset_raid_context().
    void clear_runtime_cache() override;

    // --- Filter helpers (duplicated from EspModule, kept self-contained) ---

    // The ItemTemplate subclass-derived loot bucket for a template id, or
    // loot::unknown. A thin wrapper so the filter reads in module terms rather than
    // reaching into game_items at three call sites.
    item_categories::loot loot_kind_for_template(const std::string& template_id) const;

    // Wishlist/hideout template IDs from Profile.WishlistManager, refreshed on demand.
    // Unlike the old EspModule path this does not gate on ESP's category toggles, so
    // wishlist teleports work regardless of the ESP loot-filters state.
    void ensure_wishlist_sets(Il2CppObject* profile, const bool force = false);

    item_categories::kind classify_template(const std::string& template_id) const;

    // Item-selection predicate used by the World module teleport actions. Same
    // semantics as the former EspModule::matches_loot_teleport_filter.
    bool matches_filter(const int filter, const std::string& template_id,
        std::string name, const bool is_quest, Il2CppObject* local_player = nullptr);

    // Every loot button is a CountedActionRowValue bound, in the constructor, to
    // the preview count for the filter IT presses. The count is read when the
    // label is composed, so the number is live and cannot be pushed out of step
    // with the filter by a per-frame call order.
    CountedActionRowValue* teleport_quest_loot_;
    // The old combined option 2 asked "category OR wishlist", so a caller that wanted
    // only one of them got the other's items too. Split into two buttons, each on its
    // own filter number (item_categories::matches_teleport_filter cases 4 and 5).
    CountedActionRowValue* teleport_category_loot_;
    CountedActionRowValue* teleport_hbcat_loot_;
    // THE SIDEQUEST button: filter 7, the items of the ONE picked sidequest.
    CountedActionRowValue* teleport_sidequest_loot_;
    CountedActionRowValue* teleport_wishlist_loot_;
    CountedActionRowValue* teleport_selected_loot_;
};

// UI bridge: keeps the World module's bot-control behavior but presents it as
// a dedicated Bot Spawner card.
class BotControlModule final : public Module
{
  public:
    explicit BotControlModule(WorldModule* world);


    void draw_menu_extra() override;

  private:
    WorldModule* world_ = nullptr;
};
