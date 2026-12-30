#pragma once

// Hideout Improvements — READ-ONLY.
//
// This file used to be HideoutAutomationModule: unattended auto-collect and auto-queue, plus a
// "fake workout" button. All of that is gone, deliberately, and the reasoning is worth keeping
// here so it is not rebuilt by accident.
//
// WHY IT WAS REMOVED
//
// 1. The queueing verbs do not craft for you; they ask the SERVER to. StartSingleProduction takes
//    (recipeId, IEnumerable<ItemToHandover> items, IEnumerable<ItemToHandover> tools) and the
//    handover array this module built was frequently EMPTY. Sending an empty handover and asking
//    for a production to start is a request for the server to source the materials, not a request
//    to spend the player's own. The server's answer proved it: pressing Collect produced
//
//        228 - ItemsMoving: Template 5c052fb986f7746b2101e909 not found
//
//    which is the server refusing because the template is not in the player's inventory. So the
//    feature never worked as "automation of your own crafting"; it was leaning on the server to
//    gather items, and failing when it would not.
//
// 2. Auto-collect is the same request with extra steps — TakeHideoutProduction on a timer.
//    "Taking" a finished production is a server-side pickup, not a local acknowledgement, so
//    automating it is automating an inventory transaction on the player's behalf.
//
// 3. The workout button was forging a minigame result: it rolled a physical skill and a success
//    rate locally and submitted the outcome. The skill and the outcome are the SERVER's to pick
//    (ISIL EFT/SkillManager.txt:15196-15365 shows the bench collecting Endurance, Strength,
//    Vitality and Health into an array for the interaction to choose from), so a client-side roll
//    is a forged result, not a simulation.
//
// 4. LATER, AND AGAINST (1)-(3): the QTE override (now the "Always green" toggle in Hideout Gym)
//    forces a minigame outcome too. It is kept, and the disagreement is recorded rather than
//    smoothed over, because the two are not the same claim and only one of them is certain:
//      * the workout button INVENTED data (a skill roll the game had already resolved elsewhere);
//      * this one REPLACES an answer the client itself computes, in code read from the shipped
//        binary rather than guessed (see HideoutGymModule.h).
//    What it cannot know, and does not claim, is whether the server re-checks a QTE
//    outcome. `QTEController` fills a `QTEResult` locally and the hideout interaction consumes it;
//    nothing here has been traced far enough to say what crosses the wire afterwards. So the
//    honest statement is that the CLIENT reports success every time, and whether that survives
//    contact with the server is the next thing an in-game run would have to show.
//
// None of these are "ease of use". They remove the player's inventory and their server from the
// loop, which is the line. What remains here touches nothing: it reads state the client already
// holds and reports it.
//
// WHAT THIS CARD IS NOW
//
// Three read-cost knobs and one readout. The recipe knob stops the recipe list being re-fetched,
// which is worth having on its own merits: GetProductionRecipes is a managed round trip returning
// ~260 scheme objects, and re-running it on a clock recomputes a list that does not change while
// the player stands in the hideout. Turning it off makes the list load once and stay put.
//
// The toggles live in hideout_reflection.h rather than here, because the code that honours them is
// in HideoutModule — this module owns no refresh of its own. A file-scope toggle in the shared
// header is what keeps the two modules from needing a pointer to each other.
//
// The QTE override this card used to carry (hooking ShrinkingCircleQTE.IsSuccessInput) has been
// removed: it was reported not to work. The override now lives in HideoutGymModule, which hooks
// Finish — the method that writes the outcome — under the "Always green" toggle.

#include <cstdint>
#include <string>

#include "../Module.h"
#include "../ModuleCategory.h"
#include "../hideout_reflection.h"
#include "../../config/CheckboxValue.h"
#include "../../gui/menu/imgui_addons.h"
#include "../../gui/menu/menu.h"

class HideoutAutomationModule final : public Module
{
  public:
    HideoutAutomationModule();

    // The single knob. Default ON, so behaviour is unchanged until the player opts out.
    //
    // The label says what it does rather than what it is, because "reload recipes" reads as a
    // button and this is a switch: unticking it pins the list.
    CheckboxValue* reload_recipes;

    // The second knob, and it is a SEPARATE one on purpose - see the coalescing note in
    // module/hideout_reflection.h. This one governs how often the GAME re-renders its station
    // views (~245 ms per rebuild on the Workbench, on every action); the one above governs our own
    // 30 s recipe fetch. Bundled, unticking one would silently change the cost of the other.
    CheckboxValue* rebuild_freely;

    // The third knob, and the only one that changes WHICH rows are drawn rather than how often
    // something is fetched or re-rendered. On: the crafting list narrows to whatever station the
    // player has open, using that panel's own <Schemes> set. Off: the whole hideout, as before.
    // Default ON, like its siblings, so unticking is the opt-in.
    CheckboxValue* stick_station;

    // Everything is hidden from the framework's automatic pass so the layout below is the whole
    // card. Hiding only DEPENDENT values is what previously made this card look broken: the
    // framework drew the parents and draw_menu_extra drew them again under the same ImGui IDs.
    void prepare_menu_draw() override;

    void draw_menu_extra() override;

    // The Module base declares these pure; the card is read-only so they have nothing to do.
    // Leaving them out would make the class abstract and the registration in ModuleManager.h
    // would stop compiling. gameworld_update is the one that is easy to miss — the hideout does
    // not exist in a raid, so it genuinely has nothing to do there.
    void application_update(Il2CppObject*) override;
};
