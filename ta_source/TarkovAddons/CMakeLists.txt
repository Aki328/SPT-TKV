# TarkovAddons — the mod DLL.
#
# Builds TarkovAddonsMod.dll into:
#   out/prod/with_aimbot/  (Prod)
#   x64/Debug/             (Debug)
#
# Sources are listed explicitly. External trees (imgui, tracy, safetyhook,
# nlohmann/json) are included but not built as separate libraries here.

enable_language(C)

set(TA_SOURCES
    dllmain.cpp
    ${CMAKE_SOURCE_DIR}/external/safetyhook/safetyhook.cpp
    ${CMAKE_SOURCE_DIR}/external/safetyhook/Zydis.c
    assets/menu_background.rc

    config/ActionRowValue.cpp
    config/CheckboxValue.cpp
    config/CountedActionRowValue.cpp
    config/ColorpickerValue.cpp
    config/CompactTextboxValue.cpp
    config/ConfigValue.cpp
    config/FavoritesValue.cpp
    config/FloatSliderEditableValue.cpp
    config/InfoDrawValue.cpp
    config/IntSliderEditableValue.cpp
    config/IntTextboxValue.cpp
    config/ItemSearchValue.cpp
    config/HandbookCategorySelectValue.cpp
    config/LanguageSelectValue.cpp
    config/MenuSectionValue.cpp
    config/PublishedCheckboxValue.cpp
    config/PublishedSelectValue.cpp
    config/SidequestSelectValue.cpp
    config/SelectValue.cpp
    config/SeparatorValue.cpp
    config/TextboxValue.cpp

    gui/dxhook/dxhook.cpp
    gui/menu/imgui_addons.cpp
    gui/menu/menu.cpp

    external/imgui/imgui.cpp
    external/imgui/imgui_draw.cpp
    external/imgui/imgui_tables.cpp
    external/imgui/imgui_widgets.cpp
    # imgui_demo.cpp is deliberately absent: it was never in the vcxproj.
    # It is Dear ImGui's demo/debug window, ~2k lines of code no menu path
    # reaches, and shipping it in a release DLL is dead weight.
    external/imgui/imgui_stdlib.cpp
    external/imgui/imgui_impl_dx11.cpp
    external/imgui/imgui_impl_dx12.cpp
    external/imgui/imgui_impl_win32.cpp

    il2cpp/compatibility_profile.cpp
    il2cpp/Il2CppObjectInstance.cpp
    il2cpp/unity.cpp

    module/be_stage.cpp
    module/always_on.cpp
    module/common_hooks.cpp
    module/esp_text.cpp
    module/hideout_reflection.cpp
    module/hotkeys_register.cpp
    module/Module.cpp
    module/ModuleManager.cpp
    module/optics_lens_pipeline.cpp
    module/QueuedAction.cpp

    module/impl/AimbotModule.cpp
    module/impl/AiLimitModule.cpp
    module/impl/BotBehaviorModule.cpp
    module/impl/AmmoHudModule.cpp
    module/impl/AppearanceModule.cpp
    module/impl/AntiAfkModule.cpp
    module/impl/ChamsModule.cpp
    module/impl/ConfigModule.cpp
    module/impl/CutsceneTheaterModule.cpp
    module/impl/DoorsModule.cpp
    module/impl/EspModule.cpp
    module/impl/ExperienceEditorModule.cpp
    module/impl/FavoritesModule.cpp
    module/impl/GameBackgroundModule.cpp
    module/impl/HideoutAutomationModule.cpp
    module/impl/HideoutGymModule.cpp
    module/impl/HideoutModule.cpp
    module/impl/IcebreakerScenarioModule.cpp
    module/impl/InventoryEditorModule.cpp
    module/impl/ItemModule.cpp
    module/impl/ItemSpawnerBridgeModule.cpp
    module/impl/LootTeleportModule.cpp
    module/impl/MapEditorModule.cpp
    module/impl/MapModule.cpp
    module/impl/MinimapModule.cpp
    module/impl/PlayerModule.cpp
    module/impl/PlayerActionsModule.cpp
    module/impl/ProfileModifiersModule.cpp
    module/impl/QuestModule.cpp
    module/impl/RaidDashboardModule.cpp
    module/impl/SeasonalPerksModule.cpp
    module/impl/SptBugfixesModule.cpp
    module/impl/TeleportModule.cpp
    module/impl/TestingModule.cpp
    module/impl/WatermarkModule.cpp
    module/impl/WeaponBuilderModule.cpp
    module/impl/WeaponModule.cpp
    module/impl/WeatherModule.cpp
    module/impl/WorldModule.cpp

    util/Config.cpp
    util/globals.cpp
    util/i18n.cpp
    util/linalg.cpp
    util/logger.cpp
    util/map_editor.cpp
    util/scan.cpp
    util/svg_raster_map.cpp
    util/tile_raster_map.cpp
    util/tracy_bridge.cpp
    util/utils.cpp
    external/tracy/TracyClient.cpp
)

