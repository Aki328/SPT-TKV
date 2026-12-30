#pragma once
#include <functional>
#include <type_traits>
#include <unordered_set>

#include "../util/logger.h"
#include "hotkeys.h"
#include "Module.h"
#include "impl/AiLimitModule.h"
#include "impl/BotBehaviorModule.h"
// Guarded because AimbotModule.h guards its whole contents. Including it
// unconditionally would defeat the flavour -- every consumer of this header
// would still be able to see the type and the shared aim state.
#ifdef INCLUDE_AIMBOT
#include "impl/AimbotModule.h"
#endif
#include "impl/AppearanceModule.h"
#include "impl/GameBackgroundModule.h"
#include "impl/AntiAfkModule.h"
#include "impl/ChamsModule.h"
#include "impl/ConfigModule.h"
#include "impl/DoorsModule.h"
#include "impl/EspModule.h"
#include "impl/MapEditorModule.h"
#include "impl/MapModule.h"
#include "impl/MinimapModule.h"
#include "impl/ItemModule.h"
#include "impl/HideoutAutomationModule.h"
#include "impl/HideoutGymModule.h"
#include "impl/HideoutModule.h"
#include "impl/InventoryEditorModule.h"
#include "impl/WeaponBuilderModule.h"
#include "impl/PlayerModule.h"
#include "impl/PlayerActionsModule.h"
#include "impl/ProfileModifiersModule.h"
#include "impl/ExperienceEditorModule.h"
#include "impl/FavoritesModule.h"
#include "impl/RaidDashboardModule.h"
#include "impl/SptBugfixesModule.h"
#include "impl/TeleportModule.h"
#include "impl/TestingModule.h"
#include "impl/AmmoHudModule.h"
#include "impl/WatermarkModule.h"
#include "impl/WeaponModule.h"
#include "impl/WeatherModule.h"
#include "impl/WorldModule.h"
#include "impl/LootTeleportModule.h"
#include "impl/ItemSpawnerBridgeModule.h"
#include "impl/IcebreakerScenarioModule.h"
#include "impl/CutsceneTheaterModule.h"
#include "impl/SeasonalPerksModule.h"

class ModuleManager;
inline static ModuleManager* instance = nullptr;

class ModuleManager
{
  public:
    ~ModuleManager();

    ModuleManager() = default;

    void init();

    std::vector<Module*> modules;

    // Visits every REGISTERED module whose is_active() is true.
    //
    // is_active() answers "does this module want to do work right now", and that
    // is the right question for the three hook paths (application_update,
    // gameworld_update, draw_overlay). It is the WRONG question for drawing a
    // module's settings card: the card is where the toggles that make the module
    // active live, so gating the card on is_active() means a module whose every
    // toggle is off hides the only control that can turn it back on. Use
    // apply_all() for that.
    void apply(const std::function<void(Module*)>& function) const;

    // Visits every registered module regardless of is_active(). For UI that must
    // stay reachable -- currently the category card in the menu.
    void apply_all(const std::function<void(Module*)>& function) const;

    template <typename T>
    T* module(T* value) {
        static_assert(std::is_convertible_v<T*, Module*>,
            "module<T> requires T to derive publicly from Module");
        modules.push_back(value);
        return value;
    }

    std::vector<Module*> get_modules() const;

    // register modules here
    //
    // Raid Dashboard column order — the menu draws cards in registration order and
    // splits the columns exactly once, on the Testing card, so the cards on this
    // tab have to straddle it:
    //
    //   left  : Raid Dashboard, Testing
    //   right : Anti-AFK, Favorites, Configs (+ the hotkey panel)
    //
    // Testing sits where the removed Debug Log card used to: right after Raid
    // Dashboard, before Favorites. column_layout.h declares Testing Left, so the
    // split pins on it and the right column is Anti-AFK -> Favorites -> Configs.
    // Registering Testing here -- rather than after ConfigModule -- also keeps it
    // inside ConfigModule's get_modules() snapshot, so its toggles persist across
    // restarts instead of resetting to defaults.
    //
    // Anti-AFK is registered after Testing and before Favorites, so it lands in
    // the RIGHT column with them. ConfigModule still comes last, because it
    // enumerates every module registered before it.
    RaidDashboardModule* raid_dashboard_module = module(new RaidDashboardModule());
    TestingModule* testing_module = module(new TestingModule());
    // The SPT-bugfix card follows Testing and stays in the left dashboard column
    // (column_layout.h). It owns one default-on toggle per SPT port and publishes
    // them to spt_bugfixes::g_toggles, which always_on::init() reads after the
    // config has loaded. Registered before ConfigModule so its values persist.
    SptBugfixesModule* spt_bugfixes_module = module(new SptBugfixesModule());
    AntiAfkModule* anti_afk_module = module(new AntiAfkModule());
    FavoritesModule* favorites_module = module(new FavoritesModule());

