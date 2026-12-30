#pragma once
#include <string>

#include "../util/text_fold.h"

// Developer/test items: templates the game ships for its own use and a player
// must never be handed. Two consequences, and the second is why this exists:
//
//   * Spawning one into a raid can leave an item the server never expected, and
//     CARRYING IT OUT is the reported ban risk. The spawner refuses them, and
//     the picker does not list them.
//   * The Loot Teleporter must not drag one across the map either -- moving it
//     is the same item in the player's hands, so the same risk.
//
// WHAT THE MARKERS ARE, AND WHERE THEY COME FROM
// ----------------------------------------------
// They are not guessed. Each one below was read off the live 2026-10-31 item
// dump the handbook cross-tab logged (the `handbook/loot absent [...]` lines,
// which name every item with no handbook category -- dev items never have one):
//
//   "!!!"                     5 templates: "!!! DO NOT USE !!!", "!!!DO_NOT_USE!!!"
//   "do not use" / "don't use" / "do_not_use"
//                             the same five, in their three spellings
//   "draft" / "драфт"         9 templates: "(DRAFT) ...", "(драфт) Амулет 1..5"
//   "developer"               2 containers: "DEVELOPER Кейс для хлама",
//                             "Защищенный DEVELOPER контейнер"
//   "не юзает"                4 keys: "… (не юзается)"
//   "не использует"           1 cap: "Кепка с патчем EFT: ARENA [Не используется]"
//   "не удалят"               1: "Груз X (закрыт) НЕ УДАЛЯТЬ!"
//   "test" as a WORD          "bipod_all_test" (and only as a word -- "latest",
//                             "contest" and "greatest" are not dev items)
//
// THE RAW-SLUG SHAPE RULE, AND WHY IT WAS DELETED
// ----------------------------------------------
// An earlier rule treated an UNLOCALIZED name of raw-slug shape (lowercase
// ASCII, digits and underscores, no spaces -- "helmet_all_exeptNeck",
// "ice_repair_case1") as an internal identifier that leaked into the template
// table. It assumed the game localizes every real item's display name, so a
// still-slug name could only be an internal id. Measured false 2026-12-06 on
// the live 6000.5.7 client: the localize pass resolved only ~3842 of 6058 FULL
// names, so ~2200 real items keep their raw design slug as the display name
// (EquipmentPresetStand_Stash_1, WeaponStand_Stash_3, CircleOfCultists_Stash_1,
// item_drink_waterration, item_ammo_box_762x39_20_US ...). The slug rule
// refused every one of them. The rule is therefore deleted: the shape alone no
// longer discriminates dev from real, and a name that is still a slug is not a
// signal.
//
// WHAT IS DELIBERATELY NOT A MARKER
// ---------------------------------
// "dev" is not matched on its own, because DevTac is a real helmet brand the
// game sells ("Шлем DevTac Ronin (Олива)"). "DEVELOPER" is a whole word and is
// matched as one. Nor is "закрыт"/"скрыто": those mark ordinary closed
// containers and built-in armor plates, which are real game content.
//
// PRIORITY: THE WORLD-PREFAB BUNDLE PATH IS THE PRIMARY SIGNAL
// -----------------------------------------------------------
// The strongest runtime-observable signal is the template's world-prefab bundle
// path (ItemTemplate.Prefab.path) carrying `_development`: a dev item whose
// world object lives in a `_development` bundle cannot be mistaken for real
// content whatever its display name says, and the path is read off the
// template's own data BEFORE localization runs, so it cannot be fooled by a
// name that happens to look clean. The two observed dev bundle paths are
//
//     assets/content/items/equipment/facecover_balaclava/
//         item_equipment_facecover_balaclava_development.bundle
//     assets/content/items/mods/silencers/
//         silencer_glock_fischer_development_fd917_9x19.bundle
//
// so `_development` is followed by ".bundle" in one and by "_fd917_9x19.bundle"
// in the other, which is why the predicate matches the bare substring
// `_development` (leading underscore = path-component boundary) rather than
// `_development.bundle` or `_development.`. The bare substring is safe: every
// path in the shipped item table that carries `_development` is a dev item, and
// "development" is not a word any production asset slug uses.
//
// The name markers above are the FALLBACK, not the other way round: they catch
// a dev item whose Prefab.path is empty or that reuses a production bundle
// ("!!! DO NOT USE !!!" points at a real muzzle bundle, "bipod_all_test" at a
// real bipod bundle). bundle-first still leaves them correct -- the bundle
// predicate returns false for them and the name markers then fire.
//
// Both the full name and the short name are consulted: the full name is what
// the game localizes ("DEVELOPER Кейс для хлама"), the short name is the raw
// template field and can carry a marker the localized full name dropped.
//
// OTHER DEV-ITEM EFFECTS, INVESTIGATED AND NOT USED
// ------------------------------------------------
// These fields look dev-adjacent but are not the signal, for the reason on
// each line. They are listed so a future reader does not re-derive them.
//
//   * ELootRarity.Not_exist = -1 (dump.cs:208370), read as ItemTemplate.Rarity
//     (dump.cs:447603). Too broad: "Not_exist" is the value for EVERY item that
//     has no loot rarity -- hundreds of real items, not just dev rows.
//   * ArmoredEquipmentTemplate (TypeDefIndex 11828, dump.cs:445111):
//     armorClass (0x184, dump.cs:445118), BluntThroughput (0x19C,
//     dump.cs:445124), Durability (0x17C, dump.cs:445116). Not dev-specific:
//     these are ordinary armor stats on every real armor template, so a dev
//     armor would carry normal values and a real armor can carry any of them.
//   * Indestructibility: does NOT exist as a game field -- no dump.cs match at
//     all. It is server-side only (the SPT server's items.json carries
//     "Indestructibility": 0.9) and is therefore not observable on the client
//     template, so it can never be the client-side classifier.