set(TA_HEADERS
    module/always_on_deprecated.h
    module/cutscene_api.h
    module/optics_lens_pipeline.h
    module/production_panel_probe.h
    assets/asset_bundles.h
    ${CMAKE_SOURCE_DIR}/external/safetyhook/safetyhook.hpp
    ${CMAKE_SOURCE_DIR}/external/safetyhook/Zydis.h
    module/impl/CutsceneTheaterModule.h
    module/impl/DoorsModule.h
    module/impl/ExperienceEditorModule.h
    module/impl/FavoritesModule.h
    module/impl/HideoutModule.h
    module/impl/HideoutAutomationModule.h
    module/impl/IcebreakerScenarioModule.h
    module/impl/ItemSpawnerBridgeModule.h
    module/impl/LootTeleportModule.h
    module/impl/ProfileModifiersModule.h
    module/impl/RaidDashboardModule.h
    module/impl/SeasonalPerksModule.h
    module/impl/SptBugfixesModule.h
    module/impl/TeleportModule.h
    module/impl/TestingModule.h
    module/impl/WeaponBuilderModule.h
    module/item_categories.h
    module/QueuedAction.h
    config/ActionRowValue.h
    config/CheckboxValue.h
    config/CountedActionRowValue.h
    config/CompactTextboxValue.h
    config/ColorpickerValue.h
    config/ConfigValue.h
    config/InfoDrawValue.h
    config/IntSliderEditableValue.h
    config/MenuSectionValue.h
    config/PublishedCheckboxValue.h
    config/PublishedSelectValue.h
    config/IntTextboxValue.h
    config/ItemSearchValue.h
    config/HandbookCategorySelectValue.h
    config/LanguageSelectValue.h
    config/SidequestSelectValue.h
    config/SelectValue.h
    config/SeparatorValue.h
    config/TextboxValue.h
    external/imgui/imconfig.h
    external/imgui/imgui.h
    external/imgui/imgui_impl_dx11.h
    external/imgui/imgui_impl_dx12.h
    external/imgui/imgui_impl_win32.h
    external/imgui/imgui_stdlib.h
    external/imgui/imstb_rectpack.h
    external/imgui/imstb_textedit.h
    external/imgui/imstb_truetype.h
    gui/dxhook/dxhook.h
    gui/menu/card_fold_state.h
    gui/menu/imgui_addons.h
    gui/menu/menu.h
    gui/menu/menu_style.h
    gui/menu/resources.h
    il2cpp/exports.h
    il2cpp/abi_static_asserts.h
    il2cpp/compatibility_profile.h
    il2cpp/Il2CppObjectInstance.h
    il2cpp/il2cpp_offsets.h
    il2cpp/il2utils.h
    il2cpp/libil2cpp/il2cpp-api-types.h
    il2cpp/libil2cpp/il2cpp-blob.h
    il2cpp/libil2cpp/il2cpp-class-internals.h
    il2cpp/libil2cpp/il2cpp-metadata.h
    il2cpp/libil2cpp/il2cpp-object-internals.h
    il2cpp/libil2cpp/il2cpp-runtime-metadata.h
    il2cpp/unity.h
    module/always_on.h
    module/be_stage.h
    module/auto_pve_policy.h
    module/common_hooks.h
    module/eft_api.h
    module/eft_camera.h
    module/eft_memory.h
    module/minimap.h
    module/esp_text.h
    module/game_state.h
    module/game_item_db.h
    module/hotkeys.h
    module/impl/AmmoHudModule.h
    module/impl/AimbotModule.h
    module/impl/target_registry.h
    module/impl/AiLimitModule.h
    module/impl/BotBehaviorModule.h
    module/impl/AntiAfkModule.h
    module/impl/AppearanceModule.h
    module/impl/ChamsModule.h
    module/impl/ConfigModule.h
    module/impl/EspModule.h
    module/impl/GameBackgroundModule.h
    module/impl/HideoutGymModule.h
    module/impl/MapEditorModule.h
    module/impl/MapModule.h
    module/impl/MinimapModule.h
    module/impl/ItemModule.h
    module/impl/InventoryEditorModule.h
    module/impl/PlayerModule.h
    module/impl/PlayerActionsModule.h
    module/impl/QuestModule.h
    module/impl/WatermarkModule.h
    module/impl/WeaponModule.h
    module/impl/WorldModule.h
    module/Module.h
    module/ModuleCategory.h
    module/ModuleManager.h
    module/item_pricing.h
    module/quest_esp.h
    module/quest_objective_text.h
    module/quest_objectives.h
    module/skeleton_visibility.h
    module/dev_items.h
    module/fast_actions.h
    module/survival_clamp.h
    util/Config.h
    util/globals.h
    util/i18n.h
    util/item_search_index.h
    util/linalg.h
    util/logger.h
    util/pe_resource.h
    util/raster_draw_common.h
    util/scan.h
    util/svg_raster_map.h
    util/tile_raster_map.h
    util/tracy_bridge.h
    util/utils.h
    ${CMAKE_SOURCE_DIR}/external/nlohmann/json.hpp
    ${CMAKE_SOURCE_DIR}/shared/module_paths.h
)

