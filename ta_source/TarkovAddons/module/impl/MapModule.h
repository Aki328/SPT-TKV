#pragma once

#include <atomic>

#include "../Module.h"
#include "../ModuleCategory.h"
#include "../big_map_markers.h"
#include "../teleport_area.h"
#include "../../config/CheckboxValue.h"
#include "../../config/FloatSliderEditableValue.h"
#include "../../config/InfoDrawValue.h"
#include "../../config/MenuSectionValue.h"
#include "../../config/SelectValue.h"
#include "../../il2cpp/unity.h"
#include "../../module/minimap.h"

// Pointer only -- the type is needed in full by MapModule.cpp, not by anyone who
// includes this header. EspModule.h is one of the largest in the tree and
// ModuleManager.h includes every module header, so this keeps the cost off
// every TU that wants the big map's controls.
class EspModule;

// Step 6 of tools/plan_bigmap_and_minimap.md: a keybound FULL-SCREEN map.
//
// WHY ITS OWN MODULE, and not a flag on EspModule: the overlay dispatch
// (gui/menu/menu.cpp) calls every ACTIVE module's draw_overlay() every frame and
// is not raid-gated, but EspModule::draw_overlay() early-returns when
// !game_state::is_in_raid -- so a map that should also work in the stash could
// not live there. The same reason MapEditorModule is a separate card.
//
// WHY IT RESOLVES ITS OWN LOCATION, and does not ask EspModule: ModuleManager's
// apply() visits only modules whose is_active() is true, and EspModule::is_active()
// is false when every ESP feature is off -- so with ESP off, EspModule never runs
// gameworld_update() and its current_location_id is stale. A map that went blank
// whenever the ESP card was off would be a worse bug than a duplicated probe.
//
// WHY IT HOLDS AN EspModule*, and what it is NOT allowed to do with it: the
// marker drawing is EspModule::draw_big_map_markers, so the two views share one
// renderer and cannot drift apart. This module builds the VIEW (bounds, centre,
// zoom, pan, floor) and owns the controls; it does not re-implement anything
// EspModule already draws. Constructor-injected rather than reached through a
// global, matching AiLimitModule(world_module, player_module) and
// WeaponBuilderModule(inventory_editor_module).
class MapModule : public Module
{
  public:
    explicit MapModule(EspModule* esp);

    MenuSectionValue* section_view_;
    CheckboxValue* big_map;
    // The slider is the BASELINE zoom. Wheel zoom multiplies it, and the two
    // are not the same control: the slider survives a raid, the wheel does not.
    FloatSliderEditableValue* big_map_zoom;
    // One switch per marker layer, so the big map can be more or less crowded
    // than the radar without either one asking the other what to draw.
    CheckboxValue* big_map_quest;
    // Extracts and transits are two switches. They shared one value (and one
    // label, "Extracts & Transits") until 2026-11-09, so the card's checkbox
    // and BOTH legend rows threw the same switch -- and a user who wanted to
    // see the transit points without the exit markers could not.
    CheckboxValue* big_map_extracts;
    CheckboxValue* big_map_transits;
    CheckboxValue* big_map_players;
    CheckboxValue* big_map_static;
    // Layers with no control on the card: their legend row is the switch. Both
    // default ON so the map opens showing everything, and both persist like any
    // other value.
    CheckboxValue* big_map_switches;
    CheckboxValue* big_map_place_names;
    // Click a marker that was drawn on the map and stand there. A switch rather
    // than always-on: a left click is also how the map is panned, and a single
    // click on empty map would otherwise be one stray pixel away from moving
    // the player. Off is not the default -- the feature is the point -- but the
    // escape hatch has to exist.
    CheckboxValue* big_map_click_teleport;

    // Step 7: the map picker. Options are filled from minimap::current_configs()
    // rather than declared here, because the set of maps is whatever
    // scan_configs() found on disk -- hardcoding twelve names would be a list
    // that goes stale the moment a map is added or a folder is missing.
    // Index 0 is "the map I am in", which is why a pick survives the raid it
    // was made in.
    SelectValue* big_map_location;
    // Why the picker above is inert in a raid. A control that does nothing with
    // no explanation reads as a bug, and the reason (one global loaded map, and
    // the radar re-requesting the player's own location every frame) is not
    // something the user can be expected to know.
    InfoDrawValue* big_map_loc_note;

