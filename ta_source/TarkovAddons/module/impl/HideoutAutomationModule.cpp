#include "common.h"
#include "HideoutAutomationModule.h"

// The three defaults below, hideout_rebuild_freely_flag()'s static in hideout_reflection.h, and
// the current-value slot in ta/configs/legit_sel are THREE separate sources of the same default,
// and they have to agree or the feature runs in a state nobody chose.
//
// They are all false/true/false-for-freely on purpose: freely defaults to FALSE, so coalescing is
// ON by default. The knob's LABEL still describes the ticked state ("refresh every station view on
// each change"), which is why unticking it is the fast path - see the polarity note in
// hideout_reflection.h. The label is not being changed here because it lives in 19 locale files
// owned by another workstream; that is a separate change, not a default fix.
HideoutAutomationModule::HideoutAutomationModule() : Module("Hideout Improvements", ProfileEditor, "hideout_improvements_mod"),
                                                     reload_recipes(conf(new CheckboxValue(true, "hideout_reload_recipes_cb"))),
                                                     rebuild_freely(conf(new CheckboxValue(false, "hideout_rebuild_freely_cb"))),
                                                     stick_station(conf(new CheckboxValue(true, "hideout_stick_station_cb"))) {
}

void HideoutAutomationModule::prepare_menu_draw() {
    reload_recipes->set_hidden_in_owner_menu(true);
    rebuild_freely->set_hidden_in_owner_menu(true);
    stick_station->set_hidden_in_owner_menu(true);
}

void HideoutAutomationModule::draw_menu_extra() {
    // get_value(), not get(): ConfigValue::get() is the config-SERIALISATION accessor and
    // returns std::string, so passing it to a bool parameter does not compile.
    hideout_set_recipe_reload(reload_recipes->get_value());
    hideout_set_rebuild_freely(rebuild_freely->get_value());
    hideout_set_stick_station(stick_station->get_value());

    reload_recipes->draw();
    rebuild_freely->draw();
    stick_station->draw();

    // A readout, not a control. It answers the question the knob raises — "is the list
    // actually loaded, and is it pinned?" — which is otherwise invisible, and a list that
    // silently failed to load looks exactly like a list with nothing in it.
    std::string status;
    const size_t loaded = hideout_recipe_count();
    if (loaded == 0)
    {
        status = i18n::tr("hideout_recipes_none");
    }
    else
    {
        status = i18n::tr("hideout_recipes_loaded") + " " + std::to_string(loaded);
        if (!hideout_recipe_reload())
            status += "  \xC2\xB7  " + i18n::tr("hideout_recipes_pinned");
    }
    if (!status.empty())
        imgui_addons::status_line(status, true);
}



void HideoutAutomationModule::application_update(Il2CppObject*) {}


