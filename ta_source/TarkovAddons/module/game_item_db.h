#pragma once

// Live item database — enumerates every ItemTemplate from the game's own
// ItemFactory (captured at raid init by ItemModule's hk_init_level hook),
// replacing the static assets/item_database.h snapshot that went stale and
// only covered EN/FR names.
//
// Path (dump-verified 2026-09-25):
//   EFT.ItemFactory.ItemTemplates (JsonType.ItemTemplates)
//     -> Dictionary<MongoID, EFT.InventoryLogic.ItemTemplate>
//
// Layout history (all AV-guarded now):
//   - MongoID = { uint32 _timeStamp, uint64 _counter, Il2CppString* _stringID }
//     = 24 bytes (IL-verified). Its string id is MongoID.ConvertToString =
//     timeStamp.ToString("X8") + counter.ToString("X16") — emitted lowercase
//     to match the id format already stored in saved configs.
//   - Dictionary entry = { int hashCode, int next, MongoID key, ItemTemplate* }
//     -> stride 40, value at +32. The earlier 32-byte assumption read each
//     key's _stringID as the value — sampling saw String objects, never
//     matched ItemTemplate, and the db came back silently empty.
//   - ItemTemplates may BE the dictionary (JsonType.ItemTemplates implements
//     the Dictionary<MongoID, ItemTemplate> enumeration directly — verified
//     via ItemFactory.CreateAllItemsEver passing `this.ItemTemplates` to
//     Enumerable.Where over KeyValuePair). The naive "reinterpret the object
//     as a Dictionary and read m_p_entries" shortcut caused the raid-load AV
//     (arbitrary field data at offset 24) and was removed wholesale — which
//     broke the db entirely: field discovery finds no Dictionary-typed FIELD
//     on the object because its own fields are the dictionary internals
//     (09-25 evening 4). The identity probe below re-enables that route
//     SAFELY: klass identity checked by NAME (ancestry/interface), then
//     layout guarded by readability, then content-sampled before use.

#include <atomic>
#include <format>
#include <memory>
#include <mutex>
#include <Windows.h>
#include <functional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "dev_items.h"
#include "game_state.h"
#include "main_thread_dispatch.h"
#include "game_enums.h"
#include "item_categories.h"
#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/gc_pause.h"
#include "../il2cpp/il2utils.h"
#include "../util/item_search_index.h"
#include "../util/logger.h"
#include "../util/tracy_bridge.h"

namespace game_items {
    struct entry
    {
        std::string id;
        std::string name;
        // The SHORT display name, localized the same way `name` is.
        //
        // Both names are carried because the game has two, and the mod used to
        // carry one of them. The ESP DRAWS the short name -- EspModule
        // resolves an item's short name for every label it writes -- while the
        // search box searched the FULL name only, so the string on screen was
        // frequently not a string the box accepted.
        //
        // The cost is one more owning string per template: ~192 KB of struct
        // fields for ~6000 templates, plus the heap behind the names. That is
        // accepted rather than avoided, and the reason is the neighbouring
        // `name` field: it is already an owning std::string for the same 6000
        // rows, so the second one doubles a cost this file already pays instead
        // of introducing a new shape. The alternative -- an arena of offsets --
        // would have been the smaller change to the MEMORY and the larger
        // change to the code, and the string is the thing every consumer
        // actually wants.
        std::string short_name;
        // ItemTemplate.QuestItem — a static template property (NOT "is loot for a
        // quest I have started", which is the separate active-quest filter).
        //
        // Recorded here so spawn pickers can exclude quest items while name lookups
        // keep working for quest items that legitimately appear in a raid. Quest
        // items are spawned by the Quest Completer's own path, not the generic
        // create-item UI.
        bool quest_item = false;
        // A developer/test template, per module/dev_items.h. Decided
        // bundle-first: dev_items::belongs_to_dev_bundle(prefab_path) is the
        // PRIMARY signal (the world-prefab bundle path is read off the template
        // before localization and cannot be fooled by a clean name), with the
        // name markers as the FALLBACK for dev items whose prefab path is empty
        // or reuses a production bundle. Recomputed after localization on the
        // localized pair (the localized name can be the one carrying a name
        // marker the raw pair lacked), then cached here because the loot filter
        // and the spawn path ask per item and must not re-fold every name on
        // every frame.
        bool dev_item = false;
        // ItemTemplate.Width / Height, in grid cells. Resolved from the same template objects
        // the name already comes from, so the marginal cost is two field reads per template at
        // build time. Used to size a stack against a grid before asking the server to place it
        // (hideout result collection).
        //
        // 0 means "not resolved": ItemTemplate declares its size on a base class, and a server
        // that renames the backing field leaves these at 0 rather than guessing at a size.
        int width = 0;
        int height = 0;
        // The loot bucket, from the concrete ItemTemplate subclass. See
        // item_categories::loot and loot_from_template_class for why this is the type
        // and not a field, and for the precedence rules.
        //
        // One byte, resolved once at build time from a name that is already in the
        // class object. Deliberately NOT the class name as a std::string: 6,000
        // owning copies of a string the process already holds would be ~192 KB and a
        // second owner for data nothing would ever free.
        //
        // loot::unknown is a real value, not a default to ignore: it means the class
        // was not in the table, and the filter falls back rather than excluding.
        item_categories::loot loot_kind = item_categories::loot::unknown;

        // The concrete template class name, as a NON-OWNING pointer to the interned
        // string il2cpp keeps in its metadata (`tpl->klass->name`). Same reasoning as
        // loot_kind directly above -- no owning copy -- but kept as the name rather
        // than only as a bucket, because the bucket throws away the one fact an
        // audit needs: which class a row it could not place actually was.
        //
        // LIFETIME: class metadata is loaded with the assembly and held for the life
        // of the process, so this pointer outlives the snapshot that carries it. It
        // is never freed here, and it must not be. nullptr means the class was
        // unreadable, and no caller may assume a name.
        const char* class_name = nullptr;

        // The world-prefab bundle path, from ItemTemplate.Prefab.path.
        //
        // ItemTemplate.Prefab is a public field (dump.cs:455545) of type
        // ResourceKey, and ResourceKey.path is a public field of that
        // (dump.cs:306232) holding the BUNDLE path -- the same string the game
        // names in its own "…bundle is not loaded. You should load it first."
        // exception (Player.log:112716).
        //
        // Recorded here so the spawn path can ask whether a template's world
        // prefab is AVAILABLE BEFORE it creates an item, instead of creating
        // one and then discovering that it cannot be thrown. That ordering is
        // the difference between "the card says why it did nothing" and "an
        // item exists that the game owns and the player does not".
        //
        // Empty means "not resolved" -- the field was missing, or the Prefab
        // was null -- and the caller must then treat the template as
        // UNKNOWN rather than as available.
        std::string prefab_path;

        // The ResourceKey OBJECT, not just its path.
        //
        // The pool loader needs the object: ObjectsFactory.Pools keys its
        // PoolsDictionary by ResourceKey, and AddToken takes one, so a path
        // string is not enough.
        //
        // LIFETIME: the ItemTemplate objects are held by the live
        // ItemFactory.ItemTemplates dictionary for the whole raid, and the
        // ResourceKey is a FIELD of the template, so it stays alive with it.
        // The pointer is therefore valid for as long as the db is, which is
        // one raid. It is still validated at the point of use
        // (eft_api::is_il2cpp_object_likely_valid), because a pointer this
        // old deserves a check before it is dereferenced.
        Il2CppObject* prefab_key = nullptr;

        // ---- THE TEMPLATE TREE ------------------------------------------------
        //
        // ItemTemplate is not a flat list of items; it is a TREE, and the non-leaf
        // nodes are its own grouping nodes. Proven from the dump (GameDump 115147510 /
        // 125048146, EFT.InventoryLogic):
        //
        //   ItemTemplate.<ParentId>k__BackingField   0x100  Nullable<MongoID>
        //   ItemTemplate.<_type>k__BackingField      0x120  NodeType
        //   ItemTemplate.<Parent>k__BackingField      0x140  ItemTemplate
        //
        //   enum NodeType { Item = 0, Preset = 1, Node = 2 }
        //
        // These three fields were read to expand a quest condition's CATEGORY target --
        // a `target` entry that names a group rather than an item, which is how a
        // sidequest asks for "a wide variety of items at the same time". MEASURED
        // 2026-10-18 12:05 and it does not work: the handbook category ids (the
        // 597a... range) are not keys in this dictionary. Two disjoint hierarchies.
        // See the note at template_tree_nodes below for the full refutation.
        //
        // KEPT anyway, because they are what made the refutation possible, and
        // "how many templates are nodes" is the first number any future route needs.
        // parent_index is an index rather than a string deliberately: 6,000 owning
        // copies of an id the process already holds is the ~192 KB the loot_kind note
        // above refuses to spend.
        inline static constexpr uint32_t kNoParent = 0xFFFFFFFFu;
        uint32_t parent_index = kNoParent;

        // _type, the raw NodeType: Item = 0, Preset = 1, Node = 2 (see
        // game_items::NodeType in module/game_enums.h). Kept as the VALUE
        // rather than as an `is_node` flag because the middle one decides whether a
        // gap in another table is real loot: a preset is a NAMED VARIANT of a
        // template and lives in the same dictionary, so a flag that folds it in with
        // items makes every "this item has no row anywhere" count read as loot.
        // 0 is also what an unresolved `_type` leaves, which still means "treat as an
        // item" -- the same fallback the old flag had.
        NodeType node_type = NodeType::item;

        // This template NAMED a parent, and that parent is not in the dictionary. Kept
        // per-entry rather than only as a publish-time total, so template_tree_nodes()
        // can report it from the snapshot alone -- a counter already overwritten by the
        // next rebuild says nothing about the tree currently in hand.
        bool parent_misses_pending = false;
    };