    // aimbot -- only in the flavours that define INCLUDE_AIMBOT. See the guard
    // on the include above: a no-aimbot build has no AimbotModule type at all,
    // so this member must not exist either.
#ifdef INCLUDE_AIMBOT
    AimbotModule* aimbot_module = module(new AimbotModule());
#endif
    // The Exploit tab's column order, and it is the REGISTRATION order that
    // decides it: menu.cpp draws the cards in the order ModuleManager
    // declares them, and column_layout.h splits the tab after the last card
    // the table declares Left.
    //
    // So Weapon is declared BEFORE Door Unlocker, which puts the left column
    // as Aimbot -> Weapon and the right as Door Unlocker -> Player. The
    // alternative -- Door Unlocker on the left as well -- is the more even
    // split (23 rows against 24, against 18 and 29 here), and it is one line
    // of reordering away. This is the one that puts the two COMBAT cards
    // together on the left and the two that change the WORLD or the PLAYER
    // on the right.
    WeaponModule* weapon_module = module(new WeaponModule());
    DoorsModule* doors_module = module(new DoorsModule());
    PlayerModule* player_module = module(new PlayerModule());
    // After Player: the card accelerates the player's own hands actions, and the
    // Exploit tab draws in declaration order -- right column becomes
    // Door Unlocker -> Player -> Player Actions -> Profile Modifiers.
    PlayerActionsModule* player_actions_module = module(new PlayerActionsModule());
    ProfileModifiersModule* profile_modifiers_module = module(new ProfileModifiersModule(player_module));

    // The Visuals tab: the visual cards, and the panel that restyles them.
    //
    // The order below is the DRAW order within the tab, and it is:
    //
    //   ESP  ->  Appearance  ->  Chams
    //
    // ESP is the card that owns the settings, and it is seventy-seven rows
    // of behaviour. The Appearance panel draws the APPEARANCE values ESP owns
    // -- its forty-three colour pickers, its two thickness sliders and the
    // limb-health toggle -- under a heading that says "ESP", so a colour says
    // what it restyles, and borrows the radar's corpse colour so Apply reaches
    // that too. Chams follows, carrying its own six
    // colours with the toggles that turn those chams on, because a twenty-row
    // card can hold them and a detached colour picker says nothing about what
    // it belongs to.
    //
    // ESP and Chams used to sit on the Exploit tab, which is where the
    // "Chams -> ESP right" column split in column_layout.h came from. They
    // are VISUAL features, and the Visuals category existed with no cards in
    // it at all -- so the tab is where they belong, and where a colour can be
    // next to the thing it colours.
    MinimapModule* minimap_module = module(new MinimapModule());
    EspModule* esp_module = module(new EspModule());
    // The Appearance panel borrows the ESP card's appearance values, so it
    // has to be registered AFTER esp_module. It owns none of them: the values
    // stay where they are, stay saved under the same config keys, and are
    // only DRAWN here.
    AppearanceModule* appearance_module = module(new AppearanceModule(esp_module));
    ChamsModule* chams_module = module(new ChamsModule());
    MapEditorModule* map_editor_module = module(new MapEditorModule());
    // esp_module, and not a global: the big map's markers are drawn by
    // EspModule::draw_big_map_markers so the radar and the full-screen map share
    // ONE renderer and cannot drift apart (see MapModule.h). This MUST stay
    // declared after esp_module -- C++ initialises members in declaration order,
    // and passing a not-yet-constructed pointer here would compile and then be
    // read as a valid-but-garbage EspModule*.
    MapModule* map_module = module(new MapModule(esp_module));

    // The GAME's own main-menu background, not the mod's. It is a visual
    // setting, so it goes on the Visuals tab next to Appearance, rather than
    // on the Raid Dashboard where the PR this came from wanted it. The tab has
    // no pinned column boundary, so the height heuristic places it.
    GameBackgroundModule* game_background_module = module(new GameBackgroundModule());

    WorldModule* world_module = module(new WorldModule());
    // Between World and Bot Controls on purpose: the draw order comes from this
    // declaration order, and the AI Limit card's place in the LEFT column of the
    // Bot Spawner tab depends on it sitting before the first right-column card.
    // See gui/menu/column_layout.h. player_module supplies the two
    // invisible-to-AI toggles this card presents.
    AiLimitModule* ai_limit_module = module(new AiLimitModule(world_module, player_module));
    // After AI Limit and before Bot Controls: the Bot Behavior card sits in the
    // LEFT column of the Bot Spawner tab with World and AI Limit (see
    // gui/menu/column_layout.h). It writes user overrides onto the live
    // BotGlobalsCoreSettings instance deserialized from the server bot-core JSON.
    BotBehaviorModule* bot_behavior_module = module(new BotBehaviorModule());
    BotControlModule* bot_control_module = module(new BotControlModule(world_module));
    InventoryEditorModule* inventory_editor_module = module(new InventoryEditorModule());
    ItemModule* item_module = module(new ItemModule());
    // Profile page column order — the menu draws cards in registration order and splits the
    // columns exactly once, on the Experience Editor card. So the two hideout cards have to
    // straddle it, which fixes the order below:
    //
    //   left  : Trader Editor, Hideout
    //   right : Experience Editor, Hideout Automation
    //
    // Hideout is registered BEFORE ExperienceEditorModule purely for that split; the two have
    // no dependency on each other. ExperienceEditorModule still only needs player_module,
    // registered above.
    HideoutModule* hideout_module = module(new HideoutModule());
    ExperienceEditorModule* experience_editor_module = module(new ExperienceEditorModule(player_module));
    HideoutAutomationModule* hideout_automation_module = module(new HideoutAutomationModule());
    // The QTE toggle. It hooks ShrinkingCircleQTE.Finish, the method that
    // writes the outcome; Hideout Improvements used to carry a second toggle on
    // ShrinkingCircleQTE.IsSuccessInput, which was reported not to work and has
    // been removed.
    //
    // It is registered right AFTER Hideout Automation so the two cards sit next
    // to each other in the right column.
    HideoutGymModule* hideout_gym_module = module(new HideoutGymModule());
    // Last on the Profile tab: it reads the loaded profile's PerkRuntimeState,
    // so it belongs next to the two editors that already reach into the
    // profile. Its controls do nothing until a raid has supplied that state.
    SeasonalPerksModule* seasonal_perks_module = module(new SeasonalPerksModule());
    WeaponBuilderModule* weapon_builder_module = module(new WeaponBuilderModule(inventory_editor_module));
    ItemSpawnerBridgeModule* weapon_item_spawner_module = module(new ItemSpawnerBridgeModule(item_module));
    TeleportModule* teleport_module = module(new TeleportModule());
    // Was MarkedRoomsModule, and was the card that carried two hard-coded
    // MongoIDs and two hard-coded English room names. It is now every locked
    // door on the map, named by the key that opens it.
    LockedDoorsModule* locked_doors_module = module(new LockedDoorsModule());
    LootTeleportModule* loot_teleport_module = module(new LootTeleportModule(world_module));
    IcebreakerScenarioModule* icebreaker_scenario_module = module(new IcebreakerScenarioModule());
    // The map's own cutscenes, started on demand. Sits next to Icebreaker on Map
    // Stuff because it is the same machinery with a user-chosen id -- and it
    // refuses outside an offline/local world, which is what keeps a live raid's
    // cutscene the server's to start.
    CutsceneTheaterModule* cutscene_theater_module = module(new CutsceneTheaterModule());
    // Last on Map Stuff: the live in-raid weather override card.
    WeatherModule* weather_module = module(new WeatherModule());

    // misc
    AmmoHudModule* ammo_hud_module = module(new AmmoHudModule());
    WatermarkModule* watermark_module = module(new WatermarkModule());

    // this has to get instantiated last
    ConfigModule* config_module = module(new ConfigModule(get_modules()));

    static ModuleManager* get_instance();

    bool has_module(const std::string& name) const;

    // Boot-time module switch for bisecting a boot-time lag or crash: when
    // TA_DISABLE_MODULES is set to a comma-separated list of module names, the
    // named modules skip init() (no hooks installed) and skip the per-frame
    // apply() entirely. apply_all() still visits them so the menu stays intact.
    // The names are the module->name strings printed by "  init: <name>" in the
    // log. Empty/unset means nothing is disabled.
    bool is_disabled(const std::string& name) const;
    void parse_disable_env();

    // Full kill switch for the bootstrap layer (always_on + common-hooks).
    // True when TA_DISABLE_MODULES contains "All" (disabled_all_) OR the
    // independent TA_DISABLE_ALWAYS_ON=1 is set. The caller (dllmain.cpp) skips
    // always_on::init() and common_hooks::init() on it, leaving only the BE
    // neutralize stage and the manual map load intact.
    bool is_always_on_disabled() const;

  private:
    std::unordered_set<std::string> disabled_;
    bool disabled_all_ = false;
    bool disable_always_on_ = false;
};
