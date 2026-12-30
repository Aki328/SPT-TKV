#include "common.h"
#include "MapModule.h"
#include "EspModule.h"
#include "../game_state.h"
#include "../eft_api.h"
#include "../teleport_area_game.h"
#include "../../gui/menu/menu.h"
#include "../../util/logger.h"

#include <algorithm>
#include <cctype>
#include <vector>

MapModule::MapModule(EspModule* esp)
    : Module("Big Map", MapStuff, "big_map_mod"),
      section_view_(conf(new MenuSectionValue("view_sec"))),
      big_map(conf(new CheckboxValue(false, "big_map_cb"))),
      big_map_zoom(conf(new FloatSliderEditableValue(1.f, 1.f, 8.f, "big_map_zoom_itm"))),
      big_map_quest(conf(new CheckboxValue(true, "big_map_quest_cb"))),
      big_map_extracts(conf(new CheckboxValue(true, "big_map_extracts_cb"))),
      big_map_transits(conf(new CheckboxValue(true, "big_map_transits_cb"))),
      big_map_players(conf(new CheckboxValue(true, "big_map_players_cb"))),
      big_map_static(conf(new CheckboxValue(true, "big_map_static_cb"))),
      big_map_switches(conf(new CheckboxValue(true, "big_map_switches_cb"))),
      big_map_place_names(conf(new CheckboxValue(true, "big_map_place_names_cb"))),
      big_map_click_teleport(conf(new CheckboxValue(true, "big_map_click_teleport_cb"))),
      big_map_location(conf(new SelectValue(kCurrentLocationIndex, std::vector<const char*>{"big_map_loc_current"},
          "big_map_loc_itm", false, true))),
      big_map_loc_note(conf(new InfoDrawValue([]() {
          // Only when it is TRUE. The note explains that the picker is inert
          // IN A RAID, and saying that out of raid -- next to a picker that
          // works -- is a lie about the control in front of the user.
          if (game_state::is_in_raid.load(std::memory_order_relaxed))
              imgui_addons::status_line(i18n::tr("big_map_loc_raid_locked"));
      }, "big_map_loc_note"))),
      esp_(esp) {
    map_module_self = this;
    // The rule a user cannot infer from a checkbox labelled "Click to teleport":
    // only a click that never moved counts (a pan that ends on a marker is still
    // a pan), only in a raid, and only for IN-RAID markers. The key is resolved
    // at draw time -- see the note on ConfigValue::set_tooltip.
    big_map_click_teleport->set_tooltip("big_map_click_teleport_tip");
}

void MapModule::init() {
    // These two layers are switched from their legend rows, not from the card:
    // the big map opens showing everything, and the top-right legend is where
    // each kind is turned off and back on.
    big_map_switches->set_hidden_in_owner_menu(true);
    big_map_place_names->set_hidden_in_owner_menu(true);
}

void MapModule::application_update() {
    // The player pointer is dropped the moment the raid ends. gameworld_update
    // stops being called once the game reports NOT in a raid, so without this the
    // last pointer of the raid just sits there -- and a transform from the
    // previous raid must never be moved.
    //
    // This is not the only guard: teleport_player_to() refuses outside a raid and
    // validates the pointer before touching it, because ModuleManager::apply()
    // only visits ACTIVE modules, so this function does not run at all while the
    // big map is closed and the pointer can survive the boundary un-cleared.
    if (!game_state::is_in_raid)
        main_player_.store(nullptr, std::memory_order_relaxed);

    // Everything else the big map needs is either read inside draw_overlay (the
    // map itself) or was captured on the game thread by gameworld_update (the
    // player's position), so there is nothing else for a main-thread tick to do.
}

// -----------------------------------------------------------------------------
// Location picker
// -----------------------------------------------------------------------------

// A friendly name for one config id. In a raid the game's own localised name is
// better than anything derivable from an id ("bigmap" -> "Customs"), but
// try_get_location_display_name needs the game's location settings, which do not
// exist out of raid -- so outside one it returns empty and the prettified id is
// the fallback rather than a blank row in the drop-down.
static std::string map_display_label(const std::string& id) {
    if (const std::string localized = eft_api::try_get_location_display_name(id); !localized.empty())
        return localized;

    std::string label = id;
    for (char& ch : label)
        if (ch == '-' || ch == '_')
            ch = ' ';
    if (!label.empty())
        label[0] = static_cast<char>(toupper(static_cast<unsigned char>(label[0])));
    return label;
}

// The config ids, sorted.
//
// SORTED, and that is load-bearing rather than cosmetic: scan_configs()
// enumerates a directory, directory order is not stable between runs, and the
// picker stores an INDEX. An unsorted list would mean that saving a config and
// returning to the stash shows a different map.
//
// Returned by value so the render thread holds its own copy of the ids rather
// than pointers into a set the game thread may replace mid-iteration.
static std::vector<std::string> sorted_config_ids() {
    const minimap::config_set_ptr configs = minimap::current_configs();
    std::vector<std::string> ids;
    ids.reserve(configs->items.size());
    for (const auto& item : configs->items)
        if (item && !item->id.empty())
            ids.push_back(item->id);
    std::sort(ids.begin(), ids.end());
    return ids;
}

