#pragma once

// The item search's index: one folded haystack per item template, and the two
// questions asked of it -- "does this row match what the player typed?" and "is
// this row a prefix match, so it belongs at the top of the dropdown?".
//
// WHY A HEADER OF ITS OWN. The search lives in config/ItemSearchValue.cpp, which
// is an ImGui class: it cannot be linked by a test without the game's headers,
// the artwork and the DX hook. This file is header-only and needs nothing but
// <string> and util/text_fold.h, so the harness compiles the REAL index rather
// than a transcription of it. That distinction is the whole point: this
// repository has shipped three separate checkers that passed while comparing
// nothing, and a transcription is exactly how that happens.
//
// WHAT THE HAYSTACK IS. Three fields, folded, joined by single spaces:
//
//     <localized full name> <localized short name> <template id>
//
// THE SHORT NAME IS THE SECOND FIELD because the ESP DRAWS IT.
// EspModule::resolve_localized_item_name resolves an item's SHORT name for
// every label it writes (it calls eft_api::try_get_item_short_name_for_template_id,
// which asks the game for the "<id> ShortName" key), while the search box
// matched the FULL name only. So the string on screen was frequently not the
// string the box accepted, and the box accepted a string the player had never
// seen. Both are searchable now, and the short name is searched by the SAME
// fold as the full name -- util/text_fold.h, not std::tolower, because these
// names are localized and the C-locale tolower folds A-Z and nothing else.
//
// THE SPACES BETWEEN THE FIELDS ARE NOT A BOUNDARY THE MATCHER KNOWS ABOUT.
// A localized name may contain spaces of its own, so the haystack cannot say
// where one field ends and the next begins. That is why `row` carries the
// short name's offset and length: the ranking asks "does the SHORT name start
// with the term?", and it cannot answer that from the haystack alone. The
// matcher does not need the boundary, because a query term never contains a
// space (refilter splits the query on spaces), so a term can never straddle two
// fields.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "text_fold.h"

namespace item_search_index {

    // One row of the index.
    struct row
    {
        // The folded haystack: the three fields above, joined by single spaces.
        std::string haystack;
        // Where the FULL name ends inside `haystack`, and how long it is.
        uint32_t name_len = 0;
        // Where the SHORT name starts inside `haystack`, and how long it is.
        uint32_t short_offset = 0;
        uint32_t short_len = 0;
    };

    // Build one row from the three strings the db holds.
    //
    // `id` is the template's MongoID slug -- the one the search box stores and
    // the loot filters match on, so it has to be searchable in its own right:
    // it is the one field every player can copy off the config file.
    inline void build(const std::string& name, const std::string& short_name,
                      const std::string& id, row& out)
    {
        out.haystack.clear();
        text_fold::fold(name, out.haystack);
        out.name_len = static_cast<uint32_t>(out.haystack.size());
        out.haystack.push_back(' ');
        out.short_offset = static_cast<uint32_t>(out.haystack.size());
        text_fold::fold(short_name, out.haystack);
        out.short_len = static_cast<uint32_t>(out.haystack.size() - out.short_offset);
        out.haystack.push_back(' ');
        text_fold::fold(id, out.haystack);
    }

    // Split a FOLDED query into its terms.
    //
    // Runs of spaces are collapsed rather than producing empty terms: an empty
    // term matches every row (text_fold::contains_folded finds "" at 0), so a
    // trailing space would silently turn the query into "match everything" and
    // the dropdown would list the first page of the db.
    inline std::vector<std::string> split_terms(const std::string& folded_query)
    {
        std::vector<std::string> terms;
        size_t start = 0;
        while (start < folded_query.size())
        {
            const size_t sp = folded_query.find(' ', start);
            if (sp == std::string::npos)
            {
                terms.push_back(folded_query.substr(start));
                break;
            }
            if (sp > start) terms.push_back(folded_query.substr(start, sp - start));
            start = sp + 1;
        }
        return terms;
    }

