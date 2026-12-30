#pragma once
// The quest TARGET table: which item template ids each quest names.
//
// The data is generated (quest_targets_data.h) from the SPT quest dump by
// tools/build_quest_targets.py, and this file is the lookup.
//
// WHY THE TABLE, and it is the 2026-10-22 measurement:
//
// The live quest walk reads a quest's conditions from the LIVE quest book.
// Two things about that go wrong, and the table fixes the second one
// outright:
//
//   1. A quest's conditions are stored PER PHASE. The sidequest that wants
//      "hand over these five things" keeps them in its AvailableForFinish
//      collection -- the phase it has not reached yet -- so a quest the
//      player has but has not handed in can have its handover targets
//      invisible to the live walk.
//
//   2. The quest's condition can name a CATEGORY rather than the items, and
//      the expansion of a category into its items is the one thing the live
//      walk cannot do. The 2026-10-22 log says so in as many words:
//
//        quest source: category targets -- expanded 0, no-table 0,
//        not-in-table 310
//
//      -- and the sidequest's own description is "hand over the found in raid
//      items from the Household goods category". The server EXPANDED that
//      category for us: the dump's handover condition lists thirty-seven
//      ITEM TEMPLATE IDS, one for each thing in the category. So the table
//      carries the expanded list, and the expansion that failed at runtime
//      does not have to happen at runtime at all.
//
// The table is a MAP, not a set: it says which quest wants which item, which
// is what a quest picker needs and what a flat set of ids cannot say.

#include "quest_targets_data.h"

#include <cstdint>
#include <string>
#include <vector>

namespace quest_targets {

    // The item ids a quest names, appended to `out`.
    //
    // FALSE when the table has no entry for the quest -- which is most quests,
    // and it is not a failure: most quests name no items.
    //
    // The quest ids are sorted, so this is a binary search. It is called once
    // per quest the player has, on a walk that is already reading every
    // quest's conditions, so the cost is a few hundred string comparisons on
    // a throttled refresh.
    inline bool items_for(const std::string& quest_id, std::vector<std::string>& out) {
        if (quest_id.empty()) return false;
        size_t lo = 0;
        size_t hi = kQuestCount;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            const int cmp = quest_id.compare(kQuestIds[mid]);
            if (cmp == 0) {
                const uint32_t first = kQuestItemOffset[mid];
                const uint32_t count = kQuestItemCount[mid];
                out.clear();
                out.reserve(count);
                for (uint32_t i = 0; i < count; ++i)
                    out.push_back(kItemIds[kQuestItemIndex[first + i]]);
                return true;
            }
            if (cmp < 0) hi = mid;
            else lo = mid + 1;
        }
        return false;
    }

    // The number of quests the table knows, for the log line that says whether
    // the table was consulted at all.
    inline size_t quest_count() { return kQuestCount; }

    // The number of distinct item ids the table carries.
    inline size_t item_count() { return kItemCount; }

} // namespace quest_targets
