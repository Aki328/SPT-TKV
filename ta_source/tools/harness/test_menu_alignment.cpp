#include <cstdio>
#include <string>
#include <vector>
#include "imgui.h"
#include "imgui_internal.h"
#include "../../TarkovAddons/gui/menu/imgui_addons.h"
#include "../../TarkovAddons/gui/menu/overlay_cursor.h"

namespace { float scale = 1.f; int checks = 0; int failures = 0; }
namespace menu {
float get_menu_scale_factor() { return scale; }
ImFont* get_mono_font() { return nullptr; }
}
namespace i18n {
std::string tr(const char* key) { return key; }
std::string tr(const std::string& key) { return key; }
}

static void check(bool condition, const char* message) {
    ++checks;
    if (!condition) { ++failures; std::printf("FAIL: %s at scale %.1f\n", message, scale); }
}

int main(int argc, char** argv) {
    const bool broken_cursor = argc > 1 && std::string(argv[1]) == "--negative-cursor";
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(3000, 6000);
    io.DeltaTime = 1.f / 60.f;
    // Keep ImGui's diagnostics active but report failures instead of aborting.
    io.ConfigErrorRecoveryEnableAssert = false;
    unsigned char* pixels; int w, h;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    const std::string long_label = "A long translated setting name that needs enough room beside its control##long";
    for (float zoom : {1.f, 1.5f, 2.f}) {
        scale = zoom;
        for (float width : {260.f, 360.f, 600.f}) {
            // The second frame exercises settled table and window geometry.
            for (int frame = 0; frame < 2; ++frame) {
                ImGui::NewFrame();
                ImGui::SetNextWindowPos(ImVec2(0, 0));
                ImGui::SetNextWindowSize(ImVec2(width * scale, 5500));
                ImGui::Begin("Alignment", nullptr, ImGuiWindowFlags_NoSavedSettings);
                ImGui::SetWindowFontScale(scale);
                const float card_left = ImGui::GetCursorScreenPos().x;
                const float card_width = ImGui::GetContentRegionAvail().x;
                ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(14 * scale, 6 * scale));
                if (ImGui::BeginTable("body", 1, ImGuiTableFlags_PadOuterX | ImGuiTableFlags_SizingStretchSame,
                    ImVec2(card_width, 0))) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    const float left = ImGui::GetCursorScreenPos().x;
                    const float right = left + ImGui::GetContentRegionAvail().x;
                    check(std::abs(left - card_left - 14 * scale) < 1.f, "left card padding");
                    check(std::abs(card_left + card_width - right - 14 * scale) < 1.f, "right card padding");
                    auto* draw = ImGui::GetWindowDrawList();
                    auto bounded = [&](const char* name, auto body) {
                        const int first = draw->VtxBuffer.Size;
                        body();
                        bool fits = true;
                        for (int i = first; i < draw->VtxBuffer.Size; ++i)
                            if (draw->VtxBuffer[i].pos.x < left - 1.5f || draw->VtxBuffer[i].pos.x > right + 1.5f)
                                fits = false;
                        if (!fits && failures < 4) {
                            float min_x = FLT_MAX, max_x = -FLT_MAX;
                            for (int i = first; i < draw->VtxBuffer.Size; ++i) {
                                min_x = (std::min)(min_x, draw->VtxBuffer[i].pos.x);
                                max_x = (std::max)(max_x, draw->VtxBuffer[i].pos.x);
                            }
                            std::printf("bounds %.1f..%.1f, vertices %.1f..%.1f\n", left, right, min_x, max_x);
                        }
                        check(fits, name);
                    };
                    float value = 0.5f;
                    int number = 25, selected = 0;
                    bool toggle = false, favorite = false;
                    std::string text = "example";
                    ImVec4 color(1, 1, 1, 1);
                    for (const std::string& label : {std::string("Short"), long_label}) {
                        ImGui::PushID(label.c_str());
                        bounded("label and numeric input stay inside the card", [&] {
                            imgui_addons::setting_label(imgui_addons::label_text(label), 130 * scale);
                            const ImVec2 label_end = ImGui::GetItemRectMax();
                            ImGui::InputFloat("##value", &value);
                            const ImVec2 input_start = ImGui::GetItemRectMin();
                            const ImVec2 input_end = ImGui::GetItemRectMax();
                            check(label_end.x <= input_start.x || label_end.y <= input_start.y,
                                "label does not overlap its input");
                            check(std::abs(input_end.x - right) < 1.5f, "numeric input is right aligned");
                            check(ImGui::GetCursorScreenPos().y >= (std::max)(label_end.y, input_end.y),
                                "next row starts below the label and input");
                        });
                        bounded("toggle stays inside the card", [&] {
                            const int first = draw->VtxBuffer.Size;
                            imgui_addons::checkbox(label, &toggle, false, false, false, &favorite);
                            const ImU32 label_color = ImGui::GetColorU32(menu::with_alpha(menu::palette::txt, 0.9f));
                            bool clear = true;
                            for (int i = first; i < draw->VtxBuffer.Size; ++i)
                                if (draw->VtxBuffer[i].col == label_color && draw->VtxBuffer[i].pos.x > right - 65 * scale)
                                    clear = false;
                            check(clear, "checkbox label does not overlap the star or toggle");
                        });
                        bounded("float slider and endpoint knobs fit", [&] { imgui_addons::slider_float_editable(label, &value, 0, 1); });
                        bounded("integer slider fits", [&] { imgui_addons::slider_int_editable(label, &number, 0, 100); });
                        bounded("plain slider fits", [&] { imgui_addons::slider_float(label, &value, 0, 1); });
                        bounded("textbox fits", [&] { imgui_addons::textbox(label, &text); });
                        bounded("integer input fits", [&] { imgui_addons::int_textbot(label, &number); });
                        bounded("color picker fits", [&] { imgui_addons::colorpicker(label, &color); });
                        bounded("dropdown fits", [&] { imgui_addons::select(label, &selected, {"First", "Second"}); });
                        bounded("wrapped action fits", [&] { imgui_addons::wrapped_button("##action", imgui_addons::label_text(label).c_str()); });
                        bounded("custom counter stays inside the card", [&] {
                            ImGui::PushTextWrapPos(0.f);
                            ImGui::TextUnformatted(imgui_addons::label_text(label).c_str());
                            ImGui::PopTextWrapPos();
                            const ImVec2 label_end = ImGui::GetItemRectMax();
                            imgui_addons::right_align(ImGui::CalcTextSize("12/34").x);
                            ImGui::TextUnformatted("12/34");
                            const ImVec2 count_start = ImGui::GetItemRectMin();
                            check(label_end.x <= count_start.x || label_end.y <= count_start.y,
                                "custom counter does not overlap its label");
                            check(std::abs(ImGui::GetItemRectMax().x - right) < 1.5f,
                                "custom counter is right aligned");
                        });
                        bounded("separator fits", [&] { ImGui::Separator(); });
                        ImGui::PopID();
                    }
                    // The widest knob must fit at both extremes of the track.
                    for (float end : {0.f, 1.f})
                        bounded("slider endpoint fits", [&] { imgui_addons::slider_float("Endpoint", &end, 0, 1); });
                    // A changed setting at the end of the table draws a gutter
                    // button, then restores the cursor including row spacing.
                    const ImVec2 row_top = ImGui::GetCursorScreenPos();
                    imgui_addons::slider_float("Last changed setting", &value, 0, 1);
                    const ImVec2 row_bottom = ImGui::GetCursorScreenPos();
                    ImGui::SetCursorScreenPos(ImVec2(row_top.x - 14 * scale, row_top.y));
                    ImGui::InvisibleButton("##changed", ImVec2(12 * scale, 18 * scale));
                    if (broken_cursor)
                        ImGui::SetCursorScreenPos(row_bottom);
                    else
                        menu::restore_overlay_cursor(row_bottom);
                    const ImVec2 restored = ImGui::GetCursorScreenPos();
                    check(restored.x == row_bottom.x && restored.y == row_bottom.y,
                        "reset marker preserves the next row position");
                    ImGui::EndTable();
                } else check(false, "card table was drawn");
                ImGui::PopStyleVar();
                ImGui::End();
                ImGui::Render();
                check(GImGui->ErrorCountCurrentFrame == 0,
                    "card with a final reset marker has no ImGui layout errors");
            }
        }
    }
    ImGui::DestroyContext();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