void MapModule::refresh_location_options() {
    const minimap::config_set_ptr configs = minimap::current_configs();
    // Rebuilt whenever the SET changes, not once per process. A one-shot flag
    // would leave the picker holding indices into a list that no longer exists
    // after a config reload -- the stored pick would still be in range, so
    // nothing would complain, and it would just quietly be a different map.
    if (location_options_built_ && options_built_from_ == configs)
        return;

    // Index 0 is the sentinel "the map I am in", so a pick survives the raid it
    // was made in and the list does not gain an entry when you walk into a map
    // that was not there before.
    std::vector<std::string> labels;
    labels.push_back(i18n::tr("big_map_loc_current"));
    for (const std::string& id : sorted_config_ids())
        labels.push_back(map_display_label(id));

    // set_options COPIES into SelectValue's own option_storage_, so these
    // pointers only have to outlive the call. The labels vector below is
    // therefore local rather than a member -- keeping it alive would be a leak
    // with no benefit.
    std::vector<const char*> options;
    options.reserve(labels.size());
    for (const std::string& label : labels)
        options.push_back(label.c_str());

    big_map_location->set_options(options);
    options_built_from_ = configs;
    location_options_built_ = true;
}

std::string MapModule::location_for_index(const int index) const {
    // Index 0 is "the map I am in", which out of raid is the map I was last in
    // and, before there has ever been a raid, is nothing.
    //
    // It used to be a -1 SENTINEL, and that was the bug: SelectValue's
    // clamp_value() forces any negative value to 0 and runs from the
    // constructor and from draw() every frame, so the sentinel never survived
    // to be read. The option list puts "current" at index 0 and the map ids
    // at 1..N, so index 0 has to MEAN current here -- treating it as invalid
    // left the one entry that could name a map resolving to nothing.
    if (index <= kCurrentLocationIndex)
        return current_location_id_;

    // Re-derive the SAME order refresh_location_options built its list from
    // rather than caching a parallel vector of ids beside the options. Two lists
    // that must agree is exactly the kind of thing that agrees until the set
    // changes and then silently does not.
    const std::vector<std::string> ids = sorted_config_ids();
    if (static_cast<size_t>(index) > ids.size())
        return {};
    return ids[static_cast<size_t>(index) - 1];
}

std::string MapModule::first_config_id() const {
    const std::vector<std::string> ids = sorted_config_ids();
    return ids.empty() ? std::string{} : ids.front();
}

void MapModule::sync_shown_location() {
    // IN A RAID THE PICKER IS IGNORED, and that is a property of the architecture
    // rather than a restriction invented here: minimap::active_map() is ONE
    // global loaded map, and EspModule::draw_radar_overlay() re-requests the
    // player's own location every single frame. A second map cannot be loaded
    // alongside it, so honouring the picker mid-raid would produce a big map of
    // Woods with Customs' extracts and players drawn on it -- confidently wrong,
    // which is worse than a control that visibly does not apply. Loading a second
    // map means giving active_map() per-view state, the SVG/tile caches and the
    // reload handshake, and that is its own piece of work.
    const bool in_raid = game_state::is_in_raid.load(std::memory_order_relaxed);
    std::string wanted = in_raid ? current_location_id_
                                 : location_for_index(big_map_location->get_value());

    // Out of raid with nothing to fall back ON -- before the first raid, or
    // with the location id never resolved -- the big map would have no
    // location at all and would draw nothing. Plan section 6.3 asked for this
    // decision and it was never taken, so it is taken here: the first map in
    // the list. In a raid the fallback is deliberately NOT applied, because a
    // wrong map under a live raid is worse than no map.
    if (wanted.empty() && !in_raid)
        wanted = first_config_id();

    if (wanted == shown_location_)
        return;

    shown_location_ = wanted;
    // The view belongs to the map that is leaving: centre, follow flag and zoom
    // baseline are all in that map's coordinates.
    center_u_ = 0.5f;
    center_v_ = 0.5f;
    follow_player_ = true;
    has_last_centered_pos_ = false;
    dragging_ = false;
    // A floor pick is an index into ONE map's overlay_layers -- carrying it over
    // would point at an unrelated layer or land out of range.
    minimap::clear_floor_override();
}

void MapModule::prepare_menu_draw() {
    // Every control stays editable whether the map is on or off. Disabling them
    // with the map made the card impossible to configure unless you first
    // switched the map on -- and the map is full-screen, so configuring it where
    // it appears was the only alternative left. The settings apply the moment it
    // is opened; there is nothing here that needs the map running to be set.
    section_view_->set_section_active(true);
    big_map_zoom->set_disabled(false);
    big_map_quest->set_disabled(false);
    big_map_extracts->set_disabled(false);
    big_map_transits->set_disabled(false);
    big_map_players->set_disabled(false);
    big_map_static->set_disabled(false);
    big_map_click_teleport->set_disabled(false);
    // The picker is disabled IN A RAID, and only for that reason: one global
    // loaded map, and the radar re-requests the player's own location every
    // frame, so a pick cannot stick there. The note row below it says why; see
    // sync_shown_location().
    const bool in_raid = game_state::is_in_raid.load(std::memory_order_relaxed);
    big_map_location->set_disabled(in_raid);
    big_map_loc_note->set_disabled(false);
}

void MapModule::gameworld_update(const Il2CppClass* game_world_class,
    Il2CppObjectInstance game_world_instance,
    Il2CppObjectInstance main_player) {
    TA_ZONE_N("MapModule::gameworld_update");
    if (!configs_scanned_) {
        // EspModule does this too, behind its own flag. It is a directory scan,
        // so the second call is wasted work at worst -- and without it this
        // module draws nothing at all whenever the ESP card is off.
        minimap::scan_configs();
        configs_scanned_ = true;
    }

    const std::string previous = current_location_id_;
    current_location_id_ = eft_api::read_location_id(game_world_class, game_world_instance);
    if (current_location_id_ != previous)
    {
        // EspModule's own reset, and the reason this module needs one too: the
        // player dot must not be drawn at the last raid's coordinates in the
        // frame between the location changing and the first fresh transform.
        player_pos_ = {};
        has_player_pos_ = false;
        has_last_centered_pos_ = false;
    }

    // The player transform. This was the whole reason the big map's dot sat at
    // the world origin for its first increment: gameworld_update took main_player
    // as [[maybe_unused]] and nothing ever assigned player_pos_, so every draw
    // read the default-constructed zero vector -- which is a legal position on
    // Customs, and therefore looked like a position rather than like no data.
    if (main_player.get_instance())
    {
        // Published for the click path, which runs on the render thread. One
        // relaxed store of a pointer the game thread keeps alive for the whole
        // raid; the click validates it before use and the raid boundary clears
        // it (see application_update).
        main_player_.store(main_player.get_instance(), std::memory_order_relaxed);

        Il2CppObject* player_go = unity::component_get_game_object(main_player.get_instance());
        Il2CppObject* player_transform = player_go ? unity::gameobject_get_transform(player_go) : nullptr;
        if (player_transform)
        {
            player_pos_ = unity::transform_get_pos(player_transform);
            has_player_pos_ = true;
        }
    }
}