    // ---- PUBLISHED DATABASE ------------------------------------------------
    // The entries and the id->index map travel together as one immutable
    // object, swapped in by a single pointer store.
    //
    // Two separate globals could not work, for two independent reasons.
    //
    //  1. Threads. localize_snapshot() runs on a DETACHED thread (prewarm) and
    //     used to rewrite entry::name in place, while the render thread read
    //     those std::strings through ItemSearchValue's menus and through
    //     name_by_id() from four module menus. build() meanwhile did
    //     `g_snapshot = std::move(out)`, freeing the very vector the
    //     localization thread was walking. That is the same use-after-free as
    //     the ESP skeleton crash, in a different file.
    //
    //  2. Consistency, even single-threaded. name_by_id() and dimensions() each
    //     need both halves; reading them as two globals could pair a freshly
    //     built vector with a stale index and read the wrong entry, or index
    //     past the end of the new one.
    struct db_snapshot
    {
        std::vector<entry> entries;
        // id -> index into entries (audit 09-25 #1: name_by_id was an O(N) scan
        // over ~every template, quadratic on the loot-scan fallback path).
        std::unordered_map<std::string, size_t> index;
    };
    using db_snapshot_ptr = std::shared_ptr<const db_snapshot>;

    // Held only while g_db is being read or replaced -- never across a build()
    // or a localization pass. Readers get a shared_ptr and are then lock-free.
    inline std::mutex g_publish_mutex;
    inline db_snapshot_ptr g_db = std::make_shared<const db_snapshot>();
    inline std::atomic<bool> g_built{false};
    // Serializes build(): the event edge (prewarm on the game thread at
    // InitLevel) and the snapshot() heal (render thread) must never enumerate
    // and publish concurrently. Held across the whole enumeration; readers
    // never take it (they take g_publish_mutex only, briefly, in
    // current_snapshot()), so a slow build cannot stall a lookup.
    inline std::mutex g_build_mutex;
    // Heal backoff for the snapshot() retry: snapshot() is called per loot
    // item, and a permanently-failing build() spammed ~60 debug lines/second
    // (09-25 log). Timestamp of the last failed attempt; the heal retries at
    // most once per kBuildRetryIntervalMs (see snapshot()). Atomic because
    // snapshot() is reachable from the render thread.
    inline std::atomic<ULONGLONG> g_last_build_fail_ms{0};

    // How many templates ended a publish with an unresolved parent link. A number
    // nobody measured is an assertion, so it is measured at the one place the
    // resolution happens and reported by the template-tree line.
    inline std::atomic<size_t> category_expansion_parent_misses{0};

    // The shape of ItemTemplate's own hierarchy, as a MEASUREMENT.
    //
    // This replaces a category-expansion lookup that shipped, was measured, and did
    // not work. The 2026-10-18 12:05 log line it produced was:
    //
    //   quest source categories: 0 expanded, 0 template id(s) added, 325 unresolved
    //   [54cb57776803fa99248b456e, 6a4e4b28629dc64c4001967c,
    //    597a0e5786f77426d66c0636, gazel, 597a171586f77405ba6887d3, ...]
    //   ; db parent-link misses 0
    //
    // Read that carefully: parent-link misses 0 means the tree read below was PERFECT
    // -- every parent resolved -- and expansion still found nothing, because the
    // handbook category ids simply are not keys in this dictionary. The hypothesis was
    // that the handbook is generated from the item db and must share its ids. It does
    // not.
    //
    // The lookup is deleted rather than left dormant, because it could only ever cost:
    // every miss ran a full 6,006-row name scan with a std::string allocated per
    // comparison, ~2M allocations per refresh, on the game thread, to discover nothing.
    //
    // What survives is the number that settles it. `nodes == 0` means there is no
    // hierarchy here at all and no id lookup can ever help; a small `nodes` with a
    // large `with_parent` means a real but shallow tree. Read this before proposing
    // any route that needs ItemTemplate categories.
    struct template_tree_shape
    {
        size_t entries = 0;
        size_t nodes = 0;         // _type == NodeType.Node
        size_t with_parent = 0;   // a ParentId that resolved to an entry
        size_t parent_misses = 0; // a ParentId naming something not in the dictionary
    };

    // One pass over the entries. Cheap, and only ever called once per publish.
    inline template_tree_shape template_tree_nodes(const db_snapshot_ptr& db) {
        template_tree_shape s;
        if (!db) return s;
        s.entries = db->entries.size();
        for (const entry& e : db->entries) {
            if (e.node_type == NodeType::node) ++s.nodes;
            if (e.parent_misses_pending) ++s.parent_misses;
            else if (e.parent_index != entry::kNoParent) ++s.with_parent;
        }
        return s;
    }

    // The one place the published database changes shape.
    //
    // `parent_ids` is parallel to `entries` and TRANSIENT: it carries the raw MongoID
    // string of each template's parent, read once during the walk, purely so the id can
    // become an index here. It is deliberately not a member of `entry` -- see the
    // ~192 KB note on parent_index.
    //
    // A parent id that is not in the index resolves to kNoParent rather than being
    // dropped or guessed at, and is marked per-entry. That is a real case, not a
    // hypothetical: entries with an empty `_name` are skipped during the walk (see
    // enumerate_template_dictionary), so a node whose children are all named is fine,
    // but a parent that was itself unnamed leaves its children parentless.
    inline void publish_snapshot(std::vector<entry>&& out, std::vector<std::string>&& parent_ids) {
        auto next = std::make_shared<db_snapshot>();
        next->entries = std::move(out);
        next->index.reserve(next->entries.size());
        for (size_t i = 0; i < next->entries.size(); ++i)
            next->index.emplace(next->entries[i].id, i);
        size_t unresolved = 0;
        if (parent_ids.size() == next->entries.size()) {
            for (size_t i = 0; i < next->entries.size(); ++i) {
                const std::string& pid = parent_ids[i];
                if (pid.empty()) continue;
                const auto it = next->index.find(pid);
                if (it == next->index.end()) {
                    ++unresolved;
                    next->entries[i].parent_misses_pending = true;
                    continue;
                }
                next->entries[i].parent_index = static_cast<uint32_t>(it->second);
            }
        } else {
            // Sizes disagree: the walk and the publish saw different row counts, so no
            // parent link can be trusted. Leave every parent at kNoParent and SAY SO --
            // a silently flat tree reads exactly like a hierarchy that does not exist,
            // and those two mean very different things to anyone reasoning about it.
            unresolved = next->entries.size();
            for (entry& e : next->entries) e.parent_misses_pending = true;
        }
        category_expansion_parent_misses.store(unresolved, std::memory_order_relaxed);

        // The tree shape, once per publish. Computed from `next` BEFORE it is moved
        // into g_db: current_snapshot() is declared below this function, and reading
        // g_db here would race the very readers the lock exists to serve.
        {
            const template_tree_shape shape = template_tree_nodes(next);
            logger::info(std::format(
                "game item db: template tree {}/{} entries are NodeType.Node, "
                "{}/{} have a resolved parent, {} parent id(s) unresolved",
                shape.nodes, shape.entries, shape.with_parent, shape.entries,
                shape.parent_misses));
        }

        {
            std::lock_guard<std::mutex> lock(g_publish_mutex);
            g_db = std::move(next);
        }
        g_built.store(true, std::memory_order_release);
    }

    // The currently published database, pinned for as long as the caller holds
    // the returned shared_ptr. Never null.
    inline db_snapshot_ptr current_snapshot() {
        std::lock_guard<std::mutex> lock(g_publish_mutex);
        return g_db;
    }

    struct mongo_id
    {
        uint32_t time_stamp;
        uint64_t counter;
        Il2CppString* string_id;  // ctor caches ConvertToString(_timeStamp, _counter)
    };

    // Mirror of Dictionary<MongoID, ItemTemplate>:
    // entry = { int hashCode, int next, MongoID key (24 B — _timeStamp/_counter/
    // _stringID, IL-verified), ItemTemplate* value } -> stride 40, value at +32.
    struct template_entry
    {
        int32_t hash;
        int32_t next;
        mongo_id key;
        Il2CppObject* value;
    };

    struct template_dict : Il2CppObject
    {
        Il2CppArray* m_p_buckets;  // 0x10 _buckets
        Il2CppArray* m_p_entries;  // 0x18 _entries
        int m_i_count;             // 0x20 _count
        int m_i_free_list;         // 0x24 _freeList
        int m_i_free_count;        // 0x28 _freeCount
        int m_i_version;           // 0x2C _version
        void* m_p_comparer;        // 0x30 _comparer
        void* m_p_keys;            // 0x38 (not in .NET Dictionary; trailing, unread)
        void* m_p_values;          // 0x40 (not in .NET Dictionary; trailing, unread)
    };

    // Pin Dictionary<MongoID, ItemTemplate> against the .NET runtime layout
    // (offsetof-based, the same idiom as the string_dict asserts in eft_api.h).
    // The int fields are a fixed block: _count, _freeList, _freeCount, _version.
    // A _version swapped ahead of the free-list ints is exactly the ABI-drift
    // class that caused the get/set swap crash.
    static_assert(offsetof(template_dict, m_p_buckets) == 0x10, "Dictionary _buckets at 0x10");
    static_assert(offsetof(template_dict, m_p_entries) == 0x18, "Dictionary _entries at 0x18");
    static_assert(offsetof(template_dict, m_i_count) == 0x20, "Dictionary _count at 0x20");
    static_assert(offsetof(template_dict, m_i_free_list) == 0x24, "Dictionary _freeList at 0x24");
    static_assert(offsetof(template_dict, m_i_free_count) == 0x28, "Dictionary _freeCount at 0x28");
    static_assert(offsetof(template_dict, m_i_version) == 0x2C, "Dictionary _version at 0x2C");
    static_assert(offsetof(template_dict, m_p_comparer) == 0x30, "Dictionary _comparer at 0x30");
    // MongoID key (24 B) + ItemTemplate* value -> stride 40, value at +32.
    static_assert(sizeof(template_entry) == 40, "Dictionary<MongoID, ItemTemplate> entry stride");
    static_assert(offsetof(template_entry, hash) == 0, "Dictionary<MongoID, ItemTemplate> hash offset");
    static_assert(offsetof(template_entry, next) == 4, "Dictionary<MongoID, ItemTemplate> next offset");
    static_assert(offsetof(template_entry, key) == 8, "Dictionary<MongoID, ItemTemplate> key offset");
    static_assert(offsetof(template_entry, value) == 32, "Dictionary<MongoID, ItemTemplate> value offset");

