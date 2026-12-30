#pragma once

// The `[CLEANUP-PENDING:OPTICS]` freeze that used to open this file is GONE:
// the optics rework landed and the user lifted the freeze on 2026-10-13
// (AGENTS.md, "Do not touch"). A dead-code pass had found `any_enabled` below
// with no callers; it was deferred while optics was in flight and **DELETED
// 2026-10-13** once the freeze lifted. `visual_effects_enabled` below is the
// live predicate.
// Deferred ESP items were listed in docs/CLEANUP_AUDIT.md section 2.3.

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <imgui.h>

#include "../gui/menu/imgui_addons.h"
#include "../gui/menu/menu.h"

class ConfigModule;

namespace esp_text {
    struct settings
    {
        bool outline = false;
        bool background = false;
        // A halo UNDER the text: the same glyphs one pixel out on all eight
        // sides, in translucent black, drawn before the text itself.
        //
        // It is the third readability effect and it is independent of the
        // other two. A shadow and an outline are not the same thing: the
        // outline is a hard near-opaque black line and the shadow is a soft
        // halo, and on small text that difference is visible -- the hard
        // outline makes the glyphs look slightly chunky.
        bool shadow = false;
        bool clustering = false;
        bool depth_sort = false;
    };

    // Draw order when depth-sorting / batching: world first, combat always on top of world text.
    enum class draw_layer : int {
        world = 0, // loot, extracts, containers, quests, etc.
        combat = 1 // players / NPC name labels
    };

    inline ConfigModule* config_module = nullptr;

    settings current_settings();
    bool minimap_marker_outline_enabled();
    float esp_font_size();
    float quest_esp_font_size();
    float minimap_icon_size();
    float minimap_label_font_size();

    struct minimap_marker_settings
    {
        std::string player;
        std::string entity;
        std::string quest;
        std::string exfil;
        std::string transit;
        std::string switch_;
        std::string height_up;
        std::string height_down;

        float size_player = 10.f;
        float size_entity = 7.f;
        float size_quest = 10.f;
        float size_exfil = 10.f;
        float size_transit = 10.f;
        float size_switch = 10.f;
        float size_height_up = 7.f;
        float size_height_down = 7.f;
    };

    const minimap_marker_settings& minimap_markers();
    void begin_frame();
    void queue_centered(const ImVec2& pos, const ImVec4& col, const std::string& text, float distance,
        float font_size, draw_layer layer = draw_layer::world);
    void queue_topleft(const ImVec2& top_left, const ImVec4& col, const std::string& text, float distance,
        float font_size, draw_layer layer = draw_layer::world);
    // Flush one layer (distance-sorted within the layer). Combat should be flushed after world.
    void flush_pending_layer(ImDrawList* draw_list, ImFont* font, draw_layer layer);
    // Flush all remaining pending draws (world then combat; far → near within each layer).
    void flush_pending(ImDrawList* draw_list, ImFont* font);

    inline bool visual_effects_enabled(const settings& s) {
        // The shadow counts. It is drawn by draw_text_at like the other two,
        // and the three fast paths below (draw_simple, draw_simple_two_line,
        // draw_simple_topleft) all skip draw_text_at entirely when this
        // returns false -- so a shadow-only configuration would have been
        // silently dropped without it.
        return s.outline || s.background || s.shadow;
    }

    struct label
    {
        ImVec2 pos{};
        ImVec4 color{};
        std::string text;
        float distance = 0.f;
        int price = 0;
    };

    inline ImVec2 text_size(ImFont* font, const float font_size, const std::string& text) {
        if (font)
            return font->CalcTextSizeA(font_size, FLT_MAX, 0.f, text.c_str());
        return ImGui::CalcTextSize(text.c_str());
    }

    inline ImVec4 outline_color() {
        return {0.f, 0.f, 0.f, 0.92f};
    }

    inline ImVec4 background_color() {
        return {0.f, 0.f, 0.f, 0.55f};
    }

    // The shadow's colour. Softer than the outline on purpose: an outline is
    // a hard ring the eye reads as "the edge of the glyph", and a shadow is
    // a halo the eye reads as "the text is above something".
    inline ImVec4 shadow_color() {
        return {0.f, 0.f, 0.f, 0.45f};
    }

