// Coverage for TarkovAddons/module/item_presets.h -- which builds the spawner
// offers for the item that is selected, and which build a chosen row means.
//
// WHY THIS CASE EXISTS
// --------------------
// The spawner has only ever produced ONE build per template: ItemFactory.
// GetPresetItem clones `_itemPresets[templateId]`, a dictionary with one entry
// per template, so the first preset in the profile's list is the only one that
// can ever appear. The dropdown added for the 2026-11-01 report ("wire in
// choosing to spawn a specific template if there are more than one") turns
// `_itemNamedPresets` into rows, and the two things that can go wrong are both
// silent:
//
//   * the wrong rows are offered -- every template's builds in one list, or a
//     nameless preset drawn as an empty line -- and the player picks something
//     the selected item id does not name;
//   * a row maps back to the WRONG source index, and the spawn quietly builds a
//     different weapon than the one that was clicked. That is the failure this
//     case exists for: the option index and the game's list index are two
//     different numbers for every row after the default, so an off-by-one
//     produces a real item with real mods -- just not the chosen one.
//
// WHAT THE ASSERTIONS PROTECT
// ---------------------------
//   - Option 0 is always the default, is never mistaken for a preset
//     (source_index -1), and is the only row when nothing is selected or the
//     template has no named builds.
//   - Only the selected template's builds appear, in the game's order.
//   - A nameless preset is not offered; a NAMED one next to it still is.
//   - A stock build's Name is its own MongoID; it reads as the game's own
//     composed label ("AK-74N Stock build"), while `name` keeps the raw id so
//     the spawn-time re-verification still matches the list entry. A name the
//     player chose beats the fallback; an id-shaped name with no composed
//     label is not offered.
//   - Duplicate names get distinct labels, both reachable, and the first keeps
//     the plain name. Including the case a plain suffix would collide with: a
//     preset literally named "AK (2)" beside two "AK" builds.
//   - source_index_at() returns the game's index, not the dropdown's, and
//     fails closed (-1) on any index the row list no longer has.
//
// NEGATIVE-CONTROLLED 2026-11-01, three mutations of item_presets.h, each
// failing by name:
//   - drop the template_id comparison (every template's builds appear)
//   - drop the empty-name skip (a nameless row is offered)
//   - return dropdown_index from source_index_at (the second row spawns the
//     first build)
//
// Negative-controlled again the same day for the stock-build labelling, two
// further mutations, each failing by name:
//   - show `name` regardless of shape (the id-shaped name is shown as the id)
//   - carry the chosen label, not the raw name, in option::name (the spawn
//     re-verification no longer sees the list entry's Name)
//
// item_presets.h is header-only over <string>/<vector> -- no IL2CPP, no ImGui,
// no Win32 -- so this case is PORTABLE.

#include <iostream>
#include <string>
#include <vector>

#include "../../TarkovAddons/module/item_presets.h"

namespace ip = item_presets;

static int g_pass = 0;
static int g_fail = 0;

static void check(const bool condition, const char* what) {
    if (condition) ++g_pass;
    else {
        ++g_fail;
        std::cout << "  FAIL: " << what << "\n";
    }
}

static ip::named_preset preset(const char* name, const char* template_id, const int source_index,
    const char* fallback = "") {
    ip::named_preset p;
    p.name = name;
    p.fallback = fallback;
    p.template_id = template_id;
    p.source_index = source_index;
    return p;
}

static const char* const kAk = "5ac66d9b5acfc4001633997a";
static const char* const kM4 = "5447a9cd4bdc2dbd208b4567";