    inline bool looks_like_item_template(Il2CppObject* obj) {
        return obj && obj->klass && obj->klass->name
            && strstr(obj->klass->name, "ItemTemplate") != nullptr;
    }

    // Local page-readability check (game_item_db.h must stay independent of eft_api).
    inline bool readable_range(const void* addr, size_t bytes) {
        if (!addr || bytes == 0) return false;
        constexpr DWORD ok = PAGE_READWRITE | PAGE_READONLY | PAGE_EXECUTE_READ |
                             PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY;
        const auto* first = static_cast<const uint8_t*>(addr);
        const auto* last = first + bytes - 1; // inclusive last byte
        for (const auto* probe : {first, last})
        {
            MEMORY_BASIC_INFORMATION mbi{};
            if (!VirtualQuery(probe, &mbi, sizeof(mbi))) return false;
            if (mbi.State != MEM_COMMIT) return false;
            if (!(mbi.Protect & ok)) return false;
            const auto* region_end =
                reinterpret_cast<const uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
            if (last >= region_end) return false; // range crosses past this region
        }
        return true;
    }

    inline const char* safe_class_name(const Il2CppObject* obj) {
        return (obj && obj->klass && obj->klass->name) ? obj->klass->name : nullptr;
    }

    // Identity check by NAME only — no array-layout deref. True when the object's
    // class derives from Dictionary`2 or implements IDictionary/IDictionary`2.
    // JsonType.ItemTemplates hits the interface route; a genuine
    // Dictionary<MongoID, ItemTemplate> hits the ancestry route.
    inline bool klass_looks_like_dictionary(const Il2CppClass* klass) {
        if (!klass) return false;
        for (const Il2CppClass* base = klass; base; base = base->parent)
        {
            if (base->name && strcmp(base->name, "Dictionary`2") == 0)
                return true;
        }
        Il2CppClass** interfaces = il2cpp::il2cpp_class_implemented_interfaces(klass);
        if (interfaces && klass->interfaces_count > 0)
        {
            for (uint16_t i = 0; i < klass->interfaces_count; ++i)
            {
                const Il2CppClass* itf = interfaces[i];
                if (!itf || !itf->name) continue;
                if (strcmp(itf->name, "IDictionary`2") == 0
                    || strcmp(itf->name, "IDictionary") == 0)
                    return true;
            }
        }
        return false;
    }

    // TRUE validation that a candidate object can be read with the template_dict
    // layout: identity by name, then every deref below is readability-guarded.
    // Content sampling (ItemTemplate values) happens here too, so a false
    // identity can never survive into enumeration.
    inline bool try_as_template_dictionary(Il2CppObject* obj, template_dict** out_dict) {
        *out_dict = nullptr;
        if (!obj || !obj->klass) return false;
        if (!klass_looks_like_dictionary(obj->klass)) return false;
        if (!readable_range(obj, sizeof(template_dict))) return false;

        auto* d = reinterpret_cast<template_dict*>(obj);
        if (!d->m_p_entries) return false;

        // Real Il2CppArray layout (il2cpp-object-internals.h): max_length at +0x18.
        if (!readable_range(d->m_p_entries, sizeof(Il2CppArray))) return false;
        if (d->m_p_entries->max_length == 0
            || d->m_p_entries->max_length > 100000) // absurd count => not this layout
            return false;
        if (!readable_range(&d->m_p_entries->data,
                            static_cast<size_t>(d->m_p_entries->max_length) * sizeof(template_entry)))
            return false;

        auto* entries = reinterpret_cast<const template_entry*>(&d->m_p_entries->data);
        // Content sample: ItemTemplate values AND MongoID keys. The value check
        // alone was fooled once (stride-32 era read _stringID as the value).
        // The entire entries array is already validated readable above, so we
        // can skip per-probe readability checks.
        const int n = static_cast<int>(d->m_p_entries->max_length);
        const int probes[3] = {0, n / 2, n - 1};
        int template_hits = 0;
        int key_hits = 0;
        for (int pi = 0; pi < 3; ++pi)
        {
            const template_entry& e = entries[probes[pi]];
            if (e.value && e.value->klass && looks_like_item_template(e.value))
                ++template_hits;
            if (e.key.time_stamp != 0)
                ++key_hits;
        }
        if (template_hits == 0) return false; // keys-only is not enough to enumerate names

        *out_dict = d;
        return true;
    }

    // The two name resolvers the db needs, injected rather than called directly
    // so this header keeps its stated independence from eft_api (see
    // readable_range).
    //
    // A STRUCT, not two positional std::functions: both have the signature
    // std::string(const std::string&), so two parameters of that type are
    // interchangeable at the call site and a swap compiles silently.
    //
    // Each resolver is keyed by the template id and returns the LOCALIZED name
    // for the game's key "<id> Name" / "<id> ShortName", or an empty string
    // when the key is not in the locale table.
    struct name_resolvers {
        std::function<std::string(const std::string&)> full;
        std::function<std::string(const std::string&)> short_name;
        // Optional readiness probe: observe the localization manager's _locales
        // table being POPULATED (non-empty), so the one-shot localization pass
        // waits for the table instead of re-running the whole pass on a blind
        // Sleep backoff. Empty (the default) means "no probe": prewarm() keeps
        // the old bounded retry as the fallback. Injected -- like full and
        // short_name -- so this header stays independent of eft_api.
        std::function<bool()> ready{};
        // Optional "forget the localization misses" hook: drops the negative
        // (empty) cache entries and re-arms the has-resolved latch, so a re-run
        // of the pass re-reads keys the first run answered "not loaded yet" and
        // cached as a real negative. Injected -- like full and short_name -- so
        // this header stays independent of eft_api. Empty means no re-run.
        std::function<void()> clear_misses{};
        // Optional locale-load event: a generation counter bumped after the
        // game inserts/merges a locale (eft_api's UpdateLocales hook), and a
        // wait that blocks until the generation moves past a captured value
        // or the timeout expires. Both empty (the default) means "no event
        // source": prewarm keeps the bounded Sleep poll / plateau sleep.
        // Injected like the rest, so this header stays independent of eft_api.
        std::function<unsigned long long()> load_generation{};
        std::function<bool(unsigned long long, DWORD)> wait_load{};
    };

    // How many developer/test rows a log line NAMES.
    //
    // Bounded because the markers are a judgement call (module/dev_items.h lists
    // the evidence for each): the list exists for a human to check a name, and 24
    // is enough to spot a real item while keeping the line readable. Both places
    // that print these rows -- the build and the localization pass -- use it, so
    // the two lines cannot disagree about how much they are willing to say.
    inline constexpr size_t kMaxDevListed = 24;

    // Upgrade already-collected names through a localizer.
    //
    // The enumeration above reads <_name>k__BackingField, which the ISIL dump
    // shows is a plain stored string (get__name() is a trivial getter) and NOT
    // the display name: ItemTemplate carries a separate get_NameLocalizationKey().
    // So a raw snapshot is the template/design name and consumers that fall back
    // to the 24-hex id when a name is missing show users an internal identifier.
    //
    // The localizer is injected rather than called directly so this header keeps
    // its stated independence from eft_api (see readable_range). Callers pass
    // the game's own localization-key path, which resolves per-locale display
    // names.
    //
    // BOTH names are resolved: the FULL name ("<id> Name") and the SHORT name
    // ("<id> ShortName"). The short name is the one the ESP draws for every
    // in-world item label, and the search box could not match it, so a player
    // reading "AK-74N" off the screen could not type it into the loot filter.
    //
    // Only replaces a name when the resolver returns something non-empty, so a
    // failed lookup degrades to the raw template name instead of to an empty
    // string (and therefore to the id at the call sites).
    //
    // Reports `resolved` and `changed` SEPARATELY, and the distinction matters:
    //
    //   resolved = the resolver returned a non-empty name  -> the real health
    //              signal. Stable across passes.
    //   changed  = the stored name actually differed        -> a TRANSITION count.
    //
    // These diverge on every pass after the first. The snapshot is a process-wide
    // global and the localization cache is cleared between raids
    // (EspModule::clear_runtime_cache), so pass 2 re-resolves all ~6000 keys from
    // scratch -- gets the same answers -- and therefore changes nothing. Reporting
    // only `changed` made that print "localized 0/5963", which reads as total
    // failure but in fact means "already correct, nothing to do". It is equally
    // consistent with every lookup FAILING, so the line carried no information at
    // exactly the moment it was most alarming. (Observed 2026-09-26.)
    //
    // The two names are counted SEPARATELY for the same reason: one counter
    // over both would hide a short-name pass that resolved nothing behind a
    // full-name pass that resolved everything, which is exactly the failure
    // this line exists to make visible.
    struct localize_stats {
        size_t total = 0;
        size_t resolved = 0;
        size_t changed = 0;
        size_t short_resolved = 0;
        size_t short_changed = 0;
        // THE DEV/TEST COUNT ON THE LOCALIZED NAMES, and the count on the raw
        // ones beside it.
        //
        // The build pass counts these rows too, but it counts them on the RAW
        // names -- before the game's localization has replaced them. The flag is
        // recomputed here from the localized pair, so the two numbers can differ:
        // a marker in the Russian name that the English one does not carry ADDS a
        // row, and an English marker the translation drops REMOVES one. Both
        // directions are the same defect on a Russian client -- a real item
        // refused by the loot teleporter and hidden from the spawner -- and the
        // build's line cannot see either, because it ran first.
        size_t dev_rows = 0;
        size_t dev_rows_before = 0;
        // The first few, named: a count cannot be judged, a name can.
        std::string dev_list;
        // What the SEARCH index does with those names -- the end-to-end claim.
        // See measure_published_names.
        item_search_index::self_check search{};
    };

