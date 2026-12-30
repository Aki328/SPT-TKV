// Portable test for module/price_table.h and module/price_json.h -- the
// item price table, the source selector and the six price tiers.
//
// WHAT IS UNDER TEST
// ------------------
// price_table.h is pure functions over integers: which of an item's three
// prices a source wants, and which of six tiers a price falls into.
// price_json.h is the four file shapes the table arrives in, and the one it
// leaves in.
//
// They are in headers of their own because they are the parts of the price
// feature that can be wrong without the game, and because they sit on a
// per-label, per-frame path -- the loot ESP asks "which tier is this?" for
// every visible label, every frame.
//
// The file that fetches the prices and the file that reads them off disk
// (module/item_pricing.h) are NOT covered here: they need WinHTTP, the game
// headers and a deployed folder. What is covered is that the numbers those
// files hand over are read correctly and that the tier arithmetic is right.
//
// THE ASSERTIONS THAT MATTER
// --------------------------
//   1. An item with no price is NOT tier 1. Price 0 means "unknown", and the
//      answer is -1, so the caller can use the plain loot colour. A tier
//      function that returns 0 for an unknown price paints every priceless
//      item as the cheapest tier, which is a lie the player reads as a
//      judgement about the loot.
//
//   2. The tier boundaries are EXACTLY on the bound. A price equal to a bound
//      is in the NEXT tier up ("< 25k" means 25,000 is not under 25k).
//
//   3. priceRUB beats price. An offer carries both; price is in the item's
//      own currency and priceRUB is in roubles. Taking the max of the two
//      compares roubles with dollars, and the dollar price of a cheap
//      dollar item can beat the ruble price of a rich one.
//
//   4. The three sources are three different numbers, and "best" is the
//      historical fallback chain.
//
//   5. The four file shapes agree. The same item, expressed as the
//      publisher's raw object, as the batch script's array, and as this mod's
//      own file, must produce the same three numbers.
//
// NEGATIVE CONTROLS
// -----------------
// Each mutation below was applied to price_table.h / price_json.h and
// observed to fail THIS case, by name:
//
//   [fails] tier_for_price returns 0 instead of -1 for price <= 0 -- the
//           unknown-price case below reports it.
//   [fails] the bound comparison `<` becomes `<=` -- the boundary case
//           below reports it.
//   [fails] sort_thresholds deleted -- the unsorted-bounds case below
//           reports it, because tier 1 stops being the cheapest band.
//   [fails] priceRUB loses to price (offer_roubles_ ignored) -- the
//           currency case below reports it.
//   [fails] extract() reading data.items as an object only -- the array
//           shape case below reports it.
//   [fails] extract_sax() not requiring found_items_map() -- a document with
//           no items map would report success with an empty table.

#include <cstdio>
#include <string>
#include <vector>

#include "../../TarkovAddons/module/price_json.h"
#include "../../TarkovAddons/module/price_table.h"

