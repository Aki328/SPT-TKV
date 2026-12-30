#pragma once

#include <string>
#include <vector>

// WHAT A MARKER ON THE BIG MAP MEANS, AND WHICH ONES A CLICK CAN REACH.
//
// The map draws twelve kinds of thing -- you, other players and bots, three
// colours of quest objective, extracts, transits, four categories of static
// marker, place names -- and until this header existed nothing on screen said
// which was which. The glyphs were decodable only by someone who had already
// used the radar, and nothing at all said that a marker could be clicked.
//
// WHY THE ANSWER LIVES HERE rather than in the two places that ask it: the
// legend the map draws and the ring it draws around a clickable marker are the
// same answer to "can I click this", and two lists that agree until one of them
// is edited is exactly the defect this file exists to make impossible.
// tools/harness/test_big_map_markers.cpp compiles THIS header with no ImGui, no
// Win32 and no game, which is why it is a header and not part of MapModule.cpp.
namespace big_map_markers {
    enum class kind {
        you,
        entity,
        quest_visit,
        quest_find,
        quest_place,
        exfil,
        transit,
        locked_door,
        switch_marker,
        secret,
        other_static,
        place_name,
    };

    // The kind a static marker's `category` names.
    //
    // Unrecognised categories are `other_static`, NOT dropped: the draw path
    // paints them white rather than hiding them, so the legend has to be able to
    // say what a white dot is. `switch` is spelled `switch_marker` because the
    // first spelling is a C++ keyword.
    inline kind static_kind(const std::string &category) {
        if (category == "LockedDoor")
            return kind::locked_door;
        if (category == "Switch")
            return kind::switch_marker;
        if (category == "Secret")
            return kind::secret;
        return kind::other_static;
    }

    // Whether a click on `what` moves the player at all.
    //
    // Players and corpses are absent from the pickable list on purpose (moving
    // onto another player is not what "teleport to the marker" means, and a
    // corpse is loot, not a destination), and so is the local player; a place
    // name is a piece of a map, not a point. This is the ONE place that decides
    // it, so the legend cannot promise a ring the click path does not honour.
    //
    // The user's switch is NOT part of this predicate: `legend_rows` combines
    // the two, and the click path has already read the switch by the time it
    // asks. Keeping them separate is what lets the harness check the kind table
    // exhaustively without also modelling the checkbox.
    constexpr bool is_teleportable(const kind what) noexcept {
        switch (what)
        {
        case kind::quest_visit:
        case kind::quest_find:
        case kind::quest_place:
        case kind::exfil:
        case kind::transit:
        case kind::locked_door:
        case kind::switch_marker:
        case kind::secret:
        case kind::other_static:
            return true;
        case kind::you:
        case kind::entity:
        case kind::place_name:
            return false;
        }
        return false;
    }

    // What the map is currently drawing. Filled from the same layer switches the
    // marker pass reads, so a legend row cannot outlive its layer.
    struct layers
    {
        // Already combined with "in a raid": out of raid there is no player to
        // move, so no marker promises a teleport.
        bool click_teleport = true;
        bool show_players = true;
        bool show_quest = true;
        // TWO switches, not one. An extract ends the raid HERE; a transit
        // moves it to another map. They were one value until 2026-11-09,
        // which made the legend's two rows the same button twice and made
        // "show me the transits but not the exits" impossible.
        bool show_extracts = true;
        bool show_transits = true;
        bool show_switches = true;
        bool show_static = true;
        bool show_place_names = true;
        // What THIS map carries at all. A category the map cannot produce gets
        // no row; one it can gets a row even while its layer is off, because
        // the legend rows ARE the layer switches.
        bool has_locked_door = false;
        bool has_switch = false;
        bool has_live_switch = false;
        bool has_secret = false;
        bool has_other_static = false;
        bool has_place_names = false;
    };

    // Whether the map should draw `what` as clickable RIGHT NOW: the kind table
    // above AND the user's switch (already combined with "in a raid"). The ring
    // around a marker and the legend row both ask this one question, so the two
    // cannot promise different things about the same marker.
    constexpr bool reachable(const layers &in, const kind what) noexcept {
        return in.click_teleport && is_teleportable(what);
    }

    struct row
    {
        kind what = kind::you;
        bool teleportable = false;
        // A disabled row is still drawn: it is the button that turns the layer
        // back on. `teleportable` is false while disabled, so the row cannot
        // promise a ring around a marker that is not on the map.
        bool enabled = true;
    };

    // The legend, in reading order. The local player is unconditional because
    // the dot is drawn regardless of every layer switch. Every other row is
    // present while the map can carry that kind, and DISABLED rows keep their
    // place: the legend is the control surface, so a row that vanished when
    // switched off could never be switched back on.
    inline std::vector<row> legend_rows(const layers &in) {
        std::vector<row> rows;
        rows.reserve(12);
        const auto add = [&](const kind what, const bool enabled = true) {
            rows.push_back({what, enabled && reachable(in, what), enabled});
        };

        add(kind::you);
        add(kind::entity, in.show_players);
        add(kind::quest_visit, in.show_quest);
        add(kind::quest_find, in.show_quest);
        add(kind::quest_place, in.show_quest);
        add(kind::exfil, in.show_extracts);
        add(kind::transit, in.show_transits);
        if (in.has_locked_door)
            add(kind::locked_door, in.show_static);
        if (in.has_switch || in.has_live_switch)
            add(kind::switch_marker, in.show_switches);
        if (in.has_secret)
            add(kind::secret, in.show_static);
        if (in.has_other_static)
            add(kind::other_static, in.show_static);
        if (in.has_place_names)
            add(kind::place_name, in.show_place_names);
        return rows;
    }

    // The i18n key that names `what`. Every kind has one; the harness asserts
    // none is empty and none is repeated, so a new kind cannot reach the screen
    // as an untranslated row.
    inline const char *label_key(const kind what) noexcept {
        switch (what)
        {
        case kind::you:
            return "big_map_legend_you";
        case kind::entity:
            return "big_map_legend_entity";
        case kind::quest_visit:
            return "big_map_legend_quest_visit";
        case kind::quest_find:
            return "big_map_legend_quest_find";
        case kind::quest_place:
            return "big_map_legend_quest_place";
        case kind::exfil:
            return "big_map_legend_exfil";
        case kind::transit:
            return "big_map_legend_transit";
        case kind::locked_door:
            return "big_map_legend_locked_door";
        case kind::switch_marker:
            return "big_map_legend_switch";
        case kind::secret:
            return "big_map_legend_secret";
        case kind::other_static:
            return "big_map_legend_marker";
        case kind::place_name:
            return "big_map_legend_place";
        }
        return "big_map_legend_marker";
    }
} // namespace big_map_markers
