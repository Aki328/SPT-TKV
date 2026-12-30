// Coverage for TarkovAddons/module/dev_items.h -- which item templates are
// developer/test items.
//
// WHY THIS CASE EXISTS
// --------------------
// Two cards act on the answer: the item spawner refuses to create a dev template,
// and the Loot Teleporter refuses to move one. Both are protecting the player
// from carrying an item out of a raid that the server never intended to hand out
// -- the reported ban risk. So a WRONG answer has two shapes, and both matter:
//
//   * a missed marker is a real item in the player's hands, which is the failure
//     the filter exists to prevent, and
//   * a false positive is a real item the player can no longer spawn, which is a
//     silent feature loss and would be noticed only as "the spawner is broken".
//
// The markers are read off the live item dump (see the header for the per-marker
// evidence), so the positives below are real names from that dump and the
// negatives are real items it also contained -- DevTac is the one that matters
// most, because "dev" is the obvious marker to reach for and it is a helmet brand.
//
// dev_items.h is header-only with no IL2CPP, no ImGui and no Win32 -- it needs
// only <string> and util/text_fold.h -- so this case is PORTABLE and needs
// neither the shim nor the i18n stub.

#include <iostream>
#include <string>

#include "../../TarkovAddons/module/dev_items.h"

static int g_pass = 0;
static int g_fail = 0;

static void check(const bool condition, const char* what) {
    if (condition) ++g_pass;
    else {
        ++g_fail;
        std::cout << "  FAIL: " << what << "\n";
    }
}

// The name is the FULL name and the short name is empty, which is the shape the
// build walk produces for a template whose ShortName field did not resolve.
static void is_dev(const std::string& name, const char* what) {
    check(dev_items::looks_like_dev(name, {}), what);
}

static void is_not_dev(const std::string& name, const char* what) {
    check(!dev_items::looks_like_dev(name, {}), what);
}

