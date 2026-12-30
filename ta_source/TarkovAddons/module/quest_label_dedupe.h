#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

// WHICH markers share a label, and WHICH of a quest's markers keeps the label.
//
// Why this is its own header, and not a dozen lines inside EspModule.cpp
// -----------------------------------------------------------------------
// EspModule.cpp needs IL2CPP, ImGui and the whole module tree, so a test
// could only ever exercise a COPY of this decision -- and a copy is a copy
// that drifts from the code that ships. This is arithmetic, so it lives
// here and tools/harness compiles the real thing (test_quest_label_dedupe.cpp).
// Same split as changed_marker_layout.h, card_fold_state.h and
// column_layout.h, for the same reason.
//
// THE DEFECT
// -----------
// The quest overlay groups the POIs of one quest by POSITION AND NAME
// (EspModule::quest_poi_group_key), so an objective that offers several places
// became several groups -- and each group drew its own label, so "place the
// item in one of the locations" labelled every location as a separate
// objective. Grouping by CONDITION (group_key below) is what makes an
// objective one label, anchored on its nearest visible marker.
//
// The other half of the same defect: several objectives at ONE place. Those
// are different conditions and must all survive (their descriptions are
// different), but their labels land on top of each other. The rule below
// folds them into one label and carries every description over, so the place
// shows one legible label listing all of its objectives.
//
// A quest with two objectives genuinely apart keeps two labels, at their own
// places, in their own colours.
//
// THE RULE
// --------
// One label per quest, EXCEPT where the markers are genuinely different
// places. A marker whose label would land on top of another label of the
// same quest is suppressed; the label that survives is the one on the
// NEAREST marker, so the surviving colour and position do not change from
// frame to frame. A quest with two markers far apart keeps two labels.
//
// The suppressed marker's DESCRIPTIONS are not dropped -- they are carried
// over to the label that survives. An objective's text is information, and
// the overlap was a layout problem, not a reason to hide it.
//
// THE RADIUS
// ----------
// The test is on the label CENTRES, not on the label rectangles. A quest
// label is wide -- "[QUEST] [369m] III-VisWisher" is a couple of hundred
// pixels -- and two labels of one quest a hundred pixels apart DO overlap as
// rectangles while remaining perfectly readable as two labels. What has to
// be caught is the case where they land on top of each other and read as
// one broken label, which is a handful of pixels.
namespace quest_labels {

    // One marker of one quest: where its label lands, and how far it is.
    struct marker {
        float x = 0.f;
        float y = 0.f;
        float distance = 0.f;
    };

    // What happens to one marker's label.
    struct entry {
        // True when this marker keeps the label.
        bool keeps_label = false;
        // When it does not, the index of the marker whose label it folded
        // into. Only meaningful when keeps_label is false.
        size_t folds_into = 0;
    };

    struct result {
        // The marker indices, NEAREST FIRST. This is also the draw order.
        std::vector<size_t> order;
        // Parallel to the INPUT order, not to `order`.
        std::vector<entry> entries;
    };

    // The radius, in pixels, within which two labels of one quest are the
    // same label. Scaled by the UI scale factor by the caller.
    inline constexpr float default_radius = 18.f;

    // Which POIs share one marker, and therefore one label.
    //
    // An OBJECTIVE owns its POIs. A place condition can offer several triggers
    // ("place it in one of these locations"), and they are one objective: one
    // label, anchored by the caller on the nearest VISIBLE one. A find
    // objective can have one POI per matching ground item; it is still one
    // label, and the items themselves stay as separate map markers.
    //
    // A POI with no condition keeps the old rule -- name, kind and the spot
    // rounded to 10 cm -- so a caller that has no objective identity does not
    // collapse unrelated markers into one.
    inline std::string group_key(const void* condition, const float x, const float y,
                                 const float z, const std::string& name, const int kind) {
        char buf[320];
        if (condition)
            snprintf(buf, sizeof(buf), "C%p|%s|%d", condition, name.c_str(), kind);
        else
            snprintf(buf, sizeof(buf), "P%d|%d|%d|%s|%d",
                     static_cast<int>(x * 10.f), static_cast<int>(y * 10.f),
                     static_cast<int>(z * 10.f), name.c_str(), kind);
        return buf;
    }

    inline result plan(const std::vector<marker>& markers, const float radius) {
        result out{};
        out.entries.resize(markers.size());
        out.order.reserve(markers.size());

        for (size_t i = 0; i < markers.size(); ++i)
            out.order.push_back(i);

        // Nearest first, with the position as the tie-break so the order is
        // total and does not depend on the input order. An unordered_map's
        // iteration order is not stable across frames, and a label that
        // changes colour as the hash buckets reshuffle is worse than the
        // overlap this exists to remove.
        std::sort(out.order.begin(), out.order.end(),
                  [&markers](const size_t a, const size_t b) {
                      if (markers[a].distance != markers[b].distance)
                          return markers[a].distance < markers[b].distance;
                      if (markers[a].x != markers[b].x) return markers[a].x < markers[b].x;
                      return markers[a].y < markers[b].y;
                  });

        // The markers whose label has been kept, in the order they were
        // kept. A marker is folded into the FIRST kept label it overlaps,
        // which is the nearest one -- so a chain of three overlapping
        // markers all fold into the nearest of the three, and not into the
        // middle one, which has no label of its own.
        std::vector<size_t> kept;
        for (const size_t index : out.order) {
            bool folded = false;
            for (const size_t k : kept) {
                const bool near_x = std::abs(markers[index].x - markers[k].x) < radius;
                const bool near_y = std::abs(markers[index].y - markers[k].y) < radius;
                if (!near_x || !near_y) continue;
                out.entries[index].folds_into = k;
                folded = true;
                break;
            }
            if (folded) continue;
            out.entries[index].keeps_label = true;
            kept.push_back(index);
        }

        return out;
    }

} // namespace quest_labels