# ---------------------------------------------------------------------------
# Library
# ---------------------------------------------------------------------------
add_library(TarkovAddons SHARED ${TA_SOURCES} ${TA_HEADERS})

set_target_properties(TarkovAddons PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    OUTPUT_NAME TarkovAddons
    PDB_NAME TarkovAddons
    RUNTIME_OUTPUT_DIRECTORY_PROD "${CMAKE_BINARY_DIR}/out/prod/with_aimbot"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/TarkovAddons/x64/Debug"
)

# ---------------------------------------------------------------------------
# Include directories
# ---------------------------------------------------------------------------
target_include_directories(TarkovAddons PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/external
    ${CMAKE_SOURCE_DIR}/TarkovAddons/external
    ${CMAKE_SOURCE_DIR}/TarkovAddons/external/imgui
    ${CMAKE_SOURCE_DIR}/TarkovAddons/external/tracy
    ${CMAKE_SOURCE_DIR}/shared
)

# ---------------------------------------------------------------------------
# Precompiled header
#
# common.h is what the old pch.h was: windows.h + the standard library +
# nlohmann/json, and nothing project-specific. It is precompiled again here.
#
# The CMake conversion (e605d6395) deleted pch.h/pch.cpp, renamed the contents
# to include/common.h and left it as a plain header. That is not a mechanical
# swap: with no /Yu, every one of the 82 TUs re-parses windows.h and
# nlohmann/json (56.9 MB of the old 249 MB PCH). common.h is also still named
# on line 1 of every one of those TUs, so it costs nothing to precompile it.
#
# CMake wraps the header in its own cmake_pch.hxx and force-includes that with
# /FI, which sidesteps the MSVC /Yu name-matching trap (MSVC matches /Yu
# against the name in the flag, not the resolved path).
#
# Restricted to COMPILE_LANGUAGE:CXX on purpose. This target also compiles one
# C source (safetyhook/Zydis.c), and an unrestricted target_precompile_headers
# makes CMake generate a *second* PCH for it -- which drags common.h, and
# therefore yvals_core.h, into a C compiler and dies on
# "STL1003: Unexpected compiler, expected C++ compiler".
#
# TA_NO_PCH (top-level) drops this for an analysis tree only. clang cannot read
# a cl.exe-produced .pch, so tools/run_tidy.ps1 needs a tree without one. The
# default is OFF and must stay OFF: a tree configured with TA_NO_PCH=ON is
# several times slower and is not the artefact that ships.
# ---------------------------------------------------------------------------
if(NOT TA_NO_PCH)
    target_precompile_headers(TarkovAddons PRIVATE
        "$<$<COMPILE_LANGUAGE:CXX>:$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/common.h>>"
    )