    // ALL EIGHT SIDES, at one pixel.
    //
    // This started as a single copy one pixel down and right -- a classic
    // directional DROP shadow -- and that was wrong. A drop shadow leaves the
    // top-left edge of the text bare against a bright background, which is
    // exactly the edge a readability option is supposed to protect. On all
    // sides it is a halo, and a halo is what a text shadow is for.
    //
    // It is the same ring the outline draws, and the difference is how HARD
    // the edge is: the outline is 0.92 alpha (a crisp black line, and at
    // small font sizes it makes the text look slightly chunky), the shadow is
    // 0.45 (a soft halo that hugs the glyphs). Turn one on or the other --
    // with both on, the outline is drawn second and is nearly opaque, so it
    // covers the shadow exactly and the shadow adds nothing.
    inline constexpr ImVec2 shadow_offsets[] = {
        {-1.f, -1.f}, {0.f, -1.f}, {1.f, -1.f},
        {-1.f, 0.f}, {1.f, 0.f},
        {-1.f, 1.f}, {0.f, 1.f}, {1.f, 1.f}};

    inline void draw_shadowed(ImDrawList* draw_list, ImFont* font, const float font_size,
        const ImVec2& top_left, const char* text) {
        const ImU32 shadow_col = ImGui::GetColorU32(shadow_color());
        for (const ImVec2& off : shadow_offsets)
        {
            const ImVec2 p = {top_left.x + off.x, top_left.y + off.y};
            if (font)
                draw_list->AddText(font, font_size, p, shadow_col, text);
            else
                draw_list->AddText(p, shadow_col, text);
        }
    }

    inline void draw_outlined(ImDrawList* draw_list, ImFont* font, const float font_size,
        const ImVec2& top_left, const ImVec4& col, const char* text) {
        static constexpr ImVec2 offsets[] = {
            {-1.f, -1.f}, {0.f, -1.f}, {1.f, -1.f},
            {-1.f, 0.f}, {1.f, 0.f},
            {-1.f, 1.f}, {0.f, 1.f}, {1.f, 1.f}};

        const ImU32 outline_col = ImGui::GetColorU32(outline_color());
        const ImU32 main_col = ImGui::GetColorU32(col);

        for (const ImVec2& off : offsets)
        {
            const ImVec2 p = {top_left.x + off.x, top_left.y + off.y};
            if (font)
                draw_list->AddText(font, font_size, p, outline_col, text);
            else
                draw_list->AddText(p, outline_col, text);
        }

        if (font)
            draw_list->AddText(font, font_size, top_left, main_col, text);
        else
            draw_list->AddText(top_left, main_col, text);
    }

    // Shared body of draw_centered() and draw_topleft(). The two differed only
    // in their padding, corner radius, and how top_left was derived, so a fix
    // to the background rect or the outline/fallback text choice applied to one
    // and not the other. `pad` and `radius` are the only per-caller knobs.
    inline void draw_text_at(ImDrawList* draw_list, ImFont* font, const float font_size,
        const ImVec2& top_left, const ImVec4& col, const std::string& text,
        const settings& s, const float pad_x, const float pad_y, const float radius) {
        const ImVec2 size = text_size(font, font_size, text);

        if (s.background)
        {
            draw_list->AddRectFilled(
                {top_left.x - pad_x, top_left.y - pad_y},
                {top_left.x + size.x + pad_x, top_left.y + size.y + pad_y},
                ImGui::GetColorU32(background_color()), radius);
        }

        // The shadow goes UNDER the text, so it is drawn before it -- and
        // after the background, so it is not hidden by the box it sits in.
        if (s.shadow)
            draw_shadowed(draw_list, font, font_size, top_left, text.c_str());

        if (s.outline)
            draw_outlined(draw_list, font, font_size, top_left, col, text.c_str());
        else if (font)
            draw_list->AddText(font, font_size, top_left, ImGui::GetColorU32(col), text.c_str());
        else
            draw_list->AddText(top_left, ImGui::GetColorU32(col), text.c_str());
    }

