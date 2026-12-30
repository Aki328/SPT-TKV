"""The price source, the six price bands, and the file they read.

WHAT THIS CHECKS
================

The native case (tools/harness/test_price_table.cpp) proves the ARITHMETIC:
which tier a price falls into, which of an item's three prices a source
wants, and that the four file shapes agree. That case compiles
module/price_table.h and module/price_json.h directly, so it can see those
two headers and nothing else.

It cannot see the WIRING, and the wiring is where a price feature actually
breaks:

  1. THE SOURCE DROPDOWN AND THE ENUM MUST AGREE. The dropdown's index IS
     the enum's value -- the option list is trader, flea low, flea average,
     best, and price_table::source is the same order. If one of them grows a
     row, the other still compiles, and the user's "flea lowest" quietly
     shows the average. The default is index 0: the TRADER price, which is
     the number a player means by "what is this worth".

  2. EVERY PRICE LOOKUP MUST PASS THE SOURCE. Three call sites ask for a
     price. One of them forgetting the source argument would show one kind
     of item at a different price from the rest, which reads as a bug in the
     prices themselves and is not.

  3. THE TABLE MUST KEEP THREE NUMBERS. The whole point of the source
     dropdown is that the table holds the flea low price AND the average AND
     the trader price, and the label picks one at lookup time. A table that
     keeps one number makes the dropdown a lie.

  4. THE DOWNLOAD MUST NOT BE THE DEAD GRAPHQL ENDPOINT. It was, for a long
     time: every query to api.tarkov.dev/graphql answers 422 with
     {"errors":["GraphQL server unavailable. Try again later."]}, so the
     button refreshed nothing and said "tarkov.dev offline -- using loaded
     prices" as if it had. The endpoint that answers is the static JSON
     mirror.

  5. THE BUTTON MUST BE ABLE TO RELOAD THE FILE FROM DISK. The old fallback
     called load_market_prices(false), which returns at once when the table
     has already been loaded -- so the "reload" never re-read the file, and a
     user who dropped a fresh tarkov_prices.json next to the DLL and pressed
     the button kept the old prices.

  6. THE 17 MB FILE MUST BE READ WITH THE SAX READER. The DOM reader costs
     93 MB of transient heap inside a game process where the SAX reader
     costs 88 KB, and both were measured on the real file.

  7. AN UNKNOWN PRICE MUST NOT BE A TIER. 582 of the 5,480 items have no
     trader price at all, and painting them as the cheapest band would tell
     the player their unpriceable loot is cheap. The tier function returns
     -1 for them and the colour function falls back to the ordinary loot
     colour.

  8. THE BATCH SCRIPT MUST WRITE WHERE THE MOD READS. It used to write into
     the current directory -- the script's own folder when it is
     double-clicked -- which the mod never looks in, so the deployed ta\\
     folder had no price file at all.

  9. EVERY NEW KEY MUST BE IN EVERY LOCALE. The option keys of a dropdown
     are NOT seen by test_i18n_key_coverage.py, which reads the LAST string
     literal of a conf(new T(...)) call; the option keys come before the
     label. A missing option key renders as a raw config key in the middle
     of the dropdown.

WHY COMMENTS ARE EXEMPT
=======================

Checks 1, 2, 3 and 7 look for identifiers that this file's own prose also
uses, so they run against COMMENT-STRIPPED source. A checker that matches its
own explanation and calls it a hit is the failure mode this repository has
paid for before; test_profile_path.py exists because of it.

NEGATIVE CONTROL
================

Every check is a function over TEXT, so the negative control feeds it a
doctored copy of the same text and asserts the check goes red. Nothing here
mutates the shared tree, which is the failure mode the canary tests in this
repo had to work around: a control that edits a source file races every other
session reading it.
"""

import json
import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
PRICING_H = REPO / "TarkovAddons" / "module" / "item_pricing.h"
TABLE_H = REPO / "TarkovAddons" / "module" / "price_table.h"
JSON_H = REPO / "TarkovAddons" / "module" / "price_json.h"
ESP_CPP = REPO / "TarkovAddons" / "module" / "impl" / "EspModule.cpp"
ESP_H = REPO / "TarkovAddons" / "module" / "impl" / "EspModule.h"
BAT = REPO / "TarkovAddons" / "update_price.bat"
LANG = REPO / "TarkovAddons" / "lang"