    // THE MEASUREMENT OF THE NAMES THIS DB PUBLISHES, in the search's terms.
    //
    // The db's own count says the short names RESOLVED. It says nothing about
    // whether a keystroke FINDS them -- and that is the half that was never
    // measured, for the whole life of the search box.
    //
    // So the names are indexed exactly as the search indexes them (the same
    // builder, the same fold, the same matcher) and then asked the question a
    // player asks: type the short name, does the row come back?
    //
    // It runs here rather than in the search box because this runs at every
    // raid start, with no menu and no card to find: the measurement is the
    // evidence, and evidence that needs three UI actions to produce is
    // evidence that does not arrive.
    //
    // It RETURNS the numbers rather than logging them: the caller decides
    // what is worth saying, and one line per raid is worth saying.
    inline item_search_index::self_check measure_published_names(const std::vector<entry>& entries) {
        if (entries.empty()) return {};
        std::vector<item_search_index::row> rows;
        std::vector<std::string_view> short_names;
        rows.reserve(entries.size());
        short_names.reserve(entries.size());
        for (const entry& e : entries)
        {
            item_search_index::row r;
            item_search_index::build(e.name, e.short_name, e.id, r);
            rows.push_back(std::move(r));
            short_names.emplace_back(e.short_name);
        }
        return item_search_index::self_check_rows(rows, short_names);
    }

    inline void localize_chunk(std::vector<entry>& upgraded, localize_stats& st,
        size_t cursor, size_t count, const name_resolvers& resolvers);
    inline localize_stats localize_finish(db_snapshot_ptr current,
        std::vector<entry>&& upgraded, localize_stats st);

    // Localizes a COPY and publishes it (the legacy detached-worker path when
    // TA_DISABLE_MAIN_THREAD_WALKS=1). Must not touch the published database in
    // place while the render thread reads the current names.
    inline localize_stats localize_snapshot(const name_resolvers& resolvers) {
        TA_ZONE_N("game_item_db::localize_snapshot");
        // The localization pass allocates ~6000 x 2 names (plus the search
        // index) in one bounded burst; pause automatic GC so a collection
        // cannot free a still-referenced loading object mid-pass.
        il2cpp::gc_pause_guard gc_hold("item db localize");
        localize_stats st{};
        const db_snapshot_ptr current = current_snapshot();
        if (!resolvers.full || !resolvers.short_name || current->entries.empty()) return st;

        std::vector<entry> upgraded = current->entries;
        st.total = upgraded.size();
        // The PRE-localization count, so the line can say which direction the
        // localization moved it. Same loop shape as the one below.
        for (const entry& e : current->entries)
            if (e.dev_item) ++st.dev_rows_before;
        // The localization pass is ~6000 templates x 2 managed dictionary lookups.
        // It used to run as one wall on this detached thread, competing with the
        // game's own load. Chunk it: process a bounded number of templates, then
        // yield, so the IL2CPP lookups are spread out instead of a single burst.
        localize_chunk(upgraded, st, 0, upgraded.size(), resolvers);
        return localize_finish(current, std::move(upgraded), std::move(st));
    }

    // Process up to `count` entries starting at index `cursor`. Shared by the
    // detached-thread pass and the main-thread sliced pass.
    inline void localize_chunk(std::vector<entry>& upgraded, localize_stats& st,
        size_t cursor, size_t count, const name_resolvers& resolvers) {
        if (cursor >= upgraded.size()) return;
        const size_t remaining = upgraded.size() - cursor;
        const size_t end = cursor + ((count < remaining) ? count : remaining);
        for (size_t i = cursor; i < end; ++i)
        {
            entry& e = upgraded[i];
            if (e.id.empty()) continue;
            std::string localized;
            try {
                localized = resolvers.full(e.id);
            } catch (...) {
                localized.clear(); // a throwing resolver must not take down the snapshot
            }
            if (!localized.empty())
            {
                ++st.resolved;
                if (localized != e.name)
                {
                    e.name = std::move(localized);
                    ++st.changed;
                }
            }

            // The short name is resolved SEPARATELY, and its failure does not
            // cost the full name: one resolver throwing or missing must not
            // take the other down with it.
            std::string localized_short;
            try {
                localized_short = resolvers.short_name(e.id);
            } catch (...) {
                localized_short.clear();
            }
            if (!localized_short.empty())
            {
                ++st.short_resolved;
                if (localized_short != e.short_name)
                {
                    e.short_name = std::move(localized_short);
                    ++st.short_changed;
                }
            }

            // Recomputed on the localized pair rather than carried over from the
            // raw pair: a localized name can carry a name marker the raw pair
            // lacked, or drop one the English template had.
            e.dev_item = dev_items::belongs_to_dev_bundle(e.prefab_path)
                || dev_items::looks_like_dev(e.name, e.short_name);
            if (e.dev_item)
            {
                ++st.dev_rows;
                if (st.dev_rows > kMaxDevListed) continue;
                if (!st.dev_list.empty()) st.dev_list += ", ";
                st.dev_list += "\"" + e.name + "\" (" + e.id + ")";
            }
        }
    }

    inline localize_stats localize_finish(db_snapshot_ptr current,
        std::vector<entry>&& upgraded, localize_stats st) {
        if (st.dev_rows > kMaxDevListed)
            st.dev_list += " ...(+" + std::to_string(st.dev_rows - kMaxDevListed) + " more)";
        st.search = measure_published_names(upgraded);
        {
            std::lock_guard<std::mutex> lock(g_publish_mutex);
            if (g_db != current) return st; // never resurrect an older ItemFactory generation
            auto next = std::make_shared<db_snapshot>();
            next->entries = std::move(upgraded);
            next->index = current->index;
            g_db = std::move(next);
        }
        return st;
    }

    // Emits the resolved-count, dev/test-count, and transition lines on change
    // only. Shared by the detached-thread pass and the main-thread sliced pass.
    inline void log_localize_summary(const localize_stats& st) {
        static size_t s_last_resolved = static_cast<size_t>(-1);
        static size_t s_last_total = 0;
        static size_t s_last_short_resolved = static_cast<size_t>(-1);
        static size_t s_last_short_matches = static_cast<size_t>(-1);
        if (st.resolved != s_last_resolved || st.total != s_last_total
            || st.short_resolved != s_last_short_resolved
            || st.search.short_matches != s_last_short_matches)
        {
            s_last_resolved = st.resolved;
            s_last_total = st.total;
            s_last_short_resolved = st.short_resolved;
            s_last_short_matches = st.search.short_matches;
            logger::info(std::format(
                "game item db: localized {}/{} full names, {}/{} short names ({} short "
                "keep the raw template name); the search finds {}/{} of those short names, "
                "and {} rows are reachable only by their short name",
                st.resolved, st.total, st.short_resolved, st.total,
                st.total - st.short_resolved,
                st.search.short_matches, st.search.with_short_name,
                st.search.short_adds));
        }
        static size_t s_last_dev_rows = static_cast<size_t>(-1);
        static size_t s_last_dev_rows_before = static_cast<size_t>(-1);
        if (st.dev_rows != s_last_dev_rows || st.dev_rows_before != s_last_dev_rows_before)
        {
            s_last_dev_rows = st.dev_rows;
            s_last_dev_rows_before = st.dev_rows_before;
            logger::info(std::format(
                "game item db: {} of {} entries are developer/test items AFTER "
                "localization ({} before it) -- refused by the loot teleporter and hidden "
                "from the spawner pickers | {}",
                st.dev_rows, st.total, st.dev_rows_before,
                st.dev_list.empty() ? "(none)" : st.dev_list));
        }
        logger::debug(
            "game item db: name pass changed {} full names, {} short names",
            st.changed, st.short_changed);
    }

    // Drive the localization pass + plateau re-runs on the Unity main thread in
    // 64-entry slices (~1-2 ms/frame) instead of a 30 s detached worker thread
    // racing Unity 6's lazy generic/class init across the first raid.
    inline void post_main_thread_localization(const name_resolvers& resolvers,
        bool have_event, unsigned long long gen_before_pass) {
        struct Job {
            name_resolvers resolvers;
            bool have_event = false;
            unsigned long long gen_before_pass = 0;
            db_snapshot_ptr current;
            std::vector<entry> upgraded;
            localize_stats st;
            size_t cursor = 0;
            int attempt = 0;
            int plateau_attempt = 0;
            size_t prev_resolved = 0;
            ULONGLONG pass_end_ms = 0;
            bool waiting_plateau = false;
            bool finished = false;
        };
        auto job = std::make_shared<Job>();
        job->resolvers = resolvers;
        job->have_event = have_event;
        job->gen_before_pass = gen_before_pass;

        auto step = std::make_shared<std::function<void()>>();
        *step = [job, step]() {
            if (job->finished) return;
            constexpr size_t kSliceEntries = 64;
            constexpr ULONGLONG kPlateauQuietMs = 1500;
            if (!job->waiting_plateau) {
                if (!job->current) {
                    job->current = current_snapshot();
                    job->upgraded = job->current->entries;
                    job->st.total = job->upgraded.size();
                    for (const entry& e : job->current->entries)
                        if (e.dev_item) ++job->st.dev_rows_before;
                    if (!job->resolvers.full || !job->resolvers.short_name || job->upgraded.empty()) {
                        job->finished = true;
                        return;
                    }
                }
                {
                    il2cpp::gc_pause_guard gc_hold("item db localize main slice");
                    const size_t remaining = job->upgraded.size() - job->cursor;
                    const size_t n = remaining < kSliceEntries ? remaining : kSliceEntries;
                    localize_chunk(job->upgraded, job->st, job->cursor, n, job->resolvers);
                    job->cursor += n;
                }
                if (job->cursor < job->upgraded.size()) {
                    main_thread::post(*step);
                    return;
                }
                job->st = localize_finish(job->current, std::move(job->upgraded), std::move(job->st));
                if (job->st.total == 0) { job->finished = true; return; }
                ++job->attempt;
                if (job->st.resolved == 0 && job->st.short_resolved == 0 && job->attempt < 12) {
                    job->current.reset();
                    job->pass_end_ms = GetTickCount64() + 500;
                    job->waiting_plateau = true;
                } else if (job->resolvers.clear_misses
                           && job->plateau_attempt < 12 && job->st.resolved < job->st.total) {
                    job->prev_resolved = job->st.resolved;
                    job->pass_end_ms = GetTickCount64();
                    job->waiting_plateau = true;
                } else {
                    log_localize_summary(job->st);
                    job->finished = true;
                    return;
                }
            }
            if (job->waiting_plateau) {
                const ULONGLONG now = GetTickCount64();
                const bool timed_out = now >= job->pass_end_ms;
                bool loaded = false;
                if (job->have_event) {
                    const unsigned long long gen_now = job->resolvers.load_generation();
                    loaded = gen_now != job->gen_before_pass
                        || job->resolvers.wait_load(gen_now, 0);
                    if (!loaded && !timed_out) {
                        main_thread::post(*step);
                        return;
                    }
                    if (timed_out && !loaded) { log_localize_summary(job->st); job->finished = true; return; }
                    job->gen_before_pass = job->resolvers.load_generation();
                } else if (!timed_out) {
                    main_thread::post(*step);
                    return;
                }
                if (job->plateau_attempt >= 12 || job->st.resolved >= job->st.total) {
                    log_localize_summary(job->st);
                    job->finished = true;
                    return;
                }
                ++job->plateau_attempt;
                if (job->resolvers.clear_misses) job->resolvers.clear_misses();
                job->current.reset();
                job->upgraded.clear();
                job->st = localize_stats{};
                job->cursor = 0;
                job->waiting_plateau = false;
            }
            main_thread::post(*step);
        };
        main_thread::post(*step);
    }

    // Walk a validated dictionary and append {id, name, quest_item} for every
    // ItemTemplate. Returns the number of named entries produced.
    inline size_t enumerate_template_dictionary(Il2CppObject* dict_obj, std::vector<entry>& out,
        std::vector<std::string>& parent_ids) {
        auto* dict = reinterpret_cast<template_dict*>(dict_obj);
        auto* entries = reinterpret_cast<const template_entry*>(&dict->m_p_entries->data);
        const int n = static_cast<int>(dict->m_p_entries->max_length);

        // Resolve fields once before the loop — all templates share the same class,
        // so there's no need to check per-iteration. resolve_field walks the parent
        // chain, so Width/Height on a base class are found on the first call.
        const FieldInfo* name_field = nullptr;
        const FieldInfo* short_name_field = nullptr;
        const FieldInfo* quest_field = nullptr;
        const FieldInfo* width_field = nullptr;
        const FieldInfo* height_field = nullptr;
        // The two tree fields. Same one-shot resolution, same reasoning. The dump gives
        // offsets 0x120 and 0x100, but they are resolved BY NAME so a server that moves
        // them is caught by the null check rather than read off the wrong address.
        const FieldInfo* type_field = nullptr;
        const FieldInfo* parent_field = nullptr;
        const FieldInfo* prefab_field = nullptr;

        // How far up Il2CppClass::parent to walk when classifying a template. The real
        // hierarchy is 8 deep at most among the 130 classes GameDump lists, so 24 is
        // slack -- and the bound is a guard against a malformed image turning this into
        // a spin.
        constexpr int kMaxTemplateDepth = 24;

        // Find the first valid template to resolve fields from
        for (int i = 0; i < n; ++i)
        {
            Il2CppObject* tpl = entries[i].value;
            if (!tpl || !tpl->klass) continue;
            name_field = il2utils::resolve_field(tpl->klass, "<_name>k__BackingField");
            // The template's own ShortName FIELD -- the untranslated short name
            // the server ships ("AK-74N", "M4A1"). It is the FALLBACK the
            // localized short name replaces, and it is worth one field read per
            // template: it is already in the template object, and a player who
            // knows an item by its English name can search for it whatever the
            // client locale is.
            short_name_field = il2utils::resolve_field(tpl->klass, "ShortName");
            quest_field = il2utils::resolve_field(tpl->klass, "QuestItem");
            width_field = il2utils::resolve_field(tpl->klass, "Width");
            height_field = il2utils::resolve_field(tpl->klass, "Height");
            type_field = il2utils::resolve_field(tpl->klass, "<_type>k__BackingField");
            parent_field = il2utils::resolve_field(tpl->klass, "<ParentId>k__BackingField");
            // The world-prefab bundle path. ItemTemplate.Prefab is a public
            // FIELD of type ResourceKey, and ResourceKey.path is a public field
            // of that -- so this is two field reads, no managed call, and no
            // ABI guess.
            prefab_field = il2utils::resolve_field(tpl->klass, "Prefab");
            break;
        }

        size_t named = 0;
        size_t scanned = 0;         // entries that reached the class-name read
        // Concrete template class per entry, tallied. Diagnostic only - see the note
        // on the summary below. The per-entry category is resolved into the one-byte
        // `entry::loot_kind`; this map exists only to prove the read works and to show
        // what the taxonomy actually is for this game version.
        std::unordered_map<std::string, size_t> by_class;
        // Entries per class that the walk could NOT classify. Kept separately from a
        // second guess about the table, because a second guess is exactly what broke:
        // the first version marked classes with loot_class_is_known(leaf), which only
        // ever asked "is this LEAF a family root". Now that classification walks the
        // base chain, MagazineTemplate is mapped through ModTemplate and would have
        // been marked [?] anyway -- the mark inverts as the table improves. Counted from
        // the scan, the mark cannot lie about what actually happened.
        std::unordered_map<std::string, size_t> by_class_unmapped;
        size_t unknown_class = 0;   // entries whose class is not in the category table
        for (int i = 0; i < n; ++i)
        {
            const template_entry& e = entries[i];
            Il2CppObject* tpl = e.value;
            if (!tpl || !tpl->klass) continue;

            entry out_entry;
            // Hidden/dev entries: MongoID(0,0) — skip.
            if (e.key.time_stamp == 0 && e.key.counter == 0) continue;
            // The object header is already dereferenced by the guard above, and
            // Il2CppClass::name is in the always-valid block (image+0x10), so this
            // costs one load from a pointer the loop already trusts and needs no
            // new guard. Never localized, unlike `name`.
            if (const char* cn = tpl->klass->name)
            {
                ++scanned;
                ++by_class[cn];
                out_entry.class_name = cn;
                // Classify by walking the BASE chain, not by matching the leaf name.
                // The chain is walked from tpl->klass up through ->parent, which is the
                // same walk il2utils::resolve_field already does for inherited fields,
                // and it is why a new AssaultWhateverTemplate needs no table entry here:
                // it is a weapon because it derives from WeaponTemplate.
                const char* chain[kMaxTemplateDepth];
                size_t depth = 0;
                for (const Il2CppClass* k = tpl->klass; k && depth < kMaxTemplateDepth;
                     k = k->parent)
                    chain[depth++] = k->name;
                out_entry.loot_kind = item_categories::loot_from_ancestry(chain, depth);
                if (out_entry.loot_kind == item_categories::loot::unknown) {
                    ++unknown_class;
                    ++by_class_unmapped[cn];
                }
            }
            out_entry.id = std::format("{:08x}{:016x}", e.key.time_stamp, e.key.counter);
            if (name_field)
            {
                auto* name = *reinterpret_cast<Il2CppString**>(
                    reinterpret_cast<uintptr_t>(tpl) + name_field->offset);
                out_entry.name = il2utils::conv_string(name);
            }
            // The raw short name, read from the same template object and with
            // the same reasoning as the name above: the object is proven
            // readable, so its fields are. localize_snapshot() replaces this
            // with the LOCALIZED short name when the game's "<id> ShortName"
            // key resolves, and leaves it alone when it does not -- so a failed
            // lookup degrades to the English short name, not to nothing.
            if (short_name_field && short_name_field->offset > 0)
            {
                auto* sname = *reinterpret_cast<Il2CppString**>(
                    reinterpret_cast<uintptr_t>(tpl) + short_name_field->offset);
                out_entry.short_name = il2utils::conv_string(sname);
            }
            // Per-entry readability checks are redundant: try_as_template_dictionary()
            // already validated the entire entries array is readable, and the content
            // sampling confirmed the values are valid ItemTemplate objects. The fields
            // are at fixed offsets from the template pointer — if the template object
            // is valid, its fields are valid. Removing ~24,000 VirtualQuery calls
            // per raid init (6000 templates x 4 field checks).
            if (quest_field && quest_field->offset > 0)
            {
                const auto* flag = reinterpret_cast<const uint8_t*>(tpl) + quest_field->offset;
                out_entry.quest_item = *reinterpret_cast<const bool*>(flag);
            }
            if (width_field && width_field->offset > 0)
            {
                const auto* slot = reinterpret_cast<const uint8_t*>(tpl) + width_field->offset;
                out_entry.width = *reinterpret_cast<const int*>(slot);
            }
            if (height_field && height_field->offset > 0)
            {
                const auto* slot = reinterpret_cast<const uint8_t*>(tpl) + height_field->offset;
                out_entry.height = *reinterpret_cast<const int*>(slot);
            }
            // The world-prefab bundle path: ItemTemplate.Prefab (a ResourceKey)
            // -> ResourceKey.path (the bundle path).
            //
            // Two field reads and no managed call, so there is no ABI to get
            // wrong here. The Prefab is null for templates that have no 3D
            // world object at all, which is a legitimate answer and not a
            // failure: the path stays empty and the caller asks the game
            // instead of guessing.
            if (prefab_field && prefab_field->offset > 0)
            {
                auto* resource_key = *reinterpret_cast<Il2CppObject**>(
                    reinterpret_cast<uintptr_t>(tpl) + prefab_field->offset);
                if (resource_key && resource_key->klass)
                {
                    if (const FieldInfo* path_field =
                            il2utils::resolve_field(resource_key->klass, "path"))
                    {
                        if (path_field->offset > 0)
                        {
                            auto* path_str = *reinterpret_cast<Il2CppString**>(
                                reinterpret_cast<uintptr_t>(resource_key) + path_field->offset);
                            if (path_str)
                                out_entry.prefab_path = il2utils::conv_string(path_str);
                        }
                    }
                    out_entry.prefab_key = resource_key;
                }
            }
            // The dev flag, bundle-first. The prefab path was just read (empty
            // means "no world prefab"), so belongs_to_dev_bundle runs on the
            // raw template's own data and cannot be fooled by a clean name.
            // The name markers are the fallback, on the raw pair: the
            // substring/word markers fire here ("DEVELOPER" is in the raw name
            // and survives localization; "[Не используется]" is only in the
            // localized one). The raw-slug shape rule is deleted (see
            // module/dev_items.h): it used to mark every real item dev, because
            // the raw full name (`<_name>k__BackingField`) is the design slug
            // for every item.
            out_entry.dev_item = dev_items::belongs_to_dev_bundle(out_entry.prefab_path)
                || dev_items::looks_like_dev_raw(out_entry.name, out_entry.short_name);
            // ---- tree reads -------------------------------------------------
            // NodeType: Item=0, Preset=1, Node=2. A 4-byte enum at a fixed offset on an
            // object already proven readable, so no new guard -- same reasoning as the
            // Width/Height reads directly above.
            if (type_field && type_field->offset > 0)
            {
                const auto* slot = reinterpret_cast<const uint8_t*>(tpl) + type_field->offset;
                const int node_kind = *reinterpret_cast<const int*>(slot);
                out_entry.node_type = node_kind == 2 ? NodeType::node
                    : node_kind == 1 ? NodeType::preset : NodeType::item;
            }
            // ParentId is `Nullable<MongoID>`, and that layout is NOT {bool, MongoID}.
            // MongoID holds a managed string pointer, so it is 8-byte aligned INSIDE the
            // Nullable and the value sits at +8:
            //
            //   +0x00  bool hasValue
            //   +0x08  MongoID { uint32 timeStamp; uint64 counter; Il2CppString* _stringID }
            //                                     ^0x08          ^0x0C            ^0x10
            //
            // so _stringID is at +0x18 from the field. Reading +0x10 instead would take
            // the low half of the 64-bit counter as a pointer -- the exact wild-pointer
            // shape the AV-hardening note in eft_api.h's collect_string_targets exists to
            // prevent -- which is why the +0x08 offset is spelled out rather than assumed.
            std::string parent_id;
            if (parent_field && parent_field->offset > 0)
            {
                // Deliberately non-const: hasValue and _stringID are both READS, but
                // pulling an Il2CppString* out of a const block still needs a non-const
                // base to cast to `Il2CppString**`, and nothing here writes through it.
                // `tpl` is an Il2CppObject* the walk already trusts, so dropping const on
                // the derived pointer grants no new access.
                auto* base = reinterpret_cast<uint8_t*>(tpl) + parent_field->offset;
                // 0x20, not 0x18: the Nullable's value starts at +8 and a MongoID is 24
                // bytes, so the last byte touched is +8+24-1 = +0x1F. Asking for 0x18
                // would under-check the very read it exists to guard.
                if (readable_range(base, 0x20))
                {
                    if (*reinterpret_cast<const bool*>(base))
                    {
                        auto* str = *reinterpret_cast<Il2CppString**>(base + 0x18);
                        parent_id = il2utils::conv_string(str);
                    }
                }
            }
            if (!out_entry.name.empty() || !out_entry.short_name.empty() || out_entry.node_type == NodeType::node
                || !parent_id.empty())
            {
                // A grouping NODE with no `_name` used to be dropped here, which would
                // make it invisible in the tree it exists to describe. Kept on either
                // signal that can still lead somewhere -- it is a node, it has a
                // parent, or it has a short name -- and a template with only a
                // short name is a real item the search can still find. Templates
                // with none of the four are still dropped exactly as before, so
                // the `named` count that gates a rebuild retry keeps its old
                // meaning for ordinary rows.
                out.push_back(std::move(out_entry));
                parent_ids.push_back(std::move(parent_id));
                ++named;
            }
        }

        // The tally summary. Emitted from inside this function because both callers
        // (object-as-dictionary and field route) funnel through here, so this cannot
        // be forgotten by one path and duplicated by the other.
        //
        // Why this exists: the Loot Teleporter's eight categories were eight
        // substring lists over the item's LOCALIZED display name, and they had five
        // provable defects (Valuables a strict subset of Barter; Barter unbounded;
        // Ammo unable to see a calibre; overlapping buckets; English needles against
        // a translated name). The fix is to read the concrete template class instead,
        // because the category is not a field - it IS the type. `propertiesType` in
        // the community items.json was the discriminated-union tag for exactly this,
        // and ItemTemplate.TemplateSerializer : PolymorphicSerializer<ItemTemplate,
        // string> is the game doing the same thing.
        //
        // This line is the evidence that the read works and what the real taxonomy is.
        // Without it the whole scheme would rest on a reading of dump.cs and a struct
        // layout, which is exactly the kind of evidence that turned out to be wrong
        // once already (see docs/AGENTS_TODO.md 5.12 and 5.13).
        if (!by_class.empty())
        {
            std::vector<std::pair<std::string, size_t>> rows(by_class.begin(), by_class.end());
            std::sort(rows.begin(), rows.end(),
                [](const auto& a, const auto& b) {
                    return a.second != b.second ? a.second > b.second : a.first < b.first;
                });
            // One line, not one per class. 6,000 entries is fine to walk and would
            // be 40 lines of log on every raid.
            std::string joined;
            size_t shown = 0;
            for (const auto& [cls, count] : rows)
            {
                if (shown++ == 12) {
                    joined += " ...(+" + std::to_string(rows.size() - 12) + " more)";
                    break;
                }
                if (!joined.empty()) joined += ", ";
                joined += cls + "=" + std::to_string(count);
                // Marked from the scan, not from a second opinion about the table. If
                // this build ever moves the hierarchy, the unmapped classes show up
                // here by name rather than the loot silently falling out of every
                // category filter.
                const auto it = by_class_unmapped.find(cls);
                if (it != by_class_unmapped.end() && it->second)
                    joined += "[" + std::to_string(it->second) + " unmapped]";
            }

            // Then EVERY unmapped class, because the truncated list above hid 112 of
            // them and that is how a table covering 33% of a raid survived review: the
            // evidence needed to disprove it was in the log the whole time, one page
            // down. Bounded, so a badly broken table cannot produce a megabyte.
            std::vector<std::pair<std::string, size_t>> unmapped_rows(
                by_class_unmapped.begin(), by_class_unmapped.end());
            std::sort(unmapped_rows.begin(), unmapped_rows.end(),
                [](const auto& a, const auto& b) {
                    return a.second != b.second ? a.second > b.second : a.first < b.first;
                });
            std::string unmapped_list;
            constexpr size_t kMaxUnmappedListed = 48;
            for (size_t i = 0; i < unmapped_rows.size() && i < kMaxUnmappedListed; ++i)
            {
                if (!unmapped_list.empty()) unmapped_list += ", ";
                unmapped_list += unmapped_rows[i].first + "=" +
                                 std::to_string(unmapped_rows[i].second);
            }
            if (unmapped_rows.size() > kMaxUnmappedListed)
                unmapped_list += " ...(+" + std::to_string(unmapped_rows.size() -
                                                            kMaxUnmappedListed) + " more)";

            logger::info(std::format(
                "game item db: {} distinct template classes, {}/{} entries mapped to a "
                "category ({} unmapped) - {}\n"
                "game item db: {} of {} classes unmapped: {}",
                rows.size(), scanned - unknown_class, scanned, unknown_class, joined,
                unmapped_rows.size(), rows.size(),
                unmapped_list.empty() ? "(none)" : unmapped_list));

            // The prefab-path read, counted.
            //
            // A count nobody measured is an assertion, and "the prefab path
            // resolves" is exactly such an assertion -- the field is on a base
            // class, the offset comes from a dump, and a rename would leave the
            // pre-check silently reading an empty path (which degrades to the
            // old behaviour rather than failing loudly). So the number of
            // templates that DID yield a bundle path is in the log, and a run
            // that says 0 of 6000 is a run where the pre-check is inert.
            size_t with_prefab = 0;
            for (const entry& e : out)
                if (!e.prefab_path.empty())
                    ++with_prefab;
            logger::info(std::format(
                "game item db: {}/{} templates resolved a world-prefab bundle path "
                "(the spawn pre-check uses this; 0 means the read failed and the "
                "pre-check is inert)",
                with_prefab, out.size()));

            // The developer/test filter, counted and named.
            //
            // The markers are a judgement call (module/dev_items.h lists the
            // evidence for each), so the log has to say which rows they caught:
            // a filter that hides a real item is a defect that no count would
            // reveal, while the names are checkable at a glance. Bounded, in the
            // same shape as the unmapped-class list above.
            std::string dev_list;
            size_t dev_rows = 0;
            for (const entry& e : out)
            {
                if (!e.dev_item) continue;
                ++dev_rows;
                if (dev_rows > kMaxDevListed) continue;
                if (!dev_list.empty()) dev_list += ", ";
                dev_list += "\"" + e.name + "\" (" + e.id + ")";
            }
            if (dev_rows > kMaxDevListed)
                dev_list += " ...(+" + std::to_string(dev_rows - kMaxDevListed) + " more)";
            logger::info(std::format(
                "game item db: {} of {} entries are developer/test items -- hidden from the "
                "spawner pickers and refused by the spawn path and the loot teleporter | {}",
                dev_rows, out.size(), dev_list.empty() ? "(none)" : dev_list));
        }
        return named;
    }

    inline void build() {
        // Serialize the event edge (prewarm) against the snapshot() heal, and
        // re-check g_built under the lock: a caller that waited here while
        // another thread built must not enumerate a second time.
        std::lock_guard<std::mutex> build_lock(g_build_mutex);
        if (g_built.load(std::memory_order_acquire)) return;
        // The game_item_db::build zone was removed here. The 2026-10-01 profile
        // measured it at 7.7 ms over ONE call with no children -- 0.0014% of a
        // 543 s session -- and it was nested inside prewarm, whose own inclusive
        // was 7.85 ms. Two zone names for a single ~8 ms startup event, on a path
        // that runs once per raid. localize_snapshot, which is the expensive part
        // of this file at 30.7 s, keeps its zone and is unaffected: prewarm runs it
        // on a background thread, so it was never inside either zone.
        // Enumeration is a bounded allocation burst (~6000 rows, one string per
        // name); pause automatic GC so the burst cannot trigger a collection
        // that frees a loading object the game still reads.
        il2cpp::gc_pause_guard gc_hold("item db build");
        Il2CppObject* factory = game_state::item_factory;
        if (!factory || !factory->klass) return; // retry on next draw until raid init

        const FieldInfo* itf = il2utils::resolve_field(factory->klass, "ItemTemplates");
        if (!itf) return;
        auto* item_templates = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(factory) + itf->offset);
        if (!item_templates || !item_templates->klass) return;

        // Route 1 — the ItemTemplates object itself is the dictionary (the
        // CreateAllItemsEver evidence). Every deref is guarded inside; a plain
        // non-dictionary object fails the name/interface identity check and
        // never reaches layout reads (the 09-25 raid-load AV is unreachable).
        template_dict* self_dict = nullptr;
        if (try_as_template_dictionary(item_templates, &self_dict))
        {
            std::vector<entry> out;
            std::vector<std::string> parent_ids;
            const size_t named = enumerate_template_dictionary(item_templates, out, parent_ids);
            if (named > 0)
            {
                // Entries and index are published together, so a lookup can
                // never pair a new vector with a stale map.
                const size_t built = out.size();
                publish_snapshot(std::move(out), std::move(parent_ids));
                logger::debug(
                    "game item db: {} templates from live ItemFactory (object-as-dictionary)",
                    built);
                return;
            }
            logger::debug("game item db: ItemTemplates is a dictionary but yielded no named templates");
        }

        // Route 2 — a dictionary-valued FIELD on the ItemTemplates class, its
        // ancestors, or the factory class. Each candidate object is fully
        // validated (identity + readability + content sample) before use, so a
        // wrong guess degrades to a skip, never to a deref of arbitrary data.
        Il2CppObject* dict_obj = nullptr;
        const Il2CppClass* chain[4] = {
            item_templates->klass,
            item_templates->klass->parent,
            factory->klass,
            factory->klass->parent,
        };
        for (const Il2CppClass* klass : chain)
        {
            if (!klass) continue;
            FieldInfo* fields = il2cpp::il2cpp_class_fields(klass);
            if (!fields) continue;
            for (int fi = 0; fi < klass->field_count; ++fi)
            {
                const FieldInfo& f = fields[fi];
                if (!f.type || f.type->type != 0x15 /* IL2CPP_TYPE_GENERICINST */) continue;
                const auto* gc = static_cast<const Il2CppGenericClass*>(f.type->data.generic_class);
                if (!gc || !gc->cached_class || !gc->cached_class->name) continue;
                if (strcmp(gc->cached_class->name, "Dictionary`2") != 0) continue;
                if (f.offset <= 0) continue;
                if (!readable_range(
                        reinterpret_cast<const uint8_t*>(item_templates) + f.offset,
                        sizeof(void*)))
                    continue;

                auto* cand = *reinterpret_cast<Il2CppObject**>(
                    reinterpret_cast<uintptr_t>(item_templates) + f.offset);
                template_dict* validated = nullptr;
                if (cand && cand != item_templates
                    && try_as_template_dictionary(cand, &validated))
                {
                    dict_obj = cand;
                    break;
                }
            }
            if (dict_obj) break;
        }

        if (!dict_obj)
        {
            // Route 2 fail is class-shape-specific: report the actual leaf class so
            // the next log names the shape we missed.
            logger::debug(
                "game item db: no usable Dictionary<MongoID, ItemTemplate> (leaf class '{}', identity route {})",
                safe_class_name(item_templates) ? safe_class_name(item_templates) : "?",
                self_dict ? "matched but empty" : "not matched");
            return;
        }

        std::vector<entry> out;
        std::vector<std::string> parent_ids;
        const size_t named = enumerate_template_dictionary(dict_obj, out, parent_ids);
        if (named == 0)
        {
            logger::debug("game item db: dictionary field validated but yielded no named templates");
            return; // keep retrying; the dictionary was there but unreadable
        }

        // Build the id->index map as part of the same publish, so a lookup can
        // never see a new vector with a stale (or half-built) index.
        const size_t built = out.size();
        publish_snapshot(std::move(out), std::move(parent_ids));
        logger::debug(
            "game item db: {} templates from live ItemFactory (field route)", built);
    }

    // Returns the published database by shared_ptr, so the caller keeps it
    // alive for as long as it holds the result. Never null, and always a
    // consistent (entries, index) pair.
    inline db_snapshot_ptr snapshot() {
        if (!g_built.load(std::memory_order_acquire))
        {
            // HEAL, not the producer: the build event is hk_init_level ->
            // prewarm (game thread, after InitLevel populates the dictionary).
            // This path exists for the cases that edge cannot see -- a build
            // that failed transiently at InitLevel, or a session that reaches
            // a consumer before any InitLevel prewarm landed -- and it is
            // bounded two ways: only once the factory has been captured (a
            // build before that is a guaranteed fail), and at most once per
            // kBuildRetryIntervalMs (a failing build() must not retry per
            // loot-item call: 60 lines/sec of debug spam, 09-25 log). The old
            // code compared the timestamp only against zero, which made the
            // first failure a permanent latch until the next raid.
            constexpr ULONGLONG kBuildRetryIntervalMs = 5000;
            if (game_state::item_factory)
            {
                const ULONGLONG now = GetTickCount64();
                const ULONGLONG last = g_last_build_fail_ms.load(std::memory_order_relaxed);
                if (last == 0 || now - last >= kBuildRetryIntervalMs)
                {
                    g_last_build_fail_ms.store(now, std::memory_order_relaxed);
                    build();
                    if (g_built.load(std::memory_order_acquire))
                        g_last_build_fail_ms.store(0, std::memory_order_relaxed);
                }
            }
        }
        return current_snapshot();
    }

    // Build the snapshot now and upgrade its names through `localizer`.
    //
    // Called from the ItemFactory capture point (ItemModule's InitLevel hook)
    // rather than lazily from the first loot-item lookup, so the db is complete
    // and localized before the first ESP draw instead of after it. That removes
    // the window where consumers hit an empty name and fall back to the 24-hex
    // id (locked_doors::resolve_key_name) or match the category filter against
    // an empty string (loot_ui_filter_allowed).
    //
    // The build is once per process; the localization is now ONCE per process
    // too, not per raid. A name is a fact about the game's data and is stable
    // for the process, and the localization cache holds resolved entries for the
    // process -- so re-localizing every raid re-did the ~6000-key pass for
    // nothing. Measured 2026-11-30 it was worse than waste: a still-running first
    // pass overlapped a second raid's pass (two GC-pausing localization threads),
    // which crashed. Deliberately runs AFTER the hooked ItemFactory init returns
    // — the template dictionary is not populated until then, so building earlier
    // yields an empty db.
    inline void prewarm(const name_resolvers& resolvers) {
        // Zone removed alongside game_item_db::build -- see the note there. This
        // function's whole inclusive cost was 7.85 ms and its self cost 0.14 ms;
        // the 30.7 s of localize_snapshot it starts runs on a detached thread and
        // was never inside this scope.
        if (!g_built.load(std::memory_order_acquire)) build();
        if (!g_built.load(std::memory_order_acquire))
            return; // factory absent or unreadable; next InitLevel (or the bounded snapshot() heal) retries

        // Once per process (see the block comment above). The guard is set only
        // AFTER the build succeeded, so a first raid whose factory was unreadable
        // still retries on the next one.
        static std::atomic<bool> localize_started{false};
        if (localize_started.exchange(true, std::memory_order_acq_rel))
            return;

        // Run localization on a background thread to avoid blocking raid start.
        // The snapshot is already built (enumeration is fast), so the game can
        // start with raw names and the localization happens in the background.
        // The resolvers are copied into the thread, so they must be copyable.
        std::thread([resolvers]() {
            // The locale table is rebuilt at the raid transition; a pass that
            // runs during the storm resolves nothing (the manager+table
            // localization gate blocks with an empty answer). The old code
            // retried the whole ~6000-key pass on a blind Sleep(500) backoff --
            // re-asking an absent table over and over. Now the pass is gated on
            // the localization manager being READY (observe its _locales table
            // populated) before it runs once: the cheap readiness probe is
            // polled instead of the expensive pass. A resolver set that carries
            // no probe (ready empty) keeps the old bounded retry as the
            // fallback.
            localize_stats st;
            // Event path: block on the game's own locale-load signal (the
            // UpdateLocales hook bumps a generation) instead of polling the
            // readiness probe. The probe is still re-checked every wake
            // and at entry (check-after-arm): a locale that loaded before this
            // thread started has no future event to wait for, and a spurious
            // wake (a finals/main-menu load) costs one re-check. Without an
            // event source the bounded Sleep(10) poll below is the fallback.
            const bool have_event = resolvers.load_generation && resolvers.wait_load;
            unsigned long long gen_before_pass = have_event ? resolvers.load_generation() : 0;
            if (resolvers.ready) {
                constexpr DWORD kLocalizeReadyWaitMs = 6000; // old 12 x 500 ms bound
                const DWORD ready_started = GetTickCount();
                while (!resolvers.ready()) {
                    const DWORD waited_ms = GetTickCount() - ready_started;
                    if (waited_ms >= kLocalizeReadyWaitMs) break;
                    if (have_event) {
                        gen_before_pass = resolvers.load_generation();
                        if (!resolvers.wait_load(gen_before_pass, kLocalizeReadyWaitMs - waited_ms))
                            break; // wait slice expired with no load event
                    } else {
                        Sleep(10); // observe-only poll; the probe is a couple of field reads
                    }
                }
                // DEFER, do not burn the pass: the comment above promises the pass
                // runs only once the manager is READY, but the old code fell through
                // and ran localize_snapshot unconditionally after the poll timed out
                // -- a ~6000-key pass against an absent _locales table, which resolves
                // nothing and competes with the game's own load for the ~30 s it takes.
                // Skip it instead; the snapshot keeps its raw template names, which is
                // the documented fallback and exactly what a resolved-nothing pass would
                // have left behind.
                //
                // RE-ARM the one-shot: localize_started was latched before this
                // thread spawned, so a plain return here burned the only pass for
                // the whole process after one slow (>6 s) locale load. Resetting
                // is safe precisely because this thread is exiting -- the next
                // raid's prewarm spawns the replacement, so passes still never
                // overlap (the 2026-11-30 crash was two live passes).
                if (!resolvers.ready()) {
                    localize_started.store(false, std::memory_order_release);
                    return;
                }
                if (have_event) gen_before_pass = resolvers.load_generation();
                if (main_thread::walks_enabled()) {
                    // Marshal the pass onto the Unity main thread in 64-entry
                    // slices; this worker exits so no background thread drives
                    // IL2CPP type/generic init across the raid load.
                    post_main_thread_localization(resolvers, have_event, gen_before_pass);
                    return;
                }
                st = localize_snapshot(resolvers);
            } else {
                constexpr int kMaxLocalizeAttempts = 12;
                for (int attempt = 0; attempt < kMaxLocalizeAttempts; ++attempt) {
                    st = localize_snapshot(resolvers);
                    if (st.total == 0 || st.resolved > 0 || st.short_resolved > 0)
                        break;
                    Sleep(500);
                }
            }
            if (st.total == 0) return;

            // THE PLATEAU RE-RUN. The readiness gate above only observes the
            // OUTER _locales dictionary being non-empty; the CURRENT locale's
            // key dictionary can still be filling when that fires, so a single
            // pass resolves a varying, partial subset of names and caches the
            // rest as real negatives (measured 2026-12-06: 2142..3842 of 6058,
            // so ~2200 items kept their raw design slug and the search box
            // could not find them by their display name). Re-run the pass,
            // forgetting the negatives first, until the resolved count stops
            // rising -- then the table has finished loading and every name it
            // holds is published. Bounded, and each re-run is on this detached
            // thread, so the game is never blocked.
            //
            // With an event source the re-run gate is the load generation, not
            // a blind sleep: a load landing DURING a pass (generation moved
            // since gen_before_pass) re-runs immediately; otherwise the thread
            // blocks up to the same 1500 ms quiet bound for the next load
            // event, and a quiet bound with no event is the plateau -- break
            // WITHOUT burning a full pass to learn nothing changed. Without
            // an event source the old sleep-then-rerun shape is kept.
            if (resolvers.clear_misses) {
                constexpr int kMaxPlateauReruns = 12;
                constexpr DWORD kPlateauRecheckMs = 1500;
                size_t prev_resolved = st.resolved;
                for (int attempt = 0;
                     attempt < kMaxPlateauReruns && prev_resolved < st.total;
                     ++attempt) {
                    if (have_event) {
                        const unsigned long long gen_now = resolvers.load_generation();
                        if (gen_now == gen_before_pass
                            && !resolvers.wait_load(gen_now, kPlateauRecheckMs))
                            break; // quiet: no locale load landed, table stopped changing
                    } else {
                        Sleep(kPlateauRecheckMs);
                    }
                    resolvers.clear_misses();
                    if (have_event) gen_before_pass = resolvers.load_generation();
                    const localize_stats next = localize_snapshot(resolvers);
                    if (next.resolved <= prev_resolved)
                        break; // plateau: no more keys are loading
                    st = next;
                    prev_resolved = next.resolved;
                }
            }

            // ONE line per raid, carrying every number that matters:
            //
            //   localized N/M full names, K/M short names
            //       -- how many the game's own keys resolved. K < M is not a
            //          failure: the rest keep the template's raw ShortName
            //          field, which is the English model name.
            //   the search finds X/Y of the Y short names
            //       -- the END-TO-END claim, and the one number that says the
            //          search works rather than that the names exist. It has to
            //          be Y of Y; anything less is a broken index.
            //   P rows are reachable only by their short name
            //       -- the feature's SIZE on this client. It is 0 where the
            //          short name is a prefix of the full one, and large where
            //          the full name is translated and the model name is not
            //          (measured 2026-10-21 on a Russian client: 3214 of 5999).
            //
            // Logged on CHANGE only. prewarm runs once per GameWorld.InitLevel,
            // i.e. once per raid, and every number here is stable for a given
            // game build -- so an unconditional line printed a byte-identical
            // duplicate every raid and read as a double pass (observed
            // 2026-09-26: the same 5911/5963 line 4.5 min apart, which was
            // genuinely two raids, not two passes over one raid).
            //
            // A genuine change still logs at INFO, so a build that starts
            // failing localization -- or starts resolving the previously-
            // unresolved tail -- is visible without waiting for a count to
            // move.
            //
            // BOTH names are in the line, because one counter over the two
            // would hide a short-name pass that resolved nothing behind a
            // full-name pass that resolved everything -- which is the failure
            // this line exists to make visible.
            log_localize_summary(st);
        }).detach();
    }

    inline std::string name_by_id(const std::string& id) {
        if (id.empty()) return {};
        // One snapshot for both halves of the lookup, so the index cannot
        // belong to a different generation than the vector it indexes into.
        const db_snapshot_ptr db = snapshot();
        const auto it = db->index.find(id);
        return it != db->index.end() ? db->entries[it->second].name : std::string{};
    }

    // The loot bucket for a template id, or loot::unknown if it is not in the
    // database or its class is not in the category table.
    //
    // Sibling of name_by_id() and on purpose: same snapshot-for-both-halves rule, so
    // the index cannot belong to a different generation than the vector it indexes.
    // The Loot Teleporter filter calls this per loot item per frame, which is why it
    // returns the one-byte enum rather than the name.
    inline item_categories::loot loot_kind_by_id(const std::string& id) {
        if (id.empty()) return item_categories::loot::unknown;
        const db_snapshot_ptr db = snapshot();
        const auto it = db->index.find(id);
        return it != db->index.end() ? db->entries[it->second].loot_kind
                                     : item_categories::loot::unknown;
    }

    // The world-prefab bundle path for a template id, or "" if the template is
    // not in the database or has no world prefab.
    //
    // Sibling of name_by_id() and loot_kind_by_id(), on the same
    // snapshot-for-both-halves rule.
    inline std::string prefab_path_by_id(const std::string& id) {
        if (id.empty()) return {};
        const db_snapshot_ptr db = snapshot();
        const auto it = db->index.find(id);
        return it != db->index.end() ? db->entries[it->second].prefab_path : std::string{};
    }

    // The world-prefab ResourceKey OBJECT for a template id, or nullptr.
    //
    // The pool loader needs the object, not the path: the game's
    // PoolsDictionary is keyed by ResourceKey and AddToken takes one.
    inline Il2CppObject* prefab_key_by_id(const std::string& id) {
        if (id.empty()) return nullptr;
        const db_snapshot_ptr db = snapshot();
        const auto it = db->index.find(id);
        return it != db->index.end() ? db->entries[it->second].prefab_key : nullptr;
    }

    // True when the template is flagged QuestItem. Used by spawn pickers to keep
    // quest items out of the generic create-item UI — the Quest Completer spawns
    // those through its own path. Name lookups deliberately do NOT consult this, so
    // ESP/LootTeleport still resolve names for quest items found in a raid.

    // True when the template is a developer/test item, per module/dev_items.h.
    // Sibling of name_by_id() and on the same snapshot-for-both-halves rule: the
    // loot teleporter's filter and the spawn path ask this per item, so it reads
    // the cached flag rather than re-folding names.
    inline bool is_dev_item_id(const std::string& id) {
        if (id.empty()) return false;
        const db_snapshot_ptr db = snapshot();
        const auto it = db->index.find(id);
        return it != db->index.end() && db->entries[it->second].dev_item;
    }

    // True when the template is flagged ItemTemplate.QuestItem -- the game's own
    // "this is a quest item" designation, which is what a player reads off the
    // item in a body.
    //
    // IT IS NOT "the quest I started wants this": that is the separate active-quest
    // set in eft_api.h. The two are both needed and neither is sufficient, which
    // is why eft_api::is_quest_required_item ORs them and subtracts the completed
    // set. Unknown ids answer FALSE: an id the dictionary does not hold has no
    // flag to read, and guessing "quest item" for every unknown id is how a set
    // of 246 condition strings once looked like a set of item templates.
    inline bool is_quest_item_id(const std::string& id) {
        if (id.empty()) return false;
        const db_snapshot_ptr db = snapshot();
        const auto it = db->index.find(id);
        return it != db->index.end() && db->entries[it->second].quest_item;
    }

    // Grid footprint of one item template, in cells (width * height). Returns false when the
    // template is unknown or its size did not resolve — callers must treat that as "size
    // unknown" and fall back, never as "zero cells", which would make any capacity check
    // pass vacuously.
    inline bool dimensions(const std::string& id, int& width, int& height) {
        width = 0;
        height = 0;
        if (id.empty()) return false;
        const db_snapshot_ptr db = snapshot();
        const auto it = db->index.find(id);
        if (it == db->index.end()) return false;
        const entry& found = db->entries[it->second];
        if (found.width <= 0 || found.height <= 0) return false;
        width = found.width;
        height = found.height;
        return true;
    }
} // namespace game_items