// -----------------------------------------------------------------------------
// Input
// -----------------------------------------------------------------------------

// How close a click has to be to a marker to belong to it. Scaled with the UI
// because the glyphs are, and shared by the click and the hover so the marker
// whose ring brightens is exactly the marker a click will pick.
static float marker_pick_radius() {
    return 12.f * menu::get_scale_factor();
}

void MapModule::handle_map_input(const ImVec2& origin, const float side,
    const minimap::map_view_transform* view, const unity::vector3& player_pos) {
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    // A legend row is a button, so it is handled before the "hovered" test that
    // deliberately treats the legend as covered terrain. Without this, the click
    // would fall through to the pan/teleport path and do nothing.
    if (ImGui::IsMouseClicked(0)) {
        if (const legend_hit* row = legend_row_at(mouse)) {
            if (row->toggleable)
                toggle_legend_row(row->what);
            press_moved_ = false;
            return;
        }
    }
    // The legend is drawn OVER the map, so a point inside it is not a point on
    // the map: without this, clicking a legend row would teleport to whatever
    // marker happens to sit underneath the panel.
    const bool hovered = !point_in_legend(mouse) &&
                         mouse.x >= origin.x && mouse.x <= origin.x + side &&
                         mouse.y >= origin.y && mouse.y <= origin.y + side;

    // Re-centre on the player when they have walked a radar's width away from
    // wherever the map was last centred. Same rule the radar uses, so panning
    // until you lose yourself behaves identically on both views.
    if (follow_player_ && has_player_pos_ && has_last_centered_pos_)
    {
        constexpr float recentre_range = 75.f;
        const float dx = player_pos.x - last_centered_player_pos_.x;
        const float dz = player_pos.z - last_centered_player_pos_.z;
        if (dx * dx + dz * dz > recentre_range * recentre_range)
            follow_player_ = false;
    }
    if (follow_player_ && has_player_pos_)
    {
        last_centered_player_pos_ = player_pos;
        has_last_centered_pos_ = true;
    }

    if (!hovered)
    {
        // Releasing OFF the map still ends the gesture, and the flag has to be
        // cleared here: a pan that is let go outside the window never reaches
        // the release branch below, so without this the drag bit would stay set
        // and swallow the next click on the map.
        if (!io.MouseDown[0])
            press_moved_ = false;
        dragging_ = false;
        return;
    }

    // Wheel zoom multiplies the SLIDER rather than replacing it, so the slider
    // stays the baseline the user can set once and the wheel is the per-raid
    // adjustment. Clamped to the slider's own ceiling so the two cannot disagree
    // about the maximum.
    if (io.MouseWheel != 0.f)
    {
        const float current = (std::max)(1.f, big_map_zoom->get_value());
        const float next = (std::max)(1.f, (std::min)(8.f, current * (1.f + io.MouseWheel * 0.15f)));
        if (next != current)
            big_map_zoom->set_value(next);
    }

    if (!view || view->map_w <= 1.f || view->map_h <= 1.f)
    {
        dragging_ = false;
        return;
    }

    // The press this release belongs to. ImGui records where the button went down
    // and keeps it until the next press, which is the only reliable answer to
    // "did this click start on the map" -- a drag that began on a menu button and
    // ended over the map must not teleport.
    const ImVec2 press = io.MouseClickedPos[0];
    const bool press_on_map = !point_in_legend(press) &&
                              press.x >= origin.x && press.x <= origin.x + side &&
                              press.y >= origin.y && press.y <= origin.y + side;

    if (io.MouseDown[0])
    {
        if (!dragging_)
        {
            dragging_ = true;
            drag_last_ = mouse;
        }
        else
        {
            const ImVec2 uv_last = minimap::screen_to_map_uv(*view, drag_last_);
            const ImVec2 uv_now = minimap::screen_to_map_uv(*view, mouse);
            drag_last_ = mouse;
            // A drag of any real length means the user is looking at something
            // other than the player, so stop re-centring under them. The
            // threshold stops a stray click from unpinning the map -- and it is
            // measured in PIXELS from the press, because a UV epsilon is a
            // different distance at every zoom level: "did this move" would
            // answer differently at 1x and at 8x.
            constexpr float drag_threshold = 4.f;
            if (fabsf(mouse.x - press.x) > drag_threshold || fabsf(mouse.y - press.y) > drag_threshold)
                press_moved_ = true;
            if (press_moved_)
                follow_player_ = false;
            center_u_ += uv_last.x - uv_now.x;
            center_v_ += uv_last.y - uv_now.y;
        }
    }
    else
    {
        // A press and release that never moved is a CLICK, and a click is the
        // only thing on this map that means "take me there". Tested on the
        // RELEASE rather than the press so that a pan which happens to end on a
        // marker is still just a pan -- the alternative teleports the player at
        // the end of every drag over a building.
        //
        // Keyed off io.MouseReleased rather than "dragging_ was true": a tap that
        // goes down and up inside one frame never sets dragging_, and that is
        // exactly what a fast tap on a marker produces.
        if (io.MouseReleased[0] && !press_moved_ && press_on_map)
            handle_map_click(mouse);
        dragging_ = false;
        press_moved_ = false;
    }
}