else()
    message(STATUS "TA_NO_PCH=ON -- no precompiled header. Analysis tree only; "
                   "not the artefact that ships.")
endif()

# ---------------------------------------------------------------------------
# Compiler flags
# ---------------------------------------------------------------------------
target_compile_options(TarkovAddons PRIVATE /utf-8 /FS /Zc:__cplusplus /bigobj)

# /bigobj is target-wide, matching the vcxproj (which puts it in the global
# ClCompile AdditionalOptions). It used to be per-source (map_editor.cpp + the
# imgui TUs) because under /GL those were the only TUs that hit the COFF section
# limit; without /GL the compiler emits one native COMDAT per function, so a
# large TU (EspModule.cpp first) exceeds it -- measured C1128 on the first
# no-/GL build. A per-source list would need a new entry every time a header
# grows, and the vcxproj already applied it globally, so this removes a backend
# divergence rather than creating one.

# ---------------------------------------------------------------------------
# Vendored trees opt out of the PCH, matching the vcxproj.
#
# The vcxproj marks all 13 vendored ClCompile entries <PrecompiledHeader>
# NotUsing</...> on purpose. target_precompile_headers has no per-source
# opt-out of its own, so without this the PCH is force-included into them too
# and safetyhook.cpp fails to compile: windows.h's min/max macros collide with
# its std::min/std::max calls (C2589/C2059 at safetyhook.cpp:78). The vendored
# sources were written to be self-contained; that is the property to keep.
# ---------------------------------------------------------------------------
set_source_files_properties(
    ${CMAKE_SOURCE_DIR}/external/safetyhook/safetyhook.cpp
    ${CMAKE_SOURCE_DIR}/external/safetyhook/Zydis.c
    ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui/imgui.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui/imgui_draw.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui/imgui_tables.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui/imgui_widgets.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui/imgui_stdlib.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui/imgui_impl_dx11.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui/imgui_impl_dx12.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui/imgui_impl_win32.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/external/tracy/TracyClient.cpp
    PROPERTIES SKIP_PRECOMPILE_HEADERS ON
)

