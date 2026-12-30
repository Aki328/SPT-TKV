#include "common.h"
#include "ModuleManager.h"
#include "../util/tracy_bridge.h"
#include "../util/debug_gate.h"

ModuleManager::~ModuleManager() {
    for (auto module : modules)
    {
        delete module;
    }
}

bool ModuleManager::is_disabled(const std::string& name) const {
    return disabled_all_ || disabled_.count(name) != 0;
}

bool ModuleManager::is_always_on_disabled() const {
    return disabled_all_ || disable_always_on_;
}

void ModuleManager::parse_disable_env() {
    disabled_.clear();

    // TA_DISABLE_ALWAYS_ON=1 disables the always-on + common-hooks layer alone,
    // leaving the feature modules running. Read FIRST, independent of
    // TA_DISABLE_MODULES: the early return below on an unset/oversized
    // TA_DISABLE_MODULES must not skip it. "All" also implies this layer
    // (see is_always_on_disabled()).
    const std::string always_on = config_get("TA_DISABLE_ALWAYS_ON");
    if (always_on == "1") {
        disable_always_on_ = true;
        logger::warn("module switch: TA_DISABLE_ALWAYS_ON=1 -- disabling always-on and common-hooks");
    }

    const std::string list = config_get("TA_DISABLE_MODULES");
    if (list.empty()) return;
    size_t start = 0;
    while (start <= list.size()) {
        size_t comma = list.find(',', start);
        std::string part = (comma == std::string::npos)
            ? list.substr(start)
            : list.substr(start, comma - start);
        // Trim whitespace so "Esp, Chams" and "Esp,Chams" both parse.
        const size_t first = part.find_first_not_of(" \t\r\n");
        const size_t last = part.find_last_not_of(" \t\r\n");
        if (first != std::string::npos)
            disabled_.insert(part.substr(first, last - first + 1));
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    if (!disabled_.empty()) {
        std::string names;
        for (const auto& d : disabled_) { if (!names.empty()) names += ", "; names += d; }
        logger::warn("module switch: disabling execution of {" + names + "} (TA_DISABLE_MODULES)");
    }

    // "All" (case-insensitive) disables every module, for whole-mod bisects.
    for (const auto& d : disabled_) {
        if (d.size() != 3) continue;
        const char lo = static_cast<char>(::tolower(static_cast<unsigned char>(d[0])));
        const char l1 = static_cast<char>(::tolower(static_cast<unsigned char>(d[1])));
        const char l2 = static_cast<char>(::tolower(static_cast<unsigned char>(d[2])));
        if (lo == 'a' && l1 == 'l' && l2 == 'l') {
            disabled_all_ = true;
            logger::warn("module switch: TA_DISABLE_MODULES=\"All\" -- disabling ALL modules");
            break;
        }
    }
}

void ModuleManager::init() {
    parse_disable_env();

    hotkeys::clear_bindings();
    hotkeys::register_esp(esp_module);
    hotkeys::register_minimap(minimap_module);
    hotkeys::register_map(map_module);
    hotkeys::register_player(player_module, ai_limit_module);
    hotkeys::register_weapon(weapon_module);
    hotkeys::register_doors(doors_module);
    hotkeys::register_world(world_module);
    hotkeys::register_ammo_hud(ammo_hud_module);
    hotkeys::register_icebreaker_scenario(icebreaker_scenario_module);
    hotkeys::register_config(config_module);
#ifdef INCLUDE_AIMBOT
    hotkeys::register_aimbot(aimbot_module);
#endif

    for (auto module : modules)
    {
        if (is_disabled(module->name))
        {
            logger::warn("  skipped (disabled): " + module->name);
            continue;
        }
        logger::info("  init: " + module->name);
        module->init();
        logger::info("  done: " + module->name);
    }
}

void ModuleManager::apply(const std::function<void(Module*)>& function) const {
    // Every module's per-frame work hangs off this one call, so a zone here is
    // what turns the flame graph from "one frame" into "which module cost what".
    // Without it the children are flat siblings and the per-module attribution has
    // to be inferred from zone names.
    //
    // The inner zone is what the 2026-10-01 profile asked for. This function ran
    // 110,105 calls carrying 35.0 s of SELF time -- 6.44% of the session, 318 us
    // per call -- with nothing at all underneath it, because every module's
    // per-frame body lands here unzoned. Only EspModule was measured, and only on
    // two of its three entry points. So the one number that should say "which
    // module is expensive" had no way to say it.
    //
    // One zone carrying the name as text, rather than twenty zones: same answer,
    // one entry in the zone list, and it sits AFTER the is_active() gate so it
    // only fires for modules that actually run.
    TA_ZONE_N("frame::ModuleManager::apply");
    for (auto module : modules)
    {
        if (!module->is_active()) continue;
        if (is_disabled(module->name)) continue;
        {
            // The module's NAME is the zone name, not text attached to one shared
            // zone. This was "frame::module" + ZoneText(module->name), and that is the
            // difference between a number you can query and a number you can only
            // read by eye in the UI: Tracy aggregates custom-named zones BY NAME, so
            // a shared name collapses every module into one row, while TA_ZONE_TEXT
            // lands in the per-call payload and never reaches the zone statistics at
            // all. The CSV export -- which is how these traces have been read --
            // therefore showed a single "frame::module" row carrying 2,577,013 calls
            // and 70.03 s with no way to split it by module.
            //
            // The 2026-10-01 profile added this zone precisely to answer "which module
            // is expensive". With the name as text it could not answer that in export,
            // only in the live UI, so the question survived three sessions.
            //
            // module->name is a std::string, so .data() is NUL-terminated (C++11 and later)
            // and valid for the strlen in the macro. Cost when profiling is a short
            // memcpy of the module name into the queue; when not profiling, Zone's
            // ctor returns on the running() check before touching any of it.
            TA_ZONE_N(module->name.data());
            function(module);
        }
    }
}

void ModuleManager::apply_all(const std::function<void(Module*)>& function) const {
    TA_ZONE_N("frame::ModuleManager::apply_all");
    for (auto module : modules)
    {
        function(module);
    }
}

std::vector<Module*> ModuleManager::get_modules() const {
    auto res = std::vector<Module*>();
    for (auto module : modules)
    {
        res.push_back(module);
    }
    return res;
}

ModuleManager* ModuleManager::get_instance() {
    if (!instance)
    {
        instance = new ModuleManager();
    }
    return instance;
}

bool ModuleManager::has_module(const std::string& name) const {
    for (auto module : modules)
    {
        if (module->name == name) return true;
    }
    return false;
}