void MapModule::handle_map_click(const ImVec2& mouse) {
    if (!big_map_click_teleport->get_value() || !esp_)
        return;

    // Straight from the draw pass, not a re-enumeration of the snapshots: the
    // markers the user can see are exactly the ones the picture said were there,
    // in the same screen coordinates, so the click cannot disagree with the map.
    //
    // The hit test itself lives on EspModule because the ring around a clickable
    // marker and the tooltip beside it ask the same question. It used to be
    // written out here, which meant the ring would have been a second copy of
    // "which marker is under the cursor" -- and the failure that produces is a
    // ring around one marker while the click moves the player to its neighbour.
    const EspModule::big_map_pickable* hit = esp_->big_map_pickable_at(mouse, marker_pick_radius());
    if (!hit)
        return;
    teleport_player_to(hit->pos, hit->zone);
}

bool MapModule::point_in_legend(const ImVec2& point) const {
    if (!has_legend_rect_)
        return false;
    return point.x >= legend_min_.x && point.x <= legend_max_.x && point.y >= legend_min_.y &&
           point.y <= legend_max_.y;
}

// -----------------------------------------------------------------------------
// Legend, rings and hover
// -----------------------------------------------------------------------------

// Fills the static-category flags from the config actually being drawn.
//
// A legend row exists to explain a dot that is ON the map, so a category this
// map does not carry gets no row: an "unrecognised marker" row on a map with no
// white dots in its config would be a legend entry the user can never match to
// anything. Anything unrecognised counts as `other_static`, which is the same
// bucket static_kind() puts it in and the same white the draw path paints it.
static void note_static_categories(big_map_markers::layers& layers,
    const std::shared_ptr<const minimap::map_config>& cfg) {
    if (!cfg)
        return;
    for (const minimap::map_static_marker& marker : cfg->static_markers) {
        switch (big_map_markers::static_kind(marker.category)) {
        case big_map_markers::kind::locked_door:
            layers.has_locked_door = true;
            break;
        case big_map_markers::kind::switch_marker:
            layers.has_switch = true;
            break;
        case big_map_markers::kind::secret:
            layers.has_secret = true;
            break;
        default:
            layers.has_other_static = true;
            break;
        }
    }
}

void MapModule::draw_teleport_rings(ImDrawList* draw_list, const big_map_markers::layers& layers,
    const bool have_hover, const ImVec2& hover_point) const {
    if (!esp_)
        return;

    const float sf = menu::get_scale_factor();
    // The glyphs are 7-10 units wide (esp_text::minimap_marker_settings), so a
    // ring at 9 encloses the widest of them without touching its neighbour on a
    // crowded map.
    const float ring_radius = 9.f * sf;
    const EspModule::big_map_pickable* hover =
        have_hover ? esp_->big_map_pickable_at(hover_point, marker_pick_radius()) : nullptr;

    for (const EspModule::big_map_pickable& pick : esp_->big_map_pickables()) {
        // The SAME predicate the legend row uses, so a row can never promise a
        // ring the map is not drawing (or the other way round).
        if (!big_map_markers::reachable(layers, pick.what))
            continue;

        const bool hot = &pick == hover;
        draw_list->AddCircle(pick.point, hot ? ring_radius + 1.5f * sf : ring_radius,
            hot ? IM_COL32(170, 235, 255, 240) : IM_COL32(120, 200, 240, 130), 16, hot ? 2.f : 1.f);
    }
}