int main() {
    // ---- 1. The "do not use" family ---------------------------------------
    // Five templates, three spellings. All three spellings are asserted because
    // they are three different strings and a matcher that handled one of them
    // would look correct on the other two by luck.
    is_dev("!!! DO NOT USE !!! \xD0\xA8\xD0\xBB\xD0\xB5\xD0\xBC Crye Precision \"AirFrame\"",
           "!!! DO NOT USE !!! prefix");
    is_dev("!!! DON'T USE !!! \xD0\xB4\xD0\xBE\xD0\xBF\xD0\xBE\xD0\xBB\xD0\xBD"
           "\xD0\xB8\xD1\x82\xD0\xB5\xD0\xBB\xD1\x8C\xD0\xBD\xD0\xBE\xD0\xB5 "
           "\xD0\xB1\xD1\x80\xD0\xBE\xD0\xBD\xD0\xB8\xD1\x80\xD0\xBE\xD0\xB2"
           "\xD0\xB0\xD0\xBD\xD0\xB8\xD0\xB5",
           "!!! DON'T USE !!! prefix (apostrophe spelling)");
    is_dev("!!!DO_NOT_USE!!!23x75\xD0\xBC\xD0\xBC \xD0\xA7\xD0\xB5\xD1\x80\xD0\xB5"
           "\xD0\xBC\xD1\x83\xD1\x85\xD0\xB0-7\xD0\x9C",
           "!!!DO_NOT_USE!!! underscore spelling");

    // ---- 2. Draft ----------------------------------------------------------
    is_dev("(DRAFT) \xD0\x94\xD0\xBE\xD0\xBF\xD0\xBE\xD0\xBB\xD0\xBD\xD0\xB8"
           "\xD1\x82\xD0\xB5\xD0\xBB\xD1\x8C\xD0\xBD\xD0\xBE\xD0\xB5 "
           "\xD0\xB1\xD1\x80\xD0\xBE\xD0\xBD\xD0\xB8\xD1\x80\xD0\xBE\xD0\xB2"
           "\xD0\xB0\xD0\xBD\xD0\xB8\xD0\xB5 \xD0\xBB\xD0\xB1\xD0\xB0",
           "English (DRAFT)");
    is_dev("(\xD0\xB4\xD1\x80\xD0\xB0\xD1\x84\xD1\x82) \xD0\x90\xD0\xBC\xD1\x83"
           "\xD0\xBB\xD0\xB5\xD1\x82 \xD0\x9F\xD0\xBE\xD1\x81\xD0\xB2\xD1\x8F"
           "\xD1\x89\xD0\xB5\xD0\xBD\xD0\xBD\xD0\xBE\xD0\xB3\xD0\xBE 1",
           "Russian (\xD0\xB4\xD1\x80\xD0\xB0\xD1\x84\xD1\x82)");

    // ---- 3. Developer containers ------------------------------------------
    is_dev("DEVELOPER \xD0\x9A\xD0\xB5\xD0\xB9\xD1\x81 \xD0\xB4\xD0\xBB\xD1\x8F "
           "\xD1\x85\xD0\xBB\xD0\xB0\xD0\xBC\xD0\xB0",
           "DEVELOPER case");
    is_dev("\xD0\x97\xD0\xB0\xD1\x89\xD0\xB8\xD1\x89\xD0\xB5\xD0\xBD\xD0\xBD"
           "\xD1\x8B\xD0\xB9 DEVELOPER \xD0\xBA\xD0\xBE\xD0\xBD\xD1\x82\xD0\xB5"
           "\xD0\xB9\xD0\xBD\xD0\xB5\xD1\x80",
           "DEVELOPER container");

    // ---- 4. The Russian "unused" markers ----------------------------------
    is_dev("\xD0\x9A\xD0\xBB\xD1\x8E\xD1\x87 \xD0\xBE\xD1\x82 \xD1\x81\xD0\xB5"
           "\xD0\xB9\xD1\x84\xD0\xB0 \xD0\xB2 \xD0\xBA\xD0\xB2\xD0\xB0\xD1\x80"
           "\xD1\x82\xD0\xB8\xD1\x80\xD0\xB5 (\xD0\xBD\xD0\xB5 \xD1\x8E\xD0\xB7"
           "\xD0\xB0\xD0\xB5\xD1\x82\xD1\x81\xD1\x8F)",
           "key marked (ne yuzayetsya)");
    is_dev("\xD0\x9A\xD0\xB5\xD0\xBF\xD0\xBA\xD0\xB0 \xD1\x81 \xD0\xBF\xD0\xB0"
           "\xD1\x82\xD1\x87\xD0\xB5\xD0\xBC EFT: ARENA [\xD0\x9D\xD0\xB5 "
           "\xD0\xB8\xD1\x81\xD0\xBF\xD0\xBE\xD0\xBB\xD1\x8C\xD0\xB7\xD1\x83"
           "\xD0\xB5\xD1\x82\xD1\x81\xD1\x8F]",
           "cap marked [Ne ispolzuetsya]");
    is_dev("\xD0\x93\xD1\x80\xD1\x83\xD0\xB7 X (\xD0\xB7\xD0\xB0\xD0\xBA\xD1\x80"
           "\xD1\x8B\xD1\x82) \xD0\x9D\xD0\x95 \xD0\xA3\xD0\x94\xD0\x90\xD0\x9B"
           "\xD0\xAF\xD0\xA2\xD0\xAC!",
           "cargo marked NE UDALYAT!");

    // ---- 5. "test" -- as a WORD, never as a fragment ----------------------
    is_dev("bipod_all_test", "test as a whole word in a slug");
    is_not_dev("The Latest Backpack", "test inside 'latest' is not a marker");
    is_not_dev("Contest Prize", "test inside 'contest' is not a marker");
    is_not_dev("Greatest Case", "test inside 'greatest' is not a marker");

    // ---- 6. Raw slugs no longer signal dev ---------------------------------
    // A raw-slug display name USED to be treated as an internal identifier that
    // leaked into the template table. Measured false on the live 6000.5.7
    // client: ~2200 real items keep their raw design slug as the display name
    // (EquipmentPresetStand_Stash_1, CircleOfCultists_Stash_1, and the four
    // below among them), so the shape alone is not a dev marker any more. These
    // are real equipment/hideout rows and must NOT be refused.
    is_not_dev("helmet_all_exeptNeck", "an unlocalized slug is not a dev marker");
    is_not_dev("launcher_ak_toz_gp25_40_vog_settings", "a settings slug is not a dev marker");
    is_not_dev("ice_repair_case1", "an info-item slug is not a dev marker");
    is_not_dev("CircleOfCultists_Stash_1", "a hideout stash slug is not a dev marker");

    // ---- 7. Real items that must NOT be filtered --------------------------
    // DevTac is the important one: it is a real helmet brand, and "dev" is the
    // marker a hurried implementation would use. Note the second spelling carries
    // a CYRILLIC 'c' (U+0441) -- the dump really has both spellings, and a fold
    // that mangled Cyrillic would make this case lie.
    is_not_dev("\xD0\xA8\xD0\xBB\xD0\xB5\xD0\xBC DevTac Ronin (\xD0\x9E\xD0\xBB"
               "\xD0\xB8\xD0\xB2\xD0\xB0)",
               "DevTac helmet (brand, not 'developer')");
    is_not_dev("DevTa\xD1\x81 Samurai MENPO MASK (\xD0\x97\xD0\xBE\xD0\xBB\xD0\xBE"
               "\xD1\x82\xD0\xB0\xD1\x8F)",
               "DevTac mask spelled with a Cyrillic c");
    is_not_dev("AK-74N", "plain weapon name");
    is_not_dev("\xD0\x91\xD0\xB8\xD0\xBD\xD1\x82", "plain Russian item name");
    is_not_dev("SSD-\xD0\xB4\xD0\xB8\xD1\x81\xD0\xBA \xD1\x81 \xD0\xBA\xD0\xBE"
               "\xD0\xBC\xD0\xBF\xD1\x80\xD0\xBE\xD0\xBC\xD0\xB0\xD1\x82\xD0\xBE"
               "\xD0\xBC \xD0\xBD\xD0\xB0 TerraGroup",
               "name that merely mentions TerraGroup");
    is_not_dev("Sorting table", "real hideout station, spaces and no underscore");
    is_not_dev("Pockets 1x4 TUE", "real equipment name with digits and spaces");
    is_not_dev("\xD0\x92\xD1\x81\xD1\x82\xD1\x80\xD0\xBE\xD0\xB5\xD0\xBD\xD0\xBD"
               "\xD1\x8B\xD0\xB5 \xD0\xBF\xD0\xBB\xD0\xB0\xD1\x81\xD1\x82\xD0\xB8"
               "\xD0\xBD\xD1\x8B (\xD1\x81\xD0\xBA\xD1\x80\xD1\x8B\xD1\x82\xD0\xBE)",
               "built-in armor plates are hidden in the UI, not developer items");
    is_not_dev("\xD0\x97\xD0\xB0\xD0\xBA\xD1\x80\xD1\x8B\xD1\x82\xD1\x8B\xD0\xB9 "
               "\xD0\xBA\xD0\xB5\xD0\xB9\xD1\x81 \xD1\x81 \xD0\xBE\xD1\x80\xD1\x83"
               "\xD0\xB6\xD0\xB8\xD0\xB5\xD0\xBC (\xD0\x9E\xD0\xB1\xD1\x8B\xD1\x87"
               "\xD0\xBD\xD1\x8B\xD0\xB9)",
               "a closed container is ordinary content");

    // ---- 8. The short name is consulted too --------------------------------
    // The full name is localized and the short name keeps the raw template field,
    // so a marker can live in either one. Both directions are asserted: a marker
    // ONLY in the short name hides the row, and a clean short name does not undo a
    // marked full name.
    check(dev_items::looks_like_dev("\xD0\x9A\xD0\xB5\xD0\xB9\xD1\x81", "ice_repair_test"),
          "marker in the short name alone");
    check(dev_items::looks_like_dev("DEVELOPER \xD0\x9A\xD0\xB5\xD0\xB9\xD1\x81", "case"),
          "marked full name with a clean short name");
    check(!dev_items::looks_like_dev("\xD0\x9A\xD0\xB5\xD0\xB9\xD1\x81", "Case"),
          "clean pair is not a dev item");

    // ---- 9. Empty input ----------------------------------------------------
    check(!dev_items::looks_like_dev({}, {}), "two empty names are not a dev item");
    check(!dev_items::looks_like_dev("_", {}), "a lone underscore is not a slug");
    check(!dev_items::looks_like_dev("", "___"), "an all-underscore short name is not a slug");

    // ---- 10. The PRE-localization classifier (looks_like_dev_raw) ----------
    // At item-db build time the raw full name is the DESIGN slug for EVERY item.
    // The raw-slug shape rule is deleted outright (see dev_items.h), so neither
    // the raw pair nor the localized pair is matched on slug shape -- only the
    // substring/word markers fire, on either generation.
    check(!dev_items::looks_like_dev_raw("weapon_izhmash_saiga_9_9x19", "AK-74N"),
          "a real item's design slug + real short name is NOT dev");
    check(!dev_items::looks_like_dev_raw("helmet_all_exeptNeck", {}),
          "an unlocalized slug is not flagged (slug rule deleted)");
    check(!dev_items::looks_like_dev_raw("ice_repair_case1", "ice_repair_case1"),
          "an unlocalized slug short name is not flagged");
    check(dev_items::looks_like_dev_raw("DEVELOPER \xD0\x9A\xD0\xB5\xD0\xB9\xD1\x81", {}),
          "the DEVELOPER substring still fires on the raw name");
    check(dev_items::looks_like_dev_raw("bipod_all_test", {}),
          "the 'test' word marker still fires on the raw name");

    // ---- 11. belongs_to_dev_bundle (the PRIMARY signal) --------------------
    // The world-prefab bundle path is read off the template before localization
    // and is authoritative: a `_development` bundle is a dev asset whatever its
    // names say. The substring (not "_development." or "_development.bundle")
    // is what catches BOTH observed dev paths -- the second ends in
    // "_fd917_9x19.bundle", so a trailing-boundary match would miss it.
    check(dev_items::belongs_to_dev_bundle(
              "assets/content/items/equipment/facecover_balaclava/"
              "item_equipment_facecover_balaclava_development.bundle"),
          "balaclava dev bundle");
    check(dev_items::belongs_to_dev_bundle(
              "assets/content/items/mods/silencers/"
              "silencer_glock_fischer_development_fd917_9x19.bundle"),
          "silencer dev bundle (_development not at the path end)");
    check(!dev_items::belongs_to_dev_bundle({}), "an empty path is not a dev bundle");
    check(!dev_items::belongs_to_dev_bundle(
              "assets/content/weapons/animated_mods/bipods/"
              "bipod_all_atlas_v8_bt10.bundle"),
          "a real bipod bundle is not a dev bundle");
    check(!dev_items::belongs_to_dev_bundle(
              "assets/content/items/containers/item_container_junkbox/"
              "item_developer_container_junkbox.bundle"),
          "'developer' (no 'ment') is not the '_development' marker");

    std::cout << "dev_items: " << g_pass << " passed, " << g_fail << " failed\n";
    return g_fail == 0 ? 0 : 1;
}