namespace {

int g_failures = 0;
int g_checks = 0;

void check(const bool condition, const char* what) {
    ++g_checks;
    if (condition) return;
    ++g_failures;
    std::printf("  FAIL: %s\n", what);
}

void check_eq(const long long got, const long long want, const char* what) {
    ++g_checks;
    if (got == want) return;
    ++g_failures;
    std::printf("  FAIL: %s (got %lld, want %lld)\n", what, got, want);
}

using price_table::entry;
using price_table::source;

// ---- the three prices ----------------------------------------------------

void test_source_selection() {
    const entry e{/*flea_low=*/17777, /*flea_avg=*/54460, /*trader=*/8278};

    check_eq(price_table::select(e, source::trader), 8278, "trader source picks the trader price");
    check_eq(price_table::select(e, source::flea_low), 17777, "flea_low source picks the lowest listing");
    check_eq(price_table::select(e, source::flea_avg), 54460, "flea_avg source picks the 24h average");
    check_eq(price_table::select(e, source::best), 17777, "best prefers the flea low price");

    // "best" is the historical chain: whatever is available, in order.
    const entry no_low{0, 54460, 8278};
    check_eq(price_table::select(no_low, source::best), 54460, "best falls back to the average");
    const entry no_low_no_avg{0, 0, 8278};
    check_eq(price_table::select(no_low_no_avg, source::best), 8278, "best falls back to the trader price");
    const entry nothing{0, 0, 0};
    check_eq(price_table::select(nothing, source::trader), 0, "an unpriced item is zero, not negative");
    check_eq(price_table::select(nothing, source::best), 0, "best on an unpriced item is zero");
}

// ---- the tiers -----------------------------------------------------------

void test_tiers() {
    // The bands the mod SHIPS with: 5k, 15k, 50k, 150k, 500k roubles. The
    // numbers here are the function's fixtures AND the shipped defaults,
    // because a reader who wants to know what a band MEANS should not have
    // to go looking in another file. (The shipped defaults live in
    // EspModule's constructor; tools/tests/test_price_table.py pins them
    // there, because this case cannot read a config.)
    int thresholds[price_table::kThresholdCount] = {5000, 15000, 50000, 150000, 500000};
    price_table::sort_thresholds(thresholds);

    check_eq(price_table::tier_for_price(1, thresholds), 0, "1 rouble is tier 1");
    check_eq(price_table::tier_for_price(4999, thresholds), 0, "4,999 is tier 1");
    check_eq(price_table::tier_for_price(5000, thresholds), 1, "5,000 is tier 2 -- the bound is exclusive");
    check_eq(price_table::tier_for_price(14999, thresholds), 1, "14,999 is tier 2");
    check_eq(price_table::tier_for_price(15000, thresholds), 2, "15,000 is tier 3");
    check_eq(price_table::tier_for_price(49999, thresholds), 2, "49,999 is tier 3");
    check_eq(price_table::tier_for_price(50000, thresholds), 3, "50,000 is tier 4");
    check_eq(price_table::tier_for_price(149999, thresholds), 3, "149,999 is tier 4");
    check_eq(price_table::tier_for_price(150000, thresholds), 4, "150,000 is tier 5");
    check_eq(price_table::tier_for_price(499999, thresholds), 4, "499,999 is tier 5");
    check_eq(price_table::tier_for_price(500000, thresholds), 5, "500,000 is tier 6");
    check_eq(price_table::tier_for_price(5000000, thresholds), 5, "5,000,000 is tier 6");

    // The one that matters most: an item with no price is not the cheapest
    // item in the game.
    check_eq(price_table::tier_for_price(0, thresholds), -1, "a price of zero is UNKNOWN, not tier 1");
    check_eq(price_table::tier_for_price(-5, thresholds), -1, "a negative price is unknown too");
}

void test_unsorted_bounds() {
    // The user typed the bounds in the wrong order. Sorting is what makes
    // tier 1 the cheapest band rather than the first bound they happened to
    // type.
    int unsorted[price_table::kThresholdCount] = {100000, 25000, 1000000, 50000, 300000};
    price_table::sort_thresholds(unsorted);
    check_eq(unsorted[0], 25000, "the smallest bound sorts first");
    check_eq(unsorted[1], 50000, "the second bound sorts second");
    check_eq(unsorted[2], 100000, "the third bound sorts third");
    check_eq(unsorted[3], 300000, "the fourth bound sorts fourth");
    check_eq(unsorted[4], 1000000, "the largest bound sorts last");

    int thresholds[price_table::kThresholdCount] = {100000, 25000, 1000000, 50000, 300000};
    price_table::sort_thresholds(thresholds);
    check_eq(price_table::tier_for_price(30000, thresholds), 1, "30,000 is the second band, not the first");
    check_eq(price_table::tier_for_price(300000, thresholds), 4, "300,000 is the fifth band, not the fourth");

    // A bound of zero is legal and must not produce an empty range: a price
    // below it is tier 1, and a price above it moves on.
    int zeroed[price_table::kThresholdCount] = {0, 50000, 100000, 300000, 1000000};
    check_eq(price_table::tier_for_price(1, zeroed), 1, "a zero bound is not tier 1");
    check_eq(price_table::tier_for_price(10, zeroed), 1, "a price under the second bound is tier 2");
}

// ---- the file shapes -----------------------------------------------------

// The publisher's raw shape: data.items is an OBJECT keyed by id, the
// trader offers are sellToTrader[], and the offer carries both price and
// priceRUB.
const char* kRawShape = R"({
  "data": {
    "items": {
      "aaaaaaaa0000000000000001": {
        "id": "aaaaaaaa0000000000000001",
        "name": "Test rifle",
        "avg24hPrice": 54460,
        "lastLowPrice": 17777,
        "sellToTrader": [
          {"trader": "54cb50c76803fa8b248b4571", "price": 7358, "priceRUB": 7358, "currency": "RUB"},
          {"trader": "579dc571d53a0658a154fbec", "price": 4415, "priceRUB": 4415, "currency": "RUB"}
        ]
      },
      "aaaaaaaa0000000000000002": {
        "id": "aaaaaaaa0000000000000002",
        "name": "Dollars",
        "avg24hPrice": 0,
        "lastLowPrice": 0,
        "sellToTrader": [
          {"trader": "54cb50c76803fa8b248b4571", "price": 100, "priceRUB": 15000, "currency": "RUB"}
        ]
      },
      "aaaaaaaa0000000000000003": {
        "id": "aaaaaaaa0000000000000003",
        "name": "No prices at all",
        "avg24hPrice": 0,
        "lastLowPrice": 0,
        "sellToTrader": []
      },
      "aaaaaaaa0000000000000004": {
        "id": "aaaaaaaa0000000000000004",
        "name": "Average only, no trader",
        "avg24hPrice": 900,
        "lastLowPrice": 0,
        "sellToTrader": []
      }
    },
    "itemCategories": {"cat": {"id": "cat", "name": "A category"}},
    "fleaMarket": {"name": "FleaMarket"}
  },
  "translations": ["$.data.items.*.name"]
})";

// The batch script's shape: data.items is an ARRAY, the trader offer is
// sellFor[].price, and the trader has a name.
const char* kBatchShape = R"({
  "data": {
    "items": [
      {"id": "aaaaaaaa0000000000000001", "name": "Test rifle", "shortName": "Rifle",
       "avg24hPrice": 54460, "lastLowPrice": 17777,
       "sellFor": [{"price": 7358, "source": "Prapor"}]},
      {"id": "aaaaaaaa0000000000000002", "name": "Dollars", "shortName": "Dollars",
       "avg24hPrice": 0, "lastLowPrice": 0,
       "sellFor": [{"price": 15000, "source": "Prapor"}]},
      {"id": "aaaaaaaa0000000000000003", "name": "No prices at all", "shortName": "None",
       "avg24hPrice": 0, "lastLowPrice": 0, "sellFor": []},
      {"id": "aaaaaaaa0000000000000004", "name": "Average only, no trader", "shortName": "Average",
       "avg24hPrice": 900, "lastLowPrice": 0, "sellFor": []}
    ]
  }
})";

void test_dom_extract() {
    price_table::table t;
    check(price_json::extract(price_json::json::parse(kRawShape), t), "the raw shape reads");
    check_eq((long long)t.size(), 3, "three of the four items have a price at all");
    if (t.count("aaaaaaaa0000000000000001"))
    {
        const entry& e = t["aaaaaaaa0000000000000001"];
        check_eq(e.flea_low, 17777, "the flea low price is read");
        check_eq(e.flea_avg, 54460, "the flea average is read");
        check_eq(e.trader, 7358, "the best trader offer is read");
    }
    else
    {
        check(false, "the first item is in the table");
    }
    if (t.count("aaaaaaaa0000000000000002"))
    {
        // The offer says price 100 and priceRUB 15000. The roubles win: 100
        // is a hundred DOLLARS and comparing it with a rouble price would
        // make a cheap dollar item look richer than it is.
        check_eq(t["aaaaaaaa0000000000000002"].trader, 15000, "priceRUB beats price");
    }
    else
    {
        check(false, "the dollar item is in the table");
    }
    check(t.count("aaaaaaaa0000000000000003") == 0, "an item with no price at all is not in the table");
    if (t.count("aaaaaaaa0000000000000004"))
    {
        // An average with no trader offer is still a price: the table keeps
        // it, and the trader source reads zero for it.
        check_eq(t["aaaaaaaa0000000000000004"].flea_avg, 900, "an average-only item keeps its average");
        check_eq(t["aaaaaaaa0000000000000004"].trader, 0, "an average-only item has no trader price");
        check_eq(price_table::select(t["aaaaaaaa0000000000000004"], source::trader), 0,
                 "the trader source reads zero for an item no trader buys");
    }
    else
    {
        check(false, "the average-only item is in the table");
    }

    price_table::table arr;
    check(price_json::extract(price_json::json::parse(kBatchShape), arr), "the batch shape reads");
    check_eq((long long)arr.size(), 3, "the batch shape yields the same three priced items");
    if (arr.count("aaaaaaaa0000000000000001"))
    {
        check_eq(arr["aaaaaaaa0000000000000001"].trader, 7358, "sellFor[].price is the trader price");
        check_eq(arr["aaaaaaaa0000000000000001"].flea_low, 17777, "the batch shape keeps the flea low price");
    }
    else
    {
        check(false, "the batch shape has the first item");
    }

    // A document that is not a price document must be a failure, not an
    // empty success.
    price_table::table none;
    check(!price_json::extract(price_json::json::parse(R"({"hello":"world"})"), none),
          "a document with no data.items is refused");
    check(!price_json::extract(price_json::json::parse(R"({"data":{"items":[]}})"), none),
          "an empty items list is refused");
}

void test_sax_extract() {
    price_table::table t;
    check(price_json::extract_sax(kRawShape, t), "the raw shape reads through the SAX reader");
    check_eq((long long)t.size(), 3, "the SAX reader yields the same three priced items");
    if (t.count("aaaaaaaa0000000000000001"))
    {
        const entry& e = t["aaaaaaaa0000000000000001"];
        check_eq(e.flea_low, 17777, "the SAX reader reads the flea low price");
        check_eq(e.flea_avg, 54460, "the SAX reader reads the flea average");
        check_eq(e.trader, 7358, "the SAX reader reads the best trader offer");
    }
    else
    {
        check(false, "the SAX reader has the first item");
    }
    if (t.count("aaaaaaaa0000000000000002"))
        check_eq(t["aaaaaaaa0000000000000002"].trader, 15000, "the SAX reader also prefers priceRUB");
    else
        check(false, "the SAX reader has the dollar item");
    check(t.count("aaaaaaaa0000000000000003") == 0, "the SAX reader drops the item with no price");
    if (t.count("aaaaaaaa0000000000000004"))
        check_eq(t["aaaaaaaa0000000000000004"].flea_avg, 900, "the SAX reader keeps an average-only item");
    else
        check(false, "the SAX reader has the average-only item");

    // The SAX reader and the DOM reader must agree, or the same file would
    // price differently depending on which path read it.
    price_table::table dom;
    price_json::extract(price_json::json::parse(kRawShape), dom);
    check(dom.size() == t.size(), "the two readers agree on the item count");

    price_table::table none;
    check(!price_json::extract_sax(R"({"hello":"world"})", none),
          "a document with no data.items is refused by the SAX reader too");
    check(!price_json::extract_sax("not json at all", none), "a document that is not JSON is refused");
}

void test_round_trip() {
    price_table::table t;
    check(price_json::extract(price_json::json::parse(kRawShape), t), "the raw shape reads for the round trip");

    const std::string written = price_json::serialize(t);
    price_table::table back;
    check(price_json::extract(price_json::json::parse(written), back), "this mod's own file reads back");
    check_eq((long long)back.size(), (long long)t.size(), "the round trip keeps every item");
    for (const auto& [id, e] : t) {
        if (!back.count(id)) {
            check(false, "the round trip keeps the item");
            break;
        }
        const entry& r = back[id];
        if (r.flea_low != e.flea_low || r.flea_avg != e.flea_avg || r.trader != e.trader) {
            check(false, "the round trip keeps the three numbers");
            break;
        }
    }
    check(true, "the round trip keeps the three numbers");
}

} // namespace

int main() {
    std::printf("=== price_table\n");
    test_source_selection();
    test_tiers();
    test_unsorted_bounds();
    test_dom_extract();
    test_sax_extract();
    test_round_trip();

    std::printf("  %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