void MapModule::draw_legend(ImDrawList* draw_list, const ImVec2& area_min, const ImVec2& area_max,
    const big_map_markers::layers& layers) {
    // Whatever happens below, this frame has no legend until it has drawn one.
    has_legend_rect_ = false;
    legend_hits_.clear();
    if (!esp_)
        return;

    const std::vector<big_map_markers::row> rows = big_map_markers::legend_rows(layers);
    const float sf = menu::get_scale_factor();
    const float pad = 7.f * sf;
    const float swatch = 9.f * sf;
    const float gap = 6.f * sf;
    const float line_h = ImGui::GetTextLineHeight() + 3.f * sf;

    float text_w = 0.f;
    for (const big_map_markers::row& row : rows)
        text_w = (std::max)(text_w, ImGui::CalcTextSize(i18n::tr(big_map_markers::label_key(row.what)).c_str()).x);

    // The footer exists only while a click would DO something. It reuses the
    // checkbox's own label ("Click to teleport"), so the promise on the map and
    // the switch in the menu say the same words.
    const std::string footer = layers.click_teleport ? i18n::tr("big_map_click_teleport_cb") : std::string();
    const float footer_w = footer.empty() ? 0.f : ImGui::CalcTextSize(footer.c_str()).x;

    const float width = pad * 2.f + swatch + gap + (std::max)(text_w, footer_w);
    const float height =
        pad * 2.f + line_h * static_cast<float>(rows.size()) + (footer.empty() ? 0.f : line_h);

    const float margin = 8.f * sf;
    const ImVec2 p_min{area_max.x - margin - width, area_min.y + margin};
    const ImVec2 p_max{p_min.x + width, p_min.y + height};

    // A legend that does not fit the map area is not drawn at all. Half a legend
    // is worse than none, and one hanging outside the area would publish a rect
    // that swallows clicks on the floor bar and the map below.
    if (p_min.x < area_min.x + margin || p_max.y > area_max.y - margin)
        return;

    draw_list->AddRectFilled(p_min, p_max, IM_COL32(14, 16, 20, 205), 4.f * sf);
    draw_list->AddRect(p_min, p_max, IM_COL32(255, 255, 255, 40), 4.f * sf);

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float text_x = p_min.x + pad + swatch + gap;
    const float text_dy = (line_h - ImGui::GetTextLineHeight()) * 0.5f;
    float y = p_min.y + pad;
    for (const big_map_markers::row& row : rows) {
        const float row_top = y;
        const float row_bottom = y + line_h;
        // Every row except the local player is a layer switch. A disabled row
        // stays drawn -- it is how the layer is turned back on -- but dimmed and
        // without the teleport ring, so it cannot describe a dot that is gone.
        const bool toggleable = row.what != big_map_markers::kind::you;
        const bool hovered_row = toggleable && mouse.x >= p_min.x && mouse.x <= p_max.x &&
                                 mouse.y >= row_top && mouse.y <= row_bottom;
        if (hovered_row)
            draw_list->AddRectFilled({p_min.x + 2.f * sf, row_top}, {p_max.x - 2.f * sf, row_bottom},
                IM_COL32(255, 255, 255, 18), 3.f * sf);

        const ImVec2 centre{p_min.x + pad + swatch * 0.5f, row_top + line_h * 0.5f};
        const ImU32 color = row.enabled ? ImGui::GetColorU32(esp_->big_map_marker_color(row.what))
                                        : IM_COL32(120, 124, 132, 120);
        const ImU32 text_color =
            row.enabled ? ImGui::GetColorU32(ImGuiCol_Text) : IM_COL32(150, 154, 162, 150);
        if (row.what == big_map_markers::kind::place_name) {
            // A place name is text on the map, not a dot: a bar says "a label".
            // A circle here would name a marker that is not drawn.
            draw_list->AddLine({centre.x - swatch * 0.5f, centre.y}, {centre.x + swatch * 0.5f, centre.y},
                color, 2.f * sf);
        } else {
            draw_list->AddCircleFilled(centre, (std::max)(2.f, swatch * 0.32f), color, 10);
            // The mini ring mirrors the one on the map, which is what makes the
            // legend's answer to "what can I click" the same shape as the map's.
            if (row.teleportable)
                draw_list->AddCircle(centre, swatch * 0.55f, IM_COL32(120, 200, 240, 200), 12, 1.f);
        }
        draw_list->AddText({text_x, row_top + text_dy}, text_color,
            i18n::tr(big_map_markers::label_key(row.what)).c_str());

        if (toggleable)
            legend_hits_.push_back({row.what, {p_min.x, row_top}, {p_max.x, row_bottom}, true});
        y = row_bottom;
    }
    if (!footer.empty())
        draw_list->AddText({p_min.x + pad, y + text_dy}, IM_COL32(150, 200, 240, 220), footer.c_str());

    has_legend_rect_ = true;
    legend_min_ = p_min;
    legend_max_ = p_max;
}

const MapModule::legend_hit* MapModule::legend_row_at(const ImVec2& point) const {
    for (const legend_hit& row : legend_hits_) {
        if (point.x >= row.min.x && point.x <= row.max.x && point.y >= row.min.y && point.y <= row.max.y)
            return &row;
    }
    return nullptr;
}

void MapModule::toggle_legend_row(const big_map_markers::kind what) {
    // The card's checkboxes are the storage; the legend is another way to throw
    // the same switch. One value per layer, so the two surfaces cannot disagree.
    CheckboxValue* target = nullptr;
    switch (what) {
    case big_map_markers::kind::entity:
        target = big_map_players;
        break;
    case big_map_markers::kind::quest_visit:
    case big_map_markers::kind::quest_find:
    case big_map_markers::kind::quest_place:
        target = big_map_quest;
        break;
    case big_map_markers::kind::exfil:
        target = big_map_extracts;
        break;
    case big_map_markers::kind::transit:
        target = big_map_transits;
        break;
    case big_map_markers::kind::locked_door:
    case big_map_markers::kind::secret:
    case big_map_markers::kind::other_static:
        target = big_map_static;
        break;
    case big_map_markers::kind::switch_marker:
        target = big_map_switches;
        break;
    case big_map_markers::kind::place_name:
        target = big_map_place_names;
        break;
    case big_map_markers::kind::you:
        return;
    }
    if (target)
        target->set_value(!target->get_value());
}

void MapModule::draw_marker_hover(const bool have_hover, const ImVec2& hover_point) const {
    if (!esp_ || !have_hover)
        return;
    const EspModule::big_map_pickable* hover =
        esp_->big_map_pickable_at(hover_point, marker_pick_radius());
    if (!hover)
        return;

    // The NAME first and the kind second, because the name is what the user is
    // looking for and the kind is what the glyph meant. A quest marker's name is
    // the quest, an extract's is the extract -- the same text the map already
    // draws beside it, which is why the tooltip can be silent about repetition
    // and only show what is legible at the zoom the user is at.
    imgui_addons::push_tooltip_padding();
    ImGui::BeginTooltip();
    if (!hover->name.empty())
        ImGui::TextUnformatted(hover->name.c_str());
    ImGui::TextDisabled("%s", i18n::tr(big_map_markers::label_key(hover->what)).c_str());
    ImGui::EndTooltip();
    imgui_addons::pop_tooltip_padding();
}