    inline void draw_centered(ImDrawList* draw_list, ImFont* font, const float font_size,
        ImVec2 center, const ImVec4& col, const std::string& text,
        const settings& s) {
        const ImVec2 size = text_size(font, font_size, text);
        draw_text_at(draw_list, font, font_size,
            {center.x - size.x * 0.5f, center.y - size.y * 0.5f}, col, text, s,
            4.f * menu::get_scale_factor(), 2.f * menu::get_scale_factor(), 4.f);
    }

    inline void apply_clustering(std::vector<label>& labels, ImFont* font, const float font_size) {
        if (labels.size() < 2) return;

        const float radius = 28.f * menu::get_scale_factor();
        std::vector<int> group_id(labels.size(), -1);
        int next_group = 0;

        for (size_t i = 0; i < labels.size(); ++i)
        {
            if (group_id[i] != -1) continue;
            group_id[i] = next_group;
            for (size_t j = i + 1; j < labels.size(); ++j)
            {
                const float dx = labels[i].pos.x - labels[j].pos.x;
                const float dy = labels[i].pos.y - labels[j].pos.y;
                if (dx * dx + dy * dy <= radius * radius)
                    group_id[j] = next_group;
            }
            ++next_group;
        }

        std::vector<label> merged;
        merged.reserve(labels.size());

        for (int g = 0; g < next_group; ++g)
        {
            std::vector<const label*> group;
            for (size_t i = 0; i < labels.size(); ++i)
            {
                if (group_id[i] == g)
                    group.push_back(&labels[i]);
            }

            if (group.size() <= 1)
            {
                merged.push_back(*group.front());
                continue;
            }

            label combined = *group.front();
            float cx = 0.f;
            float cy = 0.f;
            int best_price = combined.price;
            const label* best = group.front();

            for (const label* entry : group)
            {
                cx += entry->pos.x;
                cy += entry->pos.y;
                if (entry->price > best_price)
                {
                    best_price = entry->price;
                    best = entry;
                }
            }

            cx /= static_cast<float>(group.size());
            cy /= static_cast<float>(group.size());
            combined.pos = {cx, cy};
            combined.color = best->color;
            combined.price = best_price;
            combined.distance = best->distance;

            char buf[128];
            if (group.size() > 1)
                snprintf(buf, sizeof(buf), "%s (+%zu)", best->text.c_str(), group.size() - 1);
            else
                snprintf(buf, sizeof(buf), "%s", best->text.c_str());
            combined.text = buf;

            merged.push_back(std::move(combined));
        }

        labels = std::move(merged);
    }

    inline void draw_labels(ImDrawList* draw_list, ImFont* font, const float font_size,
        std::vector<label>& labels, const settings& s,
        const draw_layer layer = draw_layer::world) {
        if (labels.empty()) return;

        if (s.clustering)
            apply_clustering(labels, font, font_size);

        if (s.depth_sort)
        {
            for (const auto& entry : labels)
                queue_centered(entry.pos, entry.color, entry.text, entry.distance, font_size, layer);
            return;
        }

        for (const auto& entry : labels)
            draw_centered(draw_list, font, font_size, entry.pos, entry.color, entry.text, s);
    }

    inline void draw_topleft(ImDrawList* draw_list, ImFont* font, const float font_size,
        const ImVec2& top_left, const ImVec4& col, const std::string& text,
        const settings& s) {
        draw_text_at(draw_list, font, font_size, top_left, col, text, s,
            3.f * menu::get_scale_factor(), 1.f * menu::get_scale_factor(), 3.f);
    }

    inline void draw_simple(ImDrawList* draw_list, ImFont* font, const float font_size,
        const ImVec2& pos, const ImVec4& col, const std::string& text,
        const float distance = 0.f, const draw_layer layer = draw_layer::world) {
        const settings s = current_settings();
        if (s.depth_sort)
        {
            queue_centered(pos, col, text, distance, font_size, layer);
            return;
        }

        const ImVec2 size = text_size(font, font_size, text);
        const ImVec2 top_left = {pos.x - size.x * 0.5f, pos.y - size.y * 0.5f};

        if (visual_effects_enabled(s))
            draw_topleft(draw_list, font, font_size, top_left, col, text, s);
        else if (font)
            draw_list->AddText(font, font_size, top_left, ImGui::GetColorU32(col), text.c_str());
        else
            draw_list->AddText(top_left, ImGui::GetColorU32(col), text.c_str());
    }