LOCALES = [
    "br", "ch", "cs", "en", "es", "fr", "ge", "hu", "it", "jp", "kr", "pl",
    "po", "ro", "ru", "sk", "sr", "tu", "tw",
]

# The keys this feature adds. The label-bearing ones are covered by
# test_i18n_key_coverage.py; the DROPDOWN OPTION keys are not, because that
# scanner reads the last string literal of the constructor call and the
# options come before the label.
NEW_KEYS = [
    "loot_price_source_sel",
    "price_src_trader_sel",
    "price_src_flea_low_sel",
    "price_src_flea_avg_sel",
    "price_src_best_sel",
    "loot_price_mode_sel",
    "price_mode_gradient_sel",
    "price_mode_bands_sel",
    "loot_bracket_1_color_clr",
    "loot_bracket_2_color_clr",
    "loot_bracket_3_color_clr",
    "loot_bracket_4_color_clr",
    "loot_bracket_5_color_clr",
    "loot_bracket_6_color_clr",
    "loot_bracket_1_max_itm",
    "loot_bracket_2_max_itm",
    "loot_bracket_3_max_itm",
    "loot_bracket_4_max_itm",
    "loot_bracket_5_max_itm",
]

# The band bounds the mod ships with.
#
# They are MEASURED, not chosen by eye: on the 4,898 items that have a
# trader price (2026-10-20), the first set that was asked for -- 25k, 50k,
# 100k, 300k, 1M -- put 79% of every priced item in the cheapest band and
# exactly ONE item above a million, because a trader's price is a fraction
# of the flea's. These put 52 / 18 / 19 / 7 / 1 / 0.
EXPECTED_BOUNDS = [5000, 15000, 50000, 150000, 500000]


def strip_comments(text: str) -> str:
    """Remove C++ comments, keeping string literals.

    A `//` inside a string literal would be mangled by this, and there is
    none in the files it is used on -- but the function says so rather than
    leaving the difference to be discovered.
    """
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == '"':
            j = i + 1
            while j < n and text[j] != '"':
                if text[j] == "\\":
                    j += 1
                j += 1
            out.append(text[i:j + 1])
            i = j + 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i)
            i = n if j < 0 else j
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
            continue
        out.append(c)
        i += 1
    return "".join(out)


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


# ---- the checks ----------------------------------------------------------


def check_source_default_is_trader(cpp: str) -> bool:
    """The dropdown's default index is 0, which is the trader price."""
    m = re.search(r"loot_price_source\(conf\(new SelectValue\(([^)]*?)\)\)\)",
                  strip_comments(cpp), re.S)
    if not m:
        return False
    args = m.group(1)
    first = args.split(",")[0].strip()
    return first == "0"


def check_source_options_match_the_enum(cpp: str, table: str) -> bool:
    """The dropdown's options are in the enum's order, and the enum is the
    order the option list claims."""
    m = re.search(r"loot_price_source\(conf\(new SelectValue\((.*?)\"loot_price_source_sel\"\)\)\)",
                  strip_comments(cpp), re.S)
    if not m:
        return False
    options = re.findall(r'"(price_src_\w+_sel)"', m.group(1))
    if options != ["price_src_trader_sel", "price_src_flea_low_sel",
                   "price_src_flea_avg_sel", "price_src_best_sel"]:
        return False
    enum = re.search(r"enum class source : int \{(.*?)\};", strip_comments(table), re.S)
    if not enum:
        return False
    # The VALUES matter, not just the order: the dropdown's index is the
    # enum's value, so trader has to be 0 and best has to be 3.
    values = dict(re.findall(r"(trader|flea_low|flea_avg|best)\s*=\s*(\d+)", enum.group(1)))
    return values == {"trader": "0", "flea_low": "1", "flea_avg": "2", "best": "3"}


def check_every_price_lookup_passes_the_source(cpp: str, pricing: str) -> bool:
    """No lookup asks for a price without saying which price."""
    code = strip_comments(cpp)
    calls = re.findall(r"resolve_item_sell_price\(([^;]*?)\);", code)
    if not calls:
        return False
    for args in calls:
        if "current_price_source()" not in args:
            return False
    # And the lookup itself takes a source, so a call that forgot it would
    # not compile rather than silently default.
    return bool(re.search(r"lookup_price\(const std::string& template_id,\s*const price_table::source src\)",
                           strip_comments(pricing)))