# ---------------------------------------------------------------------------
# Configuration-specific definitions
# ---------------------------------------------------------------------------
target_compile_definitions(TarkovAddons PRIVATE
    CPPDYNAMICLIBRARYTEMPLATE_EXPORTS
    _WINDOWS
    _USRDLL
    # Kept in step with the vcxproj's <CharacterSet>Unicode</CharacterSet>,
    # which is what MSBuild turns into plain /DUNICODE /D_UNICODE.
    #
    # These two used to be spelled `UNICODE=0` / `_UNICODE=0`, and that spelling
    # is a TRAP worth knowing about rather than a difference: #ifdef tests
    # definedness, not value, so `-DUNICODE=0` still selects the WIDE side of
    # every UNICODE-ambiguous Windows typedef. Measured with a 34-line probe
    # compiled three ways against the same toolchain:
    #   no define        -> WNDCLASSEX is WNDCLASSEXA, and dxhook.cpp's
    #                       `lpszClassName = L"DXWindow"` fails with
    #                       C2440 const wchar_t[9] -> LPCSTR
    #   -DUNICODE=0      -> WNDCLASSEXW, wide literal OK, sizeof == 80
    #   /DUNICODE        -> WNDCLASSEXW, wide literal OK, sizeof == 80
    # So the `=0` moved the macro's VALUE and nothing else, and nothing in this
    # tree reads the value -- no first-party or vendored header does `#if UNICODE`
    # (measured). Writing it plainly makes the two backends textually agree and
    # removes the only place a reader could think they diverge.
    #
    # Do NOT "simplify" by deleting these: see the probe above, dxhook.cpp
    # stops compiling the moment UNICODE is not defined at all.
    UNICODE
    _UNICODE
    # The single-EXE build maps this DLL reflectively. Windows does not register
    # its TLS directory for threads created after injection, so vendored code
    # must not allocate module TLS. First-party per-thread state uses the FLS
    # wrapper in util/thread_local_store.h.
    STBI_NO_THREAD_LOCALS
)

target_compile_definitions(TarkovAddons PRIVATE
    $<$<CONFIG:Debug>:_DEBUG>
)

# Tracy is intentionally left disabled for the single-EXE build. Its client
# allocates module thread_local state, and the reflective loader cannot make
# Windows allocate that state for every existing and future game thread.

target_compile_definitions(TarkovAddons PRIVATE
    $<$<CONFIG:Prod>:INCLUDE_AIMBOT>
    $<$<CONFIG:Prod>:NDEBUG>
)

# TA_SPT (top-level option) marks the SPT variant so the manual-map survival
# code is compiled out. Mirrors TA_NO_PCH in being a tree-wide configure choice,
# not a per-config one: a tree is either live or SPT, never both.
target_compile_definitions(TarkovAddons PRIVATE
    $<$<BOOL:${TA_SPT}>:TA_SPT>
)

# ---------------------------------------------------------------------------
# Link options
# ---------------------------------------------------------------------------
target_link_libraries(TarkovAddons PRIVATE winhttp)

set_target_properties(TarkovAddons PROPERTIES
    # /Zi is applied in the top-level CMAKE_CXX_FLAGS_PROD instead of by this
    # property. As written this generator expression produced no /Zi at all --
    # measured: zero /Zi occurrences in build.ninja across a full Prod build --
    # so it read as configured while shipping a PDB with no line tables. It was
    # kept rather than deleted only because deleting a switch that looks load
    # bearing is how the next person re-adds it; see the top-level comment for
    # the measurements that make /Zi necessary.
    #
    # DO NOT "restore" it by making the genex $<$<CONFIG:Prod>:Database>: the
    # genex is not the mechanism that is broken, and the property is not what
    # makes CMake pass /Zi for a Ninja MSVC build.
    # LINK_FLAGS_RELEASE / LINK_FLAGS_DEBUG only match CMake's standard
    # Debug|Release|RelWithDebInfo|MinSizeRel names; our configuration is
    # called "Prod", so neither arm fires. CMake does honour
    # LINK_FLAGS_<CONFIG> for arbitrary configuration names, so use that.
    # /LTCG is deliberately ABSENT: it forces a single-threaded whole-program
    # code generation pass at link time (Pass 1) that stalls the machine, and
    # its compile-time pair /GL is dropped from CMAKE_CXX_FLAGS_PROD for the
    # same reason (measured 2026-11-30: /TIME reported Pass 1 = 53.4 s of a
    # 53.7 s link; /OPT:ICF cost 0.11 s). /OPT:ICF and /OPT:REF stay: ICF is
    # what tools/map_icf.py proves the folded functions with, and it is cheap.
    LINK_FLAGS_PROD "/MAP /DEBUG /OPT:REF /OPT:ICF"
    MULTIPROCESSORCompilation FALSE
)

# ---------------------------------------------------------------------------
# Resource compilation
#
# RC is enabled project-wide in the top-level CMakeLists.txt, before
# add_subdirectory. It used to be enabled here, AFTER the add_library() call
# that already lists the .rc file -- which worked only because CMake resolves
# languages at generate time. Enable it before it is used instead.
# ---------------------------------------------------------------------------
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/assets/menu_background.rc
    PROPERTY CODE_PAGE 65001
)

# ---------------------------------------------------------------------------
# The .rc EMBEDS lang\*.json as RCDATA 1300-1318, but rc.exe reports no
# dependency on them, so touching a translation does not re-run the resource
# step and the .res is reused. Measured: the .res in build\Prod\x64\opencode
# was dated 2026-10-09 while lang\*.json was edited 2026-10-10, and the DLL
# relinked 2026-10-11 still carrying the 2026-10-08 snapshot -- 712 keys, so
# container_chams_cb and the whole AI-Limit set resolved to the raw key via
# tr()'s `return key` fallback. See tools/verify/verify_lang_embedded.py.
#
# OBJECT_DEPENDS is what makes the lang files real inputs to the resource step.
# It is additive, so keeping it next to the CODE_PAGE set_property above is
# fine, but it must not be replaced by it.
#
# NEGATIVE-CONTROLLED, not assumed. With this block deleted, the generated
# build.ninja dependency line is just
#     ...menu_background.rc.res: RC_COMPILER ... assets\menu_background.rc
# and touching lang\en.json rebuilds nothing -- measured, .res stayed at
# 10:24:13 while the input went to 10:25:39, which is the original defect
# reproduced on demand. With it, the line carries all 19 lang files and the
# same touch produces "Building RC object ...menu_background.rc.res".
# ---------------------------------------------------------------------------
file(GLOB TA_LANG_FILES "${CMAKE_CURRENT_SOURCE_DIR}/lang/*.json")
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/assets/menu_background.rc
    PROPERTY OBJECT_DEPENDS ${TA_LANG_FILES}
)

# ---------------------------------------------------------------------------
# Copy compatibility profiles into the output tree.
# ---------------------------------------------------------------------------
set(TA_COMPAT_PROFILES_DIR "${CMAKE_SOURCE_DIR}/compatibility/profiles")
if(EXISTS "${TA_COMPAT_PROFILES_DIR}")
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ta/compatibility/profiles)

    # CMake foreach does NOT expand globs -- a literal "*" entry is never a
    # directory, so the old loop body never ran and the profile tree was
    # missing from the build output (the runtime silently fell back to the
    # legacy offsets.cfg path, which is the exact failure the vcxproj's
    # Content item was added to prevent). GLOB explicitly.
    #
    # CONFIGURE_DEPENDS because adding a profile is a DATA change: without it a
    # configured tree keeps copying the profiles it saw last time it configured,
    # and a refreshed profile silently never reaches out\.
    file(GLOB TA_PROFILE_DIRS CONFIGURE_DEPENDS
        LIST_DIRECTORIES true
        "${TA_COMPAT_PROFILES_DIR}/*"
    )

    foreach(TA_PROFILE_DIR ${TA_PROFILE_DIRS})
        if(NOT IS_DIRECTORY "${TA_PROFILE_DIR}")
            continue()
        endif()
        get_filename_component(TA_PROFILE_NAME "${TA_PROFILE_DIR}" NAME)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ta/compatibility/profiles/${TA_PROFILE_NAME})
        # COPYONLY: the manifest is data. Without it configure_file expands
        # @VAR@ sequences inside the notes and ships a corrupted profile.
        configure_file(
            ${TA_PROFILE_DIR}/manifest.json
            ${CMAKE_CURRENT_BINARY_DIR}/ta/compatibility/profiles/${TA_PROFILE_NAME}/manifest.json
            COPYONLY
        )
    endforeach()
endif()