    // Two lines, centred as ONE block on `pos`, and queued as one entry when depth-sorting.
    //
    // Two draw_simple calls with a y-offset render, but they are not this: draw_simple centres a
    // single line, so the pair lands half a line low, and under depth_sort it becomes two
    // independently-sorted queue entries that can interleave with other labels at the same
    // distance. Both are wrong only for multi-line labels, which is why no existing caller
    // noticed.
    //
    // `line1` is always drawn. `line2` is drawn only when non-empty, so a caller does not have to
    // branch to avoid a stray empty second line.
    inline void draw_simple_two_line(ImDrawList* draw_list, ImFont* font, const float font_size,
        const ImVec2& pos, const ImVec4& col, const std::string& line1, const std::string& line2,
        const float distance = 0.f, const draw_layer layer = draw_layer::world) {
        const settings s = current_settings();

        // Line pitch from the FONT when there is one, so the two lines match the text they sit
        // under. The fallback matches the previous hand-rolled call site's 1.15 factor, which is
        // ImGui's default line height rounded -- kept so the label does not move when font is
        // null (the depth-sorted path re-queues and draws later, where font may be absent).
        // Line pitch from the size the caller passed, which is also the scale text_size()
        // hands ImFont::CalcTextSizeA (see text_size above) -- this imgui keeps no readable
        // size on ImFont, so there is nothing else to derive it from. 1.15 is ImGui default
        // line spacing, and is what the hand-rolled two-draw version this replaced used,
        // so the label does not move now that it is centred properly.
        const float line_h = static_cast<float>(font_size) * 1.15f;

        const bool two = !line2.empty();

        // Centre the BLOCK, not the first line: the anchor goes to the middle of one or two lines.
        const ImVec2 anchor = {pos.x, pos.y - (two ? line_h * 0.5f : 0.f)};

        if (s.depth_sort)
        {
            // One queue entry per line, but offset HERE rather than by the caller, so the pair
            // shares a distance and sorts as a unit in practice. queue_centered re-centres on the
            // position it is given, which is what anchor already accounts for.
            queue_centered(anchor, col, line1, distance, font_size, layer);
            if (two)
                queue_centered({anchor.x, anchor.y + line_h}, col, line2, distance, font_size, layer);
            return;
        }

        const ImVec2 size1 = text_size(font, font_size, line1);
        const ImVec2 top1 = {anchor.x - size1.x * 0.5f, anchor.y - size1.y * 0.5f};
        if (visual_effects_enabled(s))
            draw_topleft(draw_list, font, font_size, top1, col, line1, s);
        else if (font)
            draw_list->AddText(font, font_size, top1, ImGui::GetColorU32(col), line1.c_str());
        else
            draw_list->AddText(top1, ImGui::GetColorU32(col), line1.c_str());

        if (!two) return;

        const ImVec2 size2 = text_size(font, font_size, line2);
        const ImVec2 top2 = {anchor.x - size2.x * 0.5f, anchor.y + line_h - size2.y * 0.5f};
        if (visual_effects_enabled(s))
            draw_topleft(draw_list, font, font_size, top2, col, line2, s);
        else if (font)
            draw_list->AddText(font, font_size, top2, ImGui::GetColorU32(col), line2.c_str());
        else
            draw_list->AddText(top2, ImGui::GetColorU32(col), line2.c_str());
    }

    inline void draw_simple_topleft(ImDrawList* draw_list, ImFont* font, const float font_size,
        const ImVec2& top_left, const ImVec4& col, const std::string& text,
        const float distance = 0.f, const draw_layer layer = draw_layer::world) {
        const settings s = current_settings();
        if (s.depth_sort)
        {
            queue_topleft(top_left, col, text, distance, font_size, layer);
            return;
        }

        if (visual_effects_enabled(s))
            draw_topleft(draw_list, font, font_size, top_left, col, text, s);
        else if (font)
            draw_list->AddText(font, font_size, top_left, ImGui::GetColorU32(col), text.c_str());
        else
            draw_list->AddText(top_left, ImGui::GetColorU32(col), text.c_str());
    }
} // namespace esp_text