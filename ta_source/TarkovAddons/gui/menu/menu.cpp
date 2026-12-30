#include "common.h"
#include "menu.h"
#include "accessibility.h"

#include <algorithm>
#include <cstddef>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>
#include <windows.h>

#include "resources.h"
#include "../dxhook/dxhook.h"
#include "card_fold_state.h"
#include "changed_marker_layout.h"
#include "overlay_cursor.h"
#include "column_layout.h"
#include "imgui_addons.h"
#include "navigation_layout.h"
#include "quick_search.h"
#include "../../config/CheckboxValue.h"
#include "../../module/ModuleManager.h"
#include "../../module/hotkeys.h"
#include "../../util/globals.h"
#include "../../util/i18n.h"
#include "../../../shared/module_paths.h"
#include "../../external/imgui/imgui_internal.h"
#include "../../util/pe_resource.h"
#include "../../util/utils.h"
#include "../../external/stb/stb_image.h"

namespace menu {
    namespace {
        bool draw_imgui = false;
        float widthh;
        float heightt;
        float scale_factor;
        float font_size;
        float large_font_size;
        float hud_font_size;
        // The three UI faces and the HUD face. The names say which is which:
        // "poppins" belonged to the era when the menu loaded Poppins from a
        // generated array, and `ui_regular` is Inter today.
        ImFont* ui_regular;
        ImFont* ui_bold;
        ImFont* mono_face;
        ImFont* icons;
        ImFont* hud_font_face;
        ImFont* hud_mono_face;
        ImTextureID g_brand_icon_texture = ImTextureID_Invalid;
        ID3D12Resource* g_brand_icon_resource = nullptr;
        bool g_brand_icon_attempted = false;

        void ensure_brand_icon_texture() {
            if (g_brand_icon_attempted) return;
            if (!dxhook::is_ready()) return;
            g_brand_icon_attempted = true;
            DWORD size = 0;
            const std::byte* bytes = pe_resource::rcdata(
                nullptr, &ensure_brand_icon_texture, 1403, size);
            if (!bytes || !size) return;
            int width = 0, height = 0, channels = 0;
            unsigned char* pixels = stbi_load_from_memory(
                reinterpret_cast<const unsigned char*>(bytes), static_cast<int>(size),
                &width, &height, &channels, 4);
            if (!pixels) return;
            ImTextureID texture = ImTextureID_Invalid;
            ID3D12Resource* resource = nullptr;
            if (dxhook::create_texture_rgba(pixels, static_cast<uint32_t>(width),
                    static_cast<uint32_t>(height), texture, &resource)) {
                g_brand_icon_texture = texture;
                g_brand_icon_resource = resource;
            }
            stbi_image_free(pixels);
        }

        enum class MenuGroup : uint8_t { Battle, Visuals, Growth, Items, Settings };
        MenuGroup selected_group = MenuGroup::Battle;
        constexpr MenuGroup kMenuGroups[] = {
            MenuGroup::Battle, MenuGroup::Visuals, MenuGroup::Growth,
            MenuGroup::Items, MenuGroup::Settings
        };

        MenuGroup menu_group_for_module(const Module* m) {
            const std::string& n = m->name;
            if (n == "ESP" || n == "Chams" || n == "Minimap" || n == "Big Map" ||
                n == "Map Editor" || n == "Ammo HUD" || n == "Appearance" ||
                n == "Game Background" || n == "Watermark")
                return MenuGroup::Visuals;
            if (n == "Experience Editor" || n == "Hideout" || n == "Hideout Gym" ||
                n == "Hideout Improvements" || n == "Seasonal Perks" ||
                n == "Trader Editor" || n == "Quest Completer")
                return MenuGroup::Growth;
            if (n == "Item Spawner" || n == "Item Editor" || n == "Weapon Builder" ||
                n == "Item Spawner (Weapon Builder)")
                return MenuGroup::Items;
            if (n == "Configs" || n == "Favorites" || n == "Testing" ||
                n == "SPT Bugfixes")
                return MenuGroup::Settings;
            if (n == "Raid Dashboard" || n == "Anti-AFK" || n == "Aimbot" ||
                n == "Player" || n == "Player Actions" || n == "Weapon" ||
                n == "Door Unlocker" || n == "World" || n == "AI Limit" ||
                n == "Bot Behavior" || n == "Bot Controls" || n == "Map Selector" ||
                n == "Loot Teleporter" || n == "Locked Doors" || n == "Weather" ||
                n == "Icebreaker Scenario" || n == "Cutscene Theater")
                return MenuGroup::Battle;
            // Future modules keep a sensible home based on their legacy category.
            switch (m->category) {
            case Visuals: case MapStuff: case MapEditor: return MenuGroup::Visuals;
            case ProfileEditor: case QuestCompleter: return MenuGroup::Growth;
            case ItemSpawnerEditor: case WeaponBuilder: return MenuGroup::Items;
            case Config: case Misc: case Credits: return MenuGroup::Settings;
            default: return MenuGroup::Battle;
            }
        }

        const char* group_label_key(MenuGroup g) {
            switch (g) {
            case MenuGroup::Battle: return "nav_group_battle";
            case MenuGroup::Visuals: return "nav_group_visuals";
            case MenuGroup::Growth: return "nav_group_growth";
            case MenuGroup::Items: return "nav_group_items";
            default: return "nav_group_settings";
            }
        }

        std::string group_label(MenuGroup g) {
            return i18n::tr(group_label_key(g));
        }

        ModuleCategory group_representative(MenuGroup g) {
            switch (g) {
            case MenuGroup::Battle: return RaidDashboard;
            case MenuGroup::Visuals: return Visuals;
            case MenuGroup::Growth: return ProfileEditor;
            case MenuGroup::Items: return ItemSpawnerEditor;
            default: return Config;
            }
        }

        MenuGroup group_from_representative(ModuleCategory c) {
            switch (c) {
            case Visuals: case MapStuff: case MapEditor: return MenuGroup::Visuals;
            case ProfileEditor: case QuestCompleter: return MenuGroup::Growth;
            case ItemSpawnerEditor: case WeaponBuilder: return MenuGroup::Items;
            case Config: case Misc: case Credits: return MenuGroup::Settings;
            default: return MenuGroup::Battle;
            }
        }

        void select_group(MenuGroup g) {
            selected_group = g;
        }

        // ------------------------------------------------------------------
        // QUICK JUMP (Ctrl+K).
        //
        // The menu has 31 cards across ten tabs, and a card is only reachable
        // by knowing which of the ten it is on. This is the other way in:
        // one box that finds any card, any value label and any hotkey, and
        // jumps to it. The ranking is in quick_search.h -- its own header so
        // tools/harness can compile the real one, same reason as
        // card_fold_state.h and column_layout.h.
        //
        // State is file-static rather than per-window because the palette is
        // one window for the process, and it is only ever touched from
        // draw() on the render thread.
        // ------------------------------------------------------------------
        // Open/close fade progress. File scope rather than a function-static in
        // draw() because is_visible() has to answer the same question the draw
        // block asks; two copies would drift.
        float menu_anim = 0.f;
        bool qs_open = false;
        std::string qs_query;
        std::vector<quick_search::entry> qs_index;
        std::string qs_index_locale;
        int qs_selected = 0;
        std::size_t qs_query_size_when_ranked = 1;
        bool qs_focus_pending = false;

        void qs_rebuild_index();

        // Opens the palette from either Ctrl+K or the button in the sidebar.
        // Keeping the setup in one place means both entry points clear a stale
        // query, focus the input and rebuild translated labels the same way.
        void open_quick_search() {
            qs_open = true;
            qs_query.clear();
            qs_selected = 0;
            qs_query_size_when_ranked = 0;
            qs_focus_pending = true;
            qs_rebuild_index();
        }

        // The main window's rect, captured while it is open so the palette
        // can centre on it. Read after ImGui::End(), when GetWindowPos would
        // otherwise answer for the fallback window instead.
        ImVec2 qs_anchor_pos = ImVec2(0.f, 0.f);
        ImVec2 qs_anchor_size = ImVec2(950.f, 700.f);

        // Where a jump lands: the card to scroll to, and a decaying glow so
        // the arrival is visible instead of inferred. nav_target_card is a
        // copy, not a pointer -- module names outlive frames, but a copy
        // removes the question.
        std::string nav_target_card;
        bool nav_target_pending = false;
        float nav_target_glow = 0.f;

        // The rail's label for a tab, as text. Mirrors the navs table in
        // draw() and is used only for the palette's result path.
        std::string nav_label_for_category(const ModuleCategory cat) {
            switch (cat)
            {
            case RaidDashboard: return i18n::tr("nav_raid_dashboard");
            case Exploit: return i18n::tr("nav_exploit");
            case Visuals: return i18n::tr("nav_visuals");
            case MapStuff: return i18n::tr("nav_map_stuff");
            case Teleport: return i18n::tr("nav_teleport");
            case ItemSpawnerEditor: return i18n::tr("nav_gear_editor");
            case BotSpawner: return i18n::tr("nav_bot_spawner");
            case ProfileEditor: return i18n::tr("nav_profile_editor");
            case WeaponBuilder: return i18n::tr("nav_weapon_editor");
            default: return {};
            }
        }

        // True for a tab the rail can actually show. This is a mirror of the
        // navs[] conditions in draw(), and it has to be one: jumping to a tab
        // with no rail row lands the user on a tab whose selected state
        // nothing displays. MapEditor, Config and Misc have no row (their
        // modules are hidden_in_category_menu; see MapEditorModule.cpp for
        // the one that moved).
        //
        // Visuals HAD no row, because its only module (AmmoHudModule) had a
        // hidden card and the tab therefore rendered nothing at all. It has a
        // row now, because the tab has cards: the Appearance card and the
        // Ammo HUD card.
        bool category_is_navigable(const ModuleCategory cat, const ModuleManager* mm) {
            switch (cat)
            {
            case RaidDashboard:
            case Exploit:
            case Visuals:
            case MapStuff:
            case ItemSpawnerEditor:
            case ProfileEditor:
            case WeaponBuilder:
                return true;
            case Teleport: return mm->has_module("Map Selector");
            case BotSpawner: return mm->has_module("World");
            default: return false;
            }
        }

