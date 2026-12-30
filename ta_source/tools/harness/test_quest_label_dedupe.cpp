// Which of a quest's markers keeps the label.
//
// The logic under test is INCLUDED from the tree rather than reimplemented
// here: TarkovAddons/module/quest_label_dedupe.h is header-only, has no
// IL2CPP/ImGui/Win32 dependency, and is linked for real. That is the point
// of it living in its own header -- a copy of the rule in a test is a copy
// that drifts from the rule that ships.
//
// THE DEFECT THIS EXISTS FOR
// ---------------------------
// The quest overlay groups the POIs of one quest by POSITION AND NAME, so an
// objective that offered several places became several groups, and each group
// drew its own label -- "place the item in one of the locations" labelled every
// location as a separate objective. group_key() is that decision now: an
// OBJECTIVE owns its markers, so a multi-place objective is one label anchored
// on its nearest visible marker.
//
// Several objectives at ONE place are the mirror image. They arrive as separate
// groups (different conditions -- and they must, because their descriptions
// differ), but their labels land on top of each other, which is what plan()
// folds.
//
// WHAT IS ASSERTED HERE
// ---------------------
//   * two labels of one quest that land on top of each other become ONE
//     label, and the far one folds into the near one;
//   * two labels of one quest that are genuinely far apart stay TWO;
//   * the label that survives is the one on the NEAREST marker, whatever
//     order the markers arrive in -- an unordered_map's iteration order is
//     not stable across frames, and a label that changes colour as the hash
//     buckets reshuffle is worse than the overlap;
//   * a chain of three overlapping markers all fold into the NEAREST of the
//     three, not into the middle one, which has no label of its own;
//   * the plan's order is nearest first, and it is a total order (the
//     position breaks a distance tie) so the result never depends on the
//     input order;
//   * group_key keys on the OBJECTIVE: one condition at three places is one
//     group, two conditions at one place are two.
//
// NEGATIVE-CONTROLLED 2026-11-07: keying group_key on the POSITION instead of
// the condition fails "the same condition at two places is one group" -- that
// is symptom one, a multi-place objective labelled once per place. The mirror
// (dropping the objective from quest_place_spots' marker key) is controlled in
// test_quest_place_spots.cpp.

#include "../../TarkovAddons/module/quest_label_dedupe.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {
    int checks = 0;
    int failures = 0;
} // namespace

#define CHECK(cond, what)                                                       \
    do {                                                                        \
        ++checks;                                                               \
        if (cond) { printf("  ok:   %s\n", what); }                              \
        else { ++failures; printf("  FAIL: %s\n", what); }                       \
    } while (0)

using quest_labels::marker;