bool MapModule::teleport_player_to(const unity::vector3& destination, const teleport_area::area& zone) {
    // A browsed map out of raid has no player to move, and a world position from
    // one raid means nothing in the next. Both refusals happen BEFORE the pointer
    // is touched: a stale Il2CppObject* is the one way this could fault.
    if (!game_state::is_in_raid.load(std::memory_order_relaxed))
    {
        logger::info("big-map: click-to-teleport ignored -- not in a raid. The map "
                     "browses out of raid, but there is no player to move.");
        return false;
    }

    Il2CppObject* player = main_player_.load(std::memory_order_relaxed);
    // is_il2cpp_object_strict, not is_il2cpp_object_likely_valid: the latter only
    // asks whether the pointer LOOKS managed, and this one can outlive the raid
    // that produced it (see application_update). The strict form proves the
    // object, its klass and the klass name are readable before anything
    // dereferences them. It costs a few VirtualQuery calls, which is nothing on a
    // click.
    if (!player || !eft_api::is_il2cpp_object_strict(player))
    {
        logger::warn("big-map: click-to-teleport ignored -- no live player object was captured for this raid.");
        return false;
    }

    Il2CppObject* go = unity::component_get_game_object(player);
    Il2CppObject* transform = go ? unity::gameobject_get_transform(go) : nullptr;
    if (!transform)
    {
        logger::warn("big-map: click-to-teleport ignored -- the player object has no transform.");
        return false;
    }

    // An exfil/transit marker carries the trigger zone's footprint. Land on a
    // random grounded point inside it instead of at the raw origin, which can be
    // outside the playable bounds. Every other marker kind (and any exfil/transit
    // whose zone could not be read) keeps the legacy lift below.
    if (zone.valid)
    {
        unity::vector3 grounded{};
        if (teleport_area::land_in_area(zone, grounded))
        {
            if (std::isfinite(grounded.x) && std::isfinite(grounded.y) && std::isfinite(grounded.z))
            {
                unity::transform_set_pos(transform, grounded);
                logger::info("big-map: teleported into a zone at x=" + std::to_string(grounded.x) +
                    " y=" + std::to_string(grounded.y) + " z=" + std::to_string(grounded.z));
                return true;
            }
            logger::warn("big-map: landed point is non-finite; falling back to the raw destination");
        }
        // No standable point in the zone: fall through to the legacy placement.
    }

    // The same lift TeleportModule applies: a marker sits at a trigger's origin,
    // which is at or a little below the floor, and 0.25 m clears the terrain
    // without a visible drop on arrival.
    unity::vector3 target = destination;
    target.y += 0.25f;
    if (!std::isfinite(target.x) || !std::isfinite(target.y) || !std::isfinite(target.z))
    {
        logger::warn("big-map: refusing non-finite destination");
        return false;
    }
    unity::transform_set_pos(transform, target);

    logger::info("big-map: teleported to a marker at x=" + std::to_string(target.x) + " y=" +
        std::to_string(target.y) + " z=" + std::to_string(target.z));
    return true;
}

// -----------------------------------------------------------------------------
// Floor controls
// -----------------------------------------------------------------------------