        // Small vector icons for the horizontal navigation and card headers.
        // They are drawn with ImDrawList primitives rather than a glyph font so
        // every locale gets the same shape and no extra atlas is needed.
        void draw_category_icon(ImDrawList* dl, ModuleCategory cat, ImVec2 c, float s, ImU32 col) {
            switch (cat)
            {
            case RaidDashboard:
                for (int dy = -1; dy <= 1; dy += 2)
                    for (int dx = -1; dx <= 1; dx += 2)
                        dl->AddRectFilled(
                            ImVec2(c.x + dx * 5.f * s - 2.4f * s, c.y + dy * 5.f * s - 2.4f * s),
                            ImVec2(c.x + dx * 5.f * s + 2.4f * s, c.y + dy * 5.f * s + 2.4f * s),
                            col, 1.2f * s);
                break;
            case Exploit: {
                ImVec2 p1(c.x + 2.f * s, c.y - 8.f * s);
                ImVec2 p2(c.x - 5.f * s, c.y + 1.f * s);
                ImVec2 p3(c.x + 1.f * s, c.y + 1.f * s);
                ImVec2 p4(c.x - 2.f * s, c.y + 8.f * s);
                dl->AddLine(p1, p2, col, 2.f * s);
                dl->AddLine(p2, p3, col, 2.f * s);
                dl->AddLine(p3, p4, col, 2.f * s);
                dl->AddTriangleFilled(p1, ImVec2(c.x + 4.5f * s, c.y + 2.5f * s),
                    ImVec2(c.x - 1.5f * s, c.y + 1.5f * s), col);
                break;
            }
            case Visuals:
                dl->AddCircle(c, 6.4f * s, col, 20, 1.6f * s);
                dl->AddCircleFilled(c, 2.2f * s, col);
                break;
            case MapStuff:
                dl->AddRect(ImVec2(c.x - 7.f * s, c.y - 5.f * s),
                    ImVec2(c.x + 7.f * s, c.y + 6.f * s), col, 1.5f * s, 0, 1.4f * s);
                dl->AddLine(ImVec2(c.x - 2.5f * s, c.y - 5.f * s),
                    ImVec2(c.x - 2.5f * s, c.y + 6.f * s), col, 1.2f * s);
                dl->AddLine(ImVec2(c.x + 2.5f * s, c.y - 5.f * s),
                    ImVec2(c.x + 2.5f * s, c.y + 6.f * s), col, 1.2f * s);
                break;
            case Teleport:
                dl->AddCircle(ImVec2(c.x, c.y - 2.f * s), 4.6f * s, col, 16, 1.6f * s);
                dl->AddLine(ImVec2(c.x - 3.2f * s, c.y + 1.5f * s),
                    ImVec2(c.x, c.y + 8.f * s), col, 1.6f * s);
                dl->AddLine(ImVec2(c.x + 3.2f * s, c.y + 1.5f * s),
                    ImVec2(c.x, c.y + 8.f * s), col, 1.6f * s);
                dl->AddCircleFilled(ImVec2(c.x, c.y - 2.f * s), 1.5f * s, col);
                break;
            case ItemSpawnerEditor:
                dl->AddRect(ImVec2(c.x - 7.f * s, c.y - 4.f * s),
                    ImVec2(c.x + 7.f * s, c.y + 7.f * s), col, 1.5f * s, 0, 1.4f * s);
                dl->AddLine(ImVec2(c.x - 7.f * s, c.y - 1.f * s),
                    ImVec2(c.x + 7.f * s, c.y - 1.f * s), col, 1.2f * s);
                dl->AddLine(ImVec2(c.x, c.y - 4.f * s), ImVec2(c.x, c.y + 7.f * s),
                    col, 1.2f * s);
                break;
            case WeaponBuilder:
                dl->AddLine(ImVec2(c.x - 7.f * s, c.y + 7.f * s),
                    ImVec2(c.x + 4.f * s, c.y - 4.f * s), col, 2.2f * s);
                dl->AddCircle(ImVec2(c.x + 5.5f * s, c.y - 5.5f * s), 3.4f * s,
                    col, 14, 1.6f * s);
                dl->AddLine(ImVec2(c.x - 3.f * s, c.y + 3.f * s),
                    ImVec2(c.x + 1.f * s, c.y + 7.f * s), col, 1.8f * s);
                break;
            case BotSpawner:
                dl->AddRect(ImVec2(c.x - 6.5f * s, c.y - 4.f * s),
                    ImVec2(c.x + 6.5f * s, c.y + 6.f * s), col, 2.f * s, 0, 1.4f * s);
                dl->AddCircleFilled(ImVec2(c.x - 2.5f * s, c.y + 1.f * s), 1.2f * s, col);
                dl->AddCircleFilled(ImVec2(c.x + 2.5f * s, c.y + 1.f * s), 1.2f * s, col);
                dl->AddLine(ImVec2(c.x, c.y - 4.f * s), ImVec2(c.x, c.y - 8.f * s),
                    col, 1.3f * s);
                break;
            case ProfileEditor:
                dl->AddCircle(ImVec2(c.x, c.y - 4.f * s), 3.2f * s, col, 14, 1.5f * s);
                dl->AddLine(ImVec2(c.x - 6.f * s, c.y + 7.f * s),
                    ImVec2(c.x - 4.f * s, c.y + 1.f * s), col, 1.5f * s);
                dl->AddLine(ImVec2(c.x + 6.f * s, c.y + 7.f * s),
                    ImVec2(c.x + 4.f * s, c.y + 1.f * s), col, 1.5f * s);
                dl->AddLine(ImVec2(c.x - 4.f * s, c.y + 7.f * s),
                    ImVec2(c.x + 4.f * s, c.y + 7.f * s), col, 1.5f * s);
                break;
            default:
                dl->AddCircleFilled(c, 2.5f * s, col);
                break;
            }
        }

        void draw_group_icon(ImDrawList* dl, MenuGroup group, ImVec2 c, float s, ImU32 col) {
            switch (group)
            {
            case MenuGroup::Battle:
                dl->AddCircle(c, 6.2f * s, col, 20, 1.6f * s);
                dl->AddLine(ImVec2(c.x - 9.f * s, c.y), ImVec2(c.x - 3.4f * s, c.y), col, 1.5f * s);
                dl->AddLine(ImVec2(c.x + 3.4f * s, c.y), ImVec2(c.x + 9.f * s, c.y), col, 1.5f * s);
                dl->AddLine(ImVec2(c.x, c.y - 9.f * s), ImVec2(c.x, c.y - 3.4f * s), col, 1.5f * s);
                dl->AddLine(ImVec2(c.x, c.y + 3.4f * s), ImVec2(c.x, c.y + 9.f * s), col, 1.5f * s);
                dl->AddCircleFilled(c, 1.4f * s, col);
                break;
            case MenuGroup::Visuals:
                dl->AddCircle(c, 6.4f * s, col, 20, 1.6f * s);
                dl->AddCircleFilled(c, 2.2f * s, col);
                break;
            case MenuGroup::Growth:
                dl->AddRectFilled(ImVec2(c.x - 6.5f * s, c.y + 1.f * s),
                    ImVec2(c.x - 3.2f * s, c.y + 7.f * s), col, 1.2f * s);
                dl->AddRectFilled(ImVec2(c.x - 1.7f * s, c.y - 3.f * s),
                    ImVec2(c.x + 1.7f * s, c.y + 7.f * s), col, 1.2f * s);
                dl->AddRectFilled(ImVec2(c.x + 3.1f * s, c.y - 7.5f * s),
                    ImVec2(c.x + 6.5f * s, c.y + 7.f * s), col, 1.2f * s);
                break;
            case MenuGroup::Items:
                dl->AddRect(ImVec2(c.x - 7.f * s, c.y - 5.f * s),
                    ImVec2(c.x + 7.f * s, c.y + 7.f * s), col, 1.5f * s, 0, 1.4f * s);
                dl->AddLine(ImVec2(c.x - 7.f * s, c.y - 1.5f * s),
                    ImVec2(c.x + 7.f * s, c.y - 1.5f * s), col, 1.2f * s);
                dl->AddLine(ImVec2(c.x, c.y - 5.f * s), ImVec2(c.x, c.y + 7.f * s),
                    col, 1.2f * s);
                break;
            case MenuGroup::Settings:
                for (int i = -1; i <= 1; ++i) {
                    const float y = c.y + static_cast<float>(i) * 4.6f * s;
                    dl->AddLine(ImVec2(c.x - 8.f * s, y), ImVec2(c.x + 8.f * s, y), col, 1.5f * s);
                    const float knob_x = c.x + (i == 0 ? -2.4f * s : (i < 0 ? 3.0f * s : 0.8f * s));
                    dl->AddCircleFilled(ImVec2(knob_x, y), 2.1f * s, col);
                }
                break;
            }
        }

        void qs_rebuild_index() {
            qs_index.clear();
            const ModuleManager* mm = ModuleManager::get_instance();
            mm->apply_all([&](Module* m) {
                const MenuGroup group = menu_group_for_module(m);
                const ModuleCategory tab = group_representative(group);
                const std::string tab_label = group_label(group);
                qs_index.push_back({tab, tab_label, m->name,
                    i18n::tr(m->get_display_key()), true});
                m->apply([&](ConfigValue* c) {
                    if (c->is_hidden_in_owner_menu()) return;
                    qs_index.push_back({tab, tab_label, m->name,
                        imgui_addons::label_text(c->get_imgui_title()), false});
                });
            });
            // The key panel lives in Settings; its pseudo-card id is "hotkeys".
            const std::string settings_label = group_label(MenuGroup::Settings);
            const ModuleCategory settings_tab = group_representative(MenuGroup::Settings);
            for (const auto& b : hotkeys::all()) {
                if (b.hidden_in_config_panel) continue;
                qs_index.push_back({settings_tab, settings_label, "hotkeys", i18n::tr(b.label), false});
            }
            qs_index_locale = i18n::current_locale();
        }

        // Which cards are folded, and how that reaches the config file, is in
        // card_fold_state.h. It lives there rather than here so that
        // tools/harness can link it: menu.cpp needs ImGui, resources.h and the
        // DX hook, so a test could only ever exercise a copy of the format.