int main() {
    // ---- 1. The default row -----------------------------------------------
    {
        const std::vector<ip::option> rows = ip::options_for(kAk, {}, "game default");
        check(rows.size() == 1, "no named build means exactly one row");
        check(rows[0].label == "game default", "that row is labelled with the caller's text");
        check(rows[0].source_index == -1, "the default row selects no build");
        check(rows[0].name.empty(), "the default row is not a preset");
    }

    // ---- 2. Only the selected template, in the game's order ---------------
    {
        const std::vector<ip::named_preset> all = {
            preset("AK stock", kAk, 4),
            preset("M4 custom", kM4, 5),
            preset("AK custom", kAk, 6),
        };
        const std::vector<ip::option> rows = ip::options_for(kAk, all, "game default");
        check(rows.size() == 3, "the default plus the two AK builds, and not the M4");
        check(rows[1].label == "AK stock", "the first AK build comes first");
        check(rows[2].label == "AK custom", "the second AK build follows the game's order");
        check(rows[1].source_index == 4 && rows[2].source_index == 6,
            "each row carries the game's own index, gaps and all");

        const std::vector<ip::option> m4 = ip::options_for(kM4, all, "game default");
        check(m4.size() == 2 && m4[1].label == "M4 custom",
            "selecting the other template offers only its build");
    }

    // ---- 3. Nothing selected ----------------------------------------------
    {
        const std::vector<ip::named_preset> all = {preset("AK stock", kAk, 0)};
        check(ip::options_for("", all, "game default").size() == 1,
            "an empty template id offers the default only, not every build");
    }

    // ---- 4. Nameless and missing names ------------------------------------
    {
        const std::vector<ip::named_preset> all = {
            preset("", kAk, 0),
            preset("AK stock", kAk, 1),
            preset("", kAk, 2),
        };
        const std::vector<ip::option> rows = ip::options_for(kAk, all, "game default");
        check(rows.size() == 2, "nameless builds are not offered, the named one is");
        check(rows[1].source_index == 1, "the offered build keeps its own index past the skipped ones");
    }

    // ---- 5. Duplicate names stay reachable and distinguishable ------------
    {
        const std::vector<ip::named_preset> all = {
            preset("AK", kAk, 0),
            preset("AK", kAk, 1),
            preset("AK", kAk, 2),
        };
        const std::vector<ip::option> rows = ip::options_for(kAk, all, "game default");
        check(rows.size() == 4, "three builds with one name are three rows");
        check(rows[1].label == "AK", "the first keeps the plain name");
        check(rows[2].label == "AK (2)" && rows[3].label == "AK (3)",
            "the second and third are numbered");
        check(rows[1].source_index == 0 && rows[2].source_index == 1 && rows[3].source_index == 2,
            "the numbered rows still map to their own builds");
    }

    // ---- 6. A suffix that a real name already uses ------------------------
    {
        // "AK (2)" is a name the player may have typed; the third row must not
        // be given a label the second row already reads.
        const std::vector<ip::named_preset> all = {
            preset("AK", kAk, 0),
            preset("AK (2)", kAk, 1),
            preset("AK", kAk, 2),
        };
        const std::vector<ip::option> rows = ip::options_for(kAk, all, "game default");
        check(rows.size() == 4, "all three builds are offered");
        check(rows[1].label == "AK" && rows[2].label == "AK (2)",
            "the build named AK and the build named AK (2) keep their names");
        check(rows[3].label == "AK (3)", "the second AK build skips the taken label");
        for (std::size_t i = 0; i < rows.size(); ++i)
            for (std::size_t j = i + 1; j < rows.size(); ++j)
                check(rows[i].label != rows[j].label, "every row label is unique");
    }

    // ---- 7. The index mapping, which is the silent one --------------------
    {
        const std::vector<ip::named_preset> all = {
            preset("AK stock", kAk, 7),
        };
        const std::vector<ip::option> rows = ip::options_for(kAk, all, "game default");
        check(ip::source_index_at(rows, 0) == -1, "the default row selects no build");
        check(ip::source_index_at(rows, 1) == 7,
            "row 1 selects the game's index 7, not index 1");
        check(ip::source_index_at(rows, 2) == -1, "a row past the end falls back to the default");
        check(ip::source_index_at(rows, -1) == -1, "a negative row falls back to the default");
        check(ip::source_index_at({}, 0) == -1, "an empty row list falls back to the default");
    }

    // ---- 8. Stock builds: the id in Name is a label, not a display --------
    // Stock builds carry their own MongoID in Name; the game composes
    // "ShortName Stock build" instead of showing the id (see the header).
    {
        const char* const kIdAk = "5ebbff0841a637322117a5fb";
        const char* const kIdM4 = "618aaf656bbeff39ad4acf0c";

        check(ip::detail::looks_like_mongo_id(kIdAk), "a 24-hex stock-build id is recognized");
        check(ip::detail::looks_like_mongo_id("5EBBFF0841A637322117A5FB"), "hex case does not matter");
        check(!ip::detail::looks_like_mongo_id("5ebbff0841a637322117a5f"), "23 characters is not an id");
        check(!ip::detail::looks_like_mongo_id("5ebbff0841a637322117a5fbb"), "25 characters is not an id");
        check(!ip::detail::looks_like_mongo_id("5ebbff0841a637322117a5fz"), "a non-hex character is not an id");
        check(!ip::detail::looks_like_mongo_id(""), "an empty name is not an id");
        check(!ip::detail::looks_like_mongo_id("AK stock"), "a real build name is not an id");

        // An id-shaped name reads as the composed label, and the raw id stays
        // in `name` so the spawn-time re-verification matches the list entry.
        const std::vector<ip::named_preset> all = {
            preset(kIdAk, kAk, 0, "AK-74N Stock build"),
            preset("AK suppressed", kAk, 1, "AK-74N Stock build"),
        };
        const std::vector<ip::option> rows = ip::options_for(kAk, all, "game default");
        check(rows.size() == 3, "the stock build and the custom build are both offered");
        check(rows[1].label == "AK-74N Stock build", "the id-shaped name reads as the composed label");
        check(rows[1].name == kIdAk, "the raw id stays in `name` for the spawn check");
        check(rows[2].label == "AK suppressed", "a name the player chose beats the fallback");
        check(rows[1].source_index == 0 && rows[2].source_index == 1,
            "the relabelled rows still map to their own builds");

        // Two stock builds of one template (default + folded variant) compose
        // the SAME label; the suffix keeps the second reachable.
        const std::vector<ip::named_preset> dup = {
            preset(kIdAk, kAk, 0, "AK-74N Stock build"),
            preset("5bbf1c5a88a45017bb03d7aa", kAk, 1, "AK-74N Stock build"),
        };
        const std::vector<ip::option> rows2 = ip::options_for(kAk, dup, "game default");
        check(rows2.size() == 3 && rows2[1].label == "AK-74N Stock build"
            && rows2[2].label == "AK-74N Stock build (2)",
            "two stock builds with one composed label are numbered, not collapsed");

        // Nothing readable to show: no fallback composed, no row.
        const std::vector<ip::named_preset> bare = {preset(kIdM4, kM4, 3, "")};
        check(ip::options_for(kM4, bare, "game default").size() == 1,
            "an id-shaped name with no composed label is not offered");
    }

    std::cout << "item_presets: " << g_pass << " passed, " << g_fail << " failed\n";
    return g_fail == 0 ? 0 : 1;
}