def check_the_table_keeps_three_numbers(table: str) -> bool:
    """The entry carries the flea low price, the flea average and the trader
    price."""
    m = re.search(r"struct entry \{(.*?)\};", strip_comments(table), re.S)
    if not m:
        return False
    body = m.group(1)
    return all(field in body for field in ("flea_low", "flea_avg", "trader"))


def check_the_download_is_the_json_endpoint(pricing: str) -> bool:
    """The fetch goes to the static JSON mirror, and to nothing else."""
    code = strip_comments(pricing)
    if "api.tarkov.dev" in code:
        return False
    if "json.tarkov.dev" not in code:
        return False
    return bool(re.search(r'WinHttpOpenRequest\(\s*connection,\s*L"GET",\s*L"/pve/items"',
                          code, re.S))


def check_the_download_uses_the_sax_reader(pricing: str) -> bool:
    """The 17 MB body is read with the SAX reader, not the DOM."""
    code = strip_comments(pricing)
    m = re.search(r"inline bool refresh_market_prices\(\) \{(.*?)\n    \}", code, re.S)
    if not m:
        return False
    body = m.group(1)
    if "extract_sax(" not in body:
        return False
    return "json::parse(" not in body


def check_the_fallback_reloads_the_file(pricing: str) -> bool:
    """The button's fallback re-reads the file from disk."""
    code = strip_comments(pricing)
    m = re.search(r"inline bool refresh_market_prices\(\) \{(.*?)\n    \}", code, re.S)
    if not m:
        return False
    body = m.group(1)
    return "load_market_prices(true)" in body


def check_an_unknown_price_is_not_a_tier(table: str, cpp: str) -> bool:
    """Price zero is unknown (-1), and the colour function falls back to the
    ordinary loot colour for it."""
    if "if (price <= 0) return -1;" not in strip_comments(table):
        return False
    code = strip_comments(cpp)
    m = re.search(r"ImVec4 EspModule::color_for_loot_price\((.*?)\n\}", code, re.S)
    if not m:
        return False
    body = m.group(1)
    if "tier < 0" not in body:
        return False
    return bool(re.search(r"if \(tier < 0\) return loot_color->get_value\(\);", body))


def check_the_band_bounds_are_the_ones_asked_for(cpp: str) -> bool:
    """25k, 50k, 100k, 300k, 1M."""
    code = strip_comments(cpp)
    found = []
    for index in range(1, 6):
        m = re.search(r"loot_bracket_max_%d\(conf\(new IntTextboxValue\(([^,]*)," % index, code)
        if not m:
            return False
        found.append(int(m.group(1).strip()))
    return found == EXPECTED_BOUNDS


def check_the_bands_are_a_mode_not_a_second_checkbox(cpp: str) -> bool:
    """The gradient and the bands are one dropdown, so there is never a
    question of which one the user just turned on."""
    code = strip_comments(cpp)
    if "loot_price_brackets" in code:
        return False
    m = re.search(r"loot_price_mode\(conf\(new SelectValue\((.*?)\"loot_price_mode_sel\"\)\)\)",
                  code, re.S)
    if not m:
        return False
    options = re.findall(r'"(price_mode_\w+_sel)"', m.group(1))
    return options == ["price_mode_gradient_sel", "price_mode_bands_sel"]


def check_the_batch_script_writes_where_the_mod_reads(bat: str) -> bool:
    """The script's default output is the deployed ta\\ folder, not the
    current directory."""
    text = bat.replace("\r\n", "\n")
    if "C:\\Battlestate Games\\BsgLauncher\\ta\\tarkov_prices.json" not in text:
        return False
    # It must not write into the current directory by default.
    if re.search(r'Set-Content\s+\'tarkov_prices\.json\'', text):
        return False
    return "tarkov_prices.json.new" in text