namespace dev_items {

    namespace detail {

        inline bool is_ascii_letter(const char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        }

        // A marker that cannot appear inside an unrelated word.
        inline bool contains(const std::string& haystack, const std::string& needle) {
            return haystack.find(needle) != std::string::npos;
        }

        // A marker that CAN appear inside a word ("test" in "latest"). The
        // boundary is ASCII-only on purpose: a UTF-8 continuation byte (>=0x80)
        // is not an ASCII letter, so a Cyrillic neighbour counts as a boundary,
        // which is the right answer for a Latin needle inside a mixed string.
        inline bool contains_word(const std::string& haystack, const std::string& word) {
            std::size_t at = haystack.find(word);
            while (at != std::string::npos) {
                const bool left_ok = at == 0 || !is_ascii_letter(haystack[at - 1]);
                const std::size_t end = at + word.size();
                const bool right_ok = end >= haystack.size() || !is_ascii_letter(haystack[end]);
                if (left_ok && right_ok) return true;
                at = haystack.find(word, at + 1);
            }
            return false;
        }

        inline bool looks_like_dev_one(const std::string& folded) {
            // Unambiguous as substrings: none of these occur in a real item name
            // in any shipped locale (see the header's list).
            static const char* const kSubstrings[] = {
                "!!!",
                "do not use",
                "dont use",
                "don't use",
                "do_not_use",
                "developer",
                "не юзает",
                "не использует",
                "не удалят",
            };
            for (const char* needle : kSubstrings)
                if (contains(folded, needle)) return true;

            // Word markers: "test" must not fire on "latest"/"contest".
            static const char* const kWords[] = {
                "test",
                "draft",
                "драфт",
            };
            for (const char* word : kWords)
                if (contains_word(folded, word)) return true;

            return false;
        }

        // Consult each of the pair. The ShortName field is the game's own
        // untranslated template short name -- a raw slug for the majority of
        // real items ("weapon_izhmash_saiga_9_9x19") -- so only the
        // substring/word markers ("!!!", "test", ...) mean anything on either
        // name. The empty-pair short-circuit and the "short name is not just
        // the full name again" guard live here so both classifiers below share
        // them.
        inline bool looks_like_dev_pair(const std::string& name, const std::string& short_name) {
            if (name.empty() && short_name.empty()) return false;
            if (looks_like_dev_one(text_fold::folded(name))) return true;
            if (short_name != name
                && looks_like_dev_one(text_fold::folded(short_name)))
                return true;
            return false;
        }

    } // namespace detail

    // True when the template's world-prefab bundle path belongs to a dev item
    // bundle, i.e. the path contains the substring `_development`. This is the
    // PRIMARY dev-item signal (see the header's priority section): the bundle
    // path is read off the template before localization and is authoritative,
    // while the name markers in looks_like_dev / looks_like_dev_raw are the
    // fallback for dev items whose path is empty or reuses a real bundle.
    //
    // An empty path (no world prefab) answers false: there is no bundle to
    // inspect, and the caller falls through to the name markers.
    inline bool belongs_to_dev_bundle(const std::string& prefab_path) {
        return prefab_path.find("_development") != std::string::npos;
    }

    // The classifier, for either the pre-localization RAW pair or the localized
    // pair. Only the substring/word markers ("!!!", "developer", "test",
    // "draft", "не юзает", ...) fire. The raw-slug shape rule is deleted (see
    // the header): the live client leaves ~2200 real items' full names as raw
    // design slugs, so the shape alone no longer discriminates. The two entry
    // points below stay distinct so each call site keeps documenting which
    // generation it classifies, even though the classifier is now the same for
    // both.
    inline bool looks_like_dev(const std::string& name, const std::string& short_name) {
        return detail::looks_like_dev_pair(name, short_name);
    }

    // Same classifier; named distinctly so the pre-localization call site keeps
    // documenting that it runs before localization.
    inline bool looks_like_dev_raw(const std::string& name, const std::string& short_name) {
        return detail::looks_like_dev_pair(name, short_name);
    }

} // namespace dev_items