        void build_unicode_glyph_ranges(ImGuiIO& io, ImVector<ImWchar>& out) {
            ImFontGlyphRangesBuilder builder;
            builder.AddRanges(io.Fonts->GetGlyphRangesDefault());
            builder.AddRanges(io.Fonts->GetGlyphRangesCyrillic());
            builder.AddRanges(io.Fonts->GetGlyphRangesGreek());
            builder.AddRanges(io.Fonts->GetGlyphRangesVietnamese());
            builder.AddRanges(io.Fonts->GetGlyphRangesThai());
            builder.AddRanges(io.Fonts->GetGlyphRangesKorean());
            builder.AddRanges(io.Fonts->GetGlyphRangesJapanese());
            builder.AddRanges(io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
            // The minimap marker symbols (◈ ◉ ■ ▲ ▼ ⚡ ∆) are NOT requested
            // here. Inter does not carry ◈, ◉ or ⚡ at all -- measured from the
            // font's cmap, not assumed -- so asking this face for them would
            // rasterise nothing. merge_symbol_fallbacks() supplies them.
            builder.BuildRanges(&out);
        }

        // A face embedded in the DLL as RCDATA (see assets/menu_background.rc),
        // or nullptr.
        //
        // ImGui requires the TTF bytes to outlive the ImFont, and the RCDATA
        // pointer is only stable by convention -- a manual-mapped loader is
        // reading out of the mapped image, and FreeResource on somebody else's
        // module handle could unmap it. So the bytes are copied into a
        // function-local static that lives for the process, which is the same
        // guarantee the embedded Poppins array gives and costs one memcpy of
        // ~400 KB once, at menu open.
        const std::byte* embedded_font(const WORD resource_id, std::vector<unsigned char>& keep) {
            DWORD size = 0;
            const std::byte* bytes = pe_resource::rcdata(nullptr, &embedded_font, resource_id, size);
            if (!bytes || !size)
                return nullptr;
            keep.assign(reinterpret_cast<const unsigned char*>(bytes),
                reinterpret_cast<const unsigned char*>(bytes) + size);
            return reinterpret_cast<const std::byte*>(keep.data());
        }

        // The bytes as the pointer ImGui's loader wants.
        //
        // AddFontFromMemoryTTF takes `void*` and does not modify the data -- it
        // reads the TTF and keeps the pointer for the font's lifetime, which
        // is exactly why the copy above exists. The const_cast is confined to
        // this one function so the three call sites cannot each invent their
        // own justification for it.
        inline void* embedded_font_memory(const WORD resource_id,
            std::vector<unsigned char>& keep) {
            const std::byte* face = embedded_font(resource_id, keep);
            return const_cast<std::byte*>(face);
        }

        // Inter, the menu's UI face. SIL OFL 1.1, embedded for the reason in
        // the .rc: a system font read from C:\Windows\Fonts cannot be shipped
        // inside a DLL, and Segoe UI in particular is not redistributable.
        ImFont* load_ui_font(ImGuiIO& io, const float size, const ImWchar* glyph_ranges) {
            ImFontConfig cfg{};
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            static std::vector<unsigned char> inter_bytes;
            void* face = embedded_font_memory(1400, inter_bytes);
            if (face) {
                if (ImFont* font = io.Fonts->AddFontFromMemoryTTF(face,
                        static_cast<int>(inter_bytes.size()), size, &cfg, glyph_ranges))
                    return font;
                logger::warn("ui font: Inter was embedded but refused by the atlas builder");
            }
            for (const char* font_path : {
                     "C:\\Windows\\Fonts\\segoeui.ttf",
                     "C:\\Windows\\Fonts\\arial.ttf"})
            {
                if (!std::filesystem::exists(font_path))
                    continue;

                if (ImFont* font = io.Fonts->AddFontFromFileTTF(font_path, size, &cfg, glyph_ranges))
                    return font;
            }

            // Last resort, and the only face that travels with the DLL when
            // even the resource section is unreadable.
            return io.Fonts->AddFontFromMemoryCompressedBase85TTF(poppins_regular_data, size, &cfg, glyph_ranges);
        }

        // Inter SemiBold: the heading face. Same fallback chain, and it still
        // ends on the regular face rather than on nothing, because a missing
        // heading face is a menu that reads flat, not a menu that stops.
        ImFont* load_ui_bold_font(ImGuiIO& io, const float size, const ImWchar* glyph_ranges) {
            ImFontConfig cfg{};
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            static std::vector<unsigned char> inter_bold_bytes;
            if (void* face = embedded_font_memory(1401, inter_bold_bytes)) {
                if (ImFont* font = io.Fonts->AddFontFromMemoryTTF(face,
                        static_cast<int>(inter_bold_bytes.size()), size, &cfg, glyph_ranges))
                    return font;
                logger::warn("ui font: Inter SemiBold was embedded but refused by the atlas builder");
            }
            for (const char* font_path : {
                     "C:\\Windows\\Fonts\\segoeuib.ttf",
                     "C:\\Windows\\Fonts\\arialbd.ttf"})
            {
                if (!std::filesystem::exists(font_path))
                    continue;

                if (ImFont* font = io.Fonts->AddFontFromFileTTF(font_path, size, &cfg, glyph_ranges))
                    return font;
            }

            // Keep the UI usable on systems without a bold font installed.
            return load_ui_font(io, size, glyph_ranges);
        }

        // JetBrains Mono: everything numeric -- slider readouts, coordinates,
        // keycaps, item ids. Ambiguous 0/O/1/l and a constant advance are the
        // reason a numeric menu wants a mono face at all.
        //
        // Its glyph range is deliberately Latin-only, which is also why it is
        // safe: measured coverage is 100% of Latin basic and 100% of Latin-1,
        // and the CJK/Thai faces it lacks are never rendered in it (every
        // caller uses it for digits, key names and template ids). A mono face
        // carrying the full CJK set would cost three times the atlas for
        // glyphs nothing draws.
        ImFont* load_mono_font(ImGuiIO& io, const float size) {
            ImFontConfig cfg{};
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            static std::vector<unsigned char> jbmono_bytes;
            void* face = embedded_font_memory(1402, jbmono_bytes);
            if (!face)
                return nullptr;
            return io.Fonts->AddFontFromMemoryTTF(face, static_cast<int>(jbmono_bytes.size()),
                size, &cfg, io.Fonts->GetGlyphRangesDefault());
        }

        // The HUD face, and it is the SAME FAMILY as the menu's now.
        //
        // get_hud_font() is what EspModule draws its world text with (nine
        // call sites), plus the ammo HUD and the watermark. It used to be
        // pinned to a Windows system face because the optics rework was live
        // on another machine and the typeface counted as frozen surface; the
        // freeze was lifted on 2026-10-13 and this face follows the menu onto
        // Inter, so the overlay and the menu stop looking like two products.
        //
        // The fallback chain is unchanged, and still ends on the embedded
        // Poppins: if the resource section cannot be read at all, a menu that
        // looks a bit old beats one that renders nothing.
        ImFont* load_hud_font(ImGuiIO& io, const float size, const ImWchar* glyph_ranges) {
            ImFontConfig cfg{};
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            static std::vector<unsigned char> inter_bytes;
            if (void* face = embedded_font_memory(1400, inter_bytes)) {
                if (ImFont* font = io.Fonts->AddFontFromMemoryTTF(face,
                        static_cast<int>(inter_bytes.size()), size, &cfg, glyph_ranges))
                    return font;
                logger::warn("hud font: Inter was embedded but refused by the atlas builder");
            }
            for (const char* font_path : {
                     "C:\\Windows\\Fonts\\segoeui.ttf",
                     "C:\\Windows\\Fonts\\arial.ttf"})
            {
                if (!std::filesystem::exists(font_path))
                    continue;
                if (ImFont* font = io.Fonts->AddFontFromFileTTF(font_path, size, &cfg, glyph_ranges))
                    return font;
            }
            return io.Fonts->AddFontFromMemoryCompressedBase85TTF(poppins_regular_data, size, &cfg, glyph_ranges);
        }

        void merge_font_glyphs(ImFont* dst, const float size, const char* font_path, const ImWchar* glyph_ranges) {
            if (!dst || !font_path || !std::filesystem::exists(font_path))
                return;

            ImFontConfig cfg{};
            cfg.MergeMode = true;
            cfg.DstFont = dst;
            cfg.OversampleH = 1;
            cfg.OversampleV = 1;
            ImGui::GetIO().Fonts->AddFontFromFileTTF(font_path, size, &cfg, glyph_ranges);
        }

        // The Unicode blocks the minimap/big-map marker symbols come from:
        // Geometric Shapes (◈ ◉ ■ ▲ ▼), Miscellaneous Symbols (⚡), Mathematical
        // Operators (∆) and enough neighbours that a user who types a different
        // symbol into the marker textboxes still gets a glyph.
        //
        // STATIC, and not an inline literal, because ImFontConfig keeps a
        // POINTER to this data (imgui.h: "THE ARRAY DATA NEEDS TO PERSIST AS
        // LONG AS THE FONT IS ALIVE"). A local array here would be read after
        // the function returned.
        const ImWchar k_symbol_glyph_ranges[] = {
            0x2190, 0x21FF, // Arrows
            0x2200, 0x22FF, // Mathematical Operators
            0x25A0, 0x25FF, // Geometric Shapes
            0x2600, 0x26FF, // Miscellaneous Symbols
            0x2700, 0x27BF, // Dingbats
            0
        };

        // Supplies the marker symbols Inter does not carry. Without this, ◈
        // (transit) and ◉ (extract) both fall back to '?' -- the same character
        // -- so the two layers were indistinguishable on the map and "no
        // transit points" was a rendering fault, not a missing scan.
        void merge_symbol_fallbacks(ImFont* dst, const float size) {
            merge_font_glyphs(dst, size, "C:\\Windows\\Fonts\\seguisym.ttf", k_symbol_glyph_ranges);
        }

        void merge_cjk_fallbacks(ImFont* dst, const float size, ImGuiIO& io) {
            merge_font_glyphs(dst, size, "C:\\Windows\\Fonts\\msyh.ttc",
                io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
            merge_font_glyphs(dst, size, "C:\\Windows\\Fonts\\malgun.ttf", io.Fonts->GetGlyphRangesKorean());
            merge_font_glyphs(dst, size, "C:\\Windows\\Fonts\\meiryo.ttc", io.Fonts->GetGlyphRangesJapanese());
            merge_font_glyphs(dst, size, "C:\\Windows\\Fonts\\YuGothR.ttc", io.Fonts->GetGlyphRangesJapanese());
            // THAI, and this one is a consequence of choosing Inter rather
            // than Segoe UI. Measured from the cmap (tools/check_font_coverage.py):
            // Inter covers Thai at 1.1% -- one code point -- so without this
            // merge the tu locale renders boxes, which is a regression bought
            // by a font swap. Leelawadee UI is the Windows Thai face; Arial
            // Unicode is the fallback for a machine without it.
            merge_font_glyphs(dst, size, "C:\\Windows\\Fonts\\leelawadeeui.ttf",
                io.Fonts->GetGlyphRangesThai());
            merge_font_glyphs(dst, size, "C:\\Windows\\Fonts\\arialuni.ttf",
                io.Fonts->GetGlyphRangesThai());
        }
    } // namespace

    float get_hud_font_size() {
        return hud_font_size;
    }

    ImFont* get_hud_font() {
        return hud_font_face;
    }

    ImFont* get_hud_mono_font() {
        return hud_mono_face;
    }

    ImFont* get_bold_font() {
        return ui_bold;
    }

    // The numeric face, or nullptr when it could not be embedded. Callers MUST
    // handle nullptr -- ImGui::PushFont(nullptr) asserts. push_mono_font() in
    // imgui_addons.h is the wrapper that does.
    ImFont* get_mono_font() {
        return mono_face;
    }

    float get_scale_factor() {
        return scale_factor;
    }

    float get_menu_zoom() {
        auto* appearance = ModuleManager::get_instance()->appearance_module;
        return appearance ? accessibility::bounded_scale(appearance->menu_zoom->get_value()) : 1.f;
    }

    float get_menu_scale_factor() { return scale_factor * get_menu_zoom(); }

    float get_menu_opacity() {
        auto* configs = ModuleManager::get_instance()->config_module;
        // Percent -> 0..1. The 0.8 is the constant this used to be: the window
        // is translucent by default so the raid stays readable behind it.
        return configs ? configs->menu_opacity->get_value() / 100.f : 0.8f;
    }

    float get_overlay_text_scale() {
        auto* appearance = ModuleManager::get_instance()->appearance_module;
        return appearance ? accessibility::bounded_scale(appearance->overlay_scale->get_value()) : 1.f;
    }

    bool high_contrast_enabled() {
        auto* appearance = ModuleManager::get_instance()->appearance_module;
        return appearance && appearance->high_contrast->get_value();
    }

    float get_width() {
        return widthh;
    }

    float get_height() {
        return heightt;
    }

    bool is_active() {
        return draw_imgui == true;
    }

    bool is_visible() {
        return draw_imgui || menu_anim > 0.004f;
    }

    bool big_map_is_open() {
        auto* mm = ModuleManager::get_instance();
        return mm && mm->map_module && mm->map_module->big_map->get_value();
    }

    void setup() {
        ImGuiIO io = ImGui::GetIO();
        int horizontal = 0;
        int vertical = 0;
        utils::get_desktop_resolution(horizontal, vertical);
        widthh = static_cast<float>(horizontal);
        heightt = static_cast<float>(vertical);
        scale_factor = (static_cast<float>(horizontal) / 1920.0f + static_cast<float>(vertical) / 1080.0f) / 2.0f;
        font_size = 16 * scale_factor;
        large_font_size = 18 * scale_factor;
        hud_font_size = 256 * scale_factor;

        // PROCESS-LIFETIME, not a local: ImFontConfig keeps a pointer to this
        // array for as long as the font lives, and `setup()` returns long before
        // the atlas is built. As a local it happened to work only because the
        // freed block was never reused -- the kind of bug that surfaces as
        // "labels show boxes" on somebody else's machine.
        static ImVector<ImWchar> unicode_glyph_ranges;
        build_unicode_glyph_ranges(io, unicode_glyph_ranges);

        // The menu's four faces, in the order they must exist.
        //
        // `ui_regular` is Inter Regular, `ui_bold` Inter SemiBold, `mono_face`
        // JetBrains Mono. Loaded at their FINAL pixel size (16 / 18 / 15, times
        // the scale factor) and never scaled afterwards -- io.FontGlobalScale
        // would resample an already-rasterised atlas and turn the hinting the
        // size choice exists for into mush.
        ui_regular = load_ui_font(io, font_size, unicode_glyph_ranges.Data);
        merge_cjk_fallbacks(ui_regular, font_size, io);
        // The marker-symbol textboxes in the minimap card preview their value
        // through this face, so a user typing ◈ has to see ◈ and not '?'.
        merge_symbol_fallbacks(ui_regular, font_size);

        ImFontConfig icon_cfg{};
        icon_cfg.MergeMode = true;
        icon_cfg.DstFont = ui_regular;
        icons = io.Fonts->AddFontFromMemoryCompressedTTF(icons_compressed_data, icons_compressed_size,
            font_size, &icon_cfg);

        ui_bold = load_ui_bold_font(io, large_font_size, unicode_glyph_ranges.Data);
        merge_cjk_fallbacks(ui_bold, large_font_size, io);

        // One size BELOW the UI face, because JetBrains Mono's advance is wider
        // than Inter's at the same pixel size: at 16 the digits stop lining up
        // with the labels beside them. 15 keeps the cap height matched while
        // fitting the 110*sf readout box the sliders already reserve.
        mono_face = load_mono_font(io, 15.f * scale_factor);
        if (!mono_face)
            logger::warn("ui font: JetBrains Mono is not embedded; the numeric face falls back to the UI face");

        hud_font_face = load_hud_font(io, hud_font_size, unicode_glyph_ranges.Data);
        if (hud_font_face)
        {
            merge_cjk_fallbacks(hud_font_face, hud_font_size, io);
            // THE markers draw through this face (draw_minimap_symbol_marker).
            // Without the symbol merge, ◈ and ◉ are both '?' and the map's
            // transit and extract points look like the same broken marker.
            merge_symbol_fallbacks(hud_font_face, hud_font_size);
        }

        // The HUD's numeric face, at the HUD's size. A SECOND atlas rather
        // than a second size of the first: ImGui has no cheap resize, and
        // 256px JetBrains Mono is the size the ammo block is measured
        // against. Ammo HUD is the one place that draws pure numbers into the
        // world ("12 / 60"), which is exactly what mono is for.
        hud_mono_face = load_mono_font(io, hud_font_size);

        // The menu uses opaque panels; no background texture upload is needed.
    }

    // See the declaration in menu.h for the contract. The storage is here rather than in the
    // header so there is exactly one instance and no inline-static subtleties.
    namespace {
        const char* g_draw_stage = "menu::draw";
        // Backing store for the two composed labels. A function-local static rather than a
        // member because the label has one writer and one reader, both the render thread
        // inside one draw_imgui() call -- the same argument as draw_stage() itself, and it
        // means no lock and no allocation on a per-frame path.
        char g_stage_buf[128];
    }

    const char* draw_stage() {
        return g_draw_stage;
    }

    void set_draw_stage(const char* stage) {
        if (stage) g_draw_stage = stage;
    }

    void set_draw_stage_card(const char* module) {
        if (!module) return;
        snprintf(g_stage_buf, sizeof(g_stage_buf), "%s card", module);
        g_draw_stage = g_stage_buf;
    }

    void set_draw_stage_overlay(const char* module) {
        if (!module) return;
        snprintf(g_stage_buf, sizeof(g_stage_buf), "%s::draw_overlay", module);
        g_draw_stage = g_stage_buf;
    }

        // ------------------------------------------------------------------
        // The palette window itself. Drawn after the main window's End(), so
        // it composites above the menu without any z-order push, and OUTSIDE
        // the menu's Begin block: it has its own window and its own style
        // stack, and nesting it inside the menu window would make the menu's
        // scroll and clip rect apply to a list that is not card content.
        // ------------------------------------------------------------------
        void draw_quick_search_palette() {
            set_draw_stage("quick search");
            const float sf = get_menu_scale_factor();

            // Escape dismisses the palette and returns to the menu. draw()'s
            // own Escape gate stands down while this window is open, so if the
            // answer were not here the key would do NOTHING at all -- the
            // user's only way out would be Ctrl+K again, with no affordance
            // on screen saying so. That is the state this block exists to
            // prevent, and it is not hypothetical: this is the gap found on
            // review of the first working version.
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                qs_open = false;
                return;
            }

            // Index freshness: rebuilt when the language changes, because
            // every label is translated per entry. The open-time rebuild is
            // in draw() where the toggle happens.
            if (qs_index_locale != i18n::current_locale())
                qs_rebuild_index();

            // A new query length means a new list, which means the selection
            // is meaningless -- start at the top again rather than keeping a
            // cursor position that points at a different row.
            if (qs_query.size() != qs_query_size_when_ranked) {
                qs_query_size_when_ranked = qs_query.size();
                qs_selected = 0;
            }

            const std::vector<quick_search::match> hits =
                quick_search::rank(qs_query, qs_index, 8);
            if (qs_selected >= static_cast<int>(hits.size()))
                qs_selected = 0;

            const float palette_w = (std::min)(560.f * sf, qs_anchor_size.x - 40.f * sf);
            ImGui::SetNextWindowPos(
                ImVec2(qs_anchor_pos.x + qs_anchor_size.x * 0.5f, qs_anchor_pos.y + 56.f * sf),
                ImGuiCond_Always, ImVec2(0.5f, 0.f));
            ImGui::SetNextWindowSize(ImVec2(palette_w, 0.f), ImGuiCond_Always);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.f * sf);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.f * sf, 12.f * sf));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f * sf);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, menu::with_alpha(menu::palette::bg, 0.985f));
            ImGui::PushStyleColor(ImGuiCol_Border,
                menu::with_alpha(menu::palette::accent, 0.50f));
            if (qs_focus_pending) {
                ImGui::SetNextWindowFocus();
                qs_focus_pending = false;
            }

            // Enter and the arrows are handled here, not in the input box,
            // because the box does not own them: an arrow press inside a text
            // field is a caret move the user may legitimately want.
            bool activate = false;
            if (ImGui::IsKeyPressed(ImGuiKey_Enter, false)
                || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))
                activate = !hits.empty();
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, false) && !hits.empty())
                qs_selected = (std::min)(qs_selected + 1, static_cast<int>(hits.size()) - 1);
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false))
                qs_selected = (std::max)(qs_selected - 1, 0);

            if (ImGui::Begin("##quick_jump", nullptr,
                    ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                    | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse
                    | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
            {
                ImGui::SetWindowFontScale(get_menu_zoom());
                ImGui::PushStyleColor(ImGuiCol_FrameBg,
                    menu::with_alpha(menu::palette::surface2, 0.9f));
                // The search field is the one control in this window whose
                // whole job is to show text, so it gets the padded frame
                // rather than the card row's (4, 3) -- the reason it read as
                // squished against the left and top edge.
                ImGui::SetNextItemWidth(-1.f);
                imgui_addons::push_search_padding();
                ImGui::InputTextWithHint("##qs_input",
                    i18n::tr("quick_search_hint_inf").c_str(), &qs_query);
                imgui_addons::pop_search_padding();
                ImGui::PopStyleColor();

                if (qs_query.empty()) {
                    ImGui::Dummy(ImVec2(0, 2.f * sf));
                    ImGui::TextColored(menu::palette::muted, "%s",
                        i18n::tr("quick_search_empty_inf").c_str());
                }
                else if (hits.empty()) {
                    ImGui::Dummy(ImVec2(0, 2.f * sf));
                    ImGui::TextColored(menu::palette::muted, "%s",
                        i18n::tr("quick_search_no_results_inf").c_str());
                }
                else {
                    // One row per hit: the label, then the path in caption
                    // grey. The path is what makes a value jump legible --
                    // "FOV" alone is on several cards.
                    ImGui::Dummy(ImVec2(0, 2.f * sf));
                    const float row_h = ImGui::GetTextLineHeightWithSpacing();
                    const int shown = (std::min)(static_cast<int>(hits.size()), 8);
                    if (ImGui::BeginChild("##qs_results",
                            ImVec2(0.f, row_h * static_cast<float>(shown) + 4.f * sf), false,
                            ImGuiWindowFlags_NoScrollbar))
                    {
                        for (int i = 0; i < shown; ++i) {
                            const quick_search::entry& e =
                                qs_index[hits[static_cast<size_t>(i)].index];
                            std::string row = e.label;
                            if (!e.tab_label.empty())
                                row += "    " + e.tab_label + " > " + e.card;
                            ImGui::PushID(i);
                            if (ImGui::Selectable(row.c_str(), qs_selected == i))
                                qs_selected = i;
                            // One click both selects and fires: IsItemClicked is
                            // already scoped to this row, and the row it landed
                            // on is the one qs_selected just took, so a single
                            // condition is enough.
                            if (ImGui::IsItemClicked())
                                activate = true;
                            ImGui::PopID();
                        }
                    }
                    ImGui::EndChild();
                }
            }
            ImGui::End();
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(3);

            if (activate && qs_selected >= 0
                && qs_selected < static_cast<int>(hits.size())) {
                // Jump: pick the tab, unfold the card, and ask for a scroll
                // the card frame performs on its way past its own top.
                const quick_search::entry& e = qs_index[hits[static_cast<size_t>(qs_selected)].index];
                select_group(group_from_representative(e.tab));
                card_fold::set(e.card, false);
                nav_target_card = e.card;
                nav_target_pending = true;
                qs_open = false;
            }
            set_draw_stage("menu::draw");
        }

    void draw() {

        set_draw_stage("menu::draw");
        // The menu uses opaque panels; no background texture upload is needed.

        auto* mm = ModuleManager::get_instance();
        // draw menu
        theme();
        palette::set_high_contrast(high_contrast_enabled());
        apply_modern_style();
        if (high_contrast_enabled()) {
            auto& style = ImGui::GetStyle();
            style.Colors[ImGuiCol_ChildBg] = palette::surface;
            style.Colors[ImGuiCol_Border] = palette::line;
            style.FrameBorderSize = 1.f;
            style.DisabledAlpha = 0.8f;
        }
        ImGui::GetMouseCursor();
        ImGui::SetMouseCursor(ImGuiMouseCursor_Arrow);
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        ImGui::GetIO().WantCaptureMouse = is_active();

        // Escape closes the menu. This is checked before the window is drawn,
        // so the close takes effect on the very next frame through the same
        // fade the Insert key already gets -- draw_imgui going false is what
        // animates menu_anim back to zero, and it deliberately keeps drawing
        // until then.
        //
        // THREE states own Escape first, and swallowing it there would lose
        // it: a keybind being assigned (Escape clears that binding -- see
        // draw_keybind_button, which polls GetAsyncKeyState for it later in
        // this same frame), an open popup (ImGui closes the combo itself,
        // so the user needs a second press to close the menu), and the
        // quick-jump palette (qs_open). ImGui reads Escape during EndFrame,
        // so the popup is still registered here -- testing it now is what
        // makes the two-stage behaviour work rather than dropping the menu
        // out from under the combo. The palette joins them because the first
        // press belongs to the thing the user just opened: dismissing the
        // palette and staying in the menu is what the second press is for.
        //
        // A text field being edited is NOT excluded, and that is deliberate:
        // Escape closes the menu everywhere else, and a half-typed filter is
        // cheaper to retype than a menu you cannot dismiss. Add
        // !ImGui::IsAnyItemActive() here if that trade is ever wanted the other
        // way -- it would also stop Escape closing the menu mid-slider-drag.
        if (draw_imgui && !qs_open && ImGui::IsKeyPressed(ImGuiKey_Escape, false)
            && hotkeys::waiting_for_key.load(std::memory_order_acquire) == nullptr
            && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
            draw_imgui = false;

        // CTRL+K opens the quick-jump palette, and CTRL+K again closes it.
        // Read as an ImGui chord rather than through GetAsyncKeyState because
        // the menu owns the keyboard while it is open (dxhook::WndProc routes
        // window messages to ImGui_ImplWin32 and swallows them from the
        // game), and this way the chord cannot be seen by the game either.
        //
        // IsKeyChordPressed does no routing check of its own, so the chord
        // also fires while a text field elsewhere in the menu has focus.
        // That is accepted deliberately: the alternative is a shortcut that
        // stops working exactly when the user is typing, and the failure
        // mode here is benign (the palette opens, Escape dismisses it).
        if (draw_imgui && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_K)) {
            if (qs_open)
                qs_open = false;
            else
                open_quick_search();
        }

        // smooth open/close animation (fade) — keep drawing while fading out
        const float dt = ImGui::GetIO().DeltaTime;
        const float anim_target = draw_imgui ? 1.f : 0.f;
        menu_anim += (anim_target - menu_anim) * (std::min)(1.f, dt * 14.f);
        const float ease = menu_anim * menu_anim * (3.f - 2.f * menu_anim); // smoothstep

        if (menu_anim > 0.004f)
        {
            const float sf = get_menu_scale_factor();
            const ImVec2 display = ImGui::GetIO().DisplaySize;

            // The menu is a floating panel now, not an opaque full-screen
            // sheet: a comfortable default size, centred, with native edge
            // resizing and a header that can be grabbed. It remembers its
            // rectangle through ImGui's settings under a NEW window id -- the
            // old full-screen [Window][TarkovAddons Reloaded v3.7] entry in
            // imgui.ini must not make the first launch snap back to fullscreen.
            const float default_w = (std::min)(1180.f * sf, display.x - 72.f * sf);
            const float default_h = (std::min)(740.f * sf, display.y - 72.f * sf);
            const float min_w = (std::min)(980.f * sf, default_w);
            const float min_h = (std::min)(620.f * sf, default_h);
            ImVec2 default_pos((display.x - default_w) * 0.5f,
                (display.y - default_h) * 0.45f);
            default_pos.x = (std::max)(default_pos.x, 0.f);
            default_pos.y = (std::max)(default_pos.y, 0.f);
            const std::string window_name = globals::get_display_title() + "##MenuWindow";

            ImGui::SetNextWindowPos(default_pos, ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(ImVec2(default_w, default_h), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSizeConstraints(ImVec2(min_w, min_h), display);
            // The fade multiplies the configured opacity, so opening still
            // ramps from zero instead of appearing at full strength.
            const float opacity = ease * get_menu_opacity();
            // The window itself is only a floating layout root. Its own
            // background, border and drop shadow would bridge the gap between
            // the content frame and the independent right-hand navigation rail;
            // keeping them transparent makes those parts read as separate
            // islands over the game while the child widgets still fade via
            // StyleVar Alpha below.
            ImGui::SetNextWindowBgAlpha(0.f);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, opacity);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_Border,
                menu::with_alpha(menu::palette::accent, 0.28f));

            const bool menu_drawn = ImGui::Begin(window_name.c_str(), nullptr,
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse
                | ImGuiWindowFlags_NoScrollbar);
            if (menu_drawn)
            {
                ImGui::SetWindowFontScale(get_menu_zoom());
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const ImVec2 window_pos = ImGui::GetWindowPos();
                const ImVec2 window_size = ImGui::GetWindowSize();

                // Allow the floating panel to sit partly outside the desktop,
                // but keep a draggable strip reachable. While dragging the user
                // may go past these bounds freely; on release the panel eases
                // back inside them, so dragging it downward rebounds instead of
                // getting lost off-screen.
                if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
                {
                    const float keep_visible = 112.f * sf;
                    const float min_x = keep_visible - window_size.x;
                    const float max_x = (std::max)(min_x, display.x - keep_visible);
                    const float max_y = (std::max)(0.f, display.y - keep_visible);
                    const ImVec2 bounded(
                        (std::min)((std::max)(window_pos.x, min_x), max_x),
                        (std::min)((std::max)(window_pos.y, 0.f), max_y));
                    if (bounded.x != window_pos.x || bounded.y != window_pos.y)
                    {
                        const float t = (std::min)(1.f, ImGui::GetIO().DeltaTime * 18.f);
                        ImVec2 next(window_pos.x + (bounded.x - window_pos.x) * t,
                            window_pos.y + (bounded.y - window_pos.y) * t);
                        if (fabs(bounded.x - next.x) < 0.6f) next.x = bounded.x;
                        if (fabs(bounded.y - next.y) < 0.6f) next.y = bounded.y;
                        ImGui::SetWindowPos(next);
                    }
                }

                // Remembered for the quick-jump palette and for the drop
                // shadow, both drawn after this window ends. GetWindowPos()/
                // GetWindowSize() answer for the fallback window once End()
                // has run, so the anchor has to be taken here.
                qs_anchor_pos = ImGui::GetWindowPos();
                qs_anchor_size = ImGui::GetWindowSize();
                const float header_h = 66.f * sf;
                const float inset = 18.f * sf;
                const float rail_w = 84.f * sf;
                const float rail_gap = 16.f * sf;
                const float column_w = (std::max)(1.f,
                    qs_anchor_size.x - inset * 2.f - rail_w - rail_gap);
                const float header_round = 22.f * sf;
                // The header is its own rounded box and shares the content
                // column's left/right edges. The navigation rail therefore sits
                // completely outside both boxes, separated by transparent air.
                const ImVec2 head_min(qs_anchor_pos.x + inset, qs_anchor_pos.y);
                const ImVec2 head_max(head_min.x + column_w,
                    qs_anchor_pos.y + header_h);

                // Header box. The window itself is NoTitleBar, so this is also
                // the drag surface: brand box on the left, search pill and
                // close control on the right, all inside the content column.
                dl->AddRectFilled(head_min, head_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::surface, 0.96f)),
                    header_round);
                dl->AddRect(head_min, head_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::line, 0.85f)),
                    header_round, 0, 1.f);
                // Aurora hairline: transparent at the corners, icy cyan through
                // the middle, periwinkle toward the close control.
                dl->AddRectFilledMultiColor(
                    ImVec2(head_min.x + header_round, head_min.y + 1.f),
                    ImVec2(head_max.x - header_round, head_min.y + 2.4f * sf),
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::accent, 0.f)),
                    ImGui::GetColorU32(menu::palette::accent),
                    ImGui::GetColorU32(menu::palette::accent2),
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::accent2, 0.f)));

                const float close_w = 46.f * sf;
                ImGui::SetCursorScreenPos(head_min);
                ImGui::InvisibleButton("##menu_header_drag",
                    ImVec2(column_w - close_w - 252.f * sf, header_h));
                if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
                    ImGui::StartMouseMovingWindow(ImGui::GetCurrentWindow());

                const float header_cy = head_min.y + header_h * 0.5f;
                ensure_brand_icon_texture();
                ImFont* brand_font = ui_bold ? ui_bold : ImGui::GetFont();
                const float brand_text_size = 22.f * sf;
                const ImVec2 brand_text_dims = brand_font->CalcTextSizeA(
                    brand_text_size, FLT_MAX, 0.f, "KING");
                const float brand_icon = 34.f * sf;
                const float brand_box_h = 44.f * sf;
                const ImVec2 brand_box_min(head_min.x + 16.f * sf, header_cy - brand_box_h * 0.5f);
                const float brand_box_w = 8.f * sf + brand_icon + 9.f * sf
                    + brand_text_dims.x + 14.f * sf;
                const ImVec2 brand_box_max(brand_box_min.x + brand_box_w,
                    brand_box_min.y + brand_box_h);
                dl->AddRectFilled(brand_box_min, brand_box_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::surface2, 0.82f)), 13.f * sf);
                dl->AddRect(brand_box_min, brand_box_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::line, 0.85f)),
                    13.f * sf, 0, 1.f);
                const ImVec2 brand_min(brand_box_min.x + 8.f * sf, header_cy - brand_icon * 0.5f);
                const ImVec2 brand_max(brand_min.x + brand_icon, brand_min.y + brand_icon);
                if (g_brand_icon_texture != ImTextureID_Invalid) {
                    // AddImage does not take ImGuiStyleVar_Alpha from the
                    // default white tint, so the logo stayed fully opaque while
                    // the rest of the menu faded. Route the tint through
                    // GetColorU32 so it shares the exact same fade clock.
                    dl->AddImage(g_brand_icon_texture, brand_min, brand_max,
                        ImVec2(0.f, 0.f), ImVec2(1.f, 1.f),
                        ImGui::GetColorU32(ImVec4(1.f, 1.f, 1.f, 1.f)));
                } else {
                    dl->AddRectFilled(brand_min, brand_max,
                        ImGui::GetColorU32(menu::palette::accent), 7.f * sf);
                }
                dl->AddText(brand_font, brand_text_size,
                    ImVec2(brand_max.x + 9.f * sf, header_cy - brand_text_dims.y * 0.5f),
                    ImGui::GetColorU32(menu::palette::txt), "KING");

                const float close_btn = 30.f * sf;
                const ImVec2 close_min(head_max.x - 12.f * sf - close_btn,
                    head_min.y + (header_h - close_btn) * 0.5f);
                ImGui::SetCursorScreenPos(close_min);
                const bool close_clicked = ImGui::InvisibleButton("##menu_close",
                    ImVec2(close_btn, close_btn));
                const bool close_hovered = ImGui::IsItemHovered();
                const bool close_active = ImGui::IsItemActive();
                if (close_hovered || close_active)
                    dl->AddRectFilled(close_min, ImVec2(close_min.x + close_btn, close_min.y + close_btn),
                        ImGui::GetColorU32(menu::with_alpha(menu::palette::accent,
                            close_active ? 0.26f : 0.16f)), 6.f * sf);
                const ImVec2 close_x(close_min.x + close_btn * 0.5f,
                    close_min.y + close_btn * 0.5f);
                const float cross_r = 5.5f * sf;
                const ImU32 cross_col = ImGui::GetColorU32(
                    close_hovered ? menu::palette::txt : menu::palette::muted);
                dl->AddLine(ImVec2(close_x.x - cross_r, close_x.y - cross_r),
                    ImVec2(close_x.x + cross_r, close_x.y + cross_r), cross_col, 1.4f * sf);
                dl->AddLine(ImVec2(close_x.x + cross_r, close_x.y - cross_r),
                    ImVec2(close_x.x - cross_r, close_x.y + cross_r), cross_col, 1.4f * sf);
                if (close_clicked)
                    draw_imgui = false;

                const ImVec2 work_min(qs_anchor_pos.x, head_max.y);
                const float work_w = qs_anchor_size.x;
                const float work_h = (std::max)(1.f, qs_anchor_size.y - header_h);
                const float box_x = inset;
                const float box_y = 8.f * sf;
                const float box_w = column_w;
                const float box_h = work_h - box_y - inset;
                const ImVec2 box_min(work_min.x + box_x, work_min.y + box_y);
                const ImVec2 box_max(box_min.x + box_w, box_min.y + box_h);
                const auto set_work_cursor = [&](const ImVec2& pos) {
                    ImGui::SetCursorScreenPos(ImVec2(box_min.x + pos.x, box_min.y + pos.y));
                };

                // One large rounded content frame; the five navigation boxes
                // live in a separate rail with a real gap between them.
                dl->AddRectFilled(box_min, box_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::surface, 0.96f)), 22.f * sf);
                dl->AddRect(box_min, box_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::line, 0.85f)),
                    22.f * sf, 0, 1.f);
                dl->AddLine(ImVec2(box_min.x + 26.f * sf, box_min.y + 1.f * sf),
                    ImVec2(box_max.x - 26.f * sf, box_min.y + 1.f * sf),
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::accent, 0.18f)), 1.f);

                // Header search pill, right side before the close control.
                const float search_w = 208.f * sf;
                const float search_h = 34.f * sf;
                const ImVec2 search_max(head_max.x - 58.f * sf,
                    head_min.y + (header_h + search_h) * 0.5f);
                const ImVec2 search_min(search_max.x - search_w, search_max.y - search_h);
                ImGui::SetCursorScreenPos(search_min);
                ImGui::PushID("header_quick_search");
                const bool search_clicked = ImGui::InvisibleButton("search",
                    ImVec2(search_w, search_h));
                const bool search_hovered = ImGui::IsItemHovered();
                ImGui::PopID();
                const float search_round = 12.f * sf;
                dl->AddRectFilled(search_min, search_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::surface2,
                        search_hovered ? 0.96f : 0.64f)), search_round);
                dl->AddRect(search_min, search_max,
                    ImGui::GetColorU32(search_hovered
                        ? menu::with_alpha(menu::palette::accent, 0.72f)
                        : menu::with_alpha(menu::palette::line, 0.78f)),
                    search_round, 0, 1.f);
                const ImVec2 search_icon(search_min.x + 15.f * sf,
                    search_min.y + search_h * 0.5f - 1.f * sf);
                const ImU32 search_icon_col = ImGui::GetColorU32(
                    search_hovered ? menu::palette::txt : menu::palette::muted);
                dl->AddCircle(search_icon, 4.2f * sf, search_icon_col, 16, 1.4f * sf);
                dl->AddLine(ImVec2(search_icon.x + 3.0f * sf, search_icon.y + 3.0f * sf),
                    ImVec2(search_icon.x + 6.8f * sf, search_icon.y + 6.8f * sf),
                    search_icon_col, 1.5f * sf);
                const std::string search_label = i18n::tr("quest_search_txt");
                const ImVec2 search_label_size = ImGui::CalcTextSize(search_label.c_str());
                dl->AddText(ImVec2(search_min.x + 27.f * sf,
                    search_min.y + (search_h - search_label_size.y) * 0.5f),
                    ImGui::GetColorU32(search_hovered ? menu::palette::txt : menu::palette::muted),
                    search_label.c_str());
                const char* search_shortcut = "Ctrl K";
                const ImVec2 shortcut_size = ImGui::CalcTextSize(search_shortcut);
                const float chip_h = 20.f * sf;
                const ImVec2 chip_max(search_max.x - 8.f * sf,
                    search_min.y + (search_h - chip_h) * 0.5f + chip_h);
                const ImVec2 chip_min(chip_max.x - shortcut_size.x - 10.f * sf,
                    chip_max.y - chip_h);
                dl->AddRectFilled(chip_min, chip_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::bg, 0.72f)), 5.f * sf);
                dl->AddRect(chip_min, chip_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::line, 0.9f)),
                    5.f * sf, 0, 1.f);
                dl->AddText(ImVec2(chip_min.x + 5.f * sf,
                    chip_min.y + (chip_h - shortcut_size.y) * 0.5f),
                    ImGui::GetColorU32(menu::palette::accent2), search_shortcut);
                if (search_clicked)
                    open_quick_search();

                // Right-hand floating rail: five independent rounded boxes.
                const float rail_x = work_min.x + work_w - inset - rail_w;
                const float rail_box_h = 80.f * sf;
                const float rail_item_gap = 10.f * sf;
                const float rail_total = 5.f * rail_box_h + 4.f * rail_item_gap;
                float rail_y = work_min.y + (std::max)(8.f * sf, (work_h - rail_total) * 0.5f);
                for (const MenuGroup group : kMenuGroups) {
                    const ImVec2 lo(rail_x, rail_y);
                    const ImVec2 hi(rail_x + rail_w, rail_y + rail_box_h);
                    ImGui::SetCursorScreenPos(lo);
                    ImGui::PushID(static_cast<int>(group));
                    const bool clicked = ImGui::InvisibleButton("group", ImVec2(rail_w, rail_box_h));
                    const bool hovered = ImGui::IsItemHovered();
                    const bool selected = selected_group == group;
                    if (selected) {
                        dl->AddRectFilled(lo, hi,
                            ImGui::GetColorU32(menu::palette::txt), 16.f * sf);
                        dl->AddRect(lo, hi,
                            ImGui::GetColorU32(menu::with_alpha(menu::palette::accent, 0.85f)),
                            16.f * sf, 0, 1.5f * sf);
                    } else {
                        dl->AddRectFilled(lo, hi,
                            ImGui::GetColorU32(menu::with_alpha(menu::palette::surface2,
                                hovered ? 0.98f : 0.82f)), 16.f * sf);
                        dl->AddRect(lo, hi,
                            ImGui::GetColorU32(menu::with_alpha(menu::palette::line, 0.85f)),
                            16.f * sf, 0, 1.f);
                    }
                    const ImU32 rail_icon_col = ImGui::GetColorU32(selected
                        ? menu::palette::bg : (hovered ? menu::palette::txt : menu::palette::muted));
                    const ImVec2 rail_center(lo.x + rail_w * 0.5f, lo.y + 27.f * sf);
                    draw_group_icon(dl, group, rail_center, sf * 1.02f, rail_icon_col);
                    const std::string label = group_label(group);
                    const ImVec2 label_size = ImGui::CalcTextSize(label.c_str());
                    dl->AddText(ImVec2(lo.x + (rail_w - label_size.x) * 0.5f,
                        lo.y + 50.f * sf + (18.f * sf - label_size.y) * 0.5f),
                        ImGui::GetColorU32(selected ? menu::palette::bg
                            : (hovered ? menu::palette::txt : menu::palette::muted)),
                        label.c_str());
                    ImGui::PopID();
                    if (clicked) select_group(group);
                    rail_y += rail_box_h + rail_item_gap;
                }

                const float content_x = 20.f * sf;
                const float content_title_y = 16.f * sf;
                const float content_top = 78.f * sf;
                const float content_avail = box_w - 40.f * sf;
                const float col_gap = 16.f * sf;
                const float col_w = (content_avail - col_gap) * 0.5f;
                const float content_h = (std::max)(1.f, box_h - content_top - 14.f * sf);
                const bool settings_group = selected_group == MenuGroup::Settings;
                const bool home_area = selected_group == MenuGroup::Battle;
                set_work_cursor(ImVec2(content_x, content_title_y));
                ImGui::PushFont(ui_bold ? ui_bold : ImGui::GetFont());
                ImGui::TextColored(menu::palette::txt, "%s",
                    group_label(selected_group).c_str());
                ImGui::PopFont();
                dl->AddRectFilled(
                    ImVec2(box_min.x + content_x - 12.f * sf, box_min.y + content_title_y + 2.f * sf),
                    ImVec2(box_min.x + content_x - 8.f * sf, box_min.y + content_title_y + 24.f * sf),
                    ImGui::GetColorU32(menu::palette::accent), 2.f * sf);
                int group_module_count = 0;
                mm->apply_all([&](Module* m) {
                    if (menu_group_for_module(m) == selected_group)
                        ++group_module_count;
                });
                char group_count_buf[24];
                snprintf(group_count_buf, sizeof(group_count_buf), "%d", group_module_count);
                const ImVec2 group_count_size = ImGui::CalcTextSize(group_count_buf);
                const float group_pill_h = 24.f * sf;
                const ImVec2 group_pill_max(box_max.x - 18.f * sf,
                    box_min.y + content_title_y + group_pill_h);
                const ImVec2 group_pill_min(group_pill_max.x - group_count_size.x - 34.f * sf,
                    group_pill_max.y - group_pill_h);
                dl->AddRectFilled(group_pill_min, group_pill_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::surface2, 0.72f)),
                    group_pill_h * 0.5f);
                dl->AddRect(group_pill_min, group_pill_max,
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::line, 0.75f)),
                    group_pill_h * 0.5f, 0, 1.f);
                dl->AddCircleFilled(ImVec2(group_pill_min.x + 12.f * sf,
                    group_pill_min.y + group_pill_h * 0.5f), 2.5f * sf,
                    ImGui::GetColorU32(menu::palette::accent));
                dl->AddText(ImVec2(group_pill_min.x + 21.f * sf,
                    group_pill_min.y + (group_pill_h - group_count_size.y) * 0.5f),
                    ImGui::GetColorU32(menu::palette::txt), group_count_buf);

                set_work_cursor(ImVec2(content_x, content_title_y + 28.f * sf));
                ImGui::TextColored(menu::palette::muted, "%s",
                    i18n::tr("section_settings_hint").c_str());
                dl->AddRectFilledMultiColor(
                    ImVec2(box_min.x + content_x, box_min.y + 64.f * sf),
                    ImVec2(box_max.x - 20.f * sf, box_min.y + 65.f * sf),
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::accent, 0.42f)),
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::accent2, 0.22f)),
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::accent2, 0.04f)),
                    ImGui::GetColorU32(menu::with_alpha(menu::palette::accent, 0.04f)));
                // `id` is the card's stable key (the module name; see card_fold_state.h),
                // `title` is the translated heading. Every card folds by clicking
                // its heading row -- the whole row is the hit target, not just the
                // words, which is why the heading is an InvisibleButton with the
                // text and chevron painted by hand instead of a Text call.
                auto draw_card_frame = [&](const char* id, const char* title, const std::function<void()>& body) {
                    ImDrawList* cdl = ImGui::GetWindowDrawList();
                    ImDrawListSplitter splitter;
                    splitter.Split(cdl, 2);
                    splitter.SetCurrentChannel(cdl, 1);

                    const ImVec2 card_min = ImGui::GetCursorScreenPos();
                    const float card_w = ImGui::GetContentRegionAvail().x;

                    // A jump from the quick-jump palette lands here. The
                    // unfold happened at activation time (card_fold::set);
                    // this is the half that needs the card to exist, because
                    // scrolling to it is only possible from inside its column
                    // child. Consumed once -- a card drawn twice in a frame
                    // must not scroll twice.
                    if (nav_target_pending && id == nav_target_card) {
                        nav_target_pending = false;
                        nav_target_glow = 1.f;
                        const ImVec2 clip_min = ImGui::GetWindowPos();
                        const float clip_h = ImGui::GetWindowHeight();
                        // Only when the card's top is outside the visible
                        // region: a target already in view must not move.
                        if (card_min.y < clip_min.y + 8.f * sf
                            || card_min.y > clip_min.y + clip_h - 48.f * sf) {
                            ImGui::SetScrollY(ImGui::GetScrollY()
                                + (card_min.y - clip_min.y - 24.f * sf));
                        }
                    }

                    // Every card uses the same regular UI face and scale.  This
                    // also applies to custom controls drawn by individual modules.
                    ImGui::PushFont(ui_regular ? ui_regular : ImGui::GetFont());
                    // Measure and draw the heading with the same font.
                    ImGui::PushFont(ui_bold ? ui_bold : ImGui::GetFont());
                    // The header and body have stable IDs in either fold state.
                    ImGui::PushID(id);
                    // GetID has to happen under the pushed id, before the button
                    // itself: the chevron's animation is keyed on this, and it has
                    // to survive the PopID below.
                    const ImGuiID header_id = ImGui::GetID("##card_header");
                    ImFont* heading_font = ImGui::GetFont();
                    const float heading_size = ImGui::GetFontSize();
                    const float title_width = (std::max)(1.f, card_w - 76.f * sf);
                    const ImVec2 title_size = ImGui::CalcTextSize(title, nullptr, false, title_width);
                    const bool header_clicked = ImGui::InvisibleButton("##card_header",
                        ImVec2(card_w, title_size.y + 18.f * sf));
                    ImGui::PopID();
                    ImGui::PopFont();
                    // Read AFTER the click, and re-read rather than holding a
                    // reference: card_fold::load() replaces the whole store, so a
                    // bool& taken before it would be a dangling reference by the
                    // time it was used.
                    if (header_clicked) card_fold::set(id, !card_fold::get(id));
                    const bool collapsed = card_fold::get(id);

                    const ImVec2 header_min = ImGui::GetItemRectMin();
                    const ImVec2 header_max = ImGui::GetItemRectMax();
                    const bool header_hovered = ImGui::IsItemHovered();
                    if (!collapsed && header_hovered)
                        cdl->AddRectFilled(header_min, header_max,
                            ImGui::GetColorU32(menu::with_alpha(menu::palette::accent2, 0.08f)), 8.f * sf);
                    const ImU32 card_icon_col = ImGui::GetColorU32(!collapsed
                        ? menu::palette::accent
                        : (header_hovered ? menu::palette::txt
                            : menu::with_alpha(menu::palette::muted, 0.9f)));
                    draw_group_icon(cdl, selected_group,
                        ImVec2(header_min.x + 22.f * sf, (header_min.y + header_max.y) * 0.5f),
                        sf * 0.92f, card_icon_col);
                    cdl->AddText(heading_font, heading_size,
                        ImVec2(header_min.x + 40.f * sf, header_min.y + 9.f * sf),
                        ImGui::GetColorU32(menu::palette::txt), title, nullptr, title_width);

                    // Chevron: a triangle pointing down when open and right when
                    // folded, rotated between the two by the shared animate() so
                    // the fold reads as a movement instead of a jump.
                    constexpr float half_pi = 1.57079633f;
                    const float open_amt = imgui_addons::animate(header_id, collapsed ? 0.f : 1.f);
                    const float chevron_angle = open_amt * half_pi;
                    const float chev_x = header_max.x - 18.f * sf;
                    const float chev_y = (header_min.y + header_max.y) * 0.5f;
                    const float chev_r = 4.f * sf;
                    const auto rotate = [&](const ImVec2& p) {
                        const float dx = p.x - chev_x;
                        const float dy = p.y - chev_y;
                        return ImVec2(chev_x + dx * cosf(chevron_angle) - dy * sinf(chevron_angle),
                            chev_y + dx * sinf(chevron_angle) + dy * cosf(chevron_angle));
                    };
                    cdl->AddTriangleFilled(rotate({chev_x + chev_r, chev_y}),
                        rotate({chev_x - chev_r * 0.6f, chev_y - chev_r * 0.8f}),
                        rotate({chev_x - chev_r * 0.6f, chev_y + chev_r * 0.8f}),
                        ImGui::GetColorU32(menu::with_alpha(menu::palette::accent2,
                            collapsed ? 0.75f : 1.0f)));

                    if (!collapsed)
                    {
                        // A cell reserves equal padding on both sides for every
                        // widget, including full-width buttons and separators.
                        ImGui::PushID(id);
                        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(16.f * sf, 7.f * sf));
                        if (ImGui::BeginTable("##card_body", 1,
                            ImGuiTableFlags_PadOuterX | ImGuiTableFlags_SizingStretchSame,
                            ImVec2(card_w, 0.f))) {
                            ImGui::TableNextRow();
                            ImGui::TableNextColumn();
                            ImGui::Separator();
                            ImGui::Dummy(ImVec2(0, 4.f * sf));
                            ImGui::PushTextWrapPos(0.f);
                            body();
                            ImGui::PopTextWrapPos();
                            ImGui::EndTable();
                        }
                        ImGui::PopStyleVar();
                        ImGui::PopID();
                    }
                    ImGui::PopFont();

                    // A folded card ends at its header, with no body padding.
                    const ImVec2 card_max(card_min.x + card_w,
                        collapsed ? header_max.y : ImGui::GetCursorScreenPos().y);
                    if (collapsed)
                        ImGui::SetCursorScreenPos(ImVec2(card_min.x, card_max.y));

                    splitter.SetCurrentChannel(cdl, 0);
                    if (!collapsed)
                        cdl->AddRectFilled(ImVec2(card_min.x + 2.f * sf, card_min.y + 4.f * sf),
                            ImVec2(card_max.x + 2.f * sf, card_max.y + 5.f * sf),
                            ImGui::GetColorU32(ImVec4(0.f, 0.f, 0.f, 0.22f)), 12.f * sf);
                    cdl->AddRectFilled(card_min, card_max,
                        ImGui::GetColorU32(collapsed && header_hovered
                            ? menu::palette::surface2 : menu::palette::surface), 12.f * sf);
                    // Only expanded cards have a separate header band.
                    if (!collapsed)
                        cdl->AddRectFilled(ImVec2(card_min.x + 1 * sf, card_min.y + 1 * sf),
                            ImVec2(card_max.x - 1 * sf, header_max.y),
                            ImGui::GetColorU32(menu::with_alpha(menu::palette::surface2, 0.94f)),
                            11.f * sf, ImDrawFlags_RoundCornersTop);
                    if (!collapsed)
                        cdl->AddRectFilled(
                            ImVec2(card_min.x + 12.f * sf, header_max.y - 1.f),
                            ImVec2(card_max.x - 12.f * sf, header_max.y),
                            ImGui::GetColorU32(menu::with_alpha(menu::palette::accent, 0.20f)));
                    cdl->AddRect(card_min, card_max,
                        ImGui::GetColorU32((header_hovered || !collapsed)
                            ? menu::with_alpha(menu::palette::accent, 0.30f)
                            : menu::with_alpha(menu::palette::line, 0.68f)),
                        12.f * sf, 0, 1.f);
                    // Arrival glow from a quick-jump: an accent ring that
                    // fades over ~0.9s (decayed in draw()), so the eye finds
                    // the card that was asked for instead of scanning for it.
                    if (nav_target_glow > 0.f && id == nav_target_card)
                        cdl->AddRect(ImVec2(card_min.x - 2.f * sf, card_min.y - 2.f * sf),
                            ImVec2(card_max.x + 2.f * sf, card_max.y + 2.f * sf),
                            ImGui::GetColorU32(menu::with_alpha(menu::palette::accent,
                                0.85f * nav_target_glow)), 11.f, 0, 2.f * sf);
                    splitter.Merge(cdl);

                    ImGui::Dummy(ImVec2(0, 16.f * sf));
                };

                // One row of the changed-from-default treatment: a dot in the
                // card's left gutter -- inside the 14*sf indent no control
                // occupies -- that doubles as the hit target for the reset.
                // There is no second widget to line up, and nothing outside
                // the gutter is touched, so no existing row's hit area moves.
                //
                // The reset writes get_default() back through set(), which is
                // the same path the config loader uses, so a reset row is
                // indistinguishable from a freshly loaded default -- including
                // for values whose set() does more than store (MapEditor's
                // preview_style pushes into editor state through it).
                auto draw_changed_marker = [&](ConfigValue* c, const ImVec2& row_top) {
                    const ImVec2 row_bottom = ImGui::GetCursorScreenPos();
                    const float row_h = row_bottom.y - row_top.y;
                    const float dot_x = row_top.x - 8.f * sf;
                    // Centred on the row's LABEL LINE, not on the row box. Every
                    // row here draws a label first, and GetFrameHeight() is that
                    // label's line box (they all AlignTextToFramePadding), so
                    // the line is a fixed height while the row is not: a slider
                    // is two lines, and ItemSearchValue's row grows with the
                    // number of results you typed. A position derived from
                    // row_h is therefore a function of content and slides while
                    // the user is reading the label -- which is what the two
                    // earlier attempts did (row top, then row centre) and why
                    // both read as off. The arithmetic and its reasons live in
                    // changed_marker_layout.h, which the harness compiles.
                    const changed_marker_layout::placement marker =
                        changed_marker_layout::compute(row_top.y, row_h,
                            ImGui::GetFrameHeight(), 18.f * sf);
                    const float dot_y = marker.dot_y;
                    ImDrawList* mdl = ImGui::GetWindowDrawList();
                    ImGui::PushID(c);
                    // NoNav: this is a shortcut, not a stop in the Tab order.
                    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
                    // The button spans the 14*sf card indent exactly, so its
                    // left edge is the column's content edge and no part of it
                    // is clipped by the child window -- at -15*sf it used to
                    // poke a scalar-multiple of the indent outside and lose
                    // that much hit area to the clip rect. Its height comes from
                    // the same placement, so it stays badge-sized on a tall row
                    // instead of spanning the widget and popping its tooltip
                    // into empty space beside a search-result list.
                    ImGui::SetCursorScreenPos(ImVec2(row_top.x - 14.f * sf,
                        marker.button_y));
                    ImGui::InvisibleButton("##changed",
                        ImVec2(12.f * sf, marker.button_h));
                    const bool marker_hovered = ImGui::IsItemHovered();
                    if (marker_hovered)
                        {
                            imgui_addons::push_tooltip_padding();
                            ImGui::SetTooltip("%s", i18n::tr("reset_to_default_inf").c_str());
                            imgui_addons::pop_tooltip_padding();
                        }
                    if (ImGui::IsItemClicked())
                        c->set(c->get_default());
                    ImGui::PopItemFlag();
                    ImGui::PopID();
                    // Restore the cursor: the button advanced it, and the
                    // next row must begin exactly where the value left it.
                    restore_overlay_cursor(row_bottom);
                    mdl->AddCircleFilled(ImVec2(dot_x, dot_y), 2.5f * sf, ImGui::GetColorU32(
                        menu::with_alpha(menu::palette::accent2,
                            marker_hovered ? 1.f : 0.85f)));
                    if (marker_hovered)
                        mdl->AddCircle(ImVec2(dot_x, dot_y), 5.5f * sf,
                            ImGui::GetColorU32(menu::with_alpha(menu::palette::accent2, 0.45f)));
                };

                auto draw_card = [&](Module* m) {
                    // Names the card for the overlay's exception report. Set BEFORE the
                    // frame and not reset after it, so a throw anywhere inside -- the
                    // values, prepare_menu_draw, draw_menu_extra -- still reads back as
                    // this card. Module::name outlives the frame.
                    set_draw_stage_card(m->name.c_str());
                    draw_card_frame(m->name.c_str(), i18n::tr(m->get_display_key()).c_str(), [&]() {
                        m->prepare_menu_draw();
                        if (m->draw_menu_extra_before_values())
                            m->draw_menu_extra();
                        bool section_collapsed = false;
                        m->apply([&](ConfigValue* c) {
                            if (c->is_hidden_in_owner_menu())
                                return;
                            if (m->name == "ESP" && c->is_menu_section()) {
                                // MenuSectionValue marks a run of values in the
                                // module's registration order. Inactive ESP runs
                                // start folded; a user click records either state.
                                const std::string section_id = "SECTION:" + m->name
                                    + ":" + c->get_config_key();
                                section_collapsed = card_fold::get_or(section_id,
                                    !c->is_menu_section_active());
                                const ImVec2 section_min = ImGui::GetCursorScreenPos();
                                const float section_height = ImGui::GetTextLineHeight() + 7.f * sf;
                                const float section_width = ImGui::GetContentRegionAvail().x;
                                ImGui::PushID(section_id.c_str());
                                const bool section_clicked = ImGui::InvisibleButton("header",
                                    ImVec2(section_width, section_height));
                                const bool section_hovered = ImGui::IsItemHovered();
                                ImGui::PopID();
                                if (section_clicked) {
                                    section_collapsed = !section_collapsed;
                                    card_fold::set(section_id, section_collapsed);
                                }
                                const ImVec2 section_max = ImGui::GetItemRectMax();
                                ImDrawList* section_draw_list = ImGui::GetWindowDrawList();
                                if (section_hovered)
                                    section_draw_list->AddRectFilled(section_min, section_max,
                                        ImGui::GetColorU32(menu::with_alpha(menu::palette::accent2, 0.10f)),
                                        5.f * sf);
                                const std::string section_label = (section_collapsed ? "+ " : "- ")
                                    + imgui_addons::label_text(c->get_imgui_title());
                                section_draw_list->AddText(ImVec2(section_min.x + 4.f * sf,
                                    section_min.y + 3.f * sf),
                                    ImGui::GetColorU32(c->is_menu_section_active()
                                        ? menu::palette::accent2 : menu::palette::muted),
                                    section_label.c_str());
                                const ImU32 status_colour = ImGui::GetColorU32(c->is_menu_section_active()
                                    ? menu::palette::accent : menu::palette::line);
                                section_draw_list->AddCircleFilled(ImVec2(section_max.x - 8.f * sf,
                                    (section_min.y + section_max.y) * 0.5f), 2.5f * sf, status_colour);
                                return;
                            }
                            if (section_collapsed)
                                return;
                            // Changed-from-default, marked in the gutter
                            // after the row has drawn. Computed before the
                            // draw (is_changed() reads the live value) and
                            // consumed after, because the gutter position is
                            // the row top, which only exists before the row
                            // advances the cursor.
                            const bool changed = c->is_changed();
                            const ImVec2 row_top = ImGui::GetCursorScreenPos();
                            c->draw();
                            if (changed)
                                draw_changed_marker(c, row_top);
                        });
                        if (!m->draw_menu_extra_before_values())
                            m->draw_menu_extra();
                    });
                };

                set_work_cursor(ImVec2(content_x, content_top));
                ImGui::BeginChild("##col1", ImVec2(col_w, content_h), false);
                bool switched = false;

                // Close column 1 and open column 2. Factored out because the
                // Raid Dashboard needs to perform the same switch from two
                // places (drawn above Quick access, and again at the pinned
                // boundary). Read after the card loop as well, to decide whether
                // column 2 is still open when the hotkeys panel is drawn.
                auto split_to_second_column = [&]() {
                    if (switched) return;
                    switched = true;
                    ImGui::EndChild();
                    set_work_cursor(ImVec2(content_x + col_w + col_gap, content_top));
                    ImGui::BeginChild("##col2", ImVec2(col_w, content_h), false);
                };

                {
                    // apply_all, NOT apply. apply() skips modules whose
                    // is_active() is false, and is_active() means "wants to do
                    // work" -- it is computed from the module's own toggles. Using
                    // it here meant a module with every toggle off removed its own
                    // card, taking the only control that could turn it back on with
                    // it. Minimap hit this permanently: is_active() is
                    // `radar->get_value()` and `radar` defaults to false, so on a
                    // default config the card never drew and the radar could never
                    // be enabled. ESP and Chams have the same trap waiting for
                    // anyone who turns off every sub-toggle.
                    // PARTITION, THEN DRAW.
                    //
                    // The card list is built first and the column boundary resolved
                    // from it, so the loop below has no per-card layout branch at all.
                    std::vector<Module*> cards;
                    ModuleManager::get_instance()->apply_all([&](Module* m) {
                        if (menu_group_for_module(m) != selected_group) return;
                        cards.push_back(m);
                    });

                    std::vector<std::string_view> card_names;
                    card_names.reserve(cards.size());
                    for (Module* m : cards)
                        card_names.emplace_back(m->name);

                    column_layout::Partition part =
                        column_layout::partition(group_representative(selected_group), card_names);
                    if (home_area) {
                        // Battle opens with Raid Dashboard + Quick access in
                        // column one; every other Battle card starts column two.
                        part.pinned = true;
                        part.left_count = 1;
                    }

                    int drawn = 0;
                    if (home_area) {
                        // The dashboard's own settings come first. Quick access is
                        // a compact navigator below it, not a second Favorites
                        // panel: Favorites remains the only place that renders
                        // live toggle controls on this tab.
                        for (Module* m : cards)
                            if (m->name == "Raid Dashboard") {
                                draw_card(m);
                                ++drawn;
                                break;
                            }

                        draw_card_frame("quick_access", i18n::tr("quick_access_title").c_str(), [&]() {
                            int enabled_toggle_count = 0;
                            for (CheckboxValue* toggle : CheckboxValue::all_toggles())
                                if (toggle && toggle->get_value()) ++enabled_toggle_count;

                            int changed_setting_count = 0;
                            mm->apply_all([&](Module* module) {
                                module->apply([&](ConfigValue* value) {
                                    if (!value->is_hidden_in_owner_menu() && value->is_changed())
                                        ++changed_setting_count;
                                });
                            });

                            ImGui::TextColored(palette::accent2,
                                i18n::tr("toggles_on_count_fmt").c_str(), enabled_toggle_count);
                            ImGui::SameLine();
                            ImGui::TextDisabled(
                                i18n::tr("changed_settings_count_fmt").c_str(), changed_setting_count);
                            ImGui::Dummy(ImVec2(0, 4.f * sf));

                            const float button_width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
                            auto jump_to_card = [&](const char* label, MenuGroup group, const char* card) {
                                if (ImGui::Button(label, ImVec2(button_width, 0.f))) {
                                    select_group(group);
                                    card_fold::set(card, false);
                                    nav_target_card = card;
                                    nav_target_pending = true;
                                }
                            };
                            jump_to_card(i18n::tr("quick_esp").c_str(), MenuGroup::Visuals, "ESP");
                            ImGui::SameLine();
                            jump_to_card(i18n::tr("quick_loot").c_str(), MenuGroup::Battle, "Loot Teleporter");
                            jump_to_card(i18n::tr("quick_map").c_str(), MenuGroup::Visuals, "Big Map");
                            ImGui::SameLine();
                            jump_to_card(i18n::tr("quick_hotkeys").c_str(), MenuGroup::Settings, "hotkeys");
                        });
                    }

                    for (Module* m : cards)
                    {
                        // Raid Dashboard drew above Quick access. It still counts
                        // toward the partition, so Testing remains left and
                        // Anti-AFK starts the right column.
                        if (home_area && m->name == "Raid Dashboard") continue;

                        // The pinned boundary: everything from here on is column 2.
                        if (part.pinned && drawn == part.left_count)
                            split_to_second_column();

                        draw_card(m);
                        // The height heuristic, for tabs with no pinned boundary -- and never
                        // for a card the table keeps left. On a pinned tab the split
                        // is already decided, so this cannot move it.
                        if (!part.pinned && !settings_group && !switched
                            && !column_layout::suppress_heuristic(group_representative(selected_group), m->name)
                            && ImGui::GetCursorPosY() >= content_h * 0.5f)
                            split_to_second_column();

                        ++drawn;
                    }
                }
                // Keep key assignments reachable from the Raid Dashboard as
                // well as the hidden legacy Config page.
                //
                // `switched` decides who owns column 2. If the loop above already
                // called split_to_second_column() -- which it does on every tab
                // that has an explicit boundary, and on any tab where the
                // 50%-height fallback fired -- then column 2 is STILL OPEN and
                // the hotkeys panel belongs inside it. Column 1 is only still open
                // when nothing split, and that is the only case that needs
                // closing and re-opening here.
                //
                // The previous unconditional EndChild() + BeginChild("##col2")
                // opened column 2 twice under the same ID in one frame. Whether
                // that discards the first block's cards depends on ImGui's
                // child-window reuse, which is not something to leave resting on
                // a guess: `##col1`/`##col2` are used nowhere else and no ID is
                // saved across them, so honouring `switched` is both correct and
                // free.
                if (settings_group)
                {
                    if (!switched)
                    {
                        ImGui::EndChild();                 // close column 1
                        set_work_cursor(ImVec2(content_x + col_w + col_gap, content_top));
                        ImGui::BeginChild("##col2", ImVec2(col_w, content_h), false);
                    }
                    set_draw_stage("hotkeys panel");
                    draw_card_frame("hotkeys", i18n::tr("hotkeys_sec").c_str(), []() { hotkeys::draw_panel(); });
                    ImGui::EndChild();
                }
                else
                {
                    ImGui::EndChild();                     // close column 1
                }
            }
            ImGui::End();
            ImGui::PopStyleColor(); // Window border tint
            ImGui::PopStyleVar(4); // Alpha, WindowPadding, WindowRounding, WindowBorderSize
        }

        // The palette is its own window, above the menu and outside it. It
        // survives the close animation's tail (the same reason the menu
        // does), but never outlives the menu itself: draw_imgui going false
        // through the header's close button does not touch qs_open.
        if (qs_open && !draw_imgui)
            qs_open = false;
        if (qs_open)
            draw_quick_search_palette();
        // The arrival glow decays here rather than in the card frame so it
        // advances even on frames the target card is not drawn (a folded
        // tab, or the one frame between the jump and the redraw).
        nav_target_glow = (std::max)(nav_target_glow - ImGui::GetIO().DeltaTime / 0.9f, 0.f);

        // listen to menu key
        //
        // The EDGE is read every frame, whether or not it is allowed to act: the
        // low-order bit means "pressed since the previous call to
        // GetAsyncKeyState", so skipping the call while another application has
        // focus leaves the bit set and the menu would pop open on the first frame
        // after focus came back -- a delayed version of the same bug.
        //
        // Requiring focus is the same rule hotkeys::tick() applies: this read is
        // process-global, so an Insert typed into another application used to
        // open the menu over it.
        const bool insert_edge = (GetAsyncKeyState(VK_INSERT) & 1) != 0;
        if (insert_edge && hotkeys::this_process_is_foreground())
        {
            draw_imgui = !draw_imgui;
            // The palette belongs to an open menu; hiding the menu without
            // it would leave the next Insert press opening the menu behind
            // a palette nobody can see the reason for.
            qs_open = qs_open && draw_imgui;
        }

        if (mm->appearance_module) mm->appearance_module->draw_preview();

        // draw overlay
        //
        // This runs EVERY FRAME, whether or not the menu is open, and it is outside the
        // window block above -- which is why it is worth naming per module. Every
        // draw_overlay() currently returns early when !is_in_raid, but the overlay's
        // raid-boundary cleanups are exactly the kind of code that ends up in here, and
        // "menu::draw" as the stage name cannot tell you which module it was.
        auto draw_list = ImGui::GetBackgroundDrawList();
        ModuleManager::get_instance()->apply([draw_list](Module* m) {
            set_draw_stage_overlay(m->name.c_str());
            m->draw_overlay(draw_list);
        });
        set_draw_stage("menu::draw");
    }
} // namespace menu