    void draw_overlay(ImDrawList* draw_list) override;

    void application_update() override;

    void gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance game_world_instance,
        Il2CppObjectInstance main_player) override;

    void init() override;

    void prepare_menu_draw() override;

    [[nodiscard]] bool is_active() const override {
        return big_map->get_value();
    }

  private:
    EspModule* esp_ = nullptr;

    // Owned here rather than borrowed from EspModule -- see the class comment.
    // Written on the game thread, read on the render thread, which is the same
    // hand-off EspModule::my_pos already makes.
    std::string current_location_id_;
    unity::vector3 player_pos_ = {};
    // Separate from the vector, and that is the load-bearing half: (0,0,0) is a
    // legal world position -- Customs' origin is inside the playable area -- so a
    // zero vector cannot mean "no position yet". Reading it as "the player is at
    // the origin" is the bug this flag exists to prevent.
    bool has_player_pos_ = false;

    bool configs_scanned_ = false;
    // The location the big map is SHOWING, which is the picker's choice while in
    // a raid and the live one otherwise. last_requested_location_ is what was
    // last handed to minimap::request_active_map; comparing against it is how
    // the reload is triggered exactly once per change.
    std::string shown_location_;
    std::string last_requested_location_;
    // The picker index that means "the map I am in" -- which, out of raid, is
    // the map I was last in, and, before any raid, is nothing at all.
    //
    // It is ZERO, not a sentinel. It used to be -1, and -1 cannot survive a
    // SelectValue: clamp_value() forces any negative value to 0, and it runs
    // from the constructor, from draw() EVERY FRAME, and from set(),
    // set_value() and set_options(). So the sentinel was clamped to 0 the
    // moment the widget existed, while the OPTION LIST put "current" at index
    // 0 and the map ids at 1..N. The reader then treated index 0 as invalid
    // and index -1 as "current" -- so the one entry that should have named the
    // map you are in resolved to an empty string, and out of raid the big map
    // had no location to show at all.
    //
    // The index and the option list are now the same thing, which is the only
    // way they cannot drift.
    static constexpr int kCurrentLocationIndex = 0;
    bool location_options_built_ = false;
    // The config SET the picker was built from. `reload_map_configs_from_disk()`
    // and `scan_configs()` each publish a NEW shared_ptr, so pointer identity is
    // the cheapest reliable "the map set changed" signal available -- and the
    // picker stores indices, which is exactly the thing that silently means a
    // different map after a reload if the list is not rebuilt with it.
    minimap::config_set_ptr options_built_from_;
    // The location the one-shot diagnostic last reported, so the line is
    // printed once per map rather than once per frame. A per-frame trace would
    // build its string every frame, and DEBUG being off does not stop the
    // CALLER from building the argument.
    std::string logged_location_;

    // View centre in map UV space, and whether it is still pinned to the player.
    // Panning sets follow_player_ false; pressing the follow button, or moving
    // the player more than one radar range from the last centred position, sets
    // it back -- the same re-centre rule the radar uses, so the two behave alike.
    float center_u_ = 0.5f;
    float center_v_ = 0.5f;
    bool follow_player_ = true;
    unity::vector3 last_centered_player_pos_ = {};
    bool has_last_centered_pos_ = false;

    bool dragging_ = false;
    ImVec2 drag_last_{};
    // Whether the current left press travelled far enough to be a pan. A release
    // that never moved is a CLICK, and that is the only thing that teleports --
    // otherwise every pan would end on a marker. The press position itself comes
    // from ImGui (io.MouseClickedPos), which is the only reliable answer to "did
    // this click start on the map" -- a drag that began on a menu button and
    // ended over the map must not teleport.
    bool press_moved_ = false;

    // The player object, captured on the game thread by gameworld_update and
    // read on the render thread by a click. Same hand-off TeleportModule makes
    // with its snapshot, but a single pointer is all this needs. Cleared by
    // application_update when the raid ends, and re-validated before use,
    // because a transform from the previous raid must never be moved.
    std::atomic<Il2CppObject*> main_player_{nullptr};

    // Which location the picker should point at. "Current" is first, then every
    // config scan_configs() found, sorted so the list does not reshuffle between
    // sessions (directory order is not stable).
    void refresh_location_options();
    // The location for a picker index. Index 0 is "current" -- the live
    // location in a raid, the last one out of raid, and empty before there has
    // ever been one. Index N+1 is the Nth config in sorted order.
    [[nodiscard]] std::string location_for_index(int index) const;
    // The first config id in sorted order, used as the out-of-raid fallback
    // when there is no current location to fall back ON. Plan section 6.3
    // asked for this decision ("show the last location's map, or default to
    // the drop-down's first entry") and it was never taken; without it the
    // big map is unreachable out of raid before the first raid.
    [[nodiscard]] std::string first_config_id() const;
    // Writes shown_location_ from the picker and the live location id, and
    // resets the view state that belongs to the old map.
    void sync_shown_location();

    // Pan/zoom. Split from draw_overlay so the input handling is testable
    // against a known view instead of only inside a live window.
    void handle_map_input(const ImVec2& origin, const float side,
        const minimap::map_view_transform* view, const unity::vector3& player_pos);

    // A completed click (press and release with no drag between them) at
    // `mouse`. Asks EspModule::big_map_pickable_at() -- the same hit test the
    // hover ring uses -- so the marker that is highlighted is the marker that
    // moves the player.
    void handle_map_click(const ImVec2& mouse);

    // Moves the player to `destination`. Returns false, having logged why, when
    // there is no valid player to move; the caller does not print a second line.
    // `zone`, when valid, is the exfil/transit trigger footprint the marker came
    // from: the player lands on a random grounded point inside it rather than at
    // the raw marker origin.
    bool teleport_player_to(const unity::vector3& destination, const teleport_area::area& zone);

    // The floor controls strip drawn at the top of the map. Returns nothing: it
    // mutates the minimap override through the cycling helpers.
    void draw_floor_controls(const float side, const std::string& map_label);

    // A ring around every marker a click can reach. Drawn by the same pass that
    // draws the markers, from the pickables it just collected, so a ring cannot
    // appear around something the click path does not know about.
    //
    // The hovered marker is described by the CURSOR, not by a pointer to an
    // EspModule type: this header deliberately does not include EspModule.h (see
    // the pointer comment at the top), and the ring and the tooltip ask the same
    // one hit test with the same arguments, so they cannot name two markers.
    void draw_teleport_rings(ImDrawList* draw_list, const big_map_markers::layers& layers, bool have_hover,
        const ImVec2& hover_point) const;

    // The legend in the map's top-right corner: one row per kind the map can
    // carry, then a footer explaining the click when it is live. Rows stay
    // listed while disabled -- they ARE the layer switches -- and publish their
    // rects so a click can tell a row from the map behind it.
    void draw_legend(ImDrawList* draw_list, const ImVec2& area_min, const ImVec2& area_max,
        const big_map_markers::layers& layers);

    // One legend row as painted this frame. `toggleable` is false for the local
    // player's row, which has no layer to switch.
    struct legend_hit
    {
        big_map_markers::kind what = big_map_markers::kind::you;
        ImVec2 min{};
        ImVec2 max{};
        bool toggleable = false;
    };

    // The row containing `point`, or nullptr. Reads the rows painted this frame.
    [[nodiscard]] const legend_hit* legend_row_at(const ImVec2& point) const;

    // Flips the layer a legend row owns. The card's checkboxes share the same
    // values, so the legend and the card can never disagree.
    void toggle_legend_row(big_map_markers::kind what);

    // What is under the cursor, next to the cursor. Nothing when `have_hover` is
    // false.
    void draw_marker_hover(bool have_hover, const ImVec2& hover_point) const;

    // Whether `point` is inside the legend drawn this frame. Both the map hit
    // test and the hover use it, so the legend is either outside the map for
    // both or for neither.
    [[nodiscard]] bool point_in_legend(const ImVec2& point) const;

    // The legend's rect for the frame just drawn. Deliberately "empty unless the
    // legend was actually painted": a rect left over from a frame whose legend
    // was skipped would swallow a click on a marker the user can see under it.
    bool has_legend_rect_ = false;
    ImVec2 legend_min_{};
    ImVec2 legend_max_{};
    // The rows painted by the last draw_legend() call. Cleared whenever the
    // legend is not drawn, so a click can never toggle a row that is not there.
    std::vector<legend_hit> legend_hits_;
};

// Global handle, matching minimap_module_self: consumers (EspModule's scan gate)
// can read the big map's exfil/transit needs without a back-pointer.
inline MapModule* map_module_self = nullptr;