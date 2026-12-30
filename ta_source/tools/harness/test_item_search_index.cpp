// Coverage for TarkovAddons/util/item_search_index.h -- the haystack the item
// search matches against, and the ranking it orders the dropdown by.
//
// WHY THIS CASE EXISTS
// --------------------
// The item search is a user-facing feature with a history of being wrong in a
// way no log line showed: the db carried ONE localized name (the full one),
// the ESP DREW the other one (the short name), and the search box matched
// neither of them against each other. A player reading "AK-74N" off an
// in-world label could not type it into the loot filter, because the box
// searched "AK-74N 5.56x45 assault rifle" and never the short name.
//
// The search lived in config/ItemSearchValue.cpp, an ImGui class that nothing
// can link: it needs the game's headers, the artwork and the DX hook. So the
// index was lifted into util/item_search_index.h -- header-only, no IL2CPP, no
// ImGui, no Win32 -- and THIS case compiles the REAL header rather than a
// transcription of it.
//
// A transcription is how this repository shipped three separate checkers that
// passed while comparing nothing, so the header is included, not restated.
//
// WHAT IS ASSERTED, AND WHY THESE ASSERTIONS
// ------------------------------------------
// The load-bearing one is "the short name is searchable". Everything else is
// the machinery that assertion could pass by accident:
//   - the haystack carries all THREE fields (full name, short name, id);
//   - a needle that appears ONLY in the short name matches;
//   - the terms are ANDed, not ORed;
//   - the ranking treats a short-name prefix as a prefix, so the row the
//     player meant is not below forty rows that merely contain the letters;
//   - a run of spaces does not produce an empty term, because an empty term
//     matches EVERY row and the dropdown would list a page of the db;
//   - the fold is the UTF-8 one, so a Cyrillic short name matches a Cyrillic
//     query (std::tolower folds A-Z and nothing else);
//   - an entry with NO short name still works, and the short name's offset
//     never runs past the end of the haystack.

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "../../TarkovAddons/util/item_search_index.h"

static int g_pass = 0;
static int g_fail = 0;

static void check(const bool condition, const char* what) {
    if (condition) ++g_pass;
    else {
        ++g_fail;
        std::cout << "  FAIL: " << what << "\n";
    }
}

static void eq(const std::string& got, const std::string& want, const char* what) {
    if (got == want) ++g_pass;
    else {
        ++g_fail;
        std::cout << "  FAIL: " << what << "\n    got  " << got << "\n    want " << want << "\n";
    }
}

namespace isi = item_search_index;

// Build a row the way the search box does.
static isi::row make_row(const std::string& name, const std::string& short_name,
                          const std::string& id) {
    isi::row r;
    isi::build(name, short_name, id, r);
    return r;
}

// Does the row match this needle? The needle is folded the way the box folds
// a query.
static bool hits(const isi::row& r, const std::string& needle) {
    return isi::matches(r, isi::split_terms(text_fold::folded(needle)));
}