    // Every term must be present in the row.
    //
    // AND across terms, not OR: "ak 74n" is a narrowing, and a row that
    // matches only one of the two is not what the player typed.
    //
    // The terms are expected folded already -- the query is folded ONCE and
    // reused for every row, because folding per row would rebuild the needle
    // thousands of times per keystroke.
    inline bool matches(const row& r, const std::vector<std::string>& folded_terms)
    {
        for (const std::string& term : folded_terms)
        {
            if (!text_fold::contains_folded(r.haystack, term)) return false;
        }
        return true;
    }

    // "Does the term START this row?" -- the ranking question.
    //
    // Two places count: the start of the FULL name (offset 0) and the start of
    // the SHORT name. A row whose short name is exactly what the player typed
    // is the row they meant, and it must not sit below forty rows that merely
    // contain the same letters somewhere else in their name.
    inline bool prefix_match(const row& r, const std::string& folded_term)
    {
        if (folded_term.empty()) return false;
        const std::string& h = r.haystack;
        if (h.size() >= folded_term.size() && h.compare(0, folded_term.size(), folded_term) == 0)
            return true;
        // short_len bounds the field, so short_offset + term.size() cannot run
        // past the end of the haystack and compare() cannot throw.
        if (r.short_len >= folded_term.size()
            && h.compare(r.short_offset, folded_term.size(), folded_term) == 0)
            return true;
        return false;
    }

    // ---- THE MEASUREMENT ----------------------------------------------------
    //
    // "The db resolved a short name" and "the search matches it" are two
    // different claims, and the tree was happy with the first one for a long
    // time. The db's own log line proves that 5565 of 6006 templates have a
    // localized short name; it says nothing about whether a keystroke finds
    // them. This is the second half, measured over the REAL rows.
    //
    //   with_short_name   rows whose ENTRY carries a short name
    //   short_matches     of those, rows the matcher finds by that short name
    //                     -- the end-to-end claim, and it must be every one
    //   short_field_ok    of those, rows whose short FIELD is that name, so
    //                     the ranking's prefix check looks at the short name
    //                     and not at whatever sits at that offset
    //   short_adds        rows whose short name is NOT inside their full name,
    //                     i.e. rows the short name reaches that the full name
    //                     alone does not. This is the feature's size: it is 0
    //                     in a locale where the short name is a prefix of the
    //                     full one, and large where the full name is
    //                     translated and the model name is not.
    //
    // THE SHORT NAMES COME IN AS THE SOURCE, not read back out of the row.
    // That is the whole point: a check that reads the name out of the haystack
    // it then searches can only ever find it, so it would report success on an
    // index that had dropped the short name altogether. The first version of
    // this check did exactly that, and its negative control came back GREEN.
    struct self_check
    {
        size_t rows = 0;
        size_t with_short_name = 0;
        size_t short_matches = 0;
        size_t short_field_ok = 0;
        size_t short_adds = 0;
    };

    // `short_names` is parallel to `rows`: the entry's short name, unfolded.
    // Views, not copies -- the caller holds the db snapshot alive.

    inline self_check self_check_rows(const std::vector<row>& rows,
                                       const std::vector<std::string_view>& short_names)
    {
        self_check st;
        st.rows = rows.size();
        const size_t n = (std::min)(rows.size(), short_names.size());
        for (size_t i = 0; i < n; ++i)
        {
            const std::string_view& src = short_names[i];
            if (src.empty()) continue;
            ++st.with_short_name;
            const std::string folded = text_fold::folded(std::string(src));
            // The end-to-end claim: the matcher finds this row by the name the
            // ENTRY carries. One term, because a term never contains a space
            // and a player typing the short name gets the same rows either way.
            const std::vector<std::string> terms{folded};
            if (matches(rows[i], terms)) ++st.short_matches;
            // The short FIELD must be that name.
            const std::string field =
                rows[i].haystack.substr(rows[i].short_offset, rows[i].short_len);
            if (field == folded) ++st.short_field_ok;
            // Would the full name alone have reached it?
            const std::string name_folded = rows[i].haystack.substr(0, rows[i].name_len);
            if (name_folded.find(folded) == std::string::npos) ++st.short_adds;
        }
        return st;
    }

} // namespace item_search_index