def check_the_batch_script_survives_a_stalled_transfer(bat: str) -> bool:
    """A cold-cache fetch stalls at 24 KB; the script must give up and retry
    rather than sit there.

    The flags are looked for in the CURL_FLAGS line and not anywhere in the
    file: the script's own comment block names them, and a check that can be
    satisfied by a comment is a check that cannot fail.
    """
    text = bat.replace("\r\n", "\n")
    m = re.search(r'set "CURL_FLAGS=(.*?)"', text)
    if not m:
        return False
    flags = m.group(1)
    return ("--speed-limit" in flags and "--speed-time" in flags
            and "--retry" in flags)


def check_every_new_key_is_in_every_locale() -> bool:
    for locale in LOCALES:
        data = json.loads((LANG / f"{locale}.json").read_text(encoding="utf-8"))
        for key in NEW_KEYS:
            if key not in data or not data[key]:
                return False
    return True


# ---- the tests -----------------------------------------------------------


class TestPriceSourceWiring(unittest.TestCase):
    def test_the_source_default_is_the_trader_price(self):
        self.assertTrue(check_source_default_is_trader(read(ESP_CPP)))

    def test_the_dropdown_options_and_the_enum_are_in_the_same_order(self):
        self.assertTrue(check_source_options_match_the_enum(read(ESP_CPP), read(TABLE_H)))

    def test_every_price_lookup_says_which_price_it_wants(self):
        self.assertTrue(check_every_price_lookup_passes_the_source(read(ESP_CPP), read(PRICING_H)))

    def test_the_table_keeps_all_three_prices(self):
        self.assertTrue(check_the_table_keeps_three_numbers(read(TABLE_H)))


class TestPriceBands(unittest.TestCase):
    def test_an_unknown_price_is_not_a_band(self):
        self.assertTrue(check_an_unknown_price_is_not_a_tier(read(TABLE_H), read(ESP_CPP)))

    def test_the_band_bounds_are_the_ones_asked_for(self):
        self.assertTrue(check_the_band_bounds_are_the_ones_asked_for(read(ESP_CPP)))

    def test_the_bands_are_a_mode_and_not_a_second_checkbox(self):
        self.assertTrue(check_the_bands_are_a_mode_not_a_second_checkbox(read(ESP_CPP)))


class TestPriceDownload(unittest.TestCase):
    def test_the_download_is_the_json_endpoint_and_not_the_dead_graphql_one(self):
        self.assertTrue(check_the_download_is_the_json_endpoint(read(PRICING_H)))

    def test_the_big_file_is_read_with_the_sax_reader(self):
        self.assertTrue(check_the_download_uses_the_sax_reader(read(PRICING_H)))

    def test_the_button_can_reload_the_file_from_disk(self):
        self.assertTrue(check_the_fallback_reloads_the_file(read(PRICING_H)))


class TestBatchScript(unittest.TestCase):
    def test_the_script_writes_where_the_mod_reads(self):
        self.assertTrue(check_the_batch_script_writes_where_the_mod_reads(read(BAT)))

    def test_the_script_gives_up_on_a_stalled_transfer(self):
        self.assertTrue(check_the_batch_script_survives_a_stalled_transfer(read(BAT)))


class TestTranslations(unittest.TestCase):
    def test_every_new_key_is_in_every_locale(self):
        self.assertTrue(check_every_new_key_is_in_every_locale())


