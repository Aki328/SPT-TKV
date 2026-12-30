#pragma once
//
// item_presets -- which of the game's stored builds should the spawner use?
//
// THE DATA THIS COMES FROM. ItemFactory holds the player's saved builds in
// `_itemNamedPresets` (List<ItemFactory.ItemNamedPreset>): each entry is
// {Item @0x10, Children @0x18, Name @0x20}, built by SetItemPresets from the
// profile's `SavedPresets` (ItemFactory.txt:3482). `_itemPresets`
// (Dictionary<MongoID, Item>, field 0x20) holds ONE preset per template, keyed
// by the template id, and that single entry is what GetPresetItem clones today
// -- so the spawner has only ever produced one of a weapon's builds: whichever
// the profile listed last (SetItemPresets inserts with OverwriteExisting).
//
// WHY THE DEFAULT ROW EXISTS. The dictionary entry is the game's own answer for
// "what does this template look like", and it is what the spawner has always
// used. Removing it would change every existing spawn, so it stays as option 0
// and the named builds are additions after it.
//
// WHY A PRESET WITH NO NAME IS NOT OFFERED. Selection is carried as an index
// into the game's own list, so a nameless preset COULD be spawned -- but the
// row would read as an empty line, and a player who cannot tell two rows apart
// cannot choose between them. Offering something unnameable is worse than
// offering the default.
//
// WHY DUPLICATE NAMES STILL GET THEIR OWN ROWS. Two builds of one weapon may
// share a name; the game does not prevent it. Collapsing them would make the
// second unreachable, so the label is disambiguated ("AK-74N (2)") and the row
// keeps its own source index. Labels are therefore unique by construction.
//
// WHY A NAME THAT IS A 24-HEX ID IS NOT SHOWN AS-IS. Builds saved from a
// preset store the PRESET id in the Name field (observed in the live
// 1.3.0.0.48484 client), and the game's locale keys preset names by preset id
// -- verified 2026-11-02 against the RU table, where 5ebbff0841a637322117a5fb
// maps to "USASOC-II". That lookup is how the builds browser shows "USASOC II";
// it is eft_api's first choice for `fallback`. Only when the table has no row
// for the id does the fallback fall to the composed stock-build label the
// browser uses for builds with no preset name,
// LocalizedValue(template ShortName key) + " " + LocalizedValue("Stock build")
// (WeaponBuildsStorage.BuildFromPreset, WeaponBuildsStorage.txt:~221) -- that
// key is the word "Default" in English. The 2026-11-02 build composed the
// label for every id-shaped name and twelve M4A1 builds all read "M4A1
// Default (N)". A raw id in the dropdown would be a row the player cannot
// read, so options_for prefers `fallback` over an id-shaped name. A name that
// is NOT id-shaped is a name the player chose and is shown verbatim.
//
// PURE: only <string>/<vector>, no IL2CPP -- eft_api fills the records and
// ItemModule owns the dropdown, so tools/harness/test_item_presets.cpp can pin
// the filtering and the mapping without the game.

#include <string>
#include <vector>

namespace item_presets {

// One build as the game holds it. `source_index` is the entry's position in
// `_itemNamedPresets`; the spawn re-reads the list and takes that entry, so a
// selection survives a refresh that reorders nothing.
struct named_preset
{
    std::string name;        // ItemNamedPreset.Name, verbatim (a preset id for preset-derived builds)
    std::string fallback;    // the label for an id-shaped name: the game's own preset name, else composed
    std::string template_id; // the root Item's template id
    int source_index = -1;   // index into the game's list
};

// One row of the dropdown.
struct option
{
    std::string label;       // what the player reads
    std::string name;        // the preset's own name; empty for the default row
    int source_index = -1;   // -1 = let the game choose (no swap)
};

namespace detail {

inline bool has_label(const std::vector<option>& options, const std::string& label)
{
    for (const option& o : options)
        if (o.label == label) return true;
    return false;
}

// A MongoID is exactly 24 hex characters. A name that matches is a stock
// build's id, not something the player wrote -- a player-naming collision is
// possible in principle, and accepting it is the deliberate price of not
// showing ids as labels.
inline bool looks_like_mongo_id(const std::string& s)
{
    if (s.size() != 24) return false;
    for (const char c : s)
    {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex) return false;
    }
    return true;
}

} // namespace detail

// The dropdown's rows for `template_id`: the default first, then that
// template's named builds in the game's order.
//
// An empty `template_id` is "nothing selected", not "every template": a list of
// every build the player owns would be a list of items the search box did not
// ask for, and picking one would spawn an item the id does not name.
inline std::vector<option> options_for(const std::string& template_id,
    const std::vector<named_preset>& presets, const std::string& default_label)
{
    std::vector<option> out;
    option def;
    def.label = default_label;
    out.push_back(std::move(def));

    if (template_id.empty()) return out;

    for (const named_preset& preset : presets)
    {
        // A name the player chose is shown as written. An id-shaped name reads
        // as the game's own composed label instead. A row whose name and
        // fallback are both empty cannot be identified on screen, so it is not
        // offered.
        const std::string& chosen = !preset.name.empty() && !detail::looks_like_mongo_id(preset.name)
            ? preset.name
            : preset.fallback;
        if (chosen.empty() || preset.template_id != template_id) continue;

        // A label that is already taken gets a suffix, and the suffix is checked
        // too: a preset literally named "AK (2)" next to two presets named "AK"
        // must not produce two rows reading "AK (2)". Labels are unique, which
        // is what makes a row identifiable on screen.
        std::string label = chosen;
        for (int n = 2; detail::has_label(out, label); ++n)
            label = chosen + " (" + std::to_string(n) + ")";

        option row;
        row.label = std::move(label);
        // The RAW name, id-shaped or not: the spawn re-reads the list and
        // verifies the entry by this field, so the display choice cannot
        // deselect the swap.
        row.name = preset.name;
        row.source_index = preset.source_index;
        out.push_back(std::move(row));
    }
    return out;
}

// The dropdown's index -> the game's list index. -1 means "use the default",
// which is also what an out-of-range index returns: the value is read from a
// widget that may have been rebuilt since the row was filled, and spawning a
// build nobody chose is worse than spawning the one the game would have picked.
inline int source_index_at(const std::vector<option>& options, const int dropdown_index)
{
    if (dropdown_index < 0 || static_cast<std::size_t>(dropdown_index) >= options.size())
        return -1;
    return options[static_cast<std::size_t>(dropdown_index)].source_index;
}

} // namespace item_presets
