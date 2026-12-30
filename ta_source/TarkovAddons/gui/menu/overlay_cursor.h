#pragma once
#include "imgui.h"

namespace menu {
// An overlay can restore a cursor past the last item's bounds because the
// saved position includes row spacing. Register that position before a table
// cell or window ends, without adding another row of spacing.
inline void restore_overlay_cursor(const ImVec2& position) {
    ImGui::SetCursorScreenPos(position);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.f, 0.f));
    ImGui::Dummy(ImVec2(0.f, 0.f));
    ImGui::PopStyleVar();
    ImGui::SetCursorScreenPos(position);
}
}