int main() {
    // ---- 1. the haystack carries all three fields --------------------------
    {
        const isi::row r = make_row("AK-74N 5.56x45 assault rifle", "AK-74N",
                                    "5d55276a86bbfc1b9c86f45f");
        check(r.haystack.find("ak-74n 5.56x45 assault rifle") == 0,
              "the haystack starts with the folded full name");
        check(r.haystack.find("ak-74n") != std::string::npos,
              "the haystack carries the short name");
        check(r.haystack.find("5d55276a86bbfc1b9c86f45f") != std::string::npos,
              "the haystack carries the template id");
        check(r.short_len == 6, "the short name's length is recorded");
        check(r.haystack.compare(r.short_offset, r.short_len, "ak-74n") == 0,
              "the recorded offset points at the short name");
    }

    // ---- 2. THE POINT: the short name is searchable ------------------------
    // The full name here does NOT contain the short name, which is the whole
    // point: the player's locale translates the full name, so the short name is
    // the only place the typed word appears. A fixture whose full name already
    // contained the short name would pass this assertion with the short name
    // left out of the haystack -- and the negative control proved exactly
    // that, so the fixture is built to fail without the short name.
    {
        const isi::row r = make_row("5.56x45 assault rifle", "AK-74N", "5d55");
        check(hits(r, "AK-74N"), "a needle that appears only in the short name MATCHES");
        check(hits(r, "ak-74n"), "and it matches case-insensitively");
        check(hits(r, "5.56x45"), "a needle in the full name still matches");
        check(hits(r, "5d55"), "a needle that is the template id still matches");
        check(!hits(r, "banana"), "a needle that is in neither does not match");
    }

    // ---- 3. the terms are ANDed, not ORed ---------------------------------
    {
        const isi::row r = make_row("5.56x45 assault rifle", "AK-74N", "5d55");
        check(hits(r, "5.56 ak-74n"), "one term from each field -> matches");
        check(!hits(r, "5.56 banana"), "one term absent -> does not match");
    }

    // ---- 4. the ranking: a prefix is a prefix ------------------------------
    {
        const isi::row r = make_row("5.56x45 assault rifle", "AK-74N", "5d55");
        check(isi::prefix_match(r, "5.56"), "a prefix of the FULL name is a prefix match");
        check(isi::prefix_match(r, "ak-74n"), "a prefix of the SHORT name is a prefix match");
        check(!isi::prefix_match(r, "rifle"), "a word in the middle is not a prefix match");
        check(!isi::prefix_match(r, "5d55"), "the id is not a prefix match");
        check(!isi::prefix_match(r, ""), "an empty needle is not a prefix match");
        // A needle LONGER than the short name cannot be a prefix of it, and
        // must not read past the end of the haystack.
        check(!isi::prefix_match(r, "ak-74n-and-then-some"), "a needle longer than the short name is not a prefix");
        check(!isi::prefix_match(r, "5.56x45 assault rifle and more"),
              "a needle longer than the full name is not a prefix");
    }

    // ---- 5. an entry with no short name still works ------------------------
    {
        const isi::row r = make_row("Bandage", "", "5d5527");
        check(r.short_len == 0, "an empty short name has length zero");
        check(hits(r, "bandage"), "the full name still matches");
        check(isi::prefix_match(r, "bandage"), "the full name still prefixes");
        check(!isi::prefix_match(r, "ndage"), "an empty short name gives no short-name prefix");
        check(hits(r, "5d5527"), "the id still matches");
    }

    // ---- 6. terms: runs of spaces make no empty term -----------------------
    // An empty term matches EVERY row (text_fold::contains_folded finds "" at
    // 0), so a trailing space would silently turn the query into "match
    // everything" and the dropdown would list the first page of the db.
    {
        const auto terms = isi::split_terms("  ak   74n ");
        check(terms.size() == 2, "runs of spaces collapse instead of producing empty terms");
        if (terms.size() == 2) {
            eq(terms[0], "ak", "the first term");
            eq(terms[1], "74n", "the second term");
        }
        check(isi::split_terms("").empty(), "an empty query has no terms");
        check(isi::split_terms("   ").empty(), "a query of spaces has no terms");
    }

    // ---- 7. the fold is the UTF-8 one --------------------------------------
    // The names are LOCALIZED, and std::tolower in the C locale folds A-Z and
    // nothing else, so a Russian or Greek player's query matched nothing.
    {
        // "АК-74Н" in UTF-8, uppercase and lowercase forms.
        const std::string upper = "\xD0\x90\xD0\x9A-74\xD0\x9D";
        const std::string lower = "\xD0\xB0\xD0\xBA-74\xD0\xBD";
        const isi::row r = make_row("5.56x45 assault rifle", upper, "5d55");
        check(hits(r, lower), "a Cyrillic short name matches a Cyrillic query");
        check(isi::prefix_match(r, text_fold::folded(lower)), "and it prefixes");
        check(!hits(r, "AK-74N"), "a Latin query does not match a Cyrillic short name");
    }

    // ---- 8. the needle is matched against the FOLDED haystack --------------
    {
        const isi::row r = make_row("AK-74N 5.56x45 assault rifle", "AK-74N", "5d55");
        const auto terms = isi::split_terms(text_fold::folded("AK-74N"));
        check(terms.size() == 1, "one term");
        check(isi::matches(r, terms), "an UPPERCASE query folds onto the lowercase haystack");
        // And the raw, unfolded needle against the folded haystack does NOT
        // match -- which is why the query is folded before it is used.
        check(!isi::matches(r, std::vector<std::string>{"AK-74N"}),
              "an unfolded needle does not match a folded haystack (so the query MUST be folded)");
    }

    // ---- 9. the self-check, which is what the game measures ---------------
    // The in-game measurement is the end-to-end claim: every row that carries a
    // short name is FOUND by that short name through its own haystack. A
    // fixture-driven check of the same function, so the measurement itself is
    // known to mean what it says.
    {
        std::vector<isi::row> rows;
        std::vector<std::string_view> names;
        // A row whose short name is inside its full name: the full name alone
        // would have found it.
        rows.push_back(make_row("AK-74N 5.56x45 assault rifle", "AK-74N", "5d55"));
        names.emplace_back("AK-74N");
        // A row whose short name is NOT inside its full name: the short name
        // is the only thing that reaches it.
        rows.push_back(make_row("5.56x45 assault rifle", "AK-74N", "5d56"));
        names.emplace_back("AK-74N");
        // A row with no short name at all.
        rows.push_back(make_row("Bandage", "", "5d57"));
        names.emplace_back("");

        const auto sc = isi::self_check_rows(rows, names);
        check(sc.rows == 3, "three rows");
        check(sc.with_short_name == 2, "two rows carry a short name");
        check(sc.short_matches == 2, "BOTH rows that carry a short name are found by it");
        check(sc.short_field_ok == 2, "and the short field holds that name");
        check(sc.short_adds == 1, "one row is reached by a short name the full name does not contain");
    }

    // ---- 10. the self-check can FAIL, and says so -------------------------
    // A measurement that cannot report a failure is not a measurement.
    //
    // The shape that matters is the one a BROKEN index has: the row was built
    // WITHOUT its short name, while the entry still claims one. The haystack
    // cannot find it, and the check has to say so.
    {
        std::vector<isi::row> rows;
        std::vector<std::string_view> names;
        // The index dropped the short name -- the row was built without it.
        rows.push_back(make_row("5.56x45 assault rifle", "", "5d56"));
        names.emplace_back("AK-74N");

        const auto sc = isi::self_check_rows(rows, names);
        check(sc.with_short_name == 1, "the entry still claims a short name");
        check(sc.short_matches == 0, "and the broken row is NOT counted as matching one");
        check(sc.short_field_ok == 0, "and the short field does not hold it either");
    }

    // And the ordinary row with no short name at all is simply not counted.
    {
        std::vector<isi::row> rows;
        std::vector<std::string_view> names;
        rows.push_back(make_row("Bandage", "", "5d57"));
        names.emplace_back("");
        const auto sc = isi::self_check_rows(rows, names);
        check(sc.with_short_name == 0, "a row with no short name carries none");
        check(sc.short_matches == 0, "and is not counted as matching one");
    }

    std::cout << (g_fail ? "FAILED " : "ok ") << (g_pass + g_fail)
              << " assertions, " << g_fail << " failed\n";
    return g_fail ? 1 : 0;
}
