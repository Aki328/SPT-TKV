#pragma once

#include <atomic>
#include "../Module.h"
#include "../../config/SelectValue.h"
#include "../../config/ActionRowValue.h"

// ---------------------------------------------------------------------------
// THE GAME'S OWN MAIN-MENU BACKGROUND.
//
// WHAT THIS IS
//
// EFT.UI.EnvironmentUI owns the 3D scene behind the main menu, and
// EFT.EEnvironmentUIType names the eleven backgrounds the game ships. The
// game changes it through EnvironmentUI.SetEnvironmentAsync, and its own
// Settings screen calls exactly that (see the evidence below). This module
// calls the same method with the same argument, so the player gets the same
// background the settings screen would give them -- and, unlike the settings
// screen, can pick one and keep it.
//
// THE GAME SIDE, READ FROM THE SHIPPED BINARY
//
// Build 120047965, TarkovAddons/ISIL-references/120047965/IsilDump:
//
//   EFT/UI/Settings/GameSettingsTab_..._ShowEnvironment_g__ApplyEnvironmentUi_8_d.txt:100
//       Call EnvironmentUI.SetEnvironmentAsync, v283 (Task), v308 (EnvironmentUI),
//           this.value (EFT.EEnvironmentUIType)
//       The game's OWN settings screen, the background picker a player already
//       knows, does exactly this. The disassembly around it (lines 52-55) is
//       rcx = the instance, edx = the enum, r8 = 0 -- so the enum travels as
//       an int32, which is the ABI this module calls with.
//
//   EFT/UI/EnvironmentUI_NestedType__SetEnvironmentAsync_d__36.txt:112
//       CheckEqual v229, v576.environmentUiType, v40._currentEnvironmentUiType
//       The game refuses to reload the background that is already up, so the
//       "is it already there" check has to happen before the call.
//
//   EFT/UI/EnvironmentUI_NestedType__SetEnvironmentAsync_d__36.txt:365
//       Move v40._loadingEnvironmentUiType, <the new Nullable>
//   EFT/UI/EnvironmentUI_NestedType__SetEnvironmentAsync_d__36.txt:509
//       Move v108._currentEnvironmentUiType, <the new type>
//       The load is announced by _loadingEnvironmentUiType (a
//       Nullable<EEnvironmentUIType>, so its first byte is hasValue) and
//       completed by _currentEnvironmentUiType. Polling those two fields is
//       how this module knows the scene swap finished.
//
//   dump.cs, EFT.UI.EnvironmentUI
//       _environments is an EnvironmentUI.EnvironmentData[] and each entry
//       carries a Type and a SceneName. The catalogue the game itself ships
//       is therefore readable at runtime, and this module checks it before
//       asking for a background the build cannot load.
//
// WHAT IS NOT CLAIMED
//
// Nothing here edits the profile, unlocks anything, or sends a request to the
// server. It asks the client to load a scene the client already ships.
// ---------------------------------------------------------------------------
class GameBackgroundModule final : public Module
{
  public:
    GameBackgroundModule();

    void application_update() override;
    void draw_menu_extra() override;

  private:
    // The selection, published by the render thread and read by the game
    // thread. A plain int would be a data race; the two threads really are
    // different (the menu draws on the render thread, application_update runs
    // on the game thread).
    std::atomic<int> selection_{0};

    // Set by the Apply / Retry button, which runs on the render thread.
    std::atomic<bool> retry_{false};

    // The status line, as an i18n key. A const char* rather than a std::string
    // because it is written from the game thread and read from the render
    // thread, and a std::string would be a data race on the buffer.
    std::atomic<const char*> status_{"game_background_default_inf"};

    SelectValue* background_;
    ActionRowValue* apply_;

    bool resolved_ = false;
    bool available_ = false;

    const Il2CppClass* environment_class_ = nullptr;
    const Il2CppClass* type_class_ = nullptr;
    const MethodInfo* instantiated_ = nullptr;
    const MethodInfo* instance_ = nullptr;
    const MethodInfo* set_environment_ = nullptr;
    const FieldInfo* current_ = nullptr;
    const FieldInfo* loading_ = nullptr;
    const FieldInfo* main_screen_ = nullptr;
    const FieldInfo* visible_ = nullptr;
    const FieldInfo* environments_ = nullptr;
    const FieldInfo* native_ptr_ = nullptr;

    // Identity only. The singleton is reacquired on every poll and never
    // dereferenced through a pointer retained from a previous scene: a
    // retained pointer into a torn-down scene is the crash class this whole
    // module is written to avoid.
    Il2CppObject* owner_ = nullptr;

    // The environment type that was up when the player first picked something
    // else, so "Game default" can put it back. -1 means "not known yet".
    int original_ = -1;
    int last_selection_ = -1;
    int requested_type_ = -1;
    bool was_visible_ = false;
    bool dirty_ = false;
    bool awaiting_ = false;
    ULONGLONG next_poll_ = 0;
    ULONGLONG requested_at_ = 0;

    void resolve_api();
    bool scene_available(Il2CppObject* environment, int type) const;
};
