#pragma once

// The JSON shapes the item price table arrives in, and the one it leaves in.
//
// FOUR SHAPES, ONE TABLE
// ----------------------
// The table has been read from three different files and is written as a
// fourth. All four are handled here so that the caller never has to know
// which one it is holding:
//
//   1. THE RAW PUBLISHER FILE (17 MB, https://json.tarkov.dev/pve/items).
//      data.items is an OBJECT keyed by item id. Each item carries
//      avg24hPrice, lastLowPrice and sellToTrader[] -- an array of offers
//      with {trader, price, priceRUB, currency}. This is the only shape the
//      publisher serves, and the only one big enough to need the SAX reader.
//
//   2. THE BATCH SCRIPT'S FILE (about 1 MB). Same data, reshaped by
//      update_price.bat into data.items as an ARRAY, with the best trader
//      offer collapsed into sellFor[].price and the trader's name kept as
//      sellFor[].source.
//
//   3. THIS MOD'S OWN FILE (about 500 KB). The same array shape as (2), with
//      only the three numbers kept -- the names in the batch script's file
//      are 700 KB of the 1 MB and the mod never reads them.
//
//   4. The writer, below, produces (3).
//
// WHY THE RAW FILE IS READ WITH SAX
// ---------------------------------
// Measured 2026-10-20 on the real 17,235,381 byte file, same machine, same
// compiler:
//
//   nlohmann DOM : 189 ms, working set 38,652 KB -> 131,648 KB  (+93 MB)
//   nlohmann SAX :  95 ms, working set 38,652 KB ->  38,708 KB  (+0.06 MB)
//
// The DOM costs 93 MB of transient heap in a game process to hold 5,480
// items' worth of data it would throw away, and it is thrown away on the
// render thread's clock. The SAX reader keeps three integers per item and
// never builds the tree, so the same fetch costs 56 KB. That is why the
// download path is SAX and the DOM reader is only for the small files.
//
// ONE PRICE PER OFFER, IN ROUBLES
// -------------------------------
// An offer carries BOTH "price" and "priceRUB", and they are not the same
// number: "price" is in the item's own currency (an item sold in dollars
// has a price in dollars) and "priceRUB" is always roubles. Taking the max
// of both would compare roubles with dollars. So priceRUB wins wherever it
// is present, and the raw price is only used for offers that carry no
// roubles at all -- which is the batch script's sellFor[] shape, where the
// number is already roubles.

#include "price_table.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace price_json {

    using json = nlohmann::json;

    // The best trader offer for one item, in roubles, or 0 when the item has
    // none. 582 of 5,480 items have no trader offer at all.
    inline int trader_price_from(const json& item) {
        int best_roubles = 0;
        int best_raw = 0;
        for (const char* field : {"sellToTrader", "sellFor"}) {
            const auto it = item.find(field);
            if (it == item.end() || !it->is_array()) continue;
            for (const auto& offer : *it) {
                if (!offer.is_object()) continue;
                const auto rub = offer.find("priceRUB");
                if (rub != offer.end() && rub->is_number()) {
                    const int v = rub->get<int>();
                    if (v > best_roubles) best_roubles = v;
                    continue;
                }
                const auto raw = offer.find("price");
                if (raw != offer.end() && raw->is_number()) {
                    const int v = raw->get<int>();
                    if (v > best_raw) best_raw = v;
                }
            }
        }
        return best_roubles > 0 ? best_roubles : best_raw;
    }

    // Fold one item object into an entry. The caller owns the key: the
    // publisher's file keys the map by id, and the array shapes carry an
    // "id" field the caller has already read.
    inline void merge_item(price_table::entry& out, const json& item) {
        const auto avg_it = item.find("avg24hPrice");
        if (avg_it != item.end() && avg_it->is_number()) {
            const int v = avg_it->get<int>();
            if (v > 0) out.flea_avg = v;
        }

        const auto low_it = item.find("lastLowPrice");
        if (low_it != item.end() && low_it->is_number()) {
            const int v = low_it->get<int>();
            if (v > 0) out.flea_low = v;
        }

        const int trader = trader_price_from(item);
        if (trader > 0) out.trader = trader;
    }

    // Read a whole document into the table. Handles data.items as an ARRAY
    // (the batch script's file and this mod's own file) and as an OBJECT
    // keyed by id (the publisher's raw file, which is too big to be worth
    // parsing this way in anger -- but it is the same shape, so a small
    // document in that shape still reads).
    //
    // Returns false when the document is not a price document at all, or when
    // it yielded nothing -- an empty table is a failure here, not a success,
    // because the alternative to an empty table is the table that was already
    // loaded.
    inline bool extract(const json& root, price_table::table& out) {
        try {
            const auto data_it = root.find("data");
            if (data_it == root.end()) return false;
            const auto items_it = data_it->find("items");
            if (items_it == data_it->end()) return false;

            price_table::table parsed;
            parsed.reserve(items_it->size());

            if (items_it->is_array())
            {
                for (const auto& item : *items_it) {
                    if (!item.is_object()) continue;
                    const auto id_it = item.find("id");
                    if (id_it == item.end() || !id_it->is_string()) continue;
                    price_table::entry e;
                    merge_item(e, item);
                    if (e.flea_low || e.flea_avg || e.trader) parsed[id_it->get<std::string>()] = e;
                }
            }
            else if (items_it->is_object())
            {
                for (auto it = items_it->begin(); it != items_it->end(); ++it) {
                    if (!it.value().is_object()) continue;
                    price_table::entry e;
                    merge_item(e, it.value());
                    if (e.flea_low || e.flea_avg || e.trader) parsed[it.key()] = e;
                }
            }
            else
            {
                return false;
            }

            if (parsed.empty()) return false;
            out = std::move(parsed);
            return true;
        } catch (...) {
            return false;
        }
    }

    // ---- the SAX reader ---------------------------------------------------
    //
    // A state machine over nlohmann's SAX events, specialised for the
    // publisher's file: it keeps the three numbers of the item it is inside
    // and throws everything else away as it goes.
    //
    // The frames are the JSON levels that matter:
    //
    //   root -> "data" -> "items" -> "<item id>" -> item object
    //                                                     -> "sellToTrader" -> offer
    //
    // The item id is the MAP KEY, so it is known before the item object is
    // opened, and the offer's price is folded into the item as it is read.
    class sax_reader {
      public:
        using string_t = json::string_t;

        price_table::table rows;

        bool null() { return true; }
        bool boolean(bool) { return true; }
        bool binary(json::binary_t&) { return true; }
        bool number_integer(json::number_integer_t v) { return number(static_cast<double>(v)); }
        bool number_unsigned(json::number_unsigned_t v) { return number(static_cast<double>(v)); }
        bool number_float(json::number_float_t v, const string_t&) { return number(v); }
        bool string(string_t& v) { return on_string(v); }
        bool start_object(std::size_t) { return on_start_object(); }
        bool key(string_t& v) { return on_key(v); }
        bool end_object() { return on_end_object(); }
        bool start_array(std::size_t) { return on_start_array(); }
        bool end_array() { return on_end_array(); }
        bool parse_error(std::size_t position, const std::string&, const json::exception& ex) {
            last_error_ = ex.what();
            last_error_position_ = position;
            return false;
        }

        [[nodiscard]] const std::string& last_error() const { return last_error_; }

        // True when the document held the shape this reader understands: a
        // data.items map. A document that parsed but held no items is a
        // failure, not an empty success -- see extract().
        [[nodiscard]] bool found_items_map() const { return saw_items_map_; }

      private:
        enum frame_kind {
            F_ROOT,     // the top object
            F_DATA,     // data
            F_ITEMS,    // data.items -- the map keyed by item id
            F_ITEM,     // one item's object
            F_SELLSRC,  // an item's sellToTrader array
            F_SELLROW,  // one offer inside it
            F_OTHER,    // anything else (categories, skills, translations...)
        };

        // Which number of the item is being read.
        enum item_field {
            I_NONE = 0,
            I_AVG,
            I_LOW,
            I_SELLSRC,
        };

        // Which number of the offer is being read.
        enum sell_field {
            S_NONE = 0,
            S_PRICE_RUB,
            S_PRICE,
        };

        struct frame {
            frame_kind kind = F_OTHER;
            std::string key;    // the key this frame's value belongs to
            item_field field = I_NONE;
            sell_field sell = S_NONE;
        };

        std::vector<frame> stack_;
        price_table::entry current_{};
        std::string current_id_;
        // The two offer prices are kept apart so that priceRUB can win over
        // price wherever both are present, whatever order they arrive in.
        int offer_roubles_ = 0;
        int offer_raw_ = 0;
        bool saw_items_map_ = false;
        std::string last_error_;
        std::size_t last_error_position_ = 0;

        bool number(const double v) {
            if (stack_.empty()) return true;
            frame& f = stack_.back();
            if (f.kind == F_ITEM) {
                if (f.field == I_AVG) {
                    const int i = static_cast<int>(v);
                    if (i > 0) current_.flea_avg = i;
                } else if (f.field == I_LOW) {
                    const int i = static_cast<int>(v);
                    if (i > 0) current_.flea_low = i;
                }
            } else if (f.kind == F_SELLROW) {
                const int i = static_cast<int>(v);
                if (i <= 0) return true;
                if (f.sell == S_PRICE_RUB) {
                    if (i > offer_roubles_) offer_roubles_ = i;
                } else if (f.sell == S_PRICE) {
                    if (i > offer_raw_) offer_raw_ = i;
                }
            }
            return true;
        }

        bool on_string(string_t& v) {
            (void)v;
            return true; // the id comes from the map key, not from a value
        }

        bool on_start_object() {
            frame child{};
            if (stack_.empty()) {
                child.kind = F_ROOT;
            } else {
                const frame& top = stack_.back();
                switch (top.kind) {
                case F_ROOT: child.kind = (top.key == "data") ? F_DATA : F_OTHER; break;
                case F_DATA: child.kind = (top.key == "items") ? F_ITEMS : F_OTHER; break;
                case F_ITEMS: child.kind = F_ITEM; break;
                case F_ITEM: child.kind = (top.key == "sellToTrader") ? F_SELLSRC : F_OTHER; break;
                case F_SELLSRC: child.kind = F_SELLROW; break;
                default: child.kind = F_OTHER; break;
                }
            }
            if (child.kind == F_ITEMS) saw_items_map_ = true;
            stack_.push_back(child);
            return true;
        }

        bool on_start_array() {
            frame child{};
            if (stack_.empty()) {
                child.kind = F_OTHER;
            } else {
                const frame& top = stack_.back();
                child.kind = (top.kind == F_ITEM && top.key == "sellToTrader") ? F_SELLSRC : F_OTHER;
            }
            stack_.push_back(child);
            return true;
        }

        bool on_end_object() {
            if (stack_.empty()) return true;
            const frame f = stack_.back();
            stack_.pop_back();
            if (f.kind == F_ITEM) {
                current_.trader = offer_roubles_ > 0 ? offer_roubles_ : offer_raw_;
                if (!current_id_.empty() && (current_.flea_low || current_.flea_avg || current_.trader)) {
                    rows[current_id_] = current_;
                }
                current_ = price_table::entry{};
                current_id_.clear();
                offer_roubles_ = 0;
                offer_raw_ = 0;
            }
            return true;
        }

        bool on_end_array() {
            if (!stack_.empty()) stack_.pop_back();
            return true;
        }

        bool on_key(string_t& k) {
            if (stack_.empty()) return true;
            frame& f = stack_.back();
            switch (f.kind) {
            case F_ROOT:
            case F_DATA:
                f.key = k;
                break;
            case F_ITEMS:
                // The key IS the item id.
                current_id_ = k;
                current_ = price_table::entry{};
                offer_roubles_ = 0;
                offer_raw_ = 0;
                f.key = k;
                break;
            case F_ITEM:
                f.key = k;
                f.field = I_NONE;
                if (k == "avg24hPrice") f.field = I_AVG;
                else if (k == "lastLowPrice") f.field = I_LOW;
                else if (k == "sellToTrader") f.field = I_SELLSRC;
                break;
            case F_SELLROW:
                f.sell = S_NONE;
                if (k == "priceRUB") f.sell = S_PRICE_RUB;
                else if (k == "price") f.sell = S_PRICE;
                break;
            default:
                break;
            }
            return true;
        }
    };

    // Read the publisher's raw document into the table. Returns false when
    // the document did not parse, did not hold data.items, or held no prices.
    inline bool extract_sax(const std::string& body, price_table::table& out) {
        sax_reader reader;
        try {
            json::sax_parse(body.begin(), body.end(), &reader);
        } catch (const std::exception&) {
            return false;
        }
        if (!reader.found_items_map() || reader.rows.empty()) return false;
        out = std::move(reader.rows);
        return true;
    }

    // ---- the writer -------------------------------------------------------
    //
    // The canonical on-disk shape: the batch script's array shape with only
    // the three numbers kept. The names the batch script writes are 700 KB of
    // its 1 MB file and the mod never reads them, so this mod's own file
    // does not carry them.
    inline std::string serialize(const price_table::table& t) {
        json root;
        json items = json::array();
        for (const auto& [id, e] : t) {
            json item;
            item["id"] = id;
            if (e.flea_avg > 0) item["avg24hPrice"] = e.flea_avg;
            if (e.flea_low > 0) item["lastLowPrice"] = e.flea_low;
            if (e.trader > 0) {
                json offers = json::array();
                json offer;
                offer["price"] = e.trader;
                offers.push_back(std::move(offer));
                item["sellFor"] = std::move(offers);
            }
            items.push_back(std::move(item));
        }
        json data;
        data["items"] = std::move(items);
        root["data"] = std::move(data);
        return root.dump();
    }
} // namespace price_json