void MapModule::draw_floor_controls(const float side, const std::string& map_label) {
    const std::shared_ptr<const minimap::map_config> cfg =
        shown_location_.empty() ? nullptr : minimap::find_config(shown_location_);

    // ImGuiStyleVar is a UNION in 1.92, so the {var, value} brace form that
    // older ImGui accepted does not initialise one. Two scalar pushes instead.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.f, 4.f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.f, 4.f));
    if (ImGui::BeginChild("##big_map_floor_bar", ImVec2(side, 0.f), ImGuiChildFlags_None,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        // "Auto" is the DEFAULT state, so the button only exists once there is an
        // override to drop. Showing it greyed otherwise is how the user tells
        // "this map has no manual floor" apart from "I have not chosen one" --
        // get_minimap_floor_label() underneath it answers both the same way.
        const std::string floor_label =
            minimap::has_floor_override()
                ? minimap::floor_cycle_label(*cfg, minimap::manual_floor_index())
                : i18n::tr("big_map_floor_follow");
        if (!map_label.empty())
            ImGui::Text("%s  |  %s", map_label.c_str(), floor_label.c_str());
        else
            ImGui::Text("%s", floor_label.c_str());

        ImGui::SameLine();
        if (ImGui::Button(i18n::tr("big_map_floor_prev").c_str()))
            minimap::cycle_manual_floor(*cfg, -1);
        ImGui::SameLine();
        if (ImGui::Button(i18n::tr("big_map_floor_next").c_str()))
            minimap::cycle_manual_floor(*cfg, +1);
        ImGui::SameLine();
        if (minimap::has_floor_override())
        {
            if (ImGui::Button(i18n::tr("big_map_floor_follow").c_str()))
                minimap::clear_floor_override();
        }
        else
        {
            ImGui::TextDisabled("%s", i18n::tr("big_map_floor_follow").c_str());
        }
        ImGui::SameLine();
        if (follow_player_)
            ImGui::TextDisabled("%s", i18n::tr("big_map_centre_me").c_str());
        else if (ImGui::Button(i18n::tr("big_map_centre_me").c_str()))
        {
            follow_player_ = true;
            has_last_centered_pos_ = false;
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    // two scalars pushed above, two popped here

    if (!cfg)
        return;

    // Keyboard equivalents, for a user who does not want to reach for the mouse.
    // [ and ] rather than comma/period, which these used to be: comma is now the
    // map's own default toggle, and sharing it would fire a floor change every
    // time the map was closed. Not the arrow keys, because those are ImGui's
    // navigation keys and would move focus instead of changing floors. Gated on
    // the map window being hovered, because these are bare key reads rather than
    // widget ones and would otherwise fire while the user was in the menu. Both
    // brackets reach ImGui through the backend's scancode fallback
    // (imgui_impl_win32.cpp, scancodes 26/27) even though the VK_OEM_4/6 cases are
    // commented out there, and the game's own table binds neither.
    if (!ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
        return;
    if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket, false))
        minimap::cycle_manual_floor(*cfg, -1);
    if (ImGui::IsKeyPressed(ImGuiKey_RightBracket, false))
        minimap::cycle_manual_floor(*cfg, +1);
    if (ImGui::IsKeyPressed(ImGuiKey_Backslash, false))
        minimap::clear_floor_override();
}

// -----------------------------------------------------------------------------
// Overlay
// -----------------------------------------------------------------------------

void MapModule::draw_overlay([[maybe_unused]] ImDrawList* draw_list) {
    TA_ZONE_N("MapModule::draw_overlay");
    // The overlay dispatch runs AFTER the menu window, so an unguarded map would
    // always sit on top of the card that owns its settings. While the menu is up
    // (close fade included) the map gets out of the way.
    if (menu::is_visible()) return;
    if (!big_map->get_value()) return;

    // Escape closes the map the same way it closes the menu. One press, edge
    // triggered; dxhook::WndProc swallows the same keystroke from the game while
    // the map is open, so it does not also raise the pause menu.
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        big_map->set_value(false);
        return;
    }

    // The legend publishes its rect from the DRAW, so it is cleared here rather
    // than inside draw_legend: any of the early returns below can skip the draw,
    // and a rect left over from the last frame would swallow a click on a marker
    // the user can see underneath it.
    has_legend_rect_ = false;

    if (!configs_scanned_)
    {
        // draw_overlay is reachable before the first raid's gameworld_update, so
        // the picker cannot wait for that call to run: the drop-down would be
        // empty until the user had been in a raid once.
        minimap::scan_configs();
        configs_scanned_ = true;
    }
    refresh_location_options();
    sync_shown_location();

    // Out of raid there is no location to resolve, but that is exactly what the
    // picker is for: browsing a map you are not in. With nothing picked and
    // nothing to fall back on, there is no honest map to show.
    const std::string& location = shown_location_;
    if (location.empty()) return;

    if (location != last_requested_location_) {
        minimap::request_active_map(location);
        last_requested_location_ = location;
    }

    const unity::vector3 view_player_pos = player_pos_;
    const bool have_player_pos = has_player_pos_;

    const minimap::map_floor* floor = nullptr;
    minimap::map_bounds bounds{};
    minimap::map_view_transform view{};
    uint32_t map_w = 0;
    uint32_t map_h = 0;
    // get_active_floor re-derives the active layers from the player position, so
    // it is given the real one and the manual override is applied inside it. With
    // no position yet (out of raid, or the frame before the first transform) it
    // is given the origin, which only matters for which overlay is picked by
    // default -- the manual override still wins.
    if (!minimap::get_active_floor(view_player_pos.x, view_player_pos.y, view_player_pos.z, floor) || !floor ||
        !minimap::is_map_ready() || !minimap::get_active_display_bounds(bounds) ||
        !minimap::get_map_size(map_w, map_h))
        return;

    const float world_w = bounds.max_x - bounds.min_x;
    const float world_h = bounds.max_z - bounds.min_z;
    if (world_w <= 0.f || world_h <= 0.f) return;

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    // ~90% of the smaller dimension, as the plan asks (plan 4.3). Centred and
    // sized ONCE: ImGuiCond_Once, so the user's own resize afterwards sticks and
    // is not fought every frame.
    const float side = (std::min)(display.x, display.y) * 0.9f;
    const ImVec2 window_pos{(display.x - side) * 0.5f, (display.y - side) * 0.5f};

    ImGui::SetNextWindowPos(window_pos, ImGuiCond_Once);
    ImGui::SetNextWindowSize(ImVec2(side, side), ImGuiCond_Once);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));

    // NoMove is what makes the map itself pannable by drag: the window cannot be
    // dragged off screen, so a left-drag over the map is unambiguously a pan.
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus;

    if (!ImGui::Begin("##big_map", nullptr, flags)) {
        ImGui::End();
        ImGui::PopStyleVar();
        return;
    }

    ImDrawList* window_draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();

    // Fit the WHOLE map, not a radius around the player. build_map_view takes
    // "metres from centre to the edge", so half the larger world extent is what
    // makes the larger axis exactly fill the window -- and dividing by the zoom
    // is then just a smaller window onto the same map.
    const float zoom = (std::max)(1.f, big_map_zoom->get_value());
    const float fit_range = 0.5f * (std::max)(world_w, world_h) / zoom;

    // Follow the player unless the user has panned away. Recomputed every frame
    // rather than cached, because build_map_view needs the centre BEFORE the view
    // exists and the view is what the pan maths inverts.
    float center_u = center_u_;
    float center_v = center_v_;
    if (follow_player_)
    {
        if (have_player_pos)
        {
            float player_u = 0.5f;
            float player_v = 0.5f;
            if (minimap::world_to_uv(bounds, view_player_pos.x, view_player_pos.z, player_u, player_v))
            {
                center_u = player_u;
                center_v = player_v;
                center_u_ = player_u;
                center_v_ = player_v;
            }
        }
        else
        {
            center_u = 0.5f;
            center_v = 0.5f;
        }
    }

    // The floor bar is a child window, so it shrinks the drawable area below it.
    const float floor_bar_h = 26.f * menu::get_scale_factor();
    const float map_side = (std::min)(size.x, size.y) - floor_bar_h;

    if (minimap::build_map_view(bounds, map_w, map_h, origin.x, origin.y + floor_bar_h, map_side, center_u,
            center_v, fit_range, 0.f, false, view)) {
        window_draw->PushClipRect(origin, {origin.x + size.x, origin.y + size.y}, true);
        minimap::draw_active_map(window_draw, view);

        // The config the legend describes, resolved ONCE here and handed to the
        // one-shot diagnostic below. EspModule's marker pass resolves the same
        // one; both go through find_config(), so a legend row and a drawn dot
        // cannot come from two different maps.
        const std::shared_ptr<const minimap::map_config> cfg = minimap::find_config(location);

        // ONE description of what the map is showing, read by the marker pass,
        // the rings and the legend. Three copies of these switches is how a
        // legend ends up naming a layer the map is not drawing.
        big_map_markers::layers layers;
        // Already combined with "in a raid": out of raid there is no player to
        // move, so no ring and no footer may promise a teleport that
        // teleport_player_to() would refuse.
        layers.click_teleport =
            big_map_click_teleport->get_value() && game_state::is_in_raid.load(std::memory_order_relaxed);
        layers.show_players = big_map_players->get_value();
        layers.show_quest = big_map_quest->get_value();
        layers.show_extracts = big_map_extracts->get_value();
        layers.show_transits = big_map_transits->get_value();
        layers.show_switches = big_map_switches->get_value();
        layers.show_static = big_map_static->get_value();
        // Place names are a config property as well as a switch: on a map whose
        // config carries none, "place names" would be a row for nothing. The
        // switch itself is the legend's Place name row, not the static layer.
        layers.has_place_names = cfg && !cfg->labels.empty();
        layers.show_place_names = big_map_place_names->get_value() && layers.has_place_names;
        note_static_categories(layers, cfg);

        // The player, so an unzoomed map is not just a picture. Direction comes
        // from the camera yaw when it resolves; without it the dot points north,
        // which is honest rather than wrong.
        ImVec2 player_point{};
        if (have_player_pos && minimap::world_to_map_point(bounds, view_player_pos.x, view_player_pos.z, view, player_point)) {
            const ImU32 tint = IM_COL32(255, 255, 255, 235);
            window_draw->AddCircleFilled(player_point, 5.f, tint);
            window_draw->AddCircle(player_point, 5.f, IM_COL32(0, 0, 0, 200), 8, 1.5f);
        }

        const ImVec2 map_min{origin.x, origin.y + floor_bar_h};
        const ImVec2 map_max{origin.x + map_side, origin.y + floor_bar_h + map_side};

        if (esp_)
        {
            EspModule::big_map_marker_context ctx;
            ctx.draw_list = window_draw;
            ctx.bounds = bounds;
            ctx.view = view;
            ctx.clip_min = origin;
            ctx.clip_max = {origin.x + size.x, origin.y + size.y};
            ctx.player_pos = view_player_pos;
            ctx.show_quest = layers.show_quest;
            ctx.show_quest_names = true;
            ctx.show_extracts = layers.show_extracts;
            ctx.show_transits = layers.show_transits;
            ctx.show_switches = layers.show_switches;
            ctx.show_players = layers.show_players;
            ctx.show_player_names = layers.show_players;
            ctx.show_corpse = false;
            ctx.show_static_markers = layers.show_static;
            ctx.show_labels = layers.show_place_names;
            // The switch snapshot is COPIED under its lock, then iterated: this module is
            // the second draw path that never joined draw_overlay's capture block, and the
            // member is replaced by the game thread. See EspModule::switch_snapshot_copy.
            const auto switches = esp_->switch_snapshot_copy();
            layers.has_live_switch = !switches->empty();
            esp_->draw_big_map_markers(ctx, location, *switches);

            // One answer to "which marker is under the cursor", asked once and
            // then drawn two ways: the brighter ring and the tooltip. Suppressed
            // over the legend, which covers the map and is not part of it.
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            const bool mouse_on_map = mouse.x >= map_min.x && mouse.x <= map_max.x &&
                                      mouse.y >= map_min.y && mouse.y <= map_max.y;
            const bool have_hover = mouse_on_map && !point_in_legend(mouse);
            draw_teleport_rings(window_draw, layers, have_hover, mouse);
            draw_legend(window_draw, map_min, map_max, layers);
            draw_marker_hover(have_hover, mouse);

            // ONE-SHOT DIAGNOSTIC, once per map rather than once per frame.
            //
            // It exists because "the big map shows no static markers" has two
            // answers that look identical on screen: the CONFIG it resolved has
            // none, or the DRAW path culled them. The two numbers below tell
            // them apart -- available=N drawn=N -- and without them the only
            // way to find out was to go and look.
            //
            // It is deliberately NOT a per-frame trace: DEBUG being off does
            // not stop the CALLER from building the argument, and a string
            // built every frame for a line nobody reads is a per-frame cost.
            if (location != logged_location_)
            {
                logged_location_ = location;
                // Store size AND drawn count for the three layers the user can
                // turn off independently. "transits=2 drawn=0" is a draw-path
                // fault; "transits=0" is an empty snapshot, and no amount of
                // looking at the map tells those apart.
                const EspModule::big_map_store_counts stores = esp_->big_map_stores();
                logger::debug("big-map: loc='{}' config='{}' markers={} labels={} drawn={}"
                              " drawn_labels={} exfils={}/{} transits={}/{} players={}/{}",
                    location, (cfg ? cfg->id : std::string("<none>")),
                    (cfg ? cfg->static_markers.size() : 0),
                    (cfg ? cfg->labels.size() : 0),
                    esp_->big_map_static_drawn(), esp_->big_map_labels_drawn(),
                    stores.exfils, esp_->big_map_extracts_drawn(),
                    stores.transits, esp_->big_map_transits_drawn(),
                    stores.players, esp_->big_map_players_drawn());
            }
        }
        window_draw->PopClipRect();

        handle_map_input(map_min, map_side, &view, view_player_pos);
    } else {
        window_draw->AddRectFilled(origin, {origin.x + size.x, origin.y + size.y},
            IM_COL32(16, 18, 22, 190));
    }

    const std::string label = minimap::get_minimap_floor_label();
    draw_floor_controls(map_side, label);

    ImGui::End();
    ImGui::PopStyleVar();
}