int main() {
    constexpr float R = quest_labels::default_radius;

    printf("quest labels: one marker keeps its label\n");
    {
        const std::vector<marker> markers{{100.f, 200.f, 30.f}};
        const auto laid = quest_labels::plan(markers, R);
        CHECK(laid.entries.size() == 1, "one entry per marker");
        CHECK(laid.entries[0].keeps_label, "the only marker keeps its label");
        CHECK(laid.order.size() == 1 && laid.order[0] == 0, "and it is in the order");
    }

    printf("quest labels: two labels on top of each other become one\n");
    {
        // Two pixels apart, the case from the screenshot.
        const std::vector<marker> markers{{400.f, 300.f, 369.f}, {402.f, 301.f, 369.2f}};
        const auto laid = quest_labels::plan(markers, R);
        const int keepers = [&] {
            int n = 0;
            for (const auto &e : laid.entries)
                if (e.keeps_label) ++n;
            return n;
        }();
        CHECK(keepers == 1, "exactly one label is drawn");
        CHECK(laid.entries[0].keeps_label, "the NEAREST one keeps it");
        CHECK(!laid.entries[1].keeps_label, "the other one does not");
        CHECK(laid.entries[1].folds_into == 0, "and it folds into the one that kept it");
    }

    printf("quest labels: two labels far apart stay two\n");
    {
        // A quest with two markers in genuinely different places keeps both
        // labels -- the player has to go to both.
        const std::vector<marker> markers{{400.f, 300.f, 100.f}, {900.f, 700.f, 140.f}};
        const auto laid = quest_labels::plan(markers, R);
        CHECK(laid.entries[0].keeps_label, "the near marker keeps its label");
        CHECK(laid.entries[1].keeps_label, "the far marker keeps its label too");
    }

    printf("quest labels: the nearest keeps the label, whatever the input order\n");
    {
        // The input order is the hash order, which is not stable across
        // frames. The FAR marker is FIRST here, and must still lose -- the
        // two are two pixels apart, which is the case that has to fold.
        const std::vector<marker> markers{{402.f, 301.f, 369.2f}, {400.f, 300.f, 369.f}};
        const auto laid = quest_labels::plan(markers, R);
        CHECK(laid.entries[1].keeps_label, "the near marker keeps its label");
        CHECK(!laid.entries[0].keeps_label, "the far one does not, even though it came first");
        CHECK(laid.entries[0].folds_into == 1, "and it folds into the near one");
    }

    printf("quest labels: the order is nearest first\n");
    {
        const std::vector<marker> markers{{900.f, 700.f, 140.f}, {400.f, 300.f, 100.f}, {600.f, 500.f, 120.f}};
        const auto laid = quest_labels::plan(markers, R);
        CHECK(laid.order.size() == 3, "every marker is in the order");
        CHECK(laid.order[0] == 1, "nearest first");
        CHECK(laid.order[1] == 2, "then the middle one");
        CHECK(laid.order[2] == 0, "then the farthest");
    }

    printf("quest labels: a chain of three folds into the nearest\n");
    {
        // A, B and C in a line, each within the radius of the next AND of
        // the first. The middle one has no label of its own, so the far one
        // must NOT fold into it -- it has to reach the one that actually
        // kept a label.
        const std::vector<marker> markers{{100.f, 100.f, 50.f}, {108.f, 100.f, 60.f}, {116.f, 100.f, 70.f}};
        const auto laid = quest_labels::plan(markers, R);
        CHECK(laid.entries[0].keeps_label, "the nearest keeps the label");
        CHECK(!laid.entries[1].keeps_label, "the middle one does not");
        CHECK(!laid.entries[2].keeps_label, "the far one does not either");
        CHECK(laid.entries[1].folds_into == 0, "the middle one folds into the nearest");
        CHECK(laid.entries[2].folds_into == 0, "and so does the far one -- not into the middle one");
    }

    printf("quest labels: a marker outside the radius of every kept label keeps its own\n");
    {
        // The mirror of the chain: A and B overlap, C overlaps B but NOT A.
        // C is 20 pixels from A and the radius is 18, so C's label does not
        // land on A's -- it is a separate label, and it keeps its own.
        const std::vector<marker> markers{{100.f, 100.f, 50.f}, {110.f, 100.f, 60.f}, {120.f, 100.f, 70.f}};
        const auto laid = quest_labels::plan(markers, R);
        CHECK(laid.entries[0].keeps_label, "the nearest keeps the label");
        CHECK(!laid.entries[1].keeps_label, "the middle one folds in");
        CHECK(laid.entries[2].keeps_label, "the far one is clear of the kept label and keeps its own");
    }

    printf("quest labels: the radius decides\n");
    {
        // Exactly at the radius is NOT overlapping, because the test is
        // strict. That matters: the radius is a threshold, and a marker
        // sitting exactly on it is a different place.
        const std::vector<marker> markers{{100.f, 100.f, 50.f}, {100.f + R, 100.f, 60.f}};
        const auto laid = quest_labels::plan(markers, R);
        CHECK(laid.entries[0].keeps_label, "the first keeps its label");
        CHECK(laid.entries[1].keeps_label, "and one exactly at the radius keeps its own");

        const std::vector<marker> just_inside{{100.f, 100.f, 50.f}, {100.f + R - 0.5f, 100.f, 60.f}};
        const auto inside = quest_labels::plan(just_inside, R);
        CHECK(!inside.entries[1].keeps_label, "one just inside the radius folds in");
    }

    printf("quest labels: a zero radius folds nothing\n");
    {
        const std::vector<marker> markers{{100.f, 100.f, 50.f}, {100.f, 100.f, 60.f}};
        const auto laid = quest_labels::plan(markers, 0.f);
        CHECK(laid.entries[0].keeps_label, "the first keeps its label");
        CHECK(laid.entries[1].keeps_label, "and with no radius, the second keeps its own");
    }

    printf("quest labels: one objective is one group, wherever its markers land\n");
    {
        // A place condition offering three locations: three markers, one
        // objective, one label. Where the label is anchored is the caller's
        // job; what matters here is that the three are one group.
        const int condition = 0;
        const int other_condition = 0;
        const std::string one = quest_labels::group_key(&condition, 10.f, 0.f, 20.f, "quest_a", 2);
        const std::string two = quest_labels::group_key(&condition, 40.f, 0.f, 20.f, "quest_a", 2);
        CHECK(one == two, "the same condition at two places is one group");

        // The mirror image: two conditions at ONE place are two objectives.
        // Both must reach the label, so their descriptions both survive.
        const std::string three = quest_labels::group_key(&other_condition, 10.f, 0.f, 20.f, "quest_a", 2);
        CHECK(one != three, "two conditions at one place are two groups");

        // A POI with no condition falls back to name, kind and the spot
        // rounded to 10 cm, so a caller with no objective identity still
        // collapses the repeated reads of one marker.
        const std::string fallback = quest_labels::group_key(nullptr, 10.f, 0.f, 20.f, "quest_a", 2);
        CHECK(fallback == quest_labels::group_key(nullptr, 10.04f, 0.f, 20.f, "quest_a", 2),
              "without a condition, a 10 cm-equal spot is one group");
        CHECK(fallback != quest_labels::group_key(nullptr, 10.f, 0.f, 21.f, "quest_a", 2),
              "without a condition, a different spot is its own group");
        CHECK(fallback != quest_labels::group_key(nullptr, 10.f, 0.f, 20.f, "quest_b", 2),
              "without a condition, a different quest is its own group");
        CHECK(fallback != quest_labels::group_key(nullptr, 10.f, 0.f, 20.f, "quest_a", 0),
              "without a condition, a different kind is its own group");
    }

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
