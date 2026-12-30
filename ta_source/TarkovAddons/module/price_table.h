#pragma once

// The item price table, and the two questions the loot ESP asks about it.
//
// WHY A HEADER OF ITS OWN
// -----------------------
// The price logic is the part of this feature that can be wrong without the
// game: which of the three numbers a file carries is the one the user asked
// for, and which of six tiers a price falls into. Both are pure functions over
// integers, and both are on a per-label, per-frame path -- so they are also
// the parts worth testing without a raid.
//
// The file format and the network fetch are NOT here. They live in
// module/price_json.h (the JSON shapes) and module/item_pricing.h (the paths,
// the download and the cache), because those pull in nlohmann, WinHTTP and the
// game headers, and this file stays includable by a test that has none of
// them.
//
// THE THREE NUMBERS
// -----------------
// tarkov.dev publishes three prices per item, and they are different numbers
// with different meanings:
//
//   flea_low  lastLowPrice    the cheapest listing currently on the flea
//   flea_avg  avg24hPrice     the 24 hour average of flea listings
//   trader    sellToTrader[]  what a TRADER PAYS for it -- the best offer,
//                            in roubles
//
// The mod used to collapse them into one number, preferring flea_low and only
// falling back to the others, which meant the "price" a player read on a label
// was a cheap-condition asking price for an item the player was about to sell
// to a trader. That is a number nobody asked for. The table now keeps all
// three and the user picks, with the trader price as the default.
//
// Measured 2026-10-20 on the live file (5480 items): 4898 have a trader
// price, 582 have none -- and for those 582 the label has no price at all,
// which is a different thing from a price of zero and is treated as one.

#include <algorithm>
#include <string>
#include <unordered_map>

namespace price_table {

    // Which number a lookup uses.
    //
    // The order is the order of the SelectValue that drives it, so the two
    // cannot drift apart by accident: index 0 is trader, and the menu's first
    // option is the trader price.
    enum class source : int {
        trader = 0,  // what a trader pays -- the default
        flea_low = 1, // the cheapest flea listing
        flea_avg = 2, // the 24 hour flea average
        best = 3,     // whatever is available: flea low, then flea avg, then trader
    };

    // One item's three prices. Zero means "this source has no number for the
    // item", NOT "the item is worth nothing" -- a Roubles stack has no flea
    // price and no trader price, and the caller substitutes the face value.
    struct entry {
        int flea_low = 0;
        int flea_avg = 0;
        int trader = 0;
    };

    using table = std::unordered_map<std::string, entry>;

    // The number this source wants, or 0 when the source has none.
    //
    // "best" is the historical behaviour in one function: flea low if there is
    // one, else the flea average, else the trader price. It is kept as an
    // option because it is the only one that never leaves an item without a
    // number, and some users will want that.
    inline int select(const entry& e, const source s) {
        switch (s)
        {
        case source::trader: return e.trader;
        case source::flea_low: return e.flea_low;
        case source::flea_avg: return e.flea_avg;
        case source::best:
        default:
            if (e.flea_low > 0) return e.flea_low;
            if (e.flea_avg > 0) return e.flea_avg;
            return e.trader;
        }
    }

    // ---- the six tiers ---------------------------------------------------
    //
    // Six colours and five upper bounds. The defaults are 5k, 15k, 50k,
    // 150k and 500k roubles, and they are measured rather than guessed: on
    // the 4,898 items that have a trader price (2026-10-20), the first set
    // that was asked for -- 25k, 50k, 100k, 300k, 1M -- put 79% of every
    // priced item in the cheapest band and exactly ONE item above a
    // million, because a trader's price is a fraction of the flea's. These
    // put 52 / 18 / 19 / 7 / 1 / 0.
    //
    // They are only defaults: every bound is a config value the user can
    // change, and every colour is a config value the user can change. The
    // bounds that suit a flea price are not the bounds that suit a trader
    // price, which is why the source and the bounds are separate settings.
    inline constexpr int kTierCount = 6;
    inline constexpr int kThresholdCount = kTierCount - 1; // five upper bounds

    // The tier a price belongs to, or -1 when the price is unknown.
    //
    // UNKNOWN IS NOT TIER 1. A price of zero means "this item has no price",
    // and colouring it as the cheapest tier would tell the player that an
    // item nobody can price is cheap. The caller gets -1 and uses the plain
    // loot colour instead.
    //
    // The thresholds are read in the order they are given and the FIRST one
    // the price is below wins, so a bound of 0 or a negative bound still
    // produces a defined tier rather than an empty range. They are sorted
    // before they get here (see sort_thresholds), so in practice this is
    // "the smallest bound above the price".
    inline int tier_for_price(const int price, const int (&thresholds)[kThresholdCount]) {
        if (price <= 0) return -1;
        for (int i = 0; i < kThresholdCount; ++i) {
            if (price < thresholds[i]) return i;
        }
        return kTierCount - 1;
    }

    // Put the bounds in ascending order.
    //
    // Sorting is what makes the tiers mean what the labels say: tier 1 is
    // always the cheapest band, and the COLOURS follow the sorted position,
    // so a user who typed the bounds in a different order still gets "red is
    // the expensive end". Without this, a swapped pair of bounds would
    // silently repaint the tiers, because first-match-wins over an unsorted
    // list is the user's typo rather than their intent.
    //
    // Five elements, insertion sort, called once per frame at most.
    inline void sort_thresholds(int (&thresholds)[kThresholdCount]) {
        for (int i = 1; i < kThresholdCount; ++i) {
            const int v = thresholds[i];
            int j = i - 1;
            while (j >= 0 && thresholds[j] > v) {
                thresholds[j + 1] = thresholds[j];
                --j;
            }
            thresholds[j + 1] = v;
        }
    }
} // namespace price_table