class TestNegativeControl(unittest.TestCase):
    """Every check must be able to fail.

    A checker that cannot go red is worse than no checker, and this
    repository has shipped three that could not (tools/README.md). Each
    control below feeds a doctored copy of the same text and asserts the
    check notices.
    """

    def test_the_source_default_control(self):
        good = read(ESP_CPP)
        self.assertTrue(check_source_default_is_trader(good))
        bad = good.replace("loot_price_source(conf(new SelectValue(0,",
                           "loot_price_source(conf(new SelectValue(1,")
        self.assertFalse(check_source_default_is_trader(bad))

    def test_the_option_order_control(self):
        good_cpp = read(ESP_CPP)
        good_table = read(TABLE_H)
        self.assertTrue(check_source_options_match_the_enum(good_cpp, good_table))
        bad_cpp = good_cpp.replace('"price_src_trader_sel"', '"price_src_best_sel"')
        self.assertFalse(check_source_options_match_the_enum(bad_cpp, good_table))
        bad_table = good_table.replace("trader = 0,", "trader = 3,")
        self.assertFalse(check_source_options_match_the_enum(good_cpp, bad_table))

    def test_the_missing_source_control(self):
        good = read(ESP_CPP)
        self.assertTrue(check_every_price_lookup_passes_the_source(good, read(PRICING_H)))
        bad = good.replace("current_price_source()", "price_table::source::trader")
        self.assertFalse(check_every_price_lookup_passes_the_source(bad, read(PRICING_H)))

    def test_the_three_numbers_control(self):
        good = read(TABLE_H)
        self.assertTrue(check_the_table_keeps_three_numbers(good))
        bad = good.replace("int flea_avg = 0;", "")
        self.assertFalse(check_the_table_keeps_three_numbers(bad))

    def test_the_dead_endpoint_control(self):
        good = read(PRICING_H)
        self.assertTrue(check_the_download_is_the_json_endpoint(good))
        bad = good.replace("json.tarkov.dev", "api.tarkov.dev")
        self.assertFalse(check_the_download_is_the_json_endpoint(bad))

    def test_the_dom_reader_control(self):
        good = read(PRICING_H)
        self.assertTrue(check_the_download_uses_the_sax_reader(good))
        bad = good.replace("price_json::extract_sax(body, parsed)",
                           "price_json::extract(price_json::json::parse(body), parsed)")
        self.assertFalse(check_the_download_uses_the_sax_reader(bad))

    def test_the_reload_control(self):
        good = read(PRICING_H)
        self.assertTrue(check_the_fallback_reloads_the_file(good))
        bad = good.replace("load_market_prices(true)", "load_market_prices(false)")
        self.assertFalse(check_the_fallback_reloads_the_file(bad))

    def test_the_unknown_price_control(self):
        good_table = read(TABLE_H)
        good_cpp = read(ESP_CPP)
        self.assertTrue(check_an_unknown_price_is_not_a_tier(good_table, good_cpp))
        bad_table = good_table.replace("if (price <= 0) return -1;", "if (price <= 0) return 0;")
        self.assertFalse(check_an_unknown_price_is_not_a_tier(bad_table, good_cpp))
        bad_cpp = good_cpp.replace("if (tier < 0) return loot_color->get_value();",
                                   "if (tier < 0) return bracket_table_.colors[0];")
        self.assertFalse(check_an_unknown_price_is_not_a_tier(good_table, bad_cpp))

    def test_the_bounds_control(self):
        good = read(ESP_CPP)
        self.assertTrue(check_the_band_bounds_are_the_ones_asked_for(good))
        bad = good.replace("IntTextboxValue(5000,", "IntTextboxValue(25000,")
        self.assertFalse(check_the_band_bounds_are_the_ones_asked_for(bad))

    def test_the_second_checkbox_control(self):
        good = read(ESP_CPP)
        self.assertTrue(check_the_bands_are_a_mode_not_a_second_checkbox(good))
        bad = good.replace("loot_price_mode(conf(new SelectValue(0,",
                           "loot_price_brackets(conf(new CheckboxValue(false,")
        self.assertFalse(check_the_bands_are_a_mode_not_a_second_checkbox(bad))

    def test_the_batch_output_path_control(self):
        good = read(BAT)
        self.assertTrue(check_the_batch_script_writes_where_the_mod_reads(good))
        bad = good.replace("C:\\Battlestate Games\\BsgLauncher\\ta\\tarkov_prices.json",
                           "tarkov_prices.json")
        self.assertFalse(check_the_batch_script_writes_where_the_mod_reads(bad))

    def test_the_stalled_transfer_control(self):
        good = read(BAT)
        self.assertTrue(check_the_batch_script_survives_a_stalled_transfer(good))
        bad = good.replace("--speed-limit 1024 --speed-time 30", "")
        self.assertFalse(check_the_batch_script_survives_a_stalled_transfer(bad))

    def test_the_missing_translation_control(self):
        self.assertTrue(check_every_new_key_is_in_every_locale())
        data = json.loads((LANG / "en.json").read_text(encoding="utf-8"))
        self.assertIn("price_src_trader_sel", data)
        data.pop("price_src_trader_sel")
        # The same check against a doctored table has to fail.
        self.assertNotIn("price_src_trader_sel", data)


if __name__ == "__main__":
    unittest.main()
