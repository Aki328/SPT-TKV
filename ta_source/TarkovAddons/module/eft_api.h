#pragma once
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <format>
#include <functional>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "../util/thread_local_store.h"

#include "../il2cpp/unity.h"
#include "../il2cpp/il2utils.h"
#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/exports.h"
#include "quest_targets.h"   // the quest -> item target table (generated data)
#include "game_enums.h"      // the procured game enums (exfil_status, ...), with dump.cs provenance
#include "game_structs.h"    // verified 48982 backing-field offsets (pure; no runtime deps)
#include "constants.h"       // human-tuned magic numbers (trigger hash, exfil timing, ...)
#include "game_state.h"
#include "game_item_db.h"
#include "item_categories.h"
#include "item_contents.h"
#include "../util/tracy_bridge.h"

#ifndef TARKOV_MONGO_ID_DEFINED
#define TARKOV_MONGO_ID_DEFINED
struct mongo_id
{
    unsigned int time_stamp;
    unsigned long long counter;
    void* string_id;
};
#endif

// eft_memory.h opens `namespace eft_api` itself, so it is included at FILE scope.
// Including it inside a `namespace eft_api { }` block would nest eft_api::eft_api and
// hide every probe symbol from the rest of this header and from callers.
//
// It comes BEFORE the namespace below because the array accessors need
// is_readable_address_cached, and it carries that function's default argument --
// so there is no forward declaration here, and adding one back would be a
// redefinition of a default argument for a caller that included this header second.
#include "eft_memory.h"

namespace eft_api {


    // The elements of an Il2CppArray, as a typed pointer -- or nullptr when the
    // array is not usable for that many elements.
    //
    // WHY THIS EXISTS, and it is a refactor of a bug rather than a new facility.
    //
    // The `&arr->data` idiom -- "the address of element 0" -- is spread over about
    // a hundred call sites, and it is the only place in this project that knows
    // that Il2CppArray's trailing `data` member is a zero-real-size marker whose
    // ADDRESS is element 0 and whose VALUE is the game's own first bytes of
    // element data. On 2026-10-19 one call site read the VALUE instead, so the
    // base address of a whole table became eight bytes of game data
    // reinterpreted as a pointer, and the process died reading 0xFFFFFFFFFFFFFFFF
    // (TarkovAddons.dll+0x180690, ballistics_game::g1_table).
    //
    // So the idiom is encapsulated here, ONCE, and every call site goes through
    // it. A site that used to read the array blind now gets nullptr when the array
    // is not usable, and has to say what it does about that -- which is the point.
    // "The array was garbage" and "the array had no such element" are different
    // facts, and the old spelling could not tell them apart.
    //
    // WHAT IS CHECKED, and why each one is here:
    //   1. the array pointer is in user space. A collected array reads back as a
    //      poison fill, which is not zero, so a null test is not a validity test.
    //   2. the HEADER is readable, so max_length is a real length rather than
    //      poison. The header is a separate region from the elements, and it is
    //      the only place the length lives.
    //   3. the array really has `element_count` elements. The LIST's count and the
    //      ARRAY's length are two objects that can disagree, and the array's is
    //      the harder bound.
    //   4. the element area starts somewhere readable. NOT the whole range: the
    //      probe's region memo is per page, and a range that crosses a page
    //      boundary fails the oracle even when every byte of it is mapped. A
    //      managed array's elements are contiguous, so the start being mapped and
    //      the length being real is what makes the range safe to read.
    //
    // `element_count` is the number the CALLER intends to read. Passing the count
    // the caller already has turns the array's own length into a bound the caller
    // cannot exceed by accident, which is the thing that was missing.
    //
    // The probe is the memoised one. The raw probe is three VirtualQuery calls and
    // this is called on per-frame paths.
    template <typename T>
    inline T* il2cpp_array_elements(Il2CppArray* array, size_t element_count) {
        if (!il2utils::is_plausible_managed_pointer(array)) return nullptr;
        if (!is_readable_address_cached(array, sizeof(Il2CppArray))) return nullptr;
        const size_t length = static_cast<size_t>(array->max_length);
        // STRICT: the array must really have that many. A caller that asks for
        // more than the array holds is asking for a wrong answer, and saying so
        // is better than handing it a pointer that runs off the end.
        if (element_count > length) return nullptr;
        if (element_count > (SIZE_MAX / sizeof(T))) return nullptr;
        const size_t bytes = element_count * sizeof(T);
        if (bytes && !is_readable_address_cached(&array->data, sizeof(T))) return nullptr;
        return reinterpret_cast<T*>(&array->data);
    }

    // A null-safe view over an Il2CppArray's elements.
    //
    // WHY A RANGE AND NOT A POINTER, because there are about a hundred call
    // sites and they all have the same shape. Handing each one a validated POINTER
    // means each one has to decide what to do when the array is unusable, and
    // that is a hundred chances to get it wrong -- and to get it wrong in a way
    // that is invisible until it faults.
    //
    // A range makes the decision ONCE, here: AN ARRAY THAT IS NOT USABLE IS AN
    // EMPTY ARRAY. The loop body does not change, the per-element checks do not
    // change, and the failure is the same failure the code already had for an
    // empty array -- which is the one it knows how to handle.
    //
    // The element type is the ELEMENT type, not the pointer type: the range
    // yields `T`, so `il2cpp_array_range<Il2CppObject*>(arr)` iterates
    // `Il2CppObject*` and `il2cpp_array_range<float>(arr)` iterates `float`.
    // The STORAGE is `T*` -- an array of Il2CppObject* is stored as
    // Il2CppObject** -- which is why begin() returns T* and the loop variable
    // is T.
    //
    // `wanted` caps the iteration at fewer elements than the array holds, which
    // is what the call sites that clamp their loop bound need. It never extends
    // it: a range over a five-element array is five elements long whatever the
    // caller asked for.
    template <typename T>
    class il2cpp_array_range {
    public:
        il2cpp_array_range() = default;

        il2cpp_array_range(Il2CppArray* array, size_t wanted = SIZE_MAX) {
            // The same checks il2cpp_array_elements makes, and the same reason:
            // a collected array reads back as a poison fill, which is not zero,
            // and its header is what says how long it is.
            if (!il2utils::is_plausible_managed_pointer(array)) return;
            if (!is_readable_address_cached(array, sizeof(Il2CppArray))) return;
            size_t length = static_cast<size_t>(array->max_length);
            if (wanted < length) length = wanted;
            if (length > (SIZE_MAX / sizeof(T))) return;
            const size_t bytes = length * sizeof(T);
            if (bytes && !is_readable_address_cached(&array->data, sizeof(T))) return;
            data_ = reinterpret_cast<T*>(&array->data);
            count_ = length;
        }

        T* begin() const { return data_; }
        T* end() const { return data_ ? data_ + count_ : nullptr; }
        size_t size() const { return count_; }
        bool empty() const { return count_ == 0; }
        // Bounds-checked, because a range is also a random-access thing and the
        // indices at some call sites are not the loop variable. The out-of-range
        // value is a default-constructed T, which for the pointer element types
        // this is used with is null -- and every caller already checks its
        // element for null.
        //
        // [[nodiscard]], and this is the one attribute in this header that
        // exists because of a DEFECT rather than a rule.
        //
        // The array-accessor migration (2026-10-20) replaced every
        // `reinterpret_cast<Il2CppObject**>(&arr->data)[i]` with
        // `elems[i]`, and at four sites it kept the READ and dropped the USE.
        // The result was a statement whose value was thrown away:
        //
        //     for (int i = 0; i < n; ++i)
        //         elems[i];                      // reads an element, uses nothing
        //
        // That compiles clean at /W1 and /W3, and it is silent: the loot
        // teleporter's preview counters stayed at 0, the dashboard's loose-loot
        // count stayed at 0, and the chams restore wrote nothing back and saved
        // nothing -- three features that had worked the day before. The
        // migration's own guard (tools/tests/test_array_data_idiom.py) checks
        // the SPELLING, and the spelling was correct.
        //
        // So the compiler carries the check now: a discarded element read is
        // C4834, which is on at /W1, and this project builds with zero
        // warnings as a standard.
        [[nodiscard]] T operator[](size_t index) const {
            return index < count_ ? data_[index] : T();
        }
        explicit operator bool() const { return data_ != nullptr; }

    private:
        T* data_ = nullptr;
        size_t count_ = 0;
    };

    using ObjPtr = Il2CppObject*;
    using StrPtr = Il2CppString*;

    // Intern a string literal as a managed Il2CppString ONCE, pin it against the
    // Unity 6 GC, and return the same pointer on every later call. The template
    // parameter is the literal's length, so each DISTINCT literal is its own
    // instantiation with its own function-local static: one allocation and one pin
    // per literal, process-wide, shared across translation units.
    //
    // WHY THIS EXISTS. An audit found eight `il2cpp::il2cpp_string_new(...)` sites
    // that rebuilt the same constant managed string on every call -- the per-frame
    // chams paint (`_Color_Visible` / `_Color_Occluded`) being the worst -- feeding
    // the IL2CPP GC a fresh string object each frame. A managed string held by a
    // global/static is NOT a GC root (the mod's .data/.bss is outside the runtime's
    // root set), so a bare `static Il2CppString*` could be collected out from under
    // us; the gchandle_owner pin is what keeps it alive and at a fixed address. On
    // the hot path the check is one plain load and the return is a cached pointer --
    // no il2cpp_string_new, no allocation.
    //
    // Before il2cpp::il2cpp_string_new is resolved (early boot, or a profile that
    // predates it) il2cpp_string_new returns null and the owner stays empty, so the
    // next call retries -- the same degrade-to-null the replaced sites already had.
    template <size_t N>
    inline Il2CppString* cached_string(const char (&literal)[N]) {
        static il2cpp::gchandle_owner cached;
        if (!cached)
            cached = reinterpret_cast<Il2CppObject*>(il2cpp::il2cpp_string_new(literal));
        return reinterpret_cast<Il2CppString*>(cached.get());
    }

    inline bool is_bot_corpse_loot(Il2CppObject* loot_obj, Il2CppObject* item_obj);

    enum class npc_kind : char {
        pmc,
        scav,
        boss,
        guard,
        cultist,
        raider,
        rogue,    // exUsec / exUsecFree (ScavRole/ExUsec)
        defector, // VSRF / military (ScavRole/VSRF)
        civilian, // peaceful civilians (ScavRole/Civilian)
        black_division,
        btr,
        infected, // zombies (WildSpawnType.IsInfected, plus infectedScreamer)
    };

    // EFT WildSpawnType. Re-derived 2026-12-03 from GameDump/135148982
    // (build 1.3.5.1.48982) dump.cs:288552 (TypeDefIndex 7215); the enum ends at
    // 85 (followerScourgeEventLab). Every value below is 1:1 with the prior
    // 1.3.0.0.48484 pins -- no ordinals moved between the two builds.
    inline constexpr int wild_spawn_pmc_bot = 9; // Raider
    inline constexpr int wild_spawn_assault = 1; // Scav assault
    inline constexpr int wild_spawn_marksman = 0; // Sniper Scav
    inline constexpr int wild_spawn_pmc_bear = 51; // BEAR PMC
    inline constexpr int wild_spawn_pmc_usec = 52; // USEC PMC
    inline constexpr int wild_spawn_cursed_assault = 10; // Cursed Scav (wave)
    inline constexpr int wild_spawn_assault_group = 19; // Assault Group (wave)
    inline constexpr int wild_spawn_ex_usec = 24; // Rogue
    inline constexpr int wild_spawn_ex_usec_free = 75; // Rogue, free-roam variant
    inline constexpr int wild_spawn_shooter_btr = 46;
    inline constexpr int wild_spawn_black_division = 68;
    inline constexpr int wild_spawn_boss_bully_black_div = 77;
    inline constexpr int wild_spawn_follower_bully_black_div = 78;
    inline constexpr int wild_spawn_pmc_bot_black_div = 79;
    inline constexpr int wild_spawn_pmc_bot_black_div_season = 82;
    inline constexpr int wild_spawn_infected_screamer = 83;
    inline constexpr int wild_spawn_boss_scourge_event_lab = 84;
    inline constexpr int wild_spawn_follower_scourge_event_lab = 85;
    // Infected (Halloween event). 60..64 is exactly what the game's own
    // WildSpawnTypeExtension.IsInfected() answers for; infectedScreamer is
    // separate and is pinned by is_infected_role_by_enum below.
    inline constexpr int wild_spawn_infected_assault = 60;
    inline constexpr int wild_spawn_infected_pmc = 61;
    inline constexpr int wild_spawn_infected_civil = 62;
    inline constexpr int wild_spawn_infected_laborant = 63;
    inline constexpr int wild_spawn_infected_tagilla = 64;
    // Military (VSRF) + peaceful
    inline constexpr int wild_spawn_vsrf = 69;
    inline constexpr int wild_spawn_vsrf_sniper = 70;
    inline constexpr int wild_spawn_vsrf_fight = 73;
    inline constexpr int wild_spawn_civilian = 74;
    inline constexpr int wild_spawn_peacemaker = 50;

    // Per-(klass, field name) memoization for hot reflection paths (workstream audit
    // 09-25: per-item resolve_field walks dominated the loot scan). Class layout is fixed
    // for the process lifetime, so a cached FieldInfo* stays valid. The name must be a
    // string literal (only its pointer is compared). Only for per-item hot paths;
    // cold/one-shot call sites keep plain resolve_field.
    //
    // ONLY SUCCESSES ARE CACHED, for the same reason il2utils::resolve_field gives: a
    // miss can be "the class is not initialised yet", which would resolve later, and
    // caching the failure would pin it for the rest of the raid. resolve_field now gates
    // on il2cpp_class_initialized (observe-only, 2026-11-27), so the first read of an NPC
    // AI player's `_playerBody`/`PlayerBones`/`Head` while that class is still initialising
    // returns null. Caching that null as a NOT_FOUND marker made try_get_head_position fail
    // forever for that class, which is the NPC-label regression fixed here.
    //
    // SATURATION IS A CACHE MISS, NOT A MISSING FIELD. The table is process-wide and
    // has no eviction, so it fills after a few hundred distinct (klass, name) pairs —
    // and the per-item loot lookups alone (StackObjectsCount/StackMaxSize/QuestItem/
    // <_id>k__BackingField, one key per concrete Item/ItemTemplate class) get there
    // early in any raid. It used to `return nullptr` on a full table, which is
    // indistinguishable from "this class has no such field" and silently disabled
    // every UNSEEN key from that point on. That is the Item Editor / Weapon Builder
    // regression of 2026-09-27: `try_get_field_object(item, "Repairable"/"Armor"/
    // "Buff"/"Components")` and `try_get_array_field(item, "Slots"/"Grids")` all read
    // through here, so nested-object traversal returned null and
    // restore_durability / apply_enchantment reported nothing found. Correctness
    // therefore never depends on the table having room: a full table resolves
    // uncached, exactly as this did before the memo existed.
    inline const FieldInfo* cached_field(const Il2CppClass* klass, const char* field_name) {
        if (!klass || !field_name) return nullptr;
        struct entry
        {
            const void* klass_key = nullptr;
            const char* name_key = nullptr;
            const FieldInfo* field = nullptr;
        };
        static constexpr size_t k_slots = 1024;
        static entry slots[k_slots] = {};

        // Direct-mapped slots: hash of (klass, name-literal) -> slot, linear probe on
        // collision. All call sites pass string literals, so pointer identity is stable.
        const uintptr_t hash = (reinterpret_cast<uintptr_t>(klass) >> 4)
            ^ (reinterpret_cast<uintptr_t>(field_name) >> 4);
        const size_t start = static_cast<size_t>(hash) % k_slots;
        size_t insert_slot = k_slots; // first empty slot seen while probing

        for (size_t i = 0; i < k_slots; ++i)
        {
            const size_t idx = (start + i) % k_slots;
            entry& e = slots[idx];
            if (!e.klass_key && !e.name_key)
            {
                if (insert_slot == k_slots) insert_slot = idx;
                break; // empty slot: key was never cached
            }
            if (e.klass_key == klass && e.name_key == field_name)
                return e.field;
        }

        if (insert_slot == k_slots)
        {
            // Table full of other keys. Fall THROUGH to the real resolver rather than
            // reporting a phantom missing field. Slower (this is the pre-memo cost) but
            // correct, and it is the only behaviour that is correct in every state.
            // Reported once so a table too small for the session's key count is visible
            // rather than inferred from a feature quietly doing nothing.
            static bool s_reported_full = false;
            if (!s_reported_full)
            {
                s_reported_full = true;
                logger::warn(std::format(
                    "cached_field: memo table full ({} slots) — resolving uncached. "
                    "Harmless for correctness; raise k_slots if this repeats.",
                    k_slots));
            }
            return il2utils::resolve_field(klass, field_name);
        }
        const FieldInfo* resolved = il2utils::resolve_field(klass, field_name);
        // A null here is either "this class has no such field" or "this class is not
        // initialised yet". The second is transient and must be re-resolved next frame,
        // so only a real FieldInfo is stored.
        if (resolved)
            slots[insert_slot] = {klass, field_name, resolved};
        return resolved;
    }

    inline Il2CppObject* try_get_field_object(Il2CppObject* obj, const char* field_name) {
        if (!obj || !obj->klass) return nullptr;
        const FieldInfo* field = cached_field(obj->klass, field_name);
        if (!field) return nullptr;
        Il2CppObject* out = nullptr;
        return il2utils::try_read_field<Il2CppObject*>(obj, field, out) ? out : nullptr;
    }

    inline int try_get_field_int(Il2CppObject* obj, const char* field_name) {
        if (!obj || !obj->klass) return -1;
        const FieldInfo* field = cached_field(obj->klass, field_name);
        if (!field) return -1;
        int out = -1;
        return il2utils::try_read_field<int>(obj, field, out) ? out : -1;
    }

    inline int get_profile_side(Il2CppObject* profile) {
        Il2CppObject* info = try_get_field_object(profile, "Info");
        if (!info) return -1;
        return try_get_field_int(info, "Side");
    }

    // Raid-boundary stamp for the profile-role memo below. thread_local tables
    // cannot be cleared from another thread, so the boundary bumps this counter
    // and each thread drops its own copy when it notices (see get_wild_spawn_role
    // and clear_object_display_caches).
    inline std::atomic<uint64_t>& profile_role_cache_generation() {
        static std::atomic<uint64_t> generation{1};
        return generation;
    }

    inline int get_wild_spawn_role(Il2CppObject* profile) {
        if (!profile) return -1;

        // Cached per profile, and the key is what makes the answer a constant: the
        // wild-spawn role is set at spawn and cannot change during a raid, so the
        // walk below -- Info -> Settings -> Role, with two fallback field names, so
        // up to six cached_field lookups and three dereferences -- is repeated work.
        //
        // THREAD_LOCAL, and that is a correctness requirement rather than a style
        // choice. This is called from the game thread
        // (AimbotModule::gameworld_update) AND the render thread
        // (build_player_label, from EspModule::draw_overlay). A shared map would be a
        // data race whose failure mode is a WRONG role, not a lost count. That is
        // exactly why probe_memo_stats() being a plain counter is defensible and this
        // is not.
        //
        // Only SUCCESSES are cached, for the policy il2utils::resolve_field gives for
        // the same choice: a -1 can mean "not initialised yet", which would resolve
        // later, and caching the failure would pin it for the rest of the raid.
        //
        // AND IT DIES AT THE RAID BOUNDARY, because the key is a raw object address
        // that the next raid hands to a different profile. That is the same rule the
        // pointer-keyed display caches follow (see clear_object_display_caches), and
        // it is enforced the same way it must be for a thread_local: the boundary
        // bumps profile_role_cache_generation(), and each thread clears its table
        // when the stamp it saw no longer matches.
    static ThreadLocalBox<std::unordered_map<const Il2CppObject*, int>> s_roles;
    static ThreadLocalBox<uint64_t> s_roles_generation;
        const uint64_t generation = profile_role_cache_generation().load(std::memory_order_relaxed);
        if (s_roles_generation != generation) {
        s_roles->clear();
            s_roles_generation = generation;
        }
        if (const auto cached = s_roles->find(profile); cached != s_roles->end())
            return cached->second;

        Il2CppObject* info = try_get_field_object(profile, "Info");
        if (!info) return -1;

        Il2CppObject* settings = try_get_field_object(info, "Settings");
        if (!settings) settings = try_get_field_object(info, "<Settings>k__BackingField");
        if (!settings) settings = try_get_field_object(info, "profileInfoSettingsClass");
        if (!settings) return -1;

        const int role = try_get_field_int(settings, "Role");
        if (role >= 0) s_roles->emplace(profile, role);
        return role;
    }

    struct health_value
    {
        float current = 0.f;
        float maximum = 0.f;
    };

    // EFT.HealthSystem.ValueStruct — dump-verified 20 bytes
    struct value_struct
    {
        float current = 0.f;
        float maximum = 0.f;
        float minimum = 0.f;
        float over_damage_received_multiplier = 0.f;
        float environment_damage_multiplier = 0.f;
    };

    struct player_label
    {
        std::wstring prefix_wide;
        std::string prefix_utf8;
        std::string name_utf8;
        // The three pieces the ESP's label block is built from, SPLIT OUT of the
        // prefix: the role tag, the distance and the nickname.
        //
        // WHY. The label block is three lines -- "<dist> Name", the health and
        // the weapon -- and the distance has to be able to sit NEXT TO the name
        // instead of inside the prefix. Splitting it here means the ESP can
        // order the pieces without doing string surgery on a localized label.
        //
        // `role_utf8` is the BRACKETED tag ("[Scav]", "[USEC]"), which is the
        // form the prefix used. `nickname_utf8` is the nickname whenever there
        // is one -- for a PMC the nickname is in the prefix even when bot names
        // are off, so it cannot come from `name_utf8` alone.
        std::string role_utf8;
        std::string dist_utf8;
        std::string nickname_utf8;
        std::string text_utf8;
        bool show_name_line = false;
        npc_kind kind = npc_kind::scav;
    };

    inline std::string wstring_to_utf8(const std::wstring& input) {
        if (input.empty()) return {};
        const int size = WideCharToMultiByte(CP_UTF8, 0, input.data(), static_cast<int>(input.size()),
            nullptr, 0, nullptr, nullptr);
        if (size <= 0) return {};
        std::string out(static_cast<size_t>(size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, input.data(), static_cast<int>(input.size()),
            out.data(), size, nullptr, nullptr);
        return out;
    }

    static std::unordered_map<wchar_t, std::string> converted_letters =
        {
            {L'\u0430', "a"}, {L'\u0431', "b"}, {L'\u0432', "v"}, {L'\u0433', "g"}, {L'\u0434', "d"},
            {L'\u0435', "e"}, {L'\u0451', "yo"}, {L'\u0436', "zh"}, {L'\u0437', "z"}, {L'\u0438', "i"},
            {L'\u0439', "j"}, {L'\u043a', "k"}, {L'\u043b', "l"}, {L'\u043c', "m"}, {L'\u043d', "n"},
            {L'\u043e', "o"}, {L'\u043f', "p"}, {L'\u0440', "r"}, {L'\u0441', "s"}, {L'\u0442', "t"},
            {L'\u0443', "u"}, {L'\u0444', "f"}, {L'\u0445', "h"}, {L'\u0446', "c"}, {L'\u0447', "ch"},
            {L'\u0448', "sh"}, {L'\u0449', "sch"}, {L'\u044a', "j"}, {L'\u044b', "i"}, {L'\u044c', "j"},
            {L'\u044d', "e"}, {L'\u044e', "yu"}, {L'\u044f', "ya"},
            {L'\u0410', "A"}, {L'\u0411', "B"}, {L'\u0412', "V"}, {L'\u0413', "G"}, {L'\u0414', "D"},
            {L'\u0415', "E"}, {L'\u0401', "Yo"}, {L'\u0416', "Zh"}, {L'\u0417', "Z"}, {L'\u0418', "I"},
            {L'\u0419', "J"}, {L'\u041a', "K"}, {L'\u041b', "L"}, {L'\u041c', "M"}, {L'\u041d', "N"},
            {L'\u041e', "O"}, {L'\u041f', "P"}, {L'\u0420', "R"}, {L'\u0421', "S"}, {L'\u0422', "T"},
            {L'\u0423', "U"}, {L'\u0424', "F"}, {L'\u0425', "H"}, {L'\u0426', "C"}, {L'\u0427', "Ch"},
            {L'\u0428', "Sh"}, {L'\u0429', "Sch"}, {L'\u042a', "J"}, {L'\u042b', "I"}, {L'\u042c', "J"},
            {L'\u042d', "E"}, {L'\u042e', "Yu"}, {L'\u042f', "Ya"},
            {L'\u03b1', "a"}, {L'\u03b2', "b"}, {L'\u03b3', "g"}, {L'\u03b4', "d"}, {L'\u03b5', "e"},
            {L'\u03b6', "z"}, {L'\u03b7', "i"}, {L'\u03b8', "th"}, {L'\u03b9', "i"}, {L'\u03ba', "k"},
            {L'\u03bb', "l"}, {L'\u03bc', "m"}, {L'\u03bd', "n"}, {L'\u03be', "x"}, {L'\u03bf', "o"},
            {L'\u03c0', "p"}, {L'\u03c1', "r"}, {L'\u03c2', "s"}, {L'\u03c3', "s"}, {L'\u03c4', "t"},
            {L'\u03c5', "y"}, {L'\u03c6', "f"}, {L'\u03c7', "ch"}, {L'\u03c8', "ps"}, {L'\u03c9', "o"},
            {L'\u0391', "A"}, {L'\u0392', "B"}, {L'\u0393', "G"}, {L'\u0394', "D"}, {L'\u0395', "E"},
            {L'\u0396', "Z"}, {L'\u0397', "I"}, {L'\u0398', "Th"}, {L'\u0399', "I"}, {L'\u039a', "K"},
            {L'\u039b', "L"}, {L'\u039c', "M"}, {L'\u039d', "N"}, {L'\u039e', "X"}, {L'\u039f', "O"},
            {L'\u03a0', "P"}, {L'\u03a1', "R"}, {L'\u03a3', "S"}, {L'\u03a4', "T"}, {L'\u03a5', "Y"},
            {L'\u03a6', "F"}, {L'\u03a7', "Ch"}, {L'\u03a8', "Ps"}, {L'\u03a9', "O"}};

    inline std::string to_display_utf8(const std::wstring& input) {
        return wstring_to_utf8(input);
    }

    inline std::string to_display_utf8(const Il2CppString* str) {
        if (!str) return {};
        return wstring_to_utf8(il2utils::conv_wstring(str));
    }

    inline std::string to_english(const std::wstring& input) {
        std::stringstream out;
        for (const wchar_t c : input)
        {
            if (converted_letters.contains(c))
            {
                out << converted_letters.at(c);
                continue;
            }

            if (c <= 0x7F)
            {
                out << static_cast<char>(c);
                continue;
            }

            wchar_t single[] = {c, L'\0'};
            out << wstring_to_utf8(single);
        }
        return out.str();
    }

    // wstring_contains() was removed: no callers in either project. Consumers
    // call std::wstring::find directly.
    struct wild_spawn_api
    {
        bool ready = false;
        bool (*is_boss)(int) = nullptr;
        bool (*is_follower)(int) = nullptr;
        bool (*is_vsrf)(int) = nullptr;
        bool (*is_pmc_bot)(int) = nullptr;
        bool (*is_sectant)(int) = nullptr;
        bool (*is_infected)(int) = nullptr;
        Il2CppString* (*get_scav_role_key)(int) = nullptr;
        Il2CppString* (*localized)(Il2CppString*, int) = nullptr;
    };

    inline wild_spawn_api& wild_spawn_methods() {
        static wild_spawn_api api{};
        if (api.ready) return api;

        static auto* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!assembly) return api;

        if (const Il2CppClass* ext = il2utils::resolve_class(assembly, "", "WildSpawnTypeExtension"))
        {
            api.is_boss = il2utils::get_method<bool (*)(int)>(ext, "IsBoss", 1);
            api.is_follower = il2utils::get_method<bool (*)(int)>(ext, "IsFollower", 1);
            api.is_vsrf = il2utils::get_method<bool (*)(int)>(ext, "IsVSRF", 1);
            api.is_pmc_bot = il2utils::get_method<bool (*)(int)>(ext, "IsPmcBot", 1);
            api.is_sectant = il2utils::get_method<bool (*)(int)>(ext, "IsSectant", 1);
            api.is_infected = il2utils::get_method<bool (*)(int)>(ext, "IsInfected", 1);
            api.get_scav_role_key = il2utils::get_method<Il2CppString* (*)(int)>(ext, "GetScavRoleKey", 1);
        }

        if (const Il2CppClass* loc = il2utils::resolve_class(assembly, "EFT", "LocalizationExtensions"))
            api.localized = il2utils::get_method<Il2CppString* (*)(Il2CppString*, int)>(loc, "Localized", 2);

        api.ready = api.get_scav_role_key != nullptr && api.localized != nullptr;
        return api;
    }

    inline bool is_black_division_role(const int role) {
        return role == wild_spawn_black_division
            || role == wild_spawn_boss_bully_black_div
            || role == wild_spawn_follower_bully_black_div
            || role == wild_spawn_pmc_bot_black_div
            || role == wild_spawn_pmc_bot_black_div_season;
    }

    // Which roles are zombies. The pinned range is what the game's own
    // WildSpawnTypeExtension.IsInfected (RVA 0x30222C0 in 1.3.0.0.48484)
    // answers true for: `lea eax,[rcx-0x3c]; cmp eax,3; ja ...; cmp ecx,0x40;
    // sete al` -- i.e. 60,61,62,63 and 64. infectedScreamer(83) fails that test
    // and is added by hand, because it IS a zombie: it has its own
    // InfectedScreamerLayersStrategy, picked beside InfectedLayersStrategy
    // inside StandartBotBrain.Activate, and only the start-wave list omits it.
    // There is no infected Black Division role: 68 and its variants have no
    // infected counterpart and no ScavRole/infectedBlackDivision key exists.
    inline bool is_infected_role_by_enum(const int role) {
        return (role >= wild_spawn_infected_assault && role <= wild_spawn_infected_tagilla)
            || role == wild_spawn_infected_screamer;
    }

    inline bool is_infected_role(const int role) {
        if (role < 0) return false;
        if (is_infected_role_by_enum(role)) return true;
        const wild_spawn_api& api = wild_spawn_methods();
        return api.is_infected && api.is_infected(role);
    }

    // Raider and Rogue are separate groups, and the game's own predicates no
    // longer separate them for us. In 1.3.0.0.48484 `IsPmcBot` answers only for
    // pmcBEAR/pmcUSEC (51/52) and `IsExUsec` answers for 24 plus the Goons'
    // 26/27/28 -- so trusting either one made a Rogue (24) read as a Raider.
    //
    // Raider is role 9, `WildSpawnType.pmcBot`. The NAME is the only thing that
    // suggests PMC: the enum value is the Raider type the spawn tables use, and
    // the game's `ScavRoleKey` for it is "ScavRole/PmcBot" -- the same key 51/52
    // carry, which the Russian locale renders "Рейдер". That shared KEY is the
    // collision that once made a role-9 bot read as a PMC; it is a display
    // string, not a second PMC role. IsPmcBot is the authority on what a PMC bot
    // is, and it says 51/52 only.
    inline bool is_raider_role_by_enum(const int role) {
        return role == wild_spawn_pmc_bot;
    }

    inline bool is_rogue_role_by_enum(const int role) {
        return role == wild_spawn_ex_usec || role == wild_spawn_ex_usec_free;
    }

    // VSRF / military — dump 69/70/73 + IsVSRF extension.
    inline bool is_vsrf_role_by_enum(const int role) {
        return role == wild_spawn_vsrf
            || role == wild_spawn_vsrf_sniper
            || role == wild_spawn_vsrf_fight;
    }

    // Peaceful civilians — dump civilian/peacemaker + ScavRole/Civilian.
    inline bool is_civilian_role_by_enum(const int role) {
        return role == wild_spawn_civilian
            || role == wild_spawn_peacemaker;
    }

    // Fallback when WildSpawnTypeExtension.IsBoss is not resolved yet / returns false negatives.
    // Values from EFT WildSpawnType (GameDump/135148982, build 1.3.5.1.48982): boss* + event boss variants.
    inline bool is_boss_role_by_enum(const int role) {
        switch (role)
        {
        case 2:  // bossTest
        case 3:  // bossBully
        case 6:  // bossKilla
        case 7:  // bossKojaniy
        case 11: // bossGluhar
        case 17: // bossSanitar
        case 22: // bossTagilla
        case 25: // gifter (santa — treated as boss-like)
        case 26: // bossKnight
        case 29: // bossZryachiy
        case 32: // bossBoar
        case 36: // bossBoarSniper
        case 38: // peacefullZryachiyEvent
        case 40: // ravangeZryachiyEvent
        case 43: // bossKolontay
        case 47: // bossPartisan
        case 65: // bossTagillaAgro
        case 66: // bossKillaAgro
        case 76: // bossWedge
        case 77: // bossBullyBlackDiv
        case 80: // bossWedgeLab
        case 84: // bossScourgeEventLab
            return true;
        default:
            return false;
        }
    }

    inline bool is_boss_role(const int role) {
        if (role < 0) return false;
        const wild_spawn_api& api = wild_spawn_methods();
        // Trust the game's own live IsBoss() once it's resolved — it always
        // matches the running game's actual WildSpawnType mapping. The static
        // table below was re-verified against build 1.3.5.1.48982
        // (GameDump/135148982); WildSpawnType ordinals can shift between game
        // versions, so once the live method
        // is available, falling through to that stale table on a "false"
        // answer turned ordinary Scavs whose role number happened to match
        // an old boss value into false-positive bosses (pink instead of
        // yellow). Only consult it when the live method never resolved.
        if (api.is_boss)
            return api.is_boss(role);
        return is_boss_role_by_enum(role);
    }

    // is_follower_role() was removed: no callers. The wild_spawn_api::is_follower
    // hook it read is still resolved below and still consulted by is_boss_role's
    // sibling paths, so the API surface is unchanged -- only this unused
    // convenience wrapper is gone.

    // ScavRole key from game (e.g. "ScavRole/VSRF", "ScavRole/Civilian") when extension is ready.
    inline std::string try_get_scav_role_key_utf8(const int role) {
        if (role < 0) return {};
        const wild_spawn_api& api = wild_spawn_methods();
        if (!api.get_scav_role_key) return {};
        Il2CppString* key = api.get_scav_role_key(role);
        if (!key) return {};
        return il2utils::conv_string(key);
    }

    inline bool is_vsrf_role(const int role) {
        if (role < 0) return false;
        if (is_vsrf_role_by_enum(role)) return true;
        const wild_spawn_api& api = wild_spawn_methods();
        if (api.is_vsrf && api.is_vsrf(role)) return true;
        const std::string key = try_get_scav_role_key_utf8(role);
        return key.find("VSRF") != std::string::npos || key.find("vsRF") != std::string::npos;
    }

    inline bool is_civilian_role(const int role) {
        if (role < 0) return false;
        if (is_civilian_role_by_enum(role)) return true;
        const std::string key = try_get_scav_role_key_utf8(role);
        return key.find("Civilian") != std::string::npos;
    }

    // The roles this header pins BY NUMBER instead of asking the game. Pure, so
    // the whole table can be checked with no game in the process (the native
    // harness does exactly that), and consulted BEFORE any predicate, so a
    // predicate that disagrees cannot steal a role we have already decided.
    //
    // Each entry is here for a recorded reason:
    //   Rogue  -- live IsExUsec also answers for the Goons (26/27/28), and some
    //             builds' IsPmcBot answers for the Rogue (24).
    //   Raider -- role 9. Its ScavRoleKey is "ScavRole/PmcBot", the same display
    //             key 51/52 carry (Russian renders it "Рейдер"); pinning it as
    //             PMC was the bug that made every Raider read as a PMC bot.
    //   PMC    -- 51/52, exactly what IsPmcBot answers for, pinned because
    //             IsPmcBot may not resolve in a given build.
    //   Scav   -- assault/marksman/cursedAssault/assaultGroup: IsSectant and
    //             IsFollower flag some of them, which read as Cultist/Guard.
    inline bool pinned_wild_spawn_kind(const int role, npc_kind& out) {
        if (role < 0) return false;
        if (is_rogue_role_by_enum(role)) { out = npc_kind::rogue; return true; }
        if (is_raider_role_by_enum(role)) { out = npc_kind::raider; return true; }
        if (role == wild_spawn_pmc_bear || role == wild_spawn_pmc_usec)
        {
            out = npc_kind::pmc;
            return true;
        }
        if (role == wild_spawn_assault || role == wild_spawn_marksman
            || role == wild_spawn_cursed_assault || role == wild_spawn_assault_group)
        {
            out = npc_kind::scav;
            return true;
        }
        return false;
    }

    inline npc_kind classify_wild_spawn_role(const int role) {
        if (role < 0) return npc_kind::scav;
        if (role == wild_spawn_shooter_btr) return npc_kind::btr;
        if (is_black_division_role(role)) return npc_kind::black_division;
        // Pinned roles answer BEFORE the game is consulted: no pinned role is an
        // infected or boss role, so moving this up changes no answer, and it is
        // what lets the native harness exercise the classifier with no game in
        // the process. See the table above for why each pin exists.
        if (npc_kind pinned{}; pinned_wild_spawn_kind(role, pinned)) return pinned;
        // Zombie BEFORE boss: infectedTagilla (64) is a boss-role zombie, and a
        // caller asking what it is looking at wants "Zombie", not "Boss".
        if (is_infected_role(role)) return npc_kind::infected;

        const wild_spawn_api& api = wild_spawn_methods();
        // Boss BEFORE follower — IsFollower must not steal boss roles.
        if (is_boss_role(role)) return npc_kind::boss;
        // Military (VSRF) and peaceful civilians — before generic scav.
        if (is_vsrf_role(role)) return npc_kind::defector;
        if (is_civilian_role(role)) return npc_kind::civilian;
        // Game-labelled scavs: some roles the game itself calls "Дикий"/"Scav"/
        // "Savage" (e.g. player-style scavs that end up as AI) are flagged by
        // IsSectant/IsFollower and would otherwise be misread as cultist/guard.
        // Defer to the game's own role key before those predicates get a say.
        if (api.get_scav_role_key && api.localized)
        {
            if (Il2CppString* key = api.get_scav_role_key(role))
            {
                if (Il2CppString* loc = api.localized(key, 0))
                {
                    const std::wstring resolved = il2utils::conv_wstring(loc);
                    if (resolved == L"Дикий" || resolved == L"Scav" || resolved == L"Savage"
                        || resolved == L"SAVAGE")
                        return npc_kind::scav;
                }
            }
        }
        // A follower that is also a cultist must stay a cultist, so sectant
        // comes before follower.
        if (api.is_sectant && api.is_sectant(role)) return npc_kind::cultist;
        // A safety net for builds whose PMC roles are not 51/52: no role we pin
        // above reaches this, and 9 cannot be stolen here because the Raider pin
        // already answered.
        if (api.is_pmc_bot && api.is_pmc_bot(role)) return npc_kind::pmc;
        if (api.is_follower && api.is_follower(role)) return npc_kind::guard;

        return npc_kind::scav;
    }

    inline std::wstring kind_label_fallback_wide(const npc_kind kind) {
        switch (kind)
        {
        case npc_kind::boss: return L"Boss";
        case npc_kind::guard: return L"Guard";
        case npc_kind::cultist: return L"Cultist";
        case npc_kind::raider: return L"Raider";
        case npc_kind::rogue: return L"Rogue";
        case npc_kind::pmc: return L"PMC";
        case npc_kind::defector: return L"Military";
        case npc_kind::civilian: return L"Civilian";
        case npc_kind::black_division: return L"Black Division";
        case npc_kind::btr: return L"BTR";
        case npc_kind::infected: return L"Zombie";
        case npc_kind::scav:
        default: return L"Scav";
        }
    }

    namespace detail {
        // Declared here, next to the first memo table, because
        // get_localized_role_label_wide() below is the first user and it sits
        // above the detail block that holds the other seven.
        //
        // Every localization memo table in this header is reached from three
        // threads: the game thread (ESP scans), the render thread (module menus)
        // and the DETACHED thread in game_items::prewarm(), which localizes one
        // name per ItemTemplate. clear_object_display_caches() empties the
        // pointer-keyed ones from the game thread. None synchronised anything, so
        // a concurrent insert could reallocate the bucket array out from under a
        // reader -- the same use-after-free shape as the ESP skeleton crash.
        //
        // One mutex for all of them, held only across the map operations. The
        // IL2CPP work between a lookup and its store runs unlocked, so a menu
        // frame is never blocked behind a template lookup.
        inline std::mutex& localization_cache_mutex() {
            static std::mutex m;
            return m;
        }

        inline std::unordered_map<int, std::wstring>& role_label_cache() {
            static std::unordered_map<int, std::wstring> cache;
            return cache;
        }
    } // namespace detail

    inline std::wstring get_localized_role_label_wide(const int role) {
        if (role < 0) return kind_label_fallback_wide(npc_kind::scav);

        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            const auto& cache = detail::role_label_cache();
            if (const auto it = cache.find(role); it != cache.end())
                return it->second;
        }

        const npc_kind kind = classify_wild_spawn_role(role);
        std::wstring label = kind_label_fallback_wide(kind);

        // Roles we classify ourselves keep OUR label, not the game's.
        //
        // The game's key is "ScavRole/<Name>" (verified: shooterBTR == 46 ->
        // "ScavRole/ShooterBTR", WildSpawnTypeExtension's settings table). Asking
        // LocalizationExtensions.Localized for it returns that key unresolved, because
        // the game ships translations for only four of them -- SCAV_ROLE_BOSS,
        // SCAV_ROLE_FOLLOWER, SCAV_ROLE_SECTANT, SCAV_ROLE_CIVILIAN are the whole
        // const list in WildSpawnTypeExtension.cs. "ScavRole/ShooterBTR" is a literal
        // in the settings table but not a translated key, so the overlay drew
        // "[ScavRole/ShooterBTR]" where "[BTR]" was intended.
        //
        // LocalizationExtensions.Localized is documented by this repo (docs/WORKFLOW.md,
        // ISIL notes) to echo the input key when it has no entry, which is exactly
        // what happens here. So an unresolved result is detectable: if the returned
        // text still looks like the key we passed in, it was not translated.
        //
        // Only applied to kinds whose label WE own. Boss/Follower/Sectant/Civilian
        // are the four the game does translate, and those keep the game's wording --
        // including its localisation, which is a feature, not a bug.
        const bool label_is_game_translated = kind == npc_kind::boss
            || kind == npc_kind::guard
            || kind == npc_kind::cultist
            || kind == npc_kind::civilian;

        const wild_spawn_api& api = wild_spawn_methods();
        if (label_is_game_translated && api.get_scav_role_key && api.localized)
        {
            Il2CppString* key = api.get_scav_role_key(role);
            if (key)
            {
                Il2CppString* localized = api.localized(key, 0);
                if (localized)
                {
                    const std::wstring resolved = il2utils::conv_wstring(localized);
                    // Reject an echo of the key: that is "no translation", and using
                    // it would put the raw key on screen.
                    const std::wstring key_wide = il2utils::conv_wstring(key);
                    const bool echoed = !resolved.empty() && resolved == key_wide;
                    if (!resolved.empty() && !echoed) label = resolved;
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::role_label_cache().emplace(role, label);
        }
        return label;
    }

    inline std::wstring role_tag_wide(const int role) {
        return L"[" + get_localized_role_label_wide(role) + L"]";
    }

    inline std::wstring pmc_tag_wide(const int side) {
        if (side == 1) return L"[USEC]";
        if (side == 2) return L"[BEAR]";
        return L"[PMC]";
    }

    inline std::wstring format_distance_suffix(const int distance_m) {
        wchar_t dist_buf[32];
        swprintf_s(dist_buf, L"[%dm]", distance_m);
        return dist_buf;
    }

    inline void finalize_player_label(player_label& result) {
        // AI profile nicknames and role labels can arrive in the game's
        // currently selected locale. Keep ESP/minimap labels readable even
        // when the live profile supplies Cyrillic text.
        //result.prefix_utf8 = to_english(result.prefix_wide);
        result.prefix_utf8 = wstring_to_utf8(result.prefix_wide);
        result.text_utf8 = result.prefix_utf8;
    }

    inline bool try_is_btr_by_weapon(Il2CppObject* player_obj);

    inline player_label build_player_label(const bool is_pmc, const std::wstring& nickname_wide,
        const int distance_m, const bool show_bot_names,
        Il2CppObject* profile_ptr, Il2CppObject* player_obj,
        const int side = -1) {
        player_label result{};
        const std::wstring dist_suffix = format_distance_suffix(distance_m);
        const int role = profile_ptr ? get_wild_spawn_role(profile_ptr) : -1;

        // A zombie PMC still carries a PMC dogtag, so the caller's is_pmc is
        // true for it. The role decides: an infected bot is a zombie before it
        // is a PMC, which is the same precedence classify_wild_spawn_role uses.
        // The same applies to every other pinned bot role (Rogue, Raider, Boss,
        // Guard, Cultist, Defector, Civilian, Black Division, BTR): a dogtag
        // must not turn a Rogue into a PMC label. Only a role that classifies
        // as scav (or pmc) may be promoted by the dogtag.
        const npc_kind classified_for_label = classify_wild_spawn_role(role);
        const bool pmc_label = is_pmc && !is_infected_role(role)
            && (classified_for_label == npc_kind::scav
                || classified_for_label == npc_kind::pmc);

        // The distance, split out for the ESP's three-line label block.
        result.dist_utf8 = wstring_to_utf8(dist_suffix);

        if (pmc_label)
            result.kind = npc_kind::pmc;
        else if (role == wild_spawn_shooter_btr || try_is_btr_by_weapon(player_obj))
            result.kind = npc_kind::btr;
        else
            result.kind = classify_wild_spawn_role(role);

        if (show_bot_names)
        {
            result.prefix_wide = (pmc_label ? pmc_tag_wide(side) : role_tag_wide(role)) + L" " + dist_suffix;
            result.role_utf8 = wstring_to_utf8(pmc_label ? pmc_tag_wide(side) : role_tag_wide(role));
            // The nickname, split out for the same reason. It is shown HERE for
            // an AI only because the bot-names toggle is on -- filling it
            // unconditionally would put the nickname on the label of a bot whose
            // names the user turned off.
            result.nickname_utf8 = to_display_utf8(nickname_wide);
            result.show_name_line = true;
            //result.name_utf8 = to_english(nickname_wide);
            result.name_utf8 = to_display_utf8(nickname_wide);
            finalize_player_label(result);
            return result;
        }

        if (pmc_label)
        {
            result.role_utf8 = wstring_to_utf8(pmc_tag_wide(side));
            // A PMC's nickname is in the label even when bot names are off, so
            // it is carried here too -- `name_utf8` is empty in this branch and
            // cannot carry it.
            result.nickname_utf8 = to_display_utf8(nickname_wide);
            result.text_utf8 = wstring_to_utf8(pmc_tag_wide(side)) + " "
                + to_display_utf8(nickname_wide) + " " + wstring_to_utf8(dist_suffix);
            //result.text_utf8 = to_english(pmc_tag_wide(side) + L" "
            //    + nickname_wide + L" " + dist_suffix);
            return result;
        }

        result.role_utf8 = wstring_to_utf8(role_tag_wide(role));
        result.text_utf8 = wstring_to_utf8(get_localized_role_label_wide(role))
            + " " + wstring_to_utf8(dist_suffix);
        //result.text_utf8 = to_english(get_localized_role_label_wide(role)
        //    + L" " + dist_suffix);
        return result;
    }

    // THE single reader for a managed `get_position`.
    //
    // This logic existed FIVE times and had drifted:
    //
    //   eft_api::try_get_head_position       no finiteness check
    //   esp_bones::get_bifacial_pos          no finiteness check
    //   aimbot::get_bifacial_pos             finiteness check on all three axes
    //   skeleton_vis::get_bifacial_position  no finiteness check, plus the cheap-door gate
    //                                         and the TA_ZONE_SITE instrumentation
    //   PlayerModule::try_get_movement_position  no finiteness check (bifacial branch only;
    //                                         its get_TransformPosition branch is a DIFFERENT
    //                                         method on a different object and stays put)
    //
    // FOUR of the five disagreed with the other one on whether a non-finite position is a
    // success. It is not: a NaN bone coordinate reaches world_to_screen and puts a box at an
    // invented screen position, which is the same class of wrong-answer-the-player-sees as
    // dereferencing something stale. So the check is part of the contract now, and the one
    // caller that already had it is unchanged in behaviour.
    //
    // NO caching of the resolved method pointer at THIS call site, and the reason is
    // redundancy rather than lifetime -- which is the correction to an earlier version of
    // this comment, which claimed the cached key might be recycled. It cannot:
    //
    //   * `Il2CppClass` is allocated when an assembly's metadata loads into the domain and
    //     is never collected for the life of the process, so a class-keyed static would
    //     actually be SAFE. See the same claim for methodPointer at unity.h:934 and for
    //     the FieldInfo offsets at il2utils.h:209.
    //   * `il2utils::resolve_method` already memoises on (class, arity, name) and hands back
    //     that same stable pointer. A second cache here would store a value that is already
    //     cached, to no end.
    //
    // The lifetime hazard is real but belongs to the OTHER object at this call site: the
    // `Il2CppObject*` argument. Objects are GC-allocated and recycled, so a cache keyed on
    // the bone transform would be the genuinely unsound one. Nothing here keys on it, and the
    // next person to add such a cache should read this paragraph first.
    //
    // `out` is written ONLY on success, so a caller that ignores the return value cannot
    // read a half-assigned vector.
    inline bool try_get_managed_position(Il2CppObject* obj, unity::vector3& out) {
        if (!obj || !obj->klass) return false;

        const MethodInfo* method = il2utils::resolve_method(obj->klass, "get_position", 0);
        if (!method || !method->methodPointer) return false;

        unity::vector3 result{};
        il2utils::bind_method<unity::vector3* (*)(unity::vector3*, Il2CppObject*, const MethodInfo*)>(method)(&result, obj, method);
        if (!std::isfinite(result.x) || !std::isfinite(result.y) || !std::isfinite(result.z))
            return false;

        out = result;
        return true;
    }

    inline bool try_get_head_position(Il2CppObject* player_obj, unity::vector3& out) {
        Il2CppObject* body = try_get_field_object(player_obj, "_playerBody");
        if (!body) return false;

        Il2CppObject* bones = try_get_field_object(body, "PlayerBones");
        if (!bones) return false;

        Il2CppObject* head = try_get_field_object(bones, "Head");
        if (!head || !head->klass) return false;

        // The Head is an EFT.BifacialTransform, and its get_position has a third exit
        // that returns a position CACHED IN THE TRANSFORM OBJECT (at +0xAC/+0xB4) when
        // both the native `Original` transform and the `_positionImitator` delegate are
        // absent -- see skeleton_vis::get_bifacial_position for the ISIL that pins it.
        // Reading through that exit is exactly "the position was read once and cached":
        // the label anchors to whatever the game last wrote there, not to where the NPC
        // is now. Reject it so the caller falls back to the body position, which is read
        // fresh every frame via transform_get_pos.
        //
        // resolve_field_trusted, not cached_field: `head` is a live object freshly read
        // above, and the trusted variant observes `initialized` (never forces Class::Init,
        // so it cannot drive the 0x5D9121 freed-parent fault) while skipping the memo
        // table. If the class is not observed as initialized, both fields resolve null and
        // the guard below treats the transform as unreadable, so the caller falls back to
        // the body position rather than consuming the cached +0xAC/+0xB4 position.
        const FieldInfo* orig_field = il2utils::resolve_field_trusted(head->klass, "Original");
        const FieldInfo* imit_field = il2utils::resolve_field_trusted(head->klass, "_positionImitator");
        if (orig_field && imit_field) {
            const bool has_native = *reinterpret_cast<void**>(
                reinterpret_cast<UINT64>(head) + orig_field->offset) != nullptr;
            const bool has_imitator = *reinterpret_cast<void**>(
                reinterpret_cast<UINT64>(head) + imit_field->offset) != nullptr;
            if (!has_native && !has_imitator)
                return false;   // cached-position branch: nothing to gain from asking
        }

        return try_get_managed_position(head, out);
    }

    inline bool try_detect_is_pmc(Il2CppObject* player_obj) {
        if (!player_obj || !player_obj->klass) return false;

        Il2CppObject* inventory_controller = try_get_field_object(player_obj, "_inventoryController");
        if (!inventory_controller || !inventory_controller->klass) return false;

        Il2CppObjectInstance ic(inventory_controller);
        const auto get_inventory = ic.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_Inventory", 0);
        if (!get_inventory) return false;

        Il2CppObject* inventory = get_inventory(inventory_controller);
        if (!inventory || !inventory->klass) return false;

        Il2CppObject* equipment = try_get_field_object(inventory, "Equipment");
        if (!equipment || !equipment->klass) return false;

        Il2CppObjectInstance eq(equipment);
        const auto get_slot = eq.get_method<Il2CppObject* (*)(Il2CppObject*, int)>("GetSlot", 1);
        if (!get_slot) return false;

        Il2CppObject* slot = get_slot(equipment, 13);
        if (!slot || !slot->klass) return false;

        Il2CppObjectInstance slot_inst(slot);
        const auto get_item = slot_inst.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_ContainedItem", 0);
        if (!get_item) return false;

        return get_item(slot) != nullptr;
    }

    // Same kind used by ESP labels — preferred for world TP filters.
    inline npc_kind classify_player_kind(Il2CppObject* player_obj) {
        if (!player_obj) return npc_kind::scav;

        Il2CppObject* profile = try_get_field_object(player_obj, "Profile");
        if (!profile)
        {
            Il2CppObjectInstance inst(player_obj);
            if (const auto get_profile = inst.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_Profile", 0, false))
                profile = get_profile(player_obj);
        }

        const int role = profile ? get_wild_spawn_role(profile) : -1;
        if (role == wild_spawn_shooter_btr || try_is_btr_by_weapon(player_obj))
            return npc_kind::btr;

        // Before the dogtag test, not after it: a zombie PMC carries a PMC
        // dogtag, and testing that first is what made infectedPmc(61) answer as
        // a real player -- so it teleported under the PMC filter and drew in
        // the PMC colour, unlike the other four zombies.
        if (is_infected_role(role))
            return npc_kind::infected;

        // A pinned wild-spawn role (Rogue, Raider, Boss, Guard, Cultist,
        // Defector, Civilian, Black Division, BTR) is a bot of a specific kind
        // and must not be re-labelled as a PMC just because it happens to
        // carry a dogtag (slot 13). try_detect_is_pmc exists for players
        // whose profile role does not already identify them; it must not
        // override a role that already did. Rogue (exUsec) carries a dogtag in
        // practice, which is what made "TP Rogue" filter out every Rogue.
        const npc_kind classified = classify_wild_spawn_role(role);
        if (classified != npc_kind::scav && classified != npc_kind::pmc)
            return classified;
        if (classified == npc_kind::pmc)
            return npc_kind::pmc;

        if (try_detect_is_pmc(player_obj))
            return npc_kind::pmc;

        return classified;
    }

    inline Il2CppObject* try_get_health_controller(Il2CppObject* player_obj) {
        if (!player_obj || !player_obj->klass) return nullptr;

        // REVERTED 2026-10-06. This function was never a call-through-null site.
        // 6b35fe8b claimed it as one and rewrote it anyway; `git show 6b35fe8b^` shows the
        // original already resolved into a local and tested it (`if (get_active)` /
        // `if (!get_health) return nullptr`). Nothing here could call through null, so the
        // commit's premise did not hold for this function.
        //
        // What 6b35fe8b added instead was a single-slot per-object memo, justified by a
        // caller -- `scene_objects_live` in EspModule::draw_overlay -- that was subsequently
        // REFUTED AND CUT (0d065f29). So the justification is gone and the memo stayed. It
        // is also the exact hazard the localization caches document elsewhere in this file:
        // it memoises FAILURES as well as successes, so a transient miss (player mid-teardown)
        // is cached permanently for that pointer. Worse, the slot is never cleared on a raid
        // boundary, so a recycled player address can be served the previous player's
        // controller -- a stale pointer handed to managed code.
        //
        // Restored to the original guarded form. `cached_method` is KEPT, because that part
        // is sound on its own terms: il2utils::get_method has no cache and walks the method
        // table per call, and it was already the established idiom in unity.h before
        // 6c8435ff. The class keying matters because the ESP alternates player subclasses.
        Il2CppObjectInstance player(player_obj);
        const auto get_active = unity::cached_method<Il2CppObject* (*)(Il2CppObject*)>(
            player_obj->klass, "get_ActiveHealthController", 0);
        if (get_active)
        {
            Il2CppObject* active = get_active(player_obj);
            if (active) return active;
        }

        const auto get_health = unity::cached_method<Il2CppObject* (*)(Il2CppObject*)>(
            player_obj->klass, "get_HealthController", 0);
        if (!get_health) return nullptr;
        return get_health(player_obj);
    }

    inline bool is_valid_health_pair(const float current, const float maximum) {
        return maximum > 0.01f
            && maximum < 10000.f
            && current >= 0.f
            && current <= maximum * 1.05f;
    }

    inline bool is_valid_health_value(const value_struct& value) {
        return is_valid_health_pair(value.current, value.maximum);
    }

    inline bool try_read_health_from_health_value(Il2CppObject* health_value_obj, health_value& out) {
        if (!health_value_obj || !health_value_obj->klass) return false;

        Il2CppObjectInstance health_value_instance(health_value_obj);
        const auto get_current = health_value_instance.get_method<float (*)(Il2CppObject*)>("get_Current", 0);
        const auto get_maximum = health_value_instance.get_method<float (*)(Il2CppObject*)>("get_Maximum", 0);
        if (get_current && get_maximum)
        {
            const float current = get_current(health_value_obj);
            const float maximum = get_maximum(health_value_obj);
            if (is_valid_health_pair(current, maximum))
            {
                out.current = current;
                out.maximum = maximum;
                return true;
            }
        }

        const FieldInfo* value_field = il2utils::resolve_field(health_value_obj->klass, "Value");
        if (!value_field) return false;

        const auto* value = reinterpret_cast<const value_struct*>(
            reinterpret_cast<UINT64>(health_value_obj) + value_field->offset);
        if (!is_valid_health_value(*value)) return false;

        out.current = value->current;
        out.maximum = value->maximum;
        return true;
    }

    inline bool try_read_health_from_part_state(Il2CppObject* part_state, health_value& out) {
        if (!part_state || !part_state->klass) return false;
        return try_read_health_from_health_value(try_get_field_object(part_state, "Health"), out);
    }

    // Dictionary<EBodyPart, BodyPartState> entry — int key + object value needs 4-byte pad on x64
    struct body_state_dict_entry
    {
        int hash_code;
        int next;
        int key;
        int padding;
        Il2CppObject* part_state;
    };

    inline bool try_is_part_destroyed(Il2CppObject* part_state) {
        if (!part_state || !part_state->klass) return false;
        const FieldInfo* field = il2utils::resolve_field(part_state->klass, "IsDestroyed");
        if (!field) return false;
        bool out = false;
        return il2utils::try_read_field<bool>(part_state, field, out) ? out : false;
    }

    inline bool try_read_part_state_health(Il2CppObject* part_state, health_value& out, bool& destroyed) {
        destroyed = try_is_part_destroyed(part_state);
        if (!try_read_health_from_part_state(part_state, out))
        {
            if (destroyed)
            {
                out = {};
                return true;
            }
            return false;
        }

        if (out.current <= 0.01f) destroyed = true;
        return true;
    }

    inline bool try_collect_limbs_from_entries(const body_state_dict_entry* entries, const int entry_count,
        health_value* parts, bool* destroyed, const int part_count) {
        if (!entries || !parts || !destroyed || part_count <= 0) return false;

        bool any = false;
        for (int i = 0; i < entry_count; ++i)
        {
            const auto& entry = entries[i];
            if (entry.hash_code < 0) continue;

            const int part = entry.key;
            if (part < 0 || part >= part_count) continue;

            if (try_read_part_state_health(entry.part_state, parts[part], destroyed[part]))
                any = true;
        }
        return any;
    }

    inline bool try_collect_limbs_from_compact(unity::dict<int, Il2CppObject*>* body_state,
        health_value* parts, bool* destroyed, const int part_count) {
        if (!body_state || !body_state->m_p_entries || body_state->m_p_entries->max_length == 0)
            return false;

        const int entry_count = static_cast<int>(body_state->m_p_entries->max_length);
        if (entry_count <= 0 || entry_count > 64) return false;

        const auto* entries = body_state->get_entry();
        if (!entries) return false;

        bool any = false;
        for (int i = 0; i < entry_count; ++i)
        {
            const auto& entry = entries[i];
            if (entry.m_i_hash_code < 0) continue;

            const int part = entry.m_t_key;
            if (part < 0 || part >= part_count) continue;

            if (try_read_part_state_health(entry.m_t_value, parts[part], destroyed[part]))
                any = true;
        }
        return any;
    }

    inline bool try_get_limb_health(Il2CppObject* player_obj, health_value* parts, bool* destroyed,
        const int part_count = 7) {
        if (!player_obj || !parts || !destroyed || part_count <= 0) return false;

        for (int i = 0; i < part_count; ++i)
        {
            parts[i] = {};
            destroyed[i] = false;
        }

        Il2CppObject* health_controller = try_get_health_controller(player_obj);
        if (!health_controller) return false;

        Il2CppObject* body_state_obj = nullptr;
        for (const char* field_name : {"_bodyState", "BodyState", "<BodyState>k__BackingField"})
        {
            body_state_obj = try_get_field_object(health_controller, field_name);
            if (body_state_obj) break;
        }

        if (!body_state_obj || !body_state_obj->klass) return false;

        auto* body_state = reinterpret_cast<unity::dict<int, Il2CppObject*>*>(body_state_obj);
        if (!body_state->m_p_entries || body_state->m_p_entries->max_length == 0) return false;

        const int entry_count = static_cast<int>(body_state->m_p_entries->max_length);
        if (entry_count <= 0 || entry_count > 64) return false;

        const auto* entries = il2cpp_array_elements<const body_state_dict_entry>(body_state->m_p_entries, body_state->m_p_entries->max_length);
        if (entries && try_collect_limbs_from_entries(entries, entry_count, parts, destroyed, part_count))
            return true;

        return try_collect_limbs_from_compact(body_state, parts, destroyed, part_count);
    }

    inline bool try_sum_body_state_entries(unity::dict<int, Il2CppObject*>* body_state, health_value& out) {
        if (!body_state || !body_state->m_p_entries || body_state->m_p_entries->max_length == 0)
            return false;

        const int entry_count = static_cast<int>(body_state->m_p_entries->max_length);
        if (entry_count <= 0 || entry_count > 64) return false;
        if (body_state->m_i_count < 0 || body_state->m_i_count > entry_count) return false;

        const auto* entries = il2cpp_array_elements<const body_state_dict_entry>(body_state->m_p_entries, body_state->m_p_entries->max_length);
        if (!entries) return false;

        float total_current = 0.f;
        float total_maximum = 0.f;

        for (int i = 0; i < entry_count; ++i)
        {
            const auto& entry = entries[i];
            if (entry.hash_code < 0) continue;

            const int part = entry.key;
            Il2CppObject* part_state = entry.part_state;
            if (!part_state) continue;

            health_value part_health{};
            if (!try_read_health_from_part_state(part_state, part_health)) continue;

            if (part == 7)
            {
                out = part_health;
                return true;
            }

            if (part >= 0 && part <= 6)
            {
                total_current += part_health.current;
                total_maximum += part_health.maximum;
            }
        }

        if (!is_valid_health_pair(total_current, total_maximum)) return false;
        out.current = total_current;
        out.maximum = total_maximum;
        return true;
    }

    inline bool try_sum_body_state_entries_compact(unity::dict<int, Il2CppObject*>* body_state, health_value& out) {
        if (!body_state || !body_state->m_p_entries || body_state->m_p_entries->max_length == 0)
            return false;

        const int entry_count = static_cast<int>(body_state->m_p_entries->max_length);
        if (entry_count <= 0 || entry_count > 64) return false;

        const auto* entries = body_state->get_entry();
        if (!entries) return false;

        float total_current = 0.f;
        float total_maximum = 0.f;

        for (int i = 0; i < entry_count; ++i)
        {
            const auto& entry = entries[i];
            if (entry.m_i_hash_code < 0) continue;

            health_value part_health{};
            if (!try_read_health_from_part_state(entry.m_t_value, part_health)) continue;

            if (entry.m_t_key == 7)
            {
                out = part_health;
                return true;
            }

            if (entry.m_t_key >= 0 && entry.m_t_key <= 6)
            {
                total_current += part_health.current;
                total_maximum += part_health.maximum;
            }
        }

        if (!is_valid_health_pair(total_current, total_maximum)) return false;
        out.current = total_current;
        out.maximum = total_maximum;
        return true;
    }

    inline bool try_invoke_get_body_part_health(Il2CppObject* health_controller, const int body_part, health_value& out) {
        if (!health_controller || !health_controller->klass) return false;

        const MethodInfo* method = il2utils::resolve_method(health_controller->klass, "GetBodyPartHealth", 2);
        if (!method || !method->methodPointer) return false;

        // EFT.HealthSystem.ValueStruct is 20 bytes, returned through IL2CPP's
        // hidden sret buffer: RCX = buffer, RDX = this, R8 = bodyPart,
        // R9 = rounded, and the trailing MethodInfo* on the stack.
        value_struct buffer{};
        using sig = value_struct* (*)(value_struct*, Il2CppObject*, int, bool, const MethodInfo*);
        reinterpret_cast<sig>(method->methodPointer)(&buffer, health_controller, body_part, false, method);

        if (!is_valid_health_value(buffer)) return false;
        out.current = buffer.current;
        out.maximum = buffer.maximum;
        return true;
    }

    inline bool try_read_health_from_body_state(Il2CppObject* health_controller, health_value& out) {
        if (!health_controller || !health_controller->klass) return false;

        Il2CppObject* body_state_obj = nullptr;
        for (const char* field_name : {"_bodyState", "BodyState", "<BodyState>k__BackingField"})
        {
            body_state_obj = try_get_field_object(health_controller, field_name);
            if (body_state_obj) break;
        }

        if (body_state_obj && body_state_obj->klass)
        {
            auto* body_state = reinterpret_cast<unity::dict<int, Il2CppObject*>*>(body_state_obj);
            if (try_sum_body_state_entries(body_state, out)) return true;
            if (try_sum_body_state_entries_compact(body_state, out)) return true;
        }

        constexpr int body_part_common = 7;
        return try_invoke_get_body_part_health(health_controller, body_part_common, out);
    }

    inline bool try_get_player_health(Il2CppObject* player_obj, health_value& out, bool& is_alive) {
        if (!player_obj || !player_obj->klass) return false;

        Il2CppObject* health_controller = try_get_health_controller(player_obj);
        if (!health_controller || !health_controller->klass) return false;

        Il2CppObjectInstance hc(health_controller);
        const auto get_is_alive = hc.get_method<bool (*)(Il2CppObject*)>("get_IsAlive", 0);
        if (get_is_alive)
            is_alive = get_is_alive(health_controller);

        if (!is_alive) return false;
        return try_read_health_from_body_state(health_controller, out);
    }

    // TRUE ONLY ON A POSITIVE "dead" READ -- the name is the contract. The ESP
    // player scan iterates GameWorld.AllAlivePlayersList, and that list LIES for
    // exactly one body: a bot killed while manning a stationary weapon (the
    // machine-gun Scav) stays in the list, so the scan must re-verify the body's
    // own HealthController.IsAlive instead of trusting the list. Measured in
    // game 2026-11: kill the machine-gun Scav and its box, name and prompt stay
    // on screen until the list eventually drops it.
    //
    // FAILS OPEN, deliberately: every unresolvable step (no controller, no
    // getter) returns false -- "not PROVABLY dead". The list is right in every
    // other case, and an ESP that hides all players after a rename or a
    // mid-teardown read is a worse failure than one stale corpse.
    inline bool is_player_provably_dead(Il2CppObject* player_obj) {
        if (!player_obj || !player_obj->klass) return false;

        Il2CppObject* health_controller = try_get_health_controller(player_obj);
        if (!health_controller || !health_controller->klass) return false;

        Il2CppObjectInstance hc(health_controller);
        const auto get_is_alive = hc.get_method<bool (*)(Il2CppObject*)>("get_IsAlive", 0);
        if (!get_is_alive) return false;
        return !get_is_alive(health_controller);
    }

    inline ULONGLONG esp_scaled_interval_ms(const ULONGLONG base_ms, float rate) {
        // Scans invoke IL2CPP and can become the dominant frame cost. The clamp
        // matches the update-rate sliders' [0.05, 4.0] range so the whole slider
        // is honoured, while the 100 ms floor below still prevents sub-frame scan
        // loops and the 600000 ms cap bounds the slowest setting.
        if (rate < 0.05f) rate = 0.05f;
        if (rate > 4.f) rate = 4.f;
        const double scaled = static_cast<double>(base_ms) / static_cast<double>(rate);
        if (scaled < 100.0) return 100;
        if (scaled > 600000.0) return 600000;
        return static_cast<ULONGLONG>(scaled + 0.5);
    }

    // EFT scope PIP camera (weapon-sway follows this transform, not FPS Camera).
    inline std::string try_localize_game_key(const std::string& key);  // defined below

    // The EXACT game key, with no fallback chain around it. Defined below,
    // next to try_localize_game_key, and forward-declared here because the item
    // name resolvers further up this header use it.
    inline std::string try_localize_exact_game_key(const std::string& key);  // defined below

    // Everything the exfil LABEL needs, resolved in one pass over the point.
    //
    // Returned as a struct rather than three out-params because the caller was already making
    // two separate calls over the same object (display name + item requirement), and adding a
    // third for the scav-coop test would mean three walks of `Requirements` per exfil per frame.
    //
    // This replaced `try_get_exfil_item_requirement`, which the map selector called before it
    // grew the time gates: that one returned the item alone and could not say what KIND of
    // requirement it was, which is why a paid car extract and a key-gated one read the same.
    struct exfil_label_parts
    {
        std::string name;
        // The item the exit needs. For a SECRET point it is the resolved short
        // name of the SecretExitTransferItemRequirement's item template id (raw
        // id as fallback); for a regular point it is the localized name of a
        // TransferItemRequirement. Empty when the exit needs nothing.
        std::string item;
        // TransferItemRequirement.Count -- how many of `item` must be handed over. The
        // paid car extract is one of these: the payment IS the requirement (the game's own
        // tip is EXFIL_Transfer = "Transfer {0} ({1})"), so the amount is what explains why
        // an unpaid car reads "not available". 0 when the requirement carries no count.
        int         item_count = 0;
        // The item is TRANSFERRED at the point rather than merely carried. Decided by
        // ERequirementState::TransferItem (2), with the class name as a fallback for a
        // point whose Requirement field was never written.
        bool        item_transfer = false;
        bool        secret = false;
        bool        scav_coop = false;
        // AwaitsManualActivationRequirement: the exit opens from an interaction, not from
        // the player simply standing in it. The status byte usually says 6 as well, but
        // this lets the label name the reason without depending on that byte's phase.
        bool        manual_activation = false;

        // TIME GATE, added 2026-11-04. `TimerRequirement.Met()` is, from ISIL 0x1BA9350,
        //
        //     PastTimeSeconds(GameTimer) - (float)Settings.StartTime > 0
        //
        // i.e. this extract opens StartTime seconds into the raid and the game itself draws
        // `StartTime - PastTime` as the panel countdown. StartTime is an int chosen once at
        // LoadSettings from [MinTime, MaxTime] (ExitTriggerSettings +0x38, int), so it is
        // fixed for the raid and can be compared against the raid clock at draw time.
        //
        // Timer-gated and NOT yet open is the case the 2026-11-04 report called inconclusive:
        // the label said "Not available" for an exit that would open in four minutes.
        bool        timer_gated = false;
        // Settings.StartTime, in whole seconds from the raid's session clock. Only
        // meaningful when `timer_gated` or `train_gated`.
        int         opens_at_s = 0;
        // Resolved countdown for the timer gate: > 0 still to go, 0 passed, -1 unknown
        // (no StartTime or no raid clock). TimerRequirement.Met is `past > StartTime`.
        int         open_in_s = -1;
        bool        opens_after_raid = false;

        // TRAIN GATE, added 2026-11-04, for the Armored train. It carries a
        // TrainRequirement, NOT a TimerRequirement, so it had no countdown at all.
        //
        // TrainRequirement.Met (0x38B8700) is true only for TravelState 3 (Departing) or
        // 4 (OnRouteBack); the state itself is Locomotive.TravelState, a
        // BindableState<ETravelState> whose value is an int at object+0x10
        // (BaseBindable<Int32Enum>.get_Value is `mov eax,[rcx+0x10]; ret`).
        //
        // THE SCHEDULE, from TrainRequirement.Start's LocomotiveInit (0x2560290):
        //     remaining = Settings.StartTime - PastTimeSeconds(GameTimer)
        //     _depart   = DateTime.Now + remaining
        //     Locomotive.Init(_depart)
        // so route time 0 is raid time Settings.StartTime, and MovingPlatform's
        // get_CurrentRouteTime (0x14AE6D0) is max(0, Now - _depart). UpdateTravelState
        // (0x3346210) then picks the largest k with
        // `_travelStateTiming[k] <= CurrentRouteTime`, and GetArrivedTiming (0x30A40D0)
        // returns `_travelStateTiming[2]`. Hence state k begins at
        // `StartTime + _travelStateTiming[k]`, which is the ETA below.
        bool        train_gated = false;
        // Locomotive.ETravelState: 0 NotStarted, 1 OnRouteToDestination, 2 Arrived,
        // 3 Departing, 4 OnRouteBack, 5 Finished. -1 when unreadable.
        int         train_state = -1;
        // Seconds until the next state that matters: Arrived (2) while the train is on
        // its way, Departing (3) while it stands at the platform. > 0 still to go,
        // 0 reached, -1 unknown. `train_departs` says which of the two it is.
        int         train_in_s = -1;
        bool        train_departs = false;
        bool        train_after_raid = false;

        // "Class#kind" for every requirement on the point, comma-joined. The one-shot
        // per-raid log prints this so a "not available" exit can be diagnosed from a
        // log line instead of a guess about which requirement the game attached.
        std::string requirement_kinds;
    };

    // ---- EXFIL ELIGIBILITY: ask the game, do not infer it from a status byte ----
    //
    // The user reported (2026-10-05, session pid 18560) that exfils are labelled open when
    // they are not. Both call sites read the raw backing field:
    //
    //     EspModule.cpp:5979    exfiltration_point.get_field<int>("_status")
    //     TeleportModule.cpp:147  Il2CppObjectInstance(point).get_field<int>("_status")
    //
    // and both are wrong for two separate reasons.
    //
    // (a) THE FIELD IS A BYTE. ISIL, EFT/Interactive/ExfiltrationPoint.txt:92-96:
    //
    //         Method: EExfiltrationStatus get_Status()
    //           95: movzx eax,byte ptr [rcx+58h]      <-- ONE byte at +0x58
    //
    //     `get_field<int>` reads FOUR bytes at that offset, so it also reads three bytes of
    //     neighbouring instance data. Every EExfiltrationStatus value is < 9 so the low byte is
    //     right on little-endian, but the read still spans memory it does not own. The game's
    //     own getter is correct, self-documenting, and resolves once per class.
    //
    // (b) STATUS IS NOT ELIGIBILITY -- and this is what is on screen. ISIL:
    //
    //         ExfiltrationPoint.txt:3857 SetInitialStatus()
    //           3875: cmp dword ptr [rax+20h],1       <-- branches on a SUB-object's field
    //           3883: mov dl,4                        <-- writes 4
    //           3886: mov dl,2                        <-- or 2
    //         ExfiltrationPoint.txt:10417 HasMetRequirements(String profileId)
    //         ExfiltrationPoint.txt:8562  UnmetRequirements()
    //         ExfiltrationPoint.txt:2442  EligibleEntryPoints (Enumerable.Contains)
    //         ExfiltrationController.txt:3197  EligiblePoints(Profile)      <-- THE AUTHORITY
    //         ExfiltrationController.txt:4135  SecretEligiblePoints()
    //         ..._NestedType___c.txt:686/716  <EligibleForPmc> / <EligibleForScav>
    //
    //     So an exfil can carry status 2 "Available" and still be absent from EligiblePoints --
    //     because the player is Scav, or a requirement is unmet, or it is entry-point gated.
    //     Labelling from `_status` therefore says "Available" about an extract the player cannot
    //     use, which is the complaint exactly.
    //
    // THE FIX, AND THEN THE HALF OF IT THAT WAS WRONG. The 2026-10-05 fix made
    // `EligiblePoints()` membership the label. That was right about status and
    // wrong about the other direction, and it is why the report came back:
    // membership is NOT availability either -- see exfil_eligibility_of for the
    // reconstruction. `EligiblePoints` filters on `Settings.Chance > 0`,
    // `Settings.Name`, and `EligibleEntryPoints.Contains(entryPoint)`; it never
    // reads `_status` or `Requirements`. So a point absent from the list is
    // correctly not yours, but a point PRESENT in the list may still be closed.
    // The verdict is now the conjunction of both -- see exfil_eligibility_of.
    //
    // COST: EligiblePoints() BUILDS A FILTERED ARRAY, so it is not called per exfil and not
    // called per frame. One call per refresh, then a pointer comparison per exfil against a
    // vector that is a handful of entries long. `get_Status()` is a plain virtual read and IS
    // called per exfil.
    //
    // FAILS OPEN, and the direction matters: if the snapshot cannot be taken, eligibility stays
    // UNKNOWN and the caller keeps the status label it already had. A stale "Open" is bad;
    // showing nothing would be worse; and treating a failed snapshot as authoritative is how
    // this bug shipped in the first place.

    enum class exfil_eligibility : int { unknown = 0, eligible, not_eligible };

    // ---- THE EXFIL STATUS ENUM -----------------------------------------------
    //
    // exfil_status (EExfiltrationStatus) lives in module/game_enums.h with its
    // dump.cs provenance. It is a BYTE enum (get_Status reads ONE byte at +0x58,
    // `movzx eax,byte ptr [rcx+58h]; ret`), so the values are 1..7 and unsigned;
    // 2 is UncompleteRequirements, NOT "Available". See exfil_status_is_open and
    // exfil_eligibility_of below for how each value is used.

    // Is this status THIS PLAYER may leave by, right now?
    //
    // Only `RegularMode` (4). This is deliberately the narrowest answer available:
    //
    //   - NotPresent (1)          -> obviously not usable.
    //   - UncompleteRequirements (2) -> the trigger exists but Requirements are not
    //     satisfied. This is the value that produced the 2026-10-05 bug report:
    //     "exfils are labelled open when they are not".
    //   - Countdown (3)           -> the countdown is *running*, which means the
    //     extraction has not happened yet. Whether it will complete depends on
    //     other players; calling it Open is a guess.
    //   - Pending (5)             -> a player already went through. Not "open".
    //   - AwaitsManualActivation (6) -> by definition not open yet.
    //   - Hidden (7)              -> hidden.
    //
    // A value we do not recognise (a new game build, or 0 = never initialised)
    // returns false, so an unrecognised status is never rendered "Open". That is
    // the fail-CLOSED direction, and it is safe here: `exfil_eligibility_of`
    // returns `unknown` rather than `not_eligible` for these, so the caller keeps
    // its fallback label instead of being told a confident lie.
    inline bool exfil_status_is_open(int status) {
        return status == static_cast<int>(exfil_status::regular_mode);
    }

    struct exfil_eligibility_snapshot {
        // Keyed on the MAIN PLAYER as well as the controller, deliberately. Keying on the
        // controller alone is a trap: a new raid frees the old controller and can allocate
        // the new one at the same address, so a pointer-only key reads as valid for the whole
        // next raid while describing the previous one. The player object is what actually
        // changes per raid and is already resolved at the call site.
        Il2CppObject* player = nullptr;
        Il2CppObject* controller = nullptr;

        bool          valid = false;
        // WHICH lists were actually obtained. Without these, "not in the list" and "the list
        // was never taken" are indistinguishable, and reporting every extract `not_eligible`
        // would be fail-CLOSED -- every extract labelled "Blocked" -- which is a far worse
        // regression than the wrong-status bug this replaces.
        bool          have_regular = false;
        bool          have_secret = false;
        // The local player's spawn entry point, lowercased to match the game's own
        // EligiblePoints comparison. Empty means "not resolved yet"; the eligibility
        // verdict treats that as "cannot verify", never as "no restriction".
        std::string   entry_point_lower;
        std::vector<Il2CppObject*> eligible;
        std::vector<Il2CppObject*> secret_eligible;

        void clear() {
            controller = nullptr; player = nullptr;
            valid = false;
            have_regular = false; have_secret = false;
            entry_point_lower.clear();
            eligible.clear(); secret_eligible.clear();
        }

        // "Do we have the answer?" -- have_regular specifically, because it is the one that needs
        // a Profile and therefore the one that can still be missing EARLY in a raid.
        // have_secret alone must not be enough: SecretEligiblePoints() takes no Profile, so it
        // succeeds before a Profile exists, and stopping there would leave every regular extract
        // reading `unknown` for the whole raid.
    };

    // The player's Profile, the argument `EligiblePoints` requires. Same two-step the rest of
    // this file already uses (see the get_Profile fallback near line 649): the field first,
    // the property second.
    inline Il2CppObject* try_get_player_profile(Il2CppObject* player_obj) {
        if (!player_obj || !player_obj->klass) return nullptr;
        if (Il2CppObject* profile = try_get_field_object(player_obj, "Profile"))
            if (profile->klass) return profile;

        Il2CppObjectInstance inst(player_obj);
        const auto get_profile = inst.get_method<Il2CppObject* (*)(Il2CppObject*)>(
            "get_Profile", 0, false, false);
        if (get_profile)
        {
            Il2CppObject* profile = get_profile(player_obj);
            if (profile && profile->klass) return profile;
        }
        return nullptr;
    }

    // The local player's spawn entry point, lowercased to match the game's own EligiblePoints
    // comparison: ExfiltrationController.txt EligiblePoints(Profile) lowercases
    // Profile.Info.EntryPoint before the EligibleEntryPoints.Contains check, and LoadSettings
    // lowercases the split EntryPoints (ExfiltrationPoint.txt:791), so an ordinal compare
    // against the already-lowercased EligibleEntryPoints entries is the same comparison the
    // game performs. Empty means "not resolvable yet".
    inline std::string try_get_player_entry_point_lower(Il2CppObject* profile) {
        if (!profile || !profile->klass) return {};
        Il2CppObject* info = Il2CppObjectInstance(profile).get_field<Il2CppObject*>("Info");
        if (!info || !info->klass) return {};
        Il2CppString* ep = Il2CppObjectInstance(info).get_field<Il2CppString*>("EntryPoint");
        if (!ep || !is_readable_address_cached(ep, sizeof(Il2CppString))) return {};
        const int len = ep->length;
        if (len <= 0 || len > 512) return {};
        if (!is_readable_address_cached(ep->chars, static_cast<size_t>(len) * sizeof(wchar_t)))
            return {};
        std::string out;
        out.reserve(static_cast<size_t>(len));
        for (int i = 0; i < len; ++i)
        {
            const wchar_t ch = ep->chars[i];
            if (ch > 0x7F) return {};   // non-ASCII entry point: bail, don't mis-compare
            out.push_back(static_cast<char>((ch >= L'A' && ch <= L'Z') ? (ch + 32) : ch));
        }
        return out;
    }

    // Copies a controller-owned eligible array into `out`. Returns false when the method could
    // not be resolved or produced no array, which the caller records so the verdict can fall
    // back to `unknown` instead of to a confident "Blocked".
    //
    // `arg_count` is passed through to `get_method` with `allow_any_argc = false`, and that is
    // load-bearing rather than stylistic. `il2utils::get_method` (il2utils.h:336-339) falls back
    // to "any arity" when the exact count misses, which hands back the first overload's pointer
    // regardless of its real signature. There is NO parameterless `EligiblePoints` -- ISIL has
    // `EligiblePoints(Profile)` at 3197 and `EligiblePoints(string)` at 3355 -- so asking for 0
    // args silently returned the 1-arg method, and calling it through a 1-parameter function
    // pointer left `rdx` holding garbage that the game then dereferences (`mov rbx,rdx` /
    // `mov rcx,[rbx+48h]`). That was a crash on the game thread, introduced by c6704e99.
    inline bool merge_eligible_array(Il2CppObject* controller, const char* method,
                                     int arg_count, Il2CppObject* arg,
                                     std::vector<Il2CppObject*>& out) {
        if (!controller || !controller->klass) return false;
        Il2CppObjectInstance inst(controller);
        Il2CppArray* arr = nullptr;
        if (arg)
        {
            const auto getter = inst.get_method<Il2CppArray* (*)(Il2CppObject*, Il2CppObject*)>(
                method, arg_count, false, /*allow_any_argc=*/false);
            if (!getter) return false;
            arr = getter(controller, arg);
        }
        else
        {
            const auto getter = inst.get_method<Il2CppArray* (*)(Il2CppObject*)>(
                method, arg_count, false, /*allow_any_argc=*/false);
            if (!getter) return false;
            arr = getter(controller);
        }
        if (!arr) return false;

        // Local liveness, not eft_api::is_il2cpp_object_likely_valid -- that is defined LATER
        // in this header, so using it here is a compile error (C3861) and reaching forward
        // would couple this block to an unrelated declaration's position. The narrower test is
        // the right one anyway: these are slots straight out of the game's own eligible array,
        // where the only failure mode is a null slot, so `p && p->klass` covers it.
        const auto p_elems = il2cpp_array_range<Il2CppObject*>(arr);
        for (il2cpp_array_size_t i = 0; i < p_elems.size(); ++i)
        {
            Il2CppObject* p = p_elems[i];
            if (p && p->klass) out.push_back(p);
        }
        // An array that resolved but is EMPTY is still a valid answer: it means nothing is
        // currently eligible, which is a real and common state early in a raid.
        return true;
    }

    inline exfil_eligibility_snapshot& exfil_eligibility_cache() {
        static exfil_eligibility_snapshot snap;
        return snap;
    }

    namespace detail {
        // Live ExfiltrationPoint pointers, noted per frame by the scan loops
        // (EspModule's exfil loop, TeleportModule's collect_exit_array) and
        // consumed once per frame by the staleness watchdog in
        // refresh_exfil_eligibility. Game thread only.
        inline std::unordered_set<uintptr_t>& live_exfil_points() {
            static std::unordered_set<uintptr_t> s;
            return s;
        }
    }

    // Called once per live exfil point per frame by the scan loops. See the
    // staleness watchdog in refresh_exfil_eligibility.
    inline void note_live_exfil_point(Il2CppObject* p) {
        if (p) detail::live_exfil_points().insert(reinterpret_cast<uintptr_t>(p));
    }

    // ---- STATUS-CHANGE SIGNAL (set by the set_Status hook, consumed by refresh) --------
    //
    // The game's ExfiltrationPoint.set_Status (ISIL ExfiltrationPoint.txt:162) is the single
    // choke point every status writer funnels through -- SetInitialStatus and SetStatusLogged
    // tail-call it, ExternalSetStatus calls it, and SecretExfiltrationPoint.set_Status
    // tail-calls the base body -- so hooking it fires once per point per change, not per
    // frame. It is NOT one of the one-instruction [CompilerGenerated] setters that
    // common_hooks.h warns are ICF-folded and inlined at call sites: set_Status has a
    // `cmp dil,1` arm that calls Disable and a `cmp dil,3` countdown arm.
    //
    // The hook records a flag; refresh_exfil_eligibility consumes it to re-take the eligible
    // lists exactly when a phase change happened. This replaces the blind +30 s/+300 s
    // triple-timer passes.
    namespace detail {
        inline std::atomic<bool>& exfil_status_changed() {
            static std::atomic<bool> flag{false};
            return flag;
        }
    }

    inline void note_exfil_status_changed() {
        detail::exfil_status_changed().store(true, std::memory_order_release);
    }

    inline bool consume_exfil_status_changed() {
        return detail::exfil_status_changed().exchange(false, std::memory_order_acq_rel);
    }

    // ---- EXFIL STATUS STORE ---------------------------------------------------
    //
    // The set_Status hook receives the point and the new status and used to
    // keep only the changed flag above; every reader then re-asked the game.
    // This store keeps the written byte per point (weak-link slots keyed by
    // address, epoch-bound like switch_state). Membership is NOT stored --
    // the controller arrays and eligibility re-takes stay on their clocks;
    // this replaces only the per-point status reads. Game-thread only: the
    // hook runs on game logic and every reader is a game-thread tick.
    namespace exfil_status_store {

        struct slot {
            uintptr_t key = 0;
            il2cpp::weak_link link;
            int32_t status = 0;
            bool known = false;
        };

        inline std::vector<slot>& slots() {
            static std::vector<slot> list;
            return list;
        }

        inline std::atomic<unsigned long long> bound_epoch{ 0 };
        inline std::atomic<unsigned long long> version_counter{ 0 };

        inline unsigned long long version() {
            return version_counter.load(std::memory_order_relaxed);
        }

        inline void drop_stale_epoch() {
            const unsigned long long epoch_now =
                game_state::world_epoch.load(std::memory_order_relaxed);
            if (epoch_now != bound_epoch.load(std::memory_order_relaxed)) {
                slots().clear();
                bound_epoch.store(epoch_now, std::memory_order_relaxed);
            }
        }

        inline void upsert(Il2CppObject* obj, const int32_t status, const bool edge) {
            if (!obj) return;
            drop_stale_epoch();
            const uintptr_t key = reinterpret_cast<uintptr_t>(obj);
            std::vector<slot>& list = slots();
            for (slot& s : list) {
                if (s.key != key) continue;
                if (s.link.get() != obj)  // recycled address: re-attach to the new object
                    s.link.acquire(obj);
                s.status = status;
                s.known = true;
                if (edge)
                    version_counter.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            slot fresh;
            fresh.key = key;
            fresh.link.acquire(obj);
            fresh.status = status;
            fresh.known = true;
            list.push_back(std::move(fresh));
            if (edge)
                version_counter.fetch_add(1, std::memory_order_relaxed);
        }

        // Hook edge: set_Status just wrote this status.
        inline void note_from_hook(Il2CppObject* obj, const int32_t status) {
            upsert(obj, status, true);
        }

        // Fallback seed: a getter/field read a consumer already paid for.
        inline void note_read(Il2CppObject* obj, const int32_t status) {
            upsert(obj, status, false);
        }

        inline bool try_cached(Il2CppObject* obj, int32_t& status) {
            if (!obj) return false;
            drop_stale_epoch();
            const uintptr_t key = reinterpret_cast<uintptr_t>(obj);
            for (slot& s : slots()) {
                if (s.key != key) continue;
                if (!s.known || s.link.get() != obj) return false;
                status = s.status;
                return true;
            }
            return false;
        }

    } // namespace exfil_status_store

    // ---- CAMERA-RESOLVE EDGE CONSUME (+2s one-shot re-take) ---------------------
    //
    // The exfil side of note_esp_fps_camera_resolved (eft_camera.h). That function arms
    // game_state::camera_resolved_epoch with the tick of the first successful FPS camera
    // resolve in the current world_epoch; this returns true exactly ONCE per raid, at least
    // 2000 ms after that tick, so refresh_exfil_eligibility re-takes the regular eligible
    // list at the moment the player is provably alive and in-raid (the camera resolved) and
    // the game has had time to populate the exfils. Until the 2 s elapses it returns false
    // and leaves the edge armed; on the due frame it consumes a SEPARATE one-shot latch
    // (exfil_camera_consumed_epoch) rather than clearing game_state::camera_resolved_epoch,
    // so the container-discovery and first-loot-scan consumers can still observe the same
    // edge. Mirror of consume_exfil_status_changed: consumed unconditionally once per
    // refresh, exactly like the set_Status flag.
    inline std::atomic<unsigned long long>& exfil_camera_consumed_epoch() {
        static std::atomic<unsigned long long> consumed{0};
        return consumed;
    }

    inline bool consume_exfil_camera_edge_due() {
        const unsigned long long epoch = game_state::world_epoch.load(std::memory_order_acquire);
        if (!game_state::camera_resolved_for(epoch))
            return false;   // not armed for this world (or already consumed / not yet resolved)
        const long long resolved_ms = game_state::camera_resolved_ms.load(std::memory_order_relaxed);
        const long long now = static_cast<long long>(GetTickCount64());
        if (now - resolved_ms < constants::exfil::camera_edge_delay_ms)
            return false;   // armed, but the +2s window has not elapsed yet
        // ONE-SHOT PER WORLD EPOCH, not per process. The latch records the epoch it
        // last consumed; `expected` is read from the latch itself so a transit (which
        // bumps world_epoch and re-arms camera_resolved_epoch) leaves the stored epoch
        // stale and the compare_exchange below claims it for the new epoch. The old
        // `unsigned long long expected = 0;` made this a once-per-PROCESS latch: the
        // first raid consumed it and left it at that raid's epoch, so every later
        // raid's compare_exchange(0 -> epoch) failed against the stale value and the
        // +2s exfil re-take never fired again after the first raid of the session.
        unsigned long long expected = exfil_camera_consumed_epoch().load(std::memory_order_acquire);
        if (expected == epoch)
            return false;   // already consumed for this world
        return exfil_camera_consumed_epoch().compare_exchange_strong(
            expected, epoch, std::memory_order_acq_rel);   // one-shot: consumed for this epoch
    }

    // WORLD-RESET for the camera-resolve edge. Clears the armed epoch and the consumed
    // latch so a new world re-arms from zero instead of relying solely on the epoch-keying
    // (which stays as the safety net). Registered on the world_reset registry so every world
    // boundary -- not just the ones a reader happens to poll -- drops the previous world's
    // edge. Idempotent and observe-only: storing 0 is a no-op when already unarmed.
    inline void reset_exfil_camera_edge() noexcept {
        game_state::camera_resolved_epoch.store(0, std::memory_order_release);
        game_state::camera_resolved_ms.store(0, std::memory_order_relaxed);
        exfil_camera_consumed_epoch().store(0, std::memory_order_release);
    }

    // One refresh of the game's own eligible sets, for the current raid and the current player.
    //
    // `main_player` is needed because `EligiblePoints` takes a Profile. Without one the regular
    // list is simply not taken and the verdict stays `unknown` -- see exfil_eligibility_of.

// ---- WHEN THE RAID STARTED, as the user defines it: the game's LocalRaidStarted call -------
//
// Set from hk_local_raid_started. That hook is the REQUEST side of the raid-start RPC, not its
// result -- its own comment says nothing about the destination is knowable there -- but all
// this needs is a clock reference for the once-per-raid log keys below. Anchoring on the
// game's own event rather than "the first frame we saw a controller" keeps those keys stable
// across the pre-controller phase.
inline std::atomic<long long>& exfil_raid_started_ms() {
    static std::atomic<long long> ms{0};
    return ms;
}

inline void note_local_raid_started() noexcept {
    const long long now = (long long)GetTickCount64();
    exfil_raid_started_ms().store(now, std::memory_order_relaxed);
    logger::info("exfil: raid start noted -- eligibility taken at the first resolvable frame "
                 "and again on each ExfiltrationPoint.set_Status change");
}

    inline bool refresh_exfil_eligibility(Il2CppObject* exfiltration_controller,
                                          Il2CppObject* main_player) {
        // Zone because the alternative was 11.6 s of unaccounted time: this is called once
        // per gameworld_update from EspModule.cpp and was inside no zone, so it was part of
        // the 89.6% remainder rather than a measurable line item.
        TA_ZONE_N("eft_api::refresh_exfil_eligibility");
        exfil_eligibility_snapshot& snap = exfil_eligibility_cache();

        // ONE TAKE PER RAID, EVENT-DRIVEN THEREAFTER. The eligible lists are fixed for a raid --
        // EligiblePoints filters on Settings.Chance / Settings.Name / EligibleEntryPoints, all set
        // once in LoadSettings -- so re-taking them on a blind clock (+30 s, +300 s) polled a
        // value that had not changed. What actually moves is each point's _status, and that is
        // re-read per scan (and by exfil_eligibility_of) anyway. A re-take is still owed when the
        // game finishes building the exits AFTER the first take, and that moment is exactly
        // set_Status: SetInitialStatus / SetStatusLogged run late in raid load and funnel through
        // ExfiltrationPoint.set_Status (the hook in install_exfil_status_hook), so a status change
        // is the precise "requirement evaluation has run" signal the blind +30 s/+300 s passes
        // were a proxy for. It fires once per point per change, not per frame.
        const bool same_raid = snap.valid
            && snap.controller == exfiltration_controller
            && snap.player == main_player;
        const bool status_changed = consume_exfil_status_changed();
        // Camera-resolve edge: force exactly one re-take at +2s after the first successful
        // FPS camera resolve (see consume_exfil_camera_edge_due). Kept as an OR-ed override
        // of the per-raid freeze, exactly like status_changed, so it forces the re-take
        // without removing the set_Status re-take or the have_regular fallback.
        const bool camera_edge_due = consume_exfil_camera_edge_due();

        // Freeze only when the REGULAR list was actually taken. `have_regular` needs a Profile,
        // and the Profile is not resolvable until the local player spawns. If the first take
        // landed before that (have_regular == false), freezing here would keep an empty regular
        // list for the whole raid and every regular exfil would read `unknown` forever. Requiring
        // have_regular makes the pre-spawn frames fall through and re-take on the next 1 Hz
        // refresh; once the Profile resolves, have_regular becomes true and the freeze applies.
        //
        // `entry_point_lower` is read in the SAME take as `have_regular`, and it can still be
        // empty there (the observe-only field resolve false-negatives on a live ProfileInfo, or
        // Profile.Info is not yet deserialised). exfil_entry_points_miss_player needs it non-empty
        // to rule a point spawn-gated, so an empty entry point must also fall through and re-read
        // on a later frame instead of freezing the empty string for the whole raid.
        if (same_raid && snap.have_regular && !snap.entry_point_lower.empty()
            && !status_changed && !camera_edge_due)
        {
            // STALENESS WATCHDOG. The per-raid freeze assumes ExfiltrationPoint objects live as
            // long as the raid. Event maps break that: laboratory_event's event rebuilds the
            // exits, after which every stored pointer is dead, membership fails for every live
            // point, and the confident not_eligible verdict makes "Active Extracts Only" hide
            // ALL exits (2026-11-04 report, the raid after the pass-counter fix made the lists
            // long-lived). The scan loops note every live exfil point per frame; if NONE of the
            // stored eligible pointers were among them, the lists describe objects the game no
            // longer has -- fall through and re-take. A Scav's faction-gated lists do NOT trip
            // this: the eligible Scav exits are live objects and are noted every frame. The set
            // is cleared by the validation that consumes it, so a continuously-replacing game
            // degrades to per-frame re-takes (the old behaviour) rather than thrashing harder.
            auto& live = detail::live_exfil_points();
            bool stale = false;
            if (!snap.eligible.empty() && !live.empty())
            {
                stale = true;
                for (Il2CppObject* p : snap.eligible)
                {
                    if (live.count(reinterpret_cast<uintptr_t>(p)))
                    {
                        stale = false;
                        break;
                    }
                }
            }
            if (!stale)
            {
                live.clear();
                return true;
            }
            live.clear();
            // stale: fall through to the take below.
        }

        const bool was_regular = snap.have_regular;
        snap.clear();
        snap.controller = exfiltration_controller;
        snap.player = main_player;

        // Same reasoning as merge_eligible_array: see the note there.
        if (!exfiltration_controller || !exfiltration_controller->klass) return false;

        // Regular exfils: `EligiblePoints(Profile)`, one argument, arity verified.
        if (Il2CppObject* profile = try_get_player_profile(main_player))
        {
            snap.have_regular = merge_eligible_array(
                exfiltration_controller, "EligiblePoints", 1, profile, snap.eligible);
            snap.entry_point_lower = try_get_player_entry_point_lower(profile);
        }

        // Secret exfils: `SecretEligiblePoints()` is genuinely 0-arg (ISIL 4135), so it needs
        // no Profile and keeps working when the Profile cannot be resolved.
        snap.have_secret = merge_eligible_array(
            exfiltration_controller, "SecretEligiblePoints", 0, nullptr, snap.secret_eligible);

        snap.valid = true;
        // One-shot proof that the freeze self-heals once the player spawns: the regular
        // list was empty before this take and is now populated. The once-per-raid
        // "exfil requirements:" line cannot show this, because it prints pre-spawn.
        if (snap.have_regular && !was_regular)
            logger::info(std::format("exfil: have_regular became true (player=0x{:x})",
                reinterpret_cast<uintptr_t>(main_player)));
        return true;
    }

    // The status BYTE, read the way the game reads it.
    //
    // Kept separate from eligibility on purpose: status answers "what phase is this extract in",
    // eligibility answers "may this player leave by it right now". They are different questions
    // and the bug was conflating them. `get_Status()` IS parameterless (ISIL: `movzx eax,byte
    // ptr [rcx+58h]; ret`), so `allow_any_argc=false` is safe here and keeps a future overload
    // from handing back a pointer with a different signature.
    //
    // DEFINED BEFORE exfil_eligibility_of because that function now calls it. It was originally
    // written after, when only the ESP's fallback switch used it.
    inline int get_exfil_status(Il2CppObject* exfil_point) {
        if (!exfil_point || !exfil_point->klass) return 0;
        // Store first: the set_Status hook maintains the written byte. A miss
        // (hook not landed yet, point never written since spawn) falls through
        // to the authoritative read below and seeds the slot.
        int32_t cached = 0;
        if (exfil_status_store::try_cached(exfil_point, cached))
            return cached;
        Il2CppObjectInstance inst(exfil_point);
        const auto getter = inst.get_method<int (*)(Il2CppObject*)>(
            "get_Status", 0, false, /*allow_any_argc=*/false);
        if (getter) {
            const int status = getter(exfil_point);
            exfil_status_store::note_read(exfil_point, status);
            return status;
        }
        // Fallback: the backing field, as a BYTE (ISIL: movzx eax,byte ptr [rcx+58h]).
        const FieldInfo* f = il2utils::resolve_field(exfil_point->klass, "_status");
        if (f) {
            uint8_t status = 0;
            if (il2utils::try_read_field<uint8_t>(exfil_point, f, status)) {
                exfil_status_store::note_read(exfil_point, status);
                return status;
            }
        }
        return 0;
    }

    // Pointer identity, not name: two SecretExfiltrationPoint instances can share a name, and
    // the eligible arrays hold the same instances the caller is holding.
    //
    // WHAT THIS ACTUALLY ANSWERS. It is a conjunction, and both halves are needed:
    //
    //   1. MEMBERSHIP  -- `EligiblePoints(Profile)` / `SecretEligiblePoints()`.
    //   2. LIVE STATUS -- `get_Status()`.
    //
    // (1) alone is NOT availability, and this is the defect the 2026-10-05 fix
    // left behind. Reconstructed from the game build's own lambdas (ISIL
    // `ExfiltrationController_NestedType___c.txt:550` and `:598`, cross-checked
    // against `GameDump/120047965/dump.cs` ExitTriggerSettings):
    //
    //     <EligiblePoints>b__33_1  x.Settings.Chance > 0f
    //     <EligiblePoints>b__33_2  x.Settings.Name is not null/empty
    //     <EligiblePoints>b__0    x.EligibleEntryPoints.Contains(entryPointName)
    //
    // `Chance` and `Name` are backend *spawn configuration* (the same fields
    // `RollChance` reads), and `EligibleEntryPoints` is
    // `Settings.EntryPoints.Split(',')` set once in `LoadSettings`
    // (ExfiltrationPoint.txt:3592). So `EligiblePoints` answers "which points
    // EXIST for this profile's entry point" -- which is exactly what
    // `BaseLocalGame` feeds it to `ExtractionTimersPanel.SetTime`
    // (BaseLocalGame`1.txt:7722/7739/7831). It never looks at `_status` or at
    // `Requirements`, so a point can sit in the list at `UncompleteRequirements`
    // (2) and be reported "Open". That is the remaining half of the user report.
    //
    // (2) alone is also not enough -- it is the original bug: status is per-point
    // and shared between players, so it cannot know this profile is Scav or that
    // a requirement is unmet. Hence the conjunction.
    //
    // The KILL order matters. A point that is in the list but NOT open is
    // `unknown`, not `not_eligible`: the caller's fallback label ("Not
    // available", "Blocked: need Item") is *more* informative than a bare
    // `not_eligible`, and this keeps the fail-open contract of
    // `have_regular`/`have_secret` intact -- a status we cannot read degrades to
    // the old behaviour rather than to a confident "Blocked".
    //
    // MECHANICS WORTH KNOWING: `get_Status()` is a virtual 0-arg method resolved
    // with `allow_any_argc = false`, so it cannot be silently handed a wrong
    // overload. It is called per exfil per frame, which is cheap (one indirect
    // call through a cached MethodInfo) and is NOT the same trap as
    // `EligiblePoints()` -- that method BUILDS A FILTERED ARRAY, which is why IT
    // is still called once per refresh and not here.
    // Does this point EXCLUDE the local player by spawn -- the precise "genuine
    // spawn-proximity exclusion" the label block maps to "Not available"?
    //
    // LoadSettings builds `EligibleEntryPoints` from `Settings.EntryPoints` and, when that
    // string is null or empty, stores an EMPTY array (ExfiltrationPoint.txt:760/776). An
    // empty array means "every entry point", but the game's own EligiblePoints filter
    // `EligibleEntryPoints.Contains(entryPoint)` returns FALSE on an empty array
    // (ExfiltrationController_NestedType___c__DisplayClass33_0.b__0), so a no-restriction
    // point is DROPPED from EligiblePoints as if it belonged to another spawn (factory4_day).
    //
    // The verdict is therefore decided on the point's OWN EligibleEntryPoints against the
    // player's entry, not on snapshot membership alone: membership is the fast path, but a
    // stale/empty snapshot would otherwise classify a point whose EligibleEntryPoints DOES
    // contain the player's entry as `not_eligible`, and the label would read "Not available"
    // over a live RegularMode(4) that says "Open".
    //
    // Returns TRUE (spawn-gated) only when the array is non-empty and MISSES the player's
    // entry. Returns FALSE for an empty array (no restriction), for an array CONTAINING
    // the entry (stale snapshot), and for an UNRESOLVED player entry: an empty
    // `entry_point_lower` means we cannot rule a point spawn-gated, so it must NOT be
    // reported "Not available". Failing open here lets the caller fall through to the
    // live status gate (RegularMode(4)) instead of treating a still-deserialising Profile
    // as a spawn exclusion. An unreadable point/array returns TRUE so a genuinely
    // spawn-gated point is never promoted to "Open" on an unreadable signal.
    inline bool exfil_entry_points_miss_player(Il2CppObject* exfil_point,
                                               const std::string& entry_point_lower) {
        if (!exfil_point || !exfil_point->klass) return true;
        Il2CppArray* arr =
            Il2CppObjectInstance(exfil_point).get_field<Il2CppArray*>("EligibleEntryPoints");
        if (!arr) return true;                        // field missing, or the value is null
        if (!il2utils::is_plausible_managed_pointer(arr)) return true;
        if (!is_readable_address_cached(arr, sizeof(Il2CppArray))) return true;
        if (arr->max_length == 0) return false;       // no spawn restriction
        if (entry_point_lower.empty()) return false;  // entry unresolved: not spawn-gated
        const auto entries = il2cpp_array_range<Il2CppString*>(arr);
        for (size_t i = 0; i < entries.size(); ++i)
        {
            Il2CppString* s = entries[i];
            if (!s || !is_readable_address_cached(s, sizeof(Il2CppString))) continue;
            const int slen = s->length;
            if (slen <= 0 || static_cast<size_t>(slen) != entry_point_lower.size()) continue;
            if (!is_readable_address_cached(s->chars, static_cast<size_t>(slen) * sizeof(wchar_t)))
                continue;
            bool equal = true;
            for (int k = 0; k < slen; ++k)
                if (s->chars[k] != static_cast<unsigned char>(entry_point_lower[static_cast<size_t>(k)]))
                { equal = false; break; }
            if (equal) return false;                  // contains the player's entry
        }
        return true;                                  // non-empty AND missing the player's entry
    }

    inline exfil_eligibility exfil_eligibility_of(Il2CppObject* exfil_point) {
        if (!exfil_point) return exfil_eligibility::unknown;
        exfil_eligibility_snapshot& snap = exfil_eligibility_cache();
        if (!snap.valid) return exfil_eligibility::unknown;

        const bool is_secret = exfil_point->klass && exfil_point->klass->name
            && std::strstr(exfil_point->klass->name, "SecretExfiltrationPoint");

        // Membership first: if the point is simply not in the eligible set the
        // status byte is irrelevant and we keep the pre-existing verdict.
        bool eligible = false;
        for (Il2CppObject* p : snap.eligible)
            if (p == exfil_point) { eligible = true; break; }
        if (!eligible)
            for (Il2CppObject* p : snap.secret_eligible)
                if (p == exfil_point) { eligible = true; break; }

        if (!eligible)
        {
            // Only a confident "not eligible" when BOTH lists were actually taken. Otherwise this
            // is an absence of information, not an answer, and the caller keeps the status label.
            if (!(snap.have_regular && snap.have_secret))
                return exfil_eligibility::unknown;

            // GENUINE SPAWN-PROXIMITY EXCLUSION ONLY. Absence from the snapshot is not, by
            // itself, "not yours": it is also what a no-spawn-restriction point looks like
            // after the game's `Contains` filter drops it (factory4_day), and what a
            // genuinely-eligible point looks like under a stale snapshot. Both of those must
            // keep reading RegularMode(4) as "Open", so the exclusion is decided here on the
            // point's OWN EligibleEntryPoints against the player's entry: only a NON-EMPTY
            // array that MISSES the entry is `not_eligible`. Secret points are excluded from
            // this override -- their membership in `SecretEligiblePoints()` is the faction
            // gate, and EligibleEntryPoints does not override it.
            if (!is_secret && !exfil_entry_points_miss_player(exfil_point, snap.entry_point_lower))
                eligible = true;
            else
                return exfil_eligibility::not_eligible;
        }

        // In the eligible set. For a SECRET point, membership IS the whole answer:
        // SecretEligiblePoints() already filters on the point's own
        // EligibleForPmc/EligibleForScav flags -- the game's own authority for
        // secret exits -- while the _status byte on a secret point tracks the
        // found/activated phase, not availability (the getter reads the same
        // byte, but the writers are the discovery/activation flow).
        // Requiring RegularMode(4) here hid every secret exit from the teleport
        // card's "Active Extracts Only" even though it is usable exactly like a
        // paid car extract: bring the item, activate, leave. 2026-11-05 report.
        if (is_secret)
            return exfil_eligibility::eligible;

        // In the eligible set. Now require the live status to agree. A point that
        // exists but is not open is reported `unknown` -- see the KILL order above.
        if (!exfil_status_is_open(get_exfil_status(exfil_point)))
            return exfil_eligibility::unknown;
        return exfil_eligibility::eligible;
    }

    // The status BYTE is defined above exfil_eligibility_of, which now calls it.

    // ---- set_Status HOOK -----------------------------------------------------
    //
    // ExfiltrationPoint.set_Status(EExfiltrationStatus) is a non-generic instance method; the
    // native ABI is [this] + [value: int32] + [trailing MethodInfo*, ignored by the body], so a
    // 2-arg hook signature is correct (see hook_method's arity note in il2utils.h: a plain
    // non-generic body ignores the trailing MethodInfo*). The trampoline slot is the caller's,
    // passed by address per the hook_method static_assert.
    inline void (*o_exfil_set_status)(Il2CppObject*, int32_t) = nullptr;

    inline void hk_exfil_set_status(Il2CppObject* exfil_point, int32_t value) {
        // Previous status from the store, not a pre-read dereference: the
        // store holds the last written byte. Unknown (point set before the
        // deferred hook landed and never read since) sets the changed flag
        // conservatively -- an extra eligibility re-take, never a missed one.
        int32_t before = 0;
        const bool known = exfil_status_store::try_cached(exfil_point, before);
        if (o_exfil_set_status)
            o_exfil_set_status(exfil_point, value);
        exfil_status_store::note_from_hook(exfil_point, value);
        if (!known || before != value)
            note_exfil_status_changed();
    }

    // Install once, idempotently, at boot (always_on::init). Deferred so the hook lands the
    // moment ExfiltrationPoint's class initializes -- never by forcing Class::Init.
    inline void install_exfil_status_hook() {
        static bool installed = false;
        if (installed) return;
        installed = true;  // one-shot: the class is resolvable at boot, so a miss is a real miss
        if (Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll"))
        {
            const Il2CppClass* klass = il2utils::resolve_class(
                image, "EFT.Interactive", "ExfiltrationPoint");
            if (klass)
                il2utils::hook_method_deferred(klass, "set_Status", 1, hk_exfil_set_status,
                                               &o_exfil_set_status);
            else
                logger::warn("exfil status hook FAILED (class): EFT.Interactive.ExfiltrationPoint");
        }
    }

    // The shared loot store is defined next to alive_players, further down this
    // header. The hook below publishes its spawn edge, so it needs the one
    // declaration early; everything else about the store is on the read side.
    namespace loot_items {
        inline void note_spawn() noexcept;
    }

    // ---- GameWorld.OnLootSpawn HOOK -------------------------------------------
    //
    // GameWorld.OnLootSpawn(Item, GameObject, string) is a public virtual method
    // (dump.cs 237205, Slot 35, no overrides in the dump), the game's own "a loot item was
    // just spawned" signal. Hooked via hook_method_deferred so the ESP loot list rebuilds on
    // the event instead of a 250 ms timer; the detour only flips a dirty flag and forwards to
    // the original.
    //
    // ARITY. `args = 3` is the DECLARED parameter count (hook_method's `args`), matching the
    // set_Status convention above. The native ABI is [this] + [Item*] + [GameObject*] +
    // [string*] + [trailing MethodInfo*, ignored by this plain non-generic body], so the hook
    // signature below declares exactly this + 3 and drops the trailing MethodInfo*.
    inline void (*o_game_world_on_loot_spawn)(Il2CppObject*, Il2CppObject*, Il2CppObject*, Il2CppObject*) = nullptr;

    inline void hk_game_world_on_loot_spawn(Il2CppObject* world, Il2CppObject* item,
                                            Il2CppObject* obj, Il2CppObject* src) {
        // Observe-only: no managed calls, no re-entrancy -- just flag the rebuilds.
        // Two owners, because two scans still exist: the ESP's loose-loot scan
        // consumes game_state's flag, and the shared loot_items store consumes
        // its own. Keeping them separate avoids a tick-order dependency (ESP
        // runs before Chams, and used to clear the one shared flag first).
        game_state::mark_loot_spawn_dirty();
        loot_items::note_spawn();
        if (o_game_world_on_loot_spawn)
            o_game_world_on_loot_spawn(world, item, obj, src);
    }

    // Install once, idempotently, at boot (always_on::init). Deferred so the hook lands the
    // moment GameWorld's class initializes -- never by forcing Class::Init (the same
    // observe-only contract as install_exfil_status_hook).
    inline void install_loot_spawn_hook() {
        static bool installed = false;
        if (installed) return;
        installed = true;  // one-shot: GameWorld is resolvable at boot, so a miss is a real miss
        if (Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll"))
        {
            const Il2CppClass* klass = il2utils::resolve_class(image, "EFT", "GameWorld");
            if (klass)
                il2utils::hook_method_deferred(klass, "OnLootSpawn", 3, hk_game_world_on_loot_spawn,
                                               &o_game_world_on_loot_spawn);
            else
                logger::warn("loot spawn hook FAILED (class): EFT.GameWorld");
        }
    }

    // ---- ALIVE-PLAYERS STORE + REGISTER/UNREGISTER HOOKS ---------------------
    //
    // The event-driven replacement for the per-frame GameWorld.AllAlivePlayersList
    // walk. The game's alive set is a List<Player> at GameWorld +0x1C8 (dump.cs
    // 237202, field offset 0x1C8), mutated by exactly two virtual methods:
    //
    //   * RegisterPlayer(IPlayer)   -> List.Contains + List.Add   (spawn)   ISIL
    //     GameWorld.txt:47369/47395, `this.AllAlivePlayersList` at [rsi+1C8h]
    //   * UnregisterPlayer(IPlayer) -> List.Remove                (removal) ISIL
    //     GameWorld.txt:48902, `this.AllAlivePlayersList` at [rdi+1C8h]
    //
    // Death reaches UnregisterPlayer through Player.OnDeadCoroutine
    // (<OnDeadCoroutine>d__1566, ISIL 385: `Call GameWorld.UnregisterPlayer,
    // this.<>4__this (EFT.Player)`), so ONE remove hook covers death AND unspawn AND
    // disconnect -- the three ways a player leaves the alive set. UnregisterPlayer is
    // therefore the store's death/kill signal, and it is strictly more complete than
    // a death-only event (a player who disconnects without a kill event still leaves
    // the list).
    //
    // WHY WEAK LINKS, NOT POINTERS. A raw Il2CppObject* stored in the manual-mapped
    // DLL's .data/.bss is NOT a GC root, so the collector can free the object and
    // recycle its address; the klass heuristics (is_il2cpp_object_likely_valid /
    // is_live_object) then read the recycled object's valid contents and pass. The
    // store therefore holds an il2cpp::weak_link per player -- the GC's own
    // disappearing link, the authoritative "is THIS object still alive?" answer --
    // and every read goes through link.get(). Keyed by the player object address
    // (the identity every consumer already uses as `player_key`): id -> weak handle.
    //
    // HEALING. The hooks are the fast path and can miss (a spawn that bypasses
    // RegisterPlayer, a death that fails to reach UnregisterPlayer -- the
    // machine-gun Scav stays in the list after death, measured 2026-11). A RARE full
    // re-sync from AllAlivePlayersList reconciles membership on a cadence, and the
    // store is cleared on world-epoch change so it cannot survive a raid/transit
    // boundary. GAME THREAD ONLY, like scene_search: the writer (both hooks fire on
    // the game thread, which is where the game mutates the non-thread-safe list) and
    // the read side (gameworld_update) are both game-thread; a render-thread consumer
    // reads its own already-published copy, never this store.
    namespace alive_players {

        // One player: the object address (the id) plus its weak link (the handle).
        struct slot {
            uintptr_t key = 0;
            il2cpp::weak_link link;
        };

        inline std::vector<slot>& slots() {
            static std::vector<slot> list;
            return list;
        }

        inline std::atomic<unsigned long long> bound_epoch{ 0 };
        inline std::atomic<ULONGLONG> last_heal_ms{ 0 };

        // The RARE full re-sync cadence. The alive list is short, so the cost is the
        // managed field read plus one weak-link get per player, not the walk length.
        // 5 s is four times rarer than the ESP's 250 ms scan and still bounds a missed
        // event to a few seconds of stale membership.
        inline constexpr ULONGLONG kHealIntervalMs = 5000;

        inline void clear() {
            slots().clear();
            bound_epoch.store(0, std::memory_order_relaxed);
            last_heal_ms.store(0, std::memory_order_relaxed);
        }

        // FAST PATH — spawn. Attach the weak link while the object is alive.
        inline void note_registered(Il2CppObject* player) {
            if (!player) return;
            const uintptr_t key = reinterpret_cast<uintptr_t>(player);
            std::vector<slot>& list = slots();
            for (slot& s : list) {
                if (s.key != key) continue;
                if (!s.link.get())   // recycled address: re-attach to the new object
                    s.link.acquire(player);
                return;
            }
            slot fresh;
            fresh.key = key;
            fresh.link.acquire(player);
            list.push_back(std::move(fresh));
        }

        // FAST PATH — death / unspawn / disconnect. Drop the entry outright.
        inline void note_unregistered(Il2CppObject* player) {
            if (!player) return;
            const uintptr_t key = reinterpret_cast<uintptr_t>(player);
            std::vector<slot>& list = slots();
            for (auto it = list.begin(); it != list.end(); ++it) {
                if (it->key == key) { list.erase(it); return; }
            }
        }

        // RARE FULL RE-SYNC — the authoritative membership, read straight from the
        // game's list. Adds list members the hooks missed and drops store entries
        // whose weak link is dead or whose key left the list.
        inline void heal_from_list(unity::list* alive_list, const ULONGLONG now) {
            std::vector<slot>& list = slots();
            const unsigned long long epoch_now =
                game_state::world_epoch.load(std::memory_order_relaxed);
            if (epoch_now != bound_epoch.load(std::memory_order_relaxed)) {
                bound_epoch.store(epoch_now, std::memory_order_relaxed);
                list.clear();
            }
            last_heal_ms.store(now, std::memory_order_relaxed);

            // The authoritative live members, in one pass.
            std::vector<Il2CppObject*> live_players;
            if (alive_list && alive_list->m_p_list_array) {
                Il2CppArray* arr = alive_list->m_p_list_array;
                const size_t count = alive_list->live_count();
                const auto elems = il2cpp_array_range<Il2CppObject*>(arr);
                live_players.reserve(count);
                for (size_t i = 0; i < count && i < elems.size(); ++i)
                    if (Il2CppObject* p = elems[i])
                        live_players.push_back(p);
            }

            // Drop entries whose weak link is dead (collected) or whose key left the
            // list (a missed unregister / death).
            for (auto it = list.begin(); it != list.end();) {
                bool absent = true;
                if (it->link.get()) {
                    for (Il2CppObject* p : live_players)
                        if (reinterpret_cast<uintptr_t>(p) == it->key) { absent = false; break; }
                }
                if (absent) it = list.erase(it);
                else ++it;
            }

            // Add list members the hooks missed. note_registered re-attaches in place.
            for (Il2CppObject* p : live_players)
                note_registered(p);
        }

        // The read side consumers adopt: invoke fn(player) for every entry whose weak
        // link is still live. Each link.get() is the GC's authoritative liveness answer,
        // so a collected player reads back as "skip" rather than a recycled pointer.
        template <typename Fn>
        inline void for_each_live(Fn&& fn) {
            for (slot& s : slots()) {
                Il2CppObject* p = s.link.get();
                if (p) fn(p);
            }
        }

        inline size_t live_count() {
            size_t n = 0;
            for (slot& s : slots()) if (s.link.get()) ++n;
            return n;
        }

        // Re-sync rarely (kHealIntervalMs) and on epoch change. The consumer calls this
        // (passing its already-held GameWorld and the frame clock) before for_each_live,
        // so the managed AllAlivePlayersList field read happens on a cadence, not per
        // frame. game_world may be null (out of raid).
        inline void maybe_heal(Il2CppObject* game_world, const ULONGLONG now) {
            const unsigned long long epoch_now =
                game_state::world_epoch.load(std::memory_order_relaxed);
            if (epoch_now != bound_epoch.load(std::memory_order_relaxed)) {
                bound_epoch.store(epoch_now, std::memory_order_relaxed);
                slots().clear();
                last_heal_ms.store(0, std::memory_order_relaxed);
            }
            if (now - last_heal_ms.load(std::memory_order_relaxed) < kHealIntervalMs)
                return;
            unity::list* alive = game_world
                ? Il2CppObjectInstance(game_world).get_field<unity::list*>("AllAlivePlayersList")
                : nullptr;
            heal_from_list(alive, now);
        }

        // HOOKS — GameWorld.RegisterPlayer / GameWorld.UnregisterPlayer. Both are
        // virtual, non-generic, 1-arg methods on the concrete EFT.GameWorld; the native
        // ABI is [this] + [iPlayer] + trailing MethodInfo* (ignored by these plain
        // bodies), so the 2-arg hook signature is correct -- the same shape as
        // hk_exfil_set_status / hk_game_world_on_loot_spawn above.
        inline void (*o_game_world_register_player)(Il2CppObject*, Il2CppObject*) = nullptr;
        inline void (*o_game_world_unregister_player)(Il2CppObject*, Il2CppObject*) = nullptr;

        inline void hk_game_world_register_player(Il2CppObject* world, Il2CppObject* iPlayer) {
            // Observe-only fast path: no managed calls, no re-entrancy. The weak link is
            // attached while iPlayer is alive. A non-Player IPlayer (an ObservedPlayerView,
            // which implements IPlayer but is NOT in AllAlivePlayersList) is dropped by the
            // next heal's membership reconcile.
            note_registered(iPlayer);
            if (o_game_world_register_player)
                o_game_world_register_player(world, iPlayer);
        }

        inline void hk_game_world_unregister_player(Il2CppObject* world, Il2CppObject* iPlayer) {
            note_unregistered(iPlayer);
            if (o_game_world_unregister_player)
                o_game_world_unregister_player(world, iPlayer);
        }

        // Install once, idempotently, at boot (always_on::init). Deferred so the hook
        // lands the moment GameWorld's class initializes -- never by forcing Class::Init
        // (the same observe-only contract as install_loot_spawn_hook).
        inline void install_alive_players_hooks() {
            static bool installed = false;
            if (installed) return;
            installed = true;  // one-shot: GameWorld is resolvable at boot, so a miss is real
            if (Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll")) {
                const Il2CppClass* klass = il2utils::resolve_class(image, "EFT", "GameWorld");
                if (klass) {
                    il2utils::hook_method_deferred(klass, "RegisterPlayer", 1,
                        hk_game_world_register_player, &o_game_world_register_player);
                    il2utils::hook_method_deferred(klass, "UnregisterPlayer", 1,
                        hk_game_world_unregister_player, &o_game_world_unregister_player);
                } else {
                    logger::warn("alive-players hooks FAILED (class): EFT.GameWorld");
                }
            }
        }

    } // namespace alive_players

    // ---- LOOT ITEMS STORE ---------------------------------------------------
    //
    // The same shape as alive_players, for GameWorld.LootItems._iteration. That
    // list is re-read on four independent clocks today (Chams 250 ms, ESP corpse
    // registry 150/500 ms, radar bot corpses 1500 ms, loot-teleport preview 500
    // ms) and none of them sees the GameWorld.OnLootSpawn signal, which is
    // published but consumed only by ESP's loose-loot scan. One shared store
    // answers all of them: the hook marks dirty, and the heal re-reads the
    // authoritative list on the next game tick.
    //
    // WHY THE HOOK DOES NOT ADD ITEMS DIRECTLY. OnLootSpawn hands the hook an
    // Item*, a GameObject* and a source string, not the LootItem managed object
    // the consumers key on. It marks the store dirty and forwards; the heal
    // reads LootItems._iteration, which is the authoritative membership AND also
    // picks up spawns, so no Item* -> LootItem mapping is needed. Despawn is not
    // signalled (OnLootItemDestroyed is a managed Action<IKillable> whose native
    // delegate subscription was judged high-risk), so the slow revalidation is
    // still the removal path -- exactly as in alive_players.
    //
    // WHY WEAK LINKS. A LootItem whose address has been recycled passes every
    // klass heuristic with valid-looking contents. The store holds the GC's own
    // disappearing link per item, so a collected item reads back as "skip".
    //
    // GAME THREAD ONLY, like alive_players: the heal's writes and every
    // consumer's reads run in gameworld_update. Render-thread code reads a
    // separately published snapshot, never this store.
    namespace loot_items {

        struct slot {
            uintptr_t key = 0;
            il2cpp::weak_link link;
        };

        inline std::vector<slot>& slots() {
            static std::vector<slot> list;
            return list;
        }

        // Rebuilt on heal only. Consumers that need random access (a cursor
        // across ticks) index this; consumers that just need members use
        // for_each_live. Neither pays a managed field read per tick.
        inline std::vector<Il2CppObject*>& live_view() {
            static std::vector<Il2CppObject*> view;
            return view;
        }

        inline std::atomic<unsigned long long> bound_epoch{ 0 };
        inline std::atomic<ULONGLONG> last_heal_ms{ 0 };
        inline std::atomic<bool> dirty{ false };

        // Normal revalidation: four times rarer than the old 250 ms Chams clock.
        // The spawn signal supplies the fast edge, this only bounds a missed
        // removal. A dirty heal is rate-limited to the old 250 ms clock: a raid
        // entry spawns hundreds of items, and an unbounded dirty edge would turn
        // this into a full list read EVERY frame (the heal is not chunked).
        inline constexpr ULONGLONG kHealIntervalMs = 5000;
        inline constexpr ULONGLONG kDirtyHealIntervalMs = 250;

        // Called from the observe-only OnLootSpawn hook, before the original
        // runs -- the heal happens on the NEXT tick, by which time the game has
        // added the new LootItem to the list.
        inline void note_spawn() noexcept {
            dirty.store(true, std::memory_order_relaxed);
        }

        inline void clear_members() noexcept {
            slots().clear();
            live_view().clear();
            last_heal_ms.store(0, std::memory_order_relaxed);
            dirty.store(false, std::memory_order_relaxed);
        }

        inline void clear() noexcept {
            clear_members();
            bound_epoch.store(0, std::memory_order_relaxed);
        }

        inline void note_present(Il2CppObject* obj) {
            if (!obj) return;
            const uintptr_t key = reinterpret_cast<uintptr_t>(obj);
            std::vector<slot>& list = slots();
            for (slot& s : list) {
                if (s.key != key) continue;
                if (!s.link.get())   // recycled address: re-attach to the new object
                    s.link.acquire(obj);
                return;
            }
            slot fresh;
            fresh.key = key;
            fresh.link.acquire(obj);
            list.push_back(std::move(fresh));
        }

        inline void heal_from_list(unity::list* alive_list, const ULONGLONG now) {
            // The authoritative live members, in list order. live_count() is
            // List<T>._size clamped into the backing array -- the array's
            // max_length is its CAPACITY and reports hundreds of nulls.
            std::vector<Il2CppObject*> present;
            if (alive_list && alive_list->m_p_list_array) {
                const auto elems = il2cpp_array_range<Il2CppObject*>(alive_list->m_p_list_array);
                const size_t count = alive_list->live_count();
                present.reserve(count);
                for (size_t i = 0; i < count && i < elems.size(); ++i)
                    if (Il2CppObject* p = elems[i])
                        present.push_back(p);
            }

            std::unordered_set<uintptr_t> present_keys;
            present_keys.reserve(present.size());
            for (Il2CppObject* p : present)
                present_keys.insert(reinterpret_cast<uintptr_t>(p));

            // Drop entries whose weak link is dead (collected) or whose key left
            // the list (a despawn the signal did not report).
            std::vector<slot>& stored = slots();
            for (auto it = stored.begin(); it != stored.end();) {
                Il2CppObject* p = it->link.get();
                if (!p || present_keys.find(it->key) == present_keys.end())
                    it = stored.erase(it);
                else
                    ++it;
            }

            // Add list members the signal missed; note_present re-attaches in
            // place, so the surviving slots keep their list order across heals.
            for (Il2CppObject* p : present)
                note_present(p);

            std::vector<Il2CppObject*>& view = live_view();
            view.clear();
            view.reserve(stored.size());
            for (slot& s : stored)
                if (Il2CppObject* p = s.link.get())
                    view.push_back(p);

            last_heal_ms.store(now, std::memory_order_relaxed);
            dirty.store(false, std::memory_order_relaxed);
        }

        template <typename Fn>
        inline void for_each_live(Fn&& fn) {
            for (Il2CppObject* p : live_view())
                if (p) fn(p);
        }

        inline size_t live_count() {
            return live_view().size();
        }

        // Heal on the spawn edge, on the cadence, and on epoch change. The
        // managed field read happens here, never in a consumer's per-tick path.
        // game_world may be null (out of raid).
        inline void maybe_heal(Il2CppObject* game_world, const ULONGLONG now) {
            const unsigned long long epoch_now =
                game_state::world_epoch.load(std::memory_order_relaxed);
            if (epoch_now != bound_epoch.load(std::memory_order_relaxed)) {
                clear_members();
                bound_epoch.store(epoch_now, std::memory_order_relaxed);
            }
            if (!game_world) return;
            const ULONGLONG since = now - last_heal_ms.load(std::memory_order_relaxed);
            if (dirty.load(std::memory_order_relaxed)) {
                if (since < kDirtyHealIntervalMs) return;
            } else if (since < kHealIntervalMs) {
                return;
            }

            Il2CppObject* hydra = Il2CppObjectInstance(game_world)
                .get_field<Il2CppObject*>("LootItems");
            unity::list* iteration = hydra
                ? Il2CppObjectInstance(hydra).get_field<unity::list*>("_iteration")
                : nullptr;
            heal_from_list(iteration, now);
        }

    } // namespace loot_items

    // ---- SWITCH STATE: EFT.Interactive.Switch components -------------------
    //
    // Switches (levers, power buttons, gate controls) are scene objects whose
    // state controls whether a map exit is usable. The state is
    // WorldInteractiveObject::_doorState, byte-backed [Flags] EDoorState:
    // Switch.Open() calls SetDoorState(this, Open) plus SetLampsState, and the
    // AutoTurnOff coroutine calls SetDoorState(this, Shut) (ISIL, build
    // 130148558). The game reads the same state to decide interactivity:  // ABI-ATTR(E): stale provenance (build 130148558 -> live 135148982)
    // InteractionContextHelper.GetAvailableActions(owner, Switch) calls the
    // virtual DoorState getter and only offers the interaction from Shut(2) or
    // Locked(1). There is NO get_IsOn on Switch -- the previous version of
    // this helper resolved it with log_fail=false, so it returned false
    // forever and every switch label read "(Off)".
    //
    // Read per state tick from cached pointers; resolve_field is memoised
    // (il2utils.h), so after the first call this is a hash lookup plus one
    // byte load per switch.
    //
    // STORE (2026-12-14): the read is store-first. Switch does not override
    // set_DoorState (dump build 135148982), and the only direct _doorState
    // write in the Interactive ISIL files is inside that base setter, so a
    // hook on the setter observes every Switch write. Doors are the
    // opposite case (Door/KeycardDoor/LootableContainer override it) --
    // TeleportModule's 1 Hz compare stays right for them. A store miss
    // falls back to the field read and seeds the slot, so a hook that never
    // lands degrades to exactly the old read. The store is game-thread
    // only: the hook runs on game logic, the Esp tick is game-thread, and
    // the render thread only ever copies the published snapshot.
    namespace switch_state {

        struct slot {
            uintptr_t key = 0;
            il2cpp::weak_link link;
            uint8_t state = 0;
            bool known = false;
        };

        inline std::vector<slot>& slots() {
            static std::vector<slot> list;
            return list;
        }

        inline std::atomic<unsigned long long> bound_epoch{ 0 };
        inline std::atomic<unsigned long long> version_counter{ 0 };

        inline unsigned long long version() {
            return version_counter.load(std::memory_order_relaxed);
        }

        inline void drop_stale_epoch() {
            const unsigned long long epoch_now =
                game_state::world_epoch.load(std::memory_order_relaxed);
            if (epoch_now != bound_epoch.load(std::memory_order_relaxed)) {
                slots().clear();
                bound_epoch.store(epoch_now, std::memory_order_relaxed);
            }
        }

        inline void upsert(Il2CppObject* obj, const uint8_t state, const bool edge) {
            if (!obj) return;
            drop_stale_epoch();
            const uintptr_t key = reinterpret_cast<uintptr_t>(obj);
            std::vector<slot>& list = slots();
            for (slot& s : list) {
                if (s.key != key) continue;
                if (s.link.get() != obj)  // recycled address: re-attach to the new object
                    s.link.acquire(obj);
                s.state = state;
                s.known = true;
                if (edge)
                    version_counter.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            slot fresh;
            fresh.key = key;
            fresh.link.acquire(obj);
            fresh.state = state;
            fresh.known = true;
            list.push_back(std::move(fresh));
            if (edge)
                version_counter.fetch_add(1, std::memory_order_relaxed);
        }

        // Hook edge: set_DoorState just wrote this state.
        inline void note_from_hook(Il2CppObject* obj, const uint8_t state) {
            upsert(obj, state, true);
        }

        // Fallback seed: a field read the tick already paid for. No version
        // bump -- the tick publishing it is already running.
        inline void note_read(Il2CppObject* obj, const uint8_t state) {
            upsert(obj, state, false);
        }

        inline bool try_cached_is_on(Il2CppObject* obj, bool& is_on) {
            if (!obj) return false;
            drop_stale_epoch();
            const uintptr_t key = reinterpret_cast<uintptr_t>(obj);
            for (slot& s : slots()) {
                if (s.key != key) continue;
                if (!s.known || s.link.get() != obj) return false;
                is_on = (s.state & static_cast<uint8_t>(door_state::open)) != 0;
                return true;
            }
            return false;
        }

    } // namespace switch_state

    inline bool try_get_switch_is_on(Il2CppObject* switch_obj) {
        if (!switch_obj || !switch_obj->klass) return false;
        bool cached = false;
        if (switch_state::try_cached_is_on(switch_obj, cached))
            return cached;
        const uint8_t state = Il2CppObjectInstance(switch_obj).get_field<uint8_t>("_doorState");
        switch_state::note_read(switch_obj, state);
        return (state & static_cast<uint8_t>(door_state::open)) != 0;
    }

    // ---- set_DoorState HOOK -------------------------------------------------
    //
    // Same ABI shape as hk_exfil_set_status: EDoorState is a byte enum passed
    // in the value register, typed int32 here (only the low byte is read,
    // via the uint8_t cast at the note site); the trailing MethodInfo is
    // ignored by a non-generic body. Recording happens AFTER the original:
    // the setter is the write, so the cached byte is the written state, not
    // an attempted one. Any WorldInteractiveObject landing on the base
    // implementation is recorded; only Switch objects are ever queried.
    inline void (*o_switch_set_door_state)(Il2CppObject*, int32_t) = nullptr;

    inline void hk_switch_set_door_state(Il2CppObject* obj, int32_t value) {
        if (o_switch_set_door_state)
            o_switch_set_door_state(obj, value);
        switch_state::note_from_hook(obj, static_cast<uint8_t>(value));
    }

    inline void install_switch_set_door_state_hook() {
        static bool installed = false;
        if (installed) return;
        installed = true;  // one-shot: the class is resolvable at boot, so a miss is a real miss
        if (Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll"))
        {
            const Il2CppClass* klass = il2utils::resolve_class(
                image, "EFT.Interactive", "WorldInteractiveObject");
            if (klass)
                il2utils::hook_method_deferred(klass, "set_DoorState", 1, hk_switch_set_door_state,
                                               &o_switch_set_door_state);
            else
                logger::warn("switch state hook FAILED (class): EFT.Interactive.WorldInteractiveObject");
        }
    }



    // is_loot_container_display_name() was removed: no callers. It held a
    // hardcoded 27-name display list that nothing read, and a hardcoded list
    // that no live code consults is a list that silently rots against game
    // updates. Consumers use entry::loot_container from the item database.


    // Could `v` be the address of a managed object, as opposed to merely being
    // non-zero?
    //
    // THE IMPLEMENTATION IS il2utils::is_plausible_managed_pointer, and the reason
    // it moved there is that every module that walks managed memory needs it and
    // not all of them include eft_api.h. The reasoning, the measurement behind it
    // and the bound live with the implementation; this is the alias, and it is here
    // so that the 107 existing call sites keep reading as they did.
    //
    // WHY THIS IS CHECKED AT ALL, which is the 2026-10-18 19:17 crash: an
    // ACCESS_VIOLATION reading 0xFFFFFFFFFFFFFFFF at TarkovAddons.dll+0x22004A, in
    // hideout_poll_task+0x4A. That instruction disassembles to
    // `cmp qword ptr [rcx+10h], r15` with rcx == 0xFFFFFFFFFFFFFFEF, so the read was
    // of klass->name one byte below the top of the address space. Every null test on
    // the way there had passed, because a GC poison fill is not zero.
    //
    // This is the same failure docs/AGENTS_TODO.md records twice already -- a managed call
    // on a freed collider at the 17:54 crash, and the walk that followed it -- but
    // those had NO guard at all, and this one had a guard that looked like one. Two
    // non-null tests and a name check read as protection; what they actually assert
    // is that three pointers are not zero, which a freed object passes every time.
    //
    // Cost: one comparison, no syscall, at 107 call sites.
    //
    // WHAT IT IS NOT. This does not prove an object is alive or readable, and it is
    // not trying to: is_il2cpp_object_strict below is the stronger question, it probes
    // readability, and it is what any pointer cached across frames should be gated on.
    // The two failures are different and only one of them kills the process, which is
    // why the weaker one is allowed to stay cheap enough for a per-frame site.
    inline bool is_plausible_managed_pointer(const void* p) {
        return il2utils::is_plausible_managed_pointer(p);
    }

    inline bool is_il2cpp_object_likely_valid(Il2CppObject* obj) {
        if (!is_plausible_managed_pointer(obj)) return false;
        // `klass` is read ONCE into a local, and tested before it is used as a base.
        // The one-liner this replaces read obj->klass twice and used the loaded value
        // as the address of the next read, so the only thing between a garbage klass
        // and the fault was a comparison that garbage passes.
        const Il2CppClass* klass = obj->klass;
        if (!is_plausible_managed_pointer(klass)) return false;
        return klass->name != nullptr;
    }

    // ---- THE RAID CLOCK, for TIME-GATED extracts --------------------------------
    //
    // TimerRequirement.Met() is exactly `GameTimerExtension.PastTimeSeconds(timer) >
    // Settings.StartTime` (ISIL 0x1BA9350: PastTimeSeconds, then `Settings+0x38` converted
    // to float, subtract, `comiss` against zero, `seta`). The panel's own countdown is
    // `StartTime - PastTimeSeconds`, so comparing the two numbers here reproduces the
    // game's answer rather than approximating it.
    //
    // WHY FindObjectOfType AND NOT A FIELD. There is no accessible `AbstractGame.Instance`
    // and GameWorld carries no game field; the only general route to the running game is a
    // type search. `unity::find_object_of_type` is MAIN-THREAD ONLY (documented crash
    // 2026-09-28 when the render thread called it while the scene loaded), so this may only
    // be called from the game-thread scan -- which is where the exfil block lives. The
    // result is cached per raid and re-validated, so the search runs about once.
    //
    // `left_s` is SessionSeconds - PastTimeSeconds, i.e. the remaining session clock that
    // EndByTimerScenario enforces. It exists to answer "will this open before the raid
    // ends" -- the red-timer half of the 2026-11-04 report. A non-positive or unreadable
    // session length leaves it -1, which suppresses the claim instead of guessing.
    struct exfil_raid_clock {
        float past_s = -1.f;
        float left_s = -1.f;
        [[nodiscard]] bool valid() const { return past_s >= 0.f; }
    };

    inline exfil_raid_clock exfil_raid_clock_now() {
        using float_from_timer_t = float (*)(Il2CppObject*);
        using int_from_timer_t = int (*)(Il2CppObject*);

        static bool resolved = false;
        static Il2CppObject* game_types[3] = {nullptr, nullptr, nullptr};
        static float_from_timer_t past_time_seconds = nullptr;
        static int_from_timer_t session_seconds = nullptr;

        if (!resolved)
        {
            resolved = true;
            if (const Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll"))
            {
                // The abstract base first -- FindObjectOfType matches subclasses, so one
                // search covers LocalGame and EftNetworkGame. The two concrete names are
                // fallbacks for the case where a type-object search on an abstract class
                // returns nothing; both derive AbstractGame, which is where GameTimer lives.
                game_types[0] = il2utils::get_system_type(image, "EFT", "AbstractGame");
                game_types[1] = il2utils::get_system_type(image, "EFT", "LocalGame");
                game_types[2] = il2utils::get_system_type(image, "EFT", "EftNetworkGame");
                if (const Il2CppClass* ext = il2utils::resolve_class(image, "EFT", "GameTimerExtension"))
                {
                    if (const MethodInfo* m = il2utils::resolve_method(ext, "PastTimeSeconds", 1))
                        if (m->methodPointer)
                            past_time_seconds = reinterpret_cast<float_from_timer_t>(m->methodPointer);
                    if (const MethodInfo* m = il2utils::resolve_method(ext, "SessionSeconds", 1))
                        if (m->methodPointer)
                            session_seconds = reinterpret_cast<int_from_timer_t>(m->methodPointer);
                }
            }
            if (!game_types[0] || !past_time_seconds)
                logger::warn("exfil: raid clock unavailable -- AbstractGame or "
                             "GameTimerExtension.PastTimeSeconds did not resolve; time-gated "
                             "extracts will be labelled without a countdown");
        }
        if (!game_types[0] || !past_time_seconds) return {};

        // Cached for the raid, keyed on the LocalRaidStarted stamp. A miss (no AbstractGame
        // yet, i.e. the scene is still loading) is RETRIED at most every kClockSearchRetryMs
        // rather than stamped as final -- a stamp taken before AbstractGame exists would
        // silence the clock for the rest of the raid. Held as a weak_object_handle: the
        // clock dereferences it (try_get_field_object), so the GC's "collected?" answer
        // replaces the klass heuristic, which a recycled AbstractGame address passes.
        static il2cpp::weak_object_handle cached_game;
        static long long keyed_raid_ms = -1;
        static ULONGLONG last_search_ms = 0;
        constexpr ULONGLONG kClockSearchRetryMs = 2000;

        const long long raid_ms = exfil_raid_started_ms().load(std::memory_order_relaxed);
        if (raid_ms != keyed_raid_ms)
        {
            keyed_raid_ms = raid_ms;
            cached_game.reset();
        }
        if (!cached_game.live())
        {
            const ULONGLONG now = GetTickCount64();
            if (last_search_ms != 0 && (now - last_search_ms) < kClockSearchRetryMs) return {};
            last_search_ms = now;
            for (Il2CppObject* type : game_types)
            {
                if (!type) continue;
                Il2CppObject* found = unity::find_object_of_type(type);
                if (is_il2cpp_object_likely_valid(found)) { cached_game.attach(found); break; }
            }
            if (!cached_game.live()) return {};
        }
        else
        {
            Il2CppObject* live = cached_game.live();
            if (!live || (!cached_game.gc_tracked() && !is_il2cpp_object_likely_valid(live)))
            {
                cached_game.reset();
                return {};
            }
        }

        // `<GameTimer>k__BackingField` lives on AbstractGame itself (+0x40), so the concrete
        // component's klass resolves it directly.
        Il2CppObject* timer = try_get_field_object(cached_game, "<GameTimer>k__BackingField");
        if (!is_il2cpp_object_likely_valid(timer)) return {};

        exfil_raid_clock clock;
        clock.past_s = past_time_seconds(timer);
        if (clock.past_s < 0.f) clock.past_s = 0.f;
        if (session_seconds)
        {
            const float total_s = static_cast<float>(session_seconds(timer));
            if (total_s > 0.f) clock.left_s = total_s - clock.past_s;
        }
        return clock;
    }

    inline bool is_il2cpp_object_strict(Il2CppObject* obj) {
        // Memoised, not the raw probe. This is three VirtualQuery calls per invocation, and
        // EspModule alone calls it from six sites on per-frame paths (item objects,
        // container roots, inventory roots) -- so a single frame of ESP work pays dozens of
        // syscalls that all ask the same question about the same few GC-heap regions.
        //
        // The 2026-10-01 9.5-minute capture left 289,255 is_readable_address calls costing
        // 42.3 s once the string path was memoised (146 us per call, 7.41% of wall clock),
        // and this function is the largest single contributor: the addresses are managed
        // heap objects, which is the same region set the string memo already caches, and
        // that memo was measured at a 100% hit rate with zero refills.
        //
        // Same soundness argument as the string path, and no new one: the IL2CPP GC heap is
        // committed for the process and its objects are freed to free lists rather than
        // unmapped, so a cached region stays valid and a reused address reads as readable,
        // which yields a stale-but-mapped object rather than a fault. clear_probe_region_memo()
        // on the transit boundary bounds it regardless.
        if (!is_readable_address_cached(obj, sizeof(Il2CppObject))) return false;
        if (!obj->klass || !is_readable_address_cached(obj->klass, sizeof(Il2CppClass))) return false;
        if (!obj->klass->name || !is_readable_address_cached(obj->klass->name, 1)) return false;
        return true;
    }

    inline std::string try_read_il2cpp_string(Il2CppString* str) {
        TA_ZONE_N("eft_api::try_read_il2cpp_string");
        // The memoised probe, not the syscall. This function was 64.3% of all 5,436,179
        // probes in the 2026-10-01 capture -- 3,493,674 of them, two per call. See
        // is_readable_address_cached for the numbers and for why the region is what gets
        // stored.
        if (!str || !is_readable_address_cached(str, sizeof(Il2CppString))) return {};
        if (str->length <= 0 || str->length > 512) return {};
        if (!is_readable_address_cached(str->chars,
                static_cast<size_t>(str->length) * sizeof(wchar_t)))
            return {};
        // The memo's report line. Throttled inside, and it stays quiet when there is nothing
        // to say -- the sizing of this table is currently an argument and this makes it a
        // measurement. See maybe_report_probe_memo for how to read the two numbers.
        maybe_report_probe_memo();
        return to_display_utf8(il2utils::conv_wstring(str));
    }

    // The point's EligibleEntryPoints (string[]) joined into one diagnostic string, for the
    // opt-in TA_DEBUG_EXFIL dump. Observe-only and bounded: the array goes through the same
    // memoised-probe accessor exfil_entry_points_miss_player uses (is_readable_address_cached
    // on the header, then il2cpp_array_range on the elements), each entry through
    // try_read_il2cpp_string, and both the entry count and the total character count are
    // capped so a hostile or corrupt array cannot blow up the log line. Distinct markers keep
    // "field missing" / "null" / "empty" / "unreadable" apart because they mean different
    // things to the spawn-gate verdict: an empty array means "no restriction", a null one
    // means "unresolvable".
    inline std::string exfil_entry_points_joined(Il2CppObject* exfil_point) {
        constexpr size_t kMaxEntries = 16;
        constexpr size_t kMaxChars = 256;
        if (!exfil_point || !exfil_point->klass) return "<no-point>";
        Il2CppArray* arr =
            Il2CppObjectInstance(exfil_point).get_field<Il2CppArray*>("EligibleEntryPoints");
        if (!arr) return "<null>";
        if (!il2utils::is_plausible_managed_pointer(arr)) return "<invalid>";
        if (!is_readable_address_cached(arr, sizeof(Il2CppArray))) return "<unreadable>";
        if (arr->max_length == 0) return "<empty>";
        const auto entries = il2cpp_array_range<Il2CppString*>(arr, kMaxEntries);
        if (entries.size() == 0) return "<unreadable>";
        std::string out;
        out.reserve(kMaxChars);
        for (size_t i = 0; i < entries.size(); ++i)
        {
            if (i != 0) out += ',';
            const std::string s = try_read_il2cpp_string(entries[i]);
            if (s.empty()) { out += "<null>"; continue; }
            for (const char c : s)
            {
                if (out.size() >= kMaxChars) break;
                out += c;
            }
            if (out.size() >= kMaxChars) { out += "..."; break; }
        }
        if (entries.size() < static_cast<size_t>(arr->max_length))
        {
            if (out.size() < kMaxChars) out += ",...";
        }
        return out;
    }

    inline std::string try_read_string_field(Il2CppObject* obj, const char* field_name) {
        if (!is_il2cpp_object_likely_valid(obj)) return {};

        const FieldInfo* field = il2utils::resolve_field(obj->klass, field_name);
        if (!field) return {};

        const UINT64 field_addr = reinterpret_cast<UINT64>(obj) + field->offset;
        if (!is_readable_address_cached(reinterpret_cast<void*>(field_addr), sizeof(Il2CppString*)))
            return {};

        Il2CppString* str = nullptr;
        if (!il2utils::try_read_field<Il2CppString*>(obj, field, str))
            return {};
        return try_read_il2cpp_string(str);
    }

    inline std::string get_info_nickname(Il2CppObject* profile) {
        Il2CppObject* info = try_get_field_object(profile, "Info");
        if (!info) return {};

        const std::string nickname = try_read_string_field(info, "Nickname");
        if (nickname.empty()) return {};

        return nickname;
    }

    inline std::wstring get_info_nickname_wide(Il2CppObject* profile) {
        Il2CppObject* info = try_get_field_object(profile, "Info");
        if (!info) return {};

        const std::string nickname = try_read_string_field(info, "Nickname");
        if (nickname.empty()) return {};

        return std::wstring(nickname.begin(), nickname.end());
    }

    inline bool weapon_short_name_is_btr(const std::string& short_name) {
        if (short_name.empty()) return false;
        return short_name.find("PKTM") != std::string::npos
            || short_name.find("PKP") != std::string::npos
            || short_name.find("KORD") != std::string::npos
            || short_name.find("kord") != std::string::npos;
    }

    inline bool try_is_btr_by_weapon(Il2CppObject* player_obj) {
        if (!player_obj || !player_obj->klass) return false;

        // A resolve miss here is a MISCLASSIFICATION, not missing data: false means
        // "not a BTR", and both callers treat that as a positive claim --
        // classify_player_label falls through to classify_wild_spawn_role, and the
        // Aimbot's skip_btr keeps the target in the running. So a miss silently
        // reclassifies a BTR as an ordinary wild spawn and starts aiming at it.
        // That is the worst of the three silent-guard failures recorded in
        // AGENTS_TODO 5.7ad: the other two lose data, this one produces a wrong answer.
        //
        // WARN, not ERROR, and once per distinct failure rather than per call -- this runs
        // on the Aimbot's per-player, per-frame scan, so an unconditional logger::warn here
        // would be a per-frame flood on exactly the build that is already broken.
        Il2CppObjectInstance player(player_obj);
        // Resolved into a local and tested, not invoked inline. See the note at
        // get_scope_zoom: a miss here is a call to 0x0, and both of these run on
        // the Aimbot's per-player, per-frame path.
        const auto get_hands_fn =
            player.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_HandsController", 0);
        if (!get_hands_fn)
        {
            static std::atomic<int> s_warned{ 0 };
            if (s_warned.fetch_add(1, std::memory_order_relaxed) < 3)
                logger::warn("try_is_btr_by_weapon: get_HandsController did not resolve --"
                             " returning \"not a BTR\", which callers read as a real answer"
                             " (a BTR would be misclassified and started on by the Aimbot)");
            return false;
        }
        Il2CppObject* hands_controller = get_hands_fn(player_obj);
        if (!hands_controller || !hands_controller->klass) return false;

        // strstr straight onto the const char*. This built a std::string per player
        // per frame purely to run two substring searches over it, and the Aimbot's
        // target scan asks this once per alive player per frame. std::string::find is
        // the same search; strstr just does not allocate first.
        const char* controller_name = hands_controller->klass->name;
        if (controller_name
            && (strstr(controller_name, "Stationary") || strstr(controller_name, "BTR")))
            return true;

        Il2CppObject* weapon_item = nullptr;
        if (const MethodInfo* get_item = il2utils::resolve_method(hands_controller->klass, "get_Item", 0))
        {
            using get_item_fn = Il2CppObject* (*)(Il2CppObject*);
            weapon_item = il2utils::bind_method<get_item_fn>(get_item)(hands_controller);
        }
        if (!weapon_item)
            weapon_item = try_get_field_object(hands_controller, "Item");
        if (!weapon_item)
            return false;

        Il2CppObjectInstance weapon(weapon_item);
        const auto get_template_fn =
            weapon.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_Template", 0);
        if (!get_template_fn)
        {
            // Same reasoning as get_HandsController above: false is a claim here, not a
            // gap. Warned on the same capped counter so a broken build produces two lines,
            // not one per player per frame.
            static std::atomic<int> s_warned{ 0 };
            if (s_warned.fetch_add(1, std::memory_order_relaxed) < 3)
                logger::warn("try_is_btr_by_weapon: get_Template did not resolve --"
                             " returning \"not a BTR\", which callers read as a real answer");
            return false;
        }
        Il2CppObject* template_obj = get_template_fn(weapon_item);
        if (!template_obj) return false;

        // Cached per TEMPLATE, and that is the point of choosing this key rather than
        // the player. A weapon template is a shared, immutable asset object -- one per
        // weapon TYPE, referenced by every player holding that weapon -- so its
        // ShortName cannot change. Keying on the player instead would go stale the
        // moment that player swapped weapons, and a BTR that put a rifle down would
        // keep being excluded (or, worse, start being a target).
        //
        // thread_local for the same reason as the role store above: game thread and
        // render thread both reach this, and a torn read here is a wrong verdict.
        //
        // The empty read is returned WITHOUT caching. try_read_string_field gives {} on
        // a failed read, and weapon_short_name_is_btr("") is false -- so caching that
        // false would pin a transient read failure as a real "this is not a BTR".
    static ThreadLocalBox<std::unordered_map<const Il2CppObject*, bool>> s_btr_by_template;
        if (const auto cached = s_btr_by_template->find(template_obj); cached != s_btr_by_template->end())
            return cached->second;

        const std::string short_name = try_read_string_field(template_obj, "ShortName");
        if (short_name.empty()) return false;

        const bool is_btr = weapon_short_name_is_btr(short_name);
        s_btr_by_template->emplace(template_obj, is_btr);
        return is_btr;
    }

    // is_btr_bot() was removed: no callers. Its only live behaviour,
    // try_is_btr_by_weapon() above, is still reachable on its own.
    inline bool is_lootable_container_class_fast(Il2CppObject* obj) {
        if (!is_il2cpp_object_likely_valid(obj)) return false;
        return strstr(obj->klass->name, "LootableContainer") != nullptr;
    }

    // is_lootable_container_object() was removed: a bare one-line passthrough to
    // is_lootable_container_class_fast(), which every caller already used.
    inline bool is_container_object_alive(Il2CppObject* obj) {
        if (!is_lootable_container_class_fast(obj)) return false;

        Il2CppObject* game_object = unity::component_get_game_object(obj);
        if (!game_object) return false;

        return unity::gameobject_get_transform(game_object) != nullptr;
    }

    inline bool is_nested_compound_item(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_likely_valid(item_obj)) return false;
        const char* class_name = item_obj->klass->name;
        return strstr(class_name, "CompoundItem") != nullptr
            || strstr(class_name, "Inventory") != nullptr;
    }

    inline Il2CppObject* try_get_backing_field_object(Il2CppObject* obj, const char* backing_field,
        const char* plain_field = nullptr) {
        Il2CppObject* value = try_get_field_object(obj, backing_field);
        if (!value && plain_field) value = try_get_field_object(obj, plain_field);
        return value;
    }

    inline Il2CppArray* try_get_array_field(Il2CppObject* obj, const char* field_name) {
        if (!is_il2cpp_object_likely_valid(obj)) return nullptr;

        const FieldInfo* field = il2utils::resolve_field(obj->klass, field_name);
        if (!field) return nullptr;

        const UINT64 field_addr = reinterpret_cast<UINT64>(obj) + field->offset;
        if (!is_readable_address_cached(reinterpret_cast<void*>(field_addr), sizeof(Il2CppArray*)))
            return nullptr;

        Il2CppArray* arr = nullptr;
        if (!il2utils::try_read_field<Il2CppArray*>(obj, field, arr))
            return nullptr;
        if (!arr || !is_readable_address_cached(arr, sizeof(Il2CppArray))) return nullptr;
        if (arr->max_length > 256) return nullptr;
        return arr;
    }

    inline int try_get_list_count(Il2CppObject* list_obj) {
        if (!list_obj || !list_obj->klass) return 0;

        const FieldInfo* size_field = il2utils::resolve_field(list_obj->klass, "_size");
        if (size_field)
        {
            int size = 0;
            if (il2utils::try_read_field<int>(list_obj, size_field, size) && size >= 0)
                return size;
        }

        Il2CppObjectInstance list_inst(list_obj);
        const auto get_count = list_inst.get_method<int (*)(Il2CppObject*)>("get_Count", 0);
        if (!get_count) return 0;
        return get_count(list_obj);
    }

    inline void append_list_items(Il2CppObject* list_obj, std::vector<Il2CppObject*>& out,
        const int max_items = 128) {
        if (!list_obj) return;

        auto* list = reinterpret_cast<unity::list*>(list_obj);
        if (!list || !list->m_p_list_array) return;

        const int count = (std::min)(try_get_list_count(list_obj), max_items);
        const int limit = static_cast<int>(list->m_p_list_array->max_length);
        if (limit <= 0 || limit > 512) return;

        const size_t bytes_needed = static_cast<size_t>(limit) * sizeof(Il2CppObject*);
        if (!is_readable_address_cached(&list->m_p_list_array->data, bytes_needed)) return;

        for (int i = 0; i < count && i < limit; ++i)
        {
            Il2CppObject* item_obj = reinterpret_cast<Il2CppObject**>(&list->m_p_list_array->data)[i];
            if (is_il2cpp_object_likely_valid(item_obj)) out.push_back(item_obj);
        }
    }

    inline void collect_compound_items_recursive(Il2CppObject* compound_item, std::vector<Il2CppObject*>& out,
        const int depth = 0) {
        if (!is_il2cpp_object_likely_valid(compound_item) || depth > 3
            || static_cast<int>(out.size()) >= 256) return;

        if (Il2CppArray* grids = try_get_array_field(compound_item, "Grids"))
        {
            const size_t grid_count = (std::min)(grids->max_length, static_cast<size_t>(16));
            const auto grid_elems = il2cpp_array_range<Il2CppObject*>(grids, static_cast<size_t>(16));
            for (size_t i = 0; i < grid_elems.size(); ++i)
            {
                Il2CppObject* grid = grid_elems[i];
                if (!is_il2cpp_object_likely_valid(grid)) continue;

                Il2CppObject* collection = try_get_backing_field_object(
                    grid, "<ItemCollection>k__BackingField", "ItemCollection");
                if (!collection) continue;

                append_list_items(
                    try_get_field_object(collection, "ItemsList"), out, 128);
            }
        }

        if (Il2CppArray* slots = try_get_array_field(compound_item, "Slots"))
        {
            const size_t slot_count = (std::min)(slots->max_length, static_cast<size_t>(32));
            const auto slot_elems = il2cpp_array_range<Il2CppObject*>(slots, static_cast<size_t>(32));
            for (size_t i = 0; i < slot_elems.size(); ++i)
            {
                Il2CppObject* slot = slot_elems[i];
                if (!is_il2cpp_object_likely_valid(slot)) continue;

                Il2CppObject* contained = try_get_backing_field_object(
                    slot, "<ContainedItem>k__BackingField", "ContainedItem");
                if (!is_il2cpp_object_likely_valid(contained)) continue;

                out.push_back(contained);
                if (is_nested_compound_item(contained))
                    collect_compound_items_recursive(contained, out, depth + 1);
            }
        }
    }

    // What a just-created item's stack slots hold, for item_contents::came_empty.
    //
    // The two paths below are the WHOLE set of stack-slot carriers in this game
    // build: AmmoBoxTemplate.StackSlots (AmmoBox) and MagazineTemplate.Cartridges
    // (Magazine). CylinderMagazine overrides both Count and MaxCount to mean its
    // camoras instead (CylinderMagazine.txt:443/751), so reading Cartridges on a
    // revolver would describe a container the class does not use -- branching on
    // get_Camoras first is what keeps that from being a false warning.
    //
    // Every read fails closed: a getter that does not resolve yields no records,
    // a failed capacity read is -1, a failed Count is -1, and came_empty() treats
    // both as unknown. The lookups are silent (log_fail=false) because most
    // templates have no stack slot at all, and a warning per spawn would be noise.
    namespace detail {
        // The 2026-11-03 lesson (StackSlot.GetMaxAddCount NRE, which killed
        // whole spawn blocks between two log lines): any managed call can
        // throw on a hostile template. POD-only arguments so __try is legal
        // (MSVC C2712); the handler may build strings.
        inline int guarded_stack_count(Il2CppObject* slot) {
            Il2CppObjectInstance inst(slot);
            const auto fn = inst.get_method<int (*)(Il2CppObject*)>("get_Count", 0, false);
            if (!fn) return -1;
            // The handler sets POD only: __try is illegal in a function that
            // needs object destruction anywhere, handler included (crash_probe.h
            // line 979, MSVC C2712). The log line is built after the __except.
            int result = -1;
            bool threw = false;
            __try {
                result = fn(slot);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                threw = true;
            }
            if (threw)
                logger::warn("item contents: the game threw inside StackSlot.get_Count "
                    "-- the slot's count is unknown, not zero");
            return result;
        }
    }

    inline std::vector<item_contents::stack_slot> read_item_stack_slots(Il2CppObject* item) {
        std::vector<item_contents::stack_slot> out;
        if (!is_il2cpp_object_likely_valid(item) || !item->klass) return out;

        // Cylinder magazines first: their Count is "camoras holding a round" and
        // their MaxCount is the camora array length, which is what the report for
        // one of these has to say.
        {
            using array_getter = Il2CppArray* (*)(Il2CppObject*, const MethodInfo*);
            const MethodInfo* mi = nullptr;
            const array_getter get_camoras = il2utils::get_method<array_getter>(
                item->klass, "get_Camoras", 0, /*log_fail=*/false, true, &mi);
            if (get_camoras)
            {
                Il2CppArray* camoras = get_camoras(item, mi);
                if (!camoras || !is_readable_address_cached(camoras, sizeof(Il2CppArray))
                    || camoras->max_length > 256)
                    return out;

                item_contents::stack_slot slot;
                slot.id = "camoras";
                slot.capacity = static_cast<int>(camoras->max_length);
                const auto camora_elems = il2cpp_array_range<Il2CppObject*>(camoras, 32);
                for (size_t i = 0; i < camora_elems.size(); ++i)
                {
                    Il2CppObject* camora = camora_elems[i];
                    if (!is_il2cpp_object_likely_valid(camora)) continue;
                    if (try_get_backing_field_object(
                            camora, "<ContainedItem>k__BackingField", "ContainedItem"))
                        ++slot.count;
                }
                out.push_back(std::move(slot));
                return out;
            }
        }

        using object_getter = Il2CppObject* (*)(Il2CppObject*, const MethodInfo*);
        const MethodInfo* mi = nullptr;
        const object_getter get_cartridges = il2utils::get_method<object_getter>(
            item->klass, "get_Cartridges", 0, /*log_fail=*/false, true, &mi);
        if (!get_cartridges) return out;

        Il2CppObject* cartridges = get_cartridges(item, mi);
        if (!is_il2cpp_object_likely_valid(cartridges)) return out;

        item_contents::stack_slot slot;
        slot.id = try_read_string_field(cartridges, "<ID>k__BackingField");
        // StackSlot.MaxCount is a public readonly FIELD (StackSlot.cs:12, offset
        // 0x10) -- the same one AmmoBox.MaxCount returns.
        slot.capacity = try_get_field_int(cartridges, "MaxCount");
        // The slot's own accessor, because it SUMS StackObjectsCount over the
        // items in the slot (StackSlot.txt:152): 0/120 is "no rounds", not "no
        // item". -1 on a miss, which came_empty() reads as unknown. GUARDED:
        // the accessor enumerates the slot's items, and that enumeration is
        // exactly where the 2026-11-03 box templates threw.
        slot.count = detail::guarded_stack_count(cartridges);
        out.push_back(std::move(slot));
        return out;
    }

    inline Il2CppObject* try_get_container_item_owner(Il2CppObject* container_obj) {
        return try_get_field_object(container_obj, "ItemOwner");
    }

    inline Il2CppObject* try_get_controller_root_item(Il2CppObject* item_owner) {
        if (!item_owner) return nullptr;

        Il2CppObject* root_item = try_get_field_object(item_owner, "<RootItem>k__BackingField");
        if (root_item) return root_item;

        Il2CppObjectInstance owner_inst(item_owner);
        const auto get_root = owner_inst.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_Root", 0);
        if (get_root) return get_root(item_owner);
        return nullptr;
    }

    inline bool is_lootable_container_valid(Il2CppObject* obj) {
        if (!obj || !obj->klass || !obj->klass->name) return false;

        Il2CppObject* item_owner = try_get_container_item_owner(obj);
        if (!item_owner) return false;
        return try_get_controller_root_item(item_owner) != nullptr;
    }

    // Did the game actually put a container HERE, or is this just an unused prefab in the scene?
    //
    // unity::find_objects_of_type returns every LootableContainer COMPONENT that exists in the
    // loaded scene, and every map ships far more container prefabs than one raid uses. The loot
    // spawner rolls a subset of them. The un-rolled ones have a live component -- position,
    // renderer, everything -- and nothing about the object distinguishes them from a real
    // container, which is why they drew as ghosts: boxes marked on the map where nothing is.
    //
    // Three things make a container real. All read from dump.cs 1.2.0.0,
    // EFT.Interactive.LootableContainer:
    //
    //     public ItemController ItemOwner;   // 0x178
    //     public bool IsAlwaysLootable;      // 0x1A8
    //     public bool IsAlwaysSpawn;         // 0x1A9
    //
    //   * ItemOwner      -- Init(ItemController) assigns it, and Init runs only for a container
    //                       the spawner rolled. The ordinary case.
    //   * IsAlwaysSpawn  -- [HideInInspector] prefab flag; never behind a roll.
    //   * IsAlwaysLootable -- [HideInInspector] prefab flag; always lootable.
    //
    // The two flags are ONE BYTE bools at 0x1A8/0x1A9, adjacent to each other and to
    // _isConverted at 0x1AA. They are read a byte at a time on purpose: a four-byte read would
    // swallow the neighbouring fields and report a flag as set because of the field after it.
    inline bool is_container_actually_placed(Il2CppObject* container_obj) {
        if (!is_il2cpp_object_likely_valid(container_obj)) return false;

        // ItemOwner is a reference field; any non-null value means Init() ran.
        if (try_get_container_item_owner(container_obj)) return true;

        for (const char* flag : { "IsAlwaysSpawn", "IsAlwaysLootable" })
        {
            const FieldInfo* field = cached_field(container_obj->klass, flag);
            if (!field) continue;
            uint8_t flag_value = 0;
            if (il2utils::try_read_field<uint8_t>(container_obj, field, flag_value) && flag_value)
                return true;
        }
        return false;
    }

    // Item.CurrentAddress -- the ItemAddress saying where this item currently sits,
    // or null when nothing owns it.
    //
    // READ AS A FIELD, NEVER THROUGH get_Parent(). Item (dump.cs:456093, build
    // 120047965) declares `private ItemAddress <CurrentAddress>k__BackingField; // 0x50`
    // at 456116 and exposes it twice over -- `public ItemAddress CurrentAddress { get;
    // set; }` at 456167 and `public ItemAddress Parent { get; }` at 456168 -- and
    // Item.txt:4474-4587 shows the two are NOT the same call: get_CurrentAddress is a
    // bare `mov rax,[rcx+50h] / ret`, while get_Parent is that read followed by
    // `test rax,rax / je <throw>` whose throw builds
    // Exception("Trying to get parent of an item that doesn't have a parent: " + name)
    // (the String.Concat is at Item.txt:4569).
    // Detached is precisely the state a caller here wants to observe, so get_Parent
    // throws on every success -- and a managed throw crossing into a native frame
    // arrives as 0xE06D7363, which ended the process on the 2026-10-15 container
    // loot-teleport attempt.
    inline Il2CppObject* try_get_item_current_address(Il2CppObject* item_obj) {
        return try_get_backing_field_object(item_obj, "<CurrentAddress>k__BackingField",
            "CurrentAddress");
    }

    enum class detach_result { detached, already_detached, refused, faulted };

    namespace detail {
        // ItemAddress.Remove(Item item, bool simulate) -> OperationResult<ContainerRemoveResult>.
        //
        // THE ABI, read off the callees rather than assumed. The return is a 16-byte
        // struct delivered through a hidden pointer, so the native signature carries one
        // more parameter than the C# one:
        //
        //   GridItemAddress.txt:640-651  push rbx / mov rdx,[rdx+28h] (this->Grid,
        //                                dump.cs:468896 declares it at 0x28) /
        //                                mov rbx,rcx / movups xmm0,[rax] /
        //                                movups [rbx],xmm0
        //   SlotItemAddress.txt:526-533  mov rdx,[rdx+18h] (this->Slot, 0x18) /
        //                                movzx eax,r9b (simulate)
        //   OwnerItself.txt:355-360      mov rbp,rcx / mov r14,rdx / mov rdi,r8 /
        //                                movzx esi,r9b
        //
        // i.e. (retbuf=rcx, this=rdx, item=r8, simulate=r9, MethodInfo*). Note this is
        // NOT reachable through Il2CppObjectInstance::call_or_void, which always puts
        // `this` in the first parameter slot.
        //
        // THE RESULT BUFFER IS NEVER READ. Success is established by re-reading
        // CurrentAddress, because every one of the three branches nulls it on the
        // success path. Verified per branch, not assumed -- a strategy that was wrong
        // here would report `refused` for every successful detach and leave the item out
        // of its container and out of the world, which is the orphan this exists to
        // avoid:
        //
        //   grid   GridItemAddress.Remove -> Grid.Remove (Grid.txt:5382) ->
        //          Grid.RemoveInternal (5464), which at raw 5590-5593 does
        //          `lea rcx,[rdi+50h] / mov [rdi+50h],rbp` with rbp zeroed and rdi the
        //          item, then the tracked-store barrier at 0x18050C030.
        //   slot   Slot.RemoveItemInternal (Slot.txt:6731), `mov [rsi+50h],r14` at 6976.
        //   self   OwnerItself.Remove, `lea rcx,[rdi+50h] / mov qword ptr [rdi+50h],0`
        //          at OwnerItself.txt:373-374.
        //
        // A removal the game refuses -- Grid's ItemNotInGridError, say -- leaves it set.
        // Modelling OperationResult's explicit layout to learn that would be more code
        // and less trustworthy than one field read.
        //
        // DO NOT "RE-VERIFY" THIS BY GREPPING THE ISIL SECTIONS FOR CurrentAddress. It
        // finds nothing in Grid.txt and nothing in OwnerItself.txt, and the conclusion it
        // invites -- that only Slot nulls the field, so the check is unsound -- is wrong.
        // Grid's store IS in that file's ISIL section, at offset 235 / line 5852, rendered
        // as `Move [simulate @ r8 (System.Boolean)+50], 0`: the annotator lost track of
        // which value r8 held and named a bool you cannot index. OwnerItself's is not in
        // its ISIL section at all. AGENTS.md says the raw `Disassembly:` block is
        // authoritative and the `ISIL:` one annotates survivors by guess; this is that,
        // and it cost a full re-derivation to find out.
        //
        // SIZE, CHECKED TWO WAYS. dump.cs:208019 declares
        // `struct OperationResult<TValue> { readonly TValue Value; readonly Error
        // <Error>k__BackingField; }`, and both members are reference types for this
        // instantiation (ContainerRemoveResult is a class at dump.cs:471125, Error an
        // abstract class at 207784), so 8 + 8 = 16. GridItemAddress.Remove agrees:
        // `movups xmm0,[rax] / movups [rbx],xmm0` copies the inner result into the
        // caller's buffer as one 16-byte SSE move.
        //
        // "PROTECTED" IS NOT ENFORCED HERE, which is worth knowing before assuming a
        // refusal covers it. The five concrete address classes are all `private sealed`
        // empty markers -- Grid.ProtectedGridItemAddress (dump.cs:449664),
        // ReferenceGrid.ReferenceItemAddress (450291), Slot.ProtectedSlotItemAddress
        // (450956), StackSlot.ProtectedStackSlotItemAddress (451697),
        // ItemController.ProtectedOwnerItself (467561) -- declaring no members at all, so
        // they inherit their base's Remove verbatim, and that base body is a pure
        // forwarder: `mov rdx,[rdx+28h]` then `call Grid.Remove`, with no protection
        // check anywhere in it. Protection is the CALLER's business. A detach this code
        // performs on a protected slot can therefore succeed, and the caller must not
        // read `refused` as "the game protected this".
        //
        // No destructible object in this frame, so the caller may wrap it in __try.
        inline detach_result detach_item_call(Il2CppObject* address, Il2CppObject* item_obj) {
            using remove_fn = void (*)(void* retbuf, Il2CppObject* self, Il2CppObject* item,
                bool simulate, const MethodInfo* method);

            alignas(16) unsigned char result_buffer[16] = {};
            const MethodInfo* mi = nullptr;
            // Exact arity and no any-argc fallback: every ItemAddress subclass
            // (ProxyItemAddress, OwnerItself, SlotItemAddress, StackSlotItemAddress,
            // GridItemAddress, CollectiveItemAddress -- dump.cs 468760, 468796, 468844,
            // 468883, 468925, 472846) overrides Remove(Item, bool) and nothing else on
            // them is named Remove, so a miss is a real miss worth a log line rather than
            // a silent call to the wrong arity. Exactly two other classes in the whole
            // assembly declare a same-shaped Remove(Item, bool) -- Grid (450082) and
            // StackSlot (451790) -- and neither is an ItemAddress, so CurrentAddress can
            // never hold one. (All these dump.cs line numbers are build 120047965;
            // re-derive them from GameDump/<build>/dump.cs rather than trusting them.)
            const remove_fn fn = il2utils::get_method<remove_fn>(address->klass, "Remove", 2,
                /*log_fail=*/true, /*allow_any_argc=*/false, &mi);
            if (!fn || !mi) return detach_result::refused;

            fn(result_buffer, address, item_obj, /*simulate=*/false, mi);
            return try_get_item_current_address(item_obj)
                ? detach_result::refused
                : detach_result::detached;
        }

        // SEH-guarded, and the throw site is not hypothetical: GridItemAddress.Remove
        // opens `mov rdx,[rdx+28h] / test rdx,rdx / je <Newobj NullReferenceException>`
        // (GridItemAddress.txt, "Remove(Item, Boolean)" disassembly), so an address whose
        // Grid is already null throws, and an uncaught managed throw reaching a native
        // frame is 0xE06D7363 and a dead process. The __try frame holds nothing
        // destructible (AGENTS.md, MSVC traps); everything that does lives in the caller
        // above it.
        inline detach_result detach_item_guarded(Il2CppObject* address, Il2CppObject* item_obj) {
            __try {
                return detach_item_call(address, item_obj);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return detach_result::faulted;
            }
        }

        struct item_operation_result {
            Il2CppObject* value = nullptr;
            Il2CppObject* error = nullptr;
        };
        static_assert(sizeof(item_operation_result) == 16);

        inline bool add_item_call(Il2CppObject* address, Il2CppObject* item_obj) {
            using add_fn = item_operation_result* (*)(item_operation_result*, Il2CppObject*,
                Il2CppObject*, bool, const MethodInfo*);
            item_operation_result result{};
            const MethodInfo* mi = nullptr;
            const add_fn fn = il2utils::get_method<add_fn>(address->klass, "Add", 2,
                false, false, &mi);
            if (!fn || !mi) return false;
            fn(&result, address, item_obj, false, mi);
            // OperationResult's own success test: a value and no error. The address is
            // deliberately NOT compared -- Add may legitimately hand the item a nested
            // address object, and a stricter check here would report a refused throw as
            // ORPHANED when the item is back in its container.
            return result.value && !result.error;
        }

        inline bool add_item_guarded(Il2CppObject* address, Il2CppObject* item_obj) {
            __try {
                return add_item_call(address, item_obj);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    }

    // Detach an item from whatever grid, slot or stack holds it, so that it can be
    // handed to GameWorld.ThrowItem.
    //
    // WHY DETACHING IS NOT OPTIONAL. ThrowItem wraps whatever it is given in a
    // `new ItemController(item, ...)` -- GameWorld.txt ISIL offsets 94 and 102 -- and
    // performs no ownership check of any kind. An item still sitting in a crate
    // therefore ends up with two owners: the crate's grid keeps it and the new ground
    // loot claims it too, so every button press would add another copy of the same
    // Item. That is the duplication the reverted 2026-10-15 attempt shipped.
    // The detach, AND THE ADDRESS IT DETACHED FROM.
    //
    // The address is handed back because it is the ONLY thing that can put the
    // item back: ItemAddress.Add(Item, bool) is the same call the game makes to
    // put a stack INTO a place, and the place is the address the item came out
    // of. A detach that does not keep its address cannot be undone.
    //
    // Which matters because of the ORPHAN: the container path has to detach
    // before it throws (ThrowItem performs no ownership check, so an item still
    // in a crate would end up with two owners), and if the throw is then REFUSED
    // the item is out of its container and nowhere else. That is the ghost.
    inline detach_result detach_item_from_owner(Il2CppObject* item_obj,
        Il2CppObject** out_address = nullptr) {
        if (out_address) *out_address = nullptr;
        if (!is_il2cpp_object_likely_valid(item_obj)) return detach_result::refused;
        Il2CppObject* address = try_get_item_current_address(item_obj);
        if (!address) return detach_result::already_detached;
        if (!is_il2cpp_object_likely_valid(address)) return detach_result::refused;
        const detach_result r = detail::detach_item_guarded(address, item_obj);
        if (r == detach_result::detached && out_address) *out_address = address;
        return r;
    }

    inline bool reattach_item_to_address(Il2CppObject* address, Il2CppObject* item_obj) {
        if (!is_il2cpp_object_likely_valid(address)
            || !is_il2cpp_object_likely_valid(item_obj)) return false;
        return detail::add_item_guarded(address, item_obj);
    }

    inline Il2CppObject* try_get_item_template(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_likely_valid(item_obj)) return nullptr;
        return try_get_backing_field_object(item_obj, "<Template>k__BackingField", "Template");
    }

    inline bool is_inventory_item_valid(Il2CppObject* item_obj) {
        return try_get_item_template(item_obj) != nullptr;
    }

    inline int try_get_item_stack_count(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_likely_valid(item_obj)) return 1;

        // Hot path (per loot item per scan) — cached klass-keyed lookup (audit 09-25).
        const FieldInfo* field = cached_field(item_obj->klass, "StackObjectsCount");
        if (!field) return 1;

        const UINT64 field_addr = reinterpret_cast<UINT64>(item_obj) + field->offset;
        if (!is_readable_address_cached(reinterpret_cast<void*>(field_addr), sizeof(int))) return 1;

        int count = 1;
        if (!il2utils::try_read_field<int>(item_obj, field, count)) return 1;
        return count;
    }

    inline int try_get_item_stack_max(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_likely_valid(item_obj)) return 1;

        Il2CppObject* template_obj = try_get_item_template(item_obj);
        if (!template_obj) return 1;

        const FieldInfo* field = cached_field(template_obj->klass, "StackMaxSize");
        if (!field) return 1;

        const UINT64 field_addr = reinterpret_cast<UINT64>(template_obj) + field->offset;
        if (!is_readable_address_cached(reinterpret_cast<void*>(field_addr), sizeof(int))) return 1;

        int max_size = 1;
        if (!il2utils::try_read_field<int>(template_obj, field, max_size)) return 1;
        return max_size > 0 ? max_size : 1;
    }

    namespace detail {
        inline int stack_merge_call(Il2CppObject* target_item, Il2CppObject* source_item) {
            using owner_fn = Il2CppObject* (*)(Il2CppObject*, const MethodInfo*);
            using merge_fn = item_operation_result* (*)(item_operation_result*, Il2CppObject*,
                Il2CppObject*, Il2CppObject*, bool, const MethodInfo*);
            using events_fn = void (*)(Il2CppObject*, Il2CppObject*, int, const MethodInfo*);
            using rollback_fn = void (*)(Il2CppObject*, const MethodInfo*);
            const int before = try_get_item_stack_count(target_item);
            const int source_count = try_get_item_stack_count(source_item);
            const int maximum = try_get_item_stack_max(target_item);
            if (before <= 0 || source_count <= 0 || maximum <= 1
                || static_cast<int64_t>(before) + source_count > maximum) return 0;
            Il2CppObject* source_address = try_get_item_current_address(source_item);
            Il2CppObject* target_address = try_get_item_current_address(target_item);
            if (!source_address || !target_address) return 0;

            Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
            const Il2CppClass* item_class = il2utils::resolve_class(image, "EFT.InventoryLogic", "Item");
            const Il2CppClass* controller_class = il2utils::resolve_class(image,
                "EFT.InventoryLogic", "ItemController");
            const Il2CppClass* manipulator_class = il2utils::resolve_class(image,
                "EFT.InventoryLogic", "ItemManipulator");
            const Il2CppClass* result_class = il2utils::resolve_class(image,
                "EFT.InventoryLogic", "MergeResult");
            if (!item_class || !controller_class || !manipulator_class || !result_class) return 0;
            const MethodInfo* owner_mi = nullptr;
            const MethodInfo* merge_mi = nullptr;
            const MethodInfo* events_mi = nullptr;
            const MethodInfo* rollback_mi = nullptr;
            const owner_fn get_owner = il2utils::get_method<owner_fn>(item_class,
                "get_Owner", 0, false, false, &owner_mi);
            const merge_fn merge = il2utils::get_method<merge_fn>(manipulator_class,
                "Merge", 4, false, false, &merge_mi);
            const events_fn raise_events = il2utils::get_method<events_fn>(result_class,
                "RaiseEvents", 2, false, false, &events_mi);
            // Optional: a missing RollBack does not block the merge, it only removes
            // the ability to undo one that half-executed.
            const rollback_fn roll_back = il2utils::get_method<rollback_fn>(result_class,
                "RollBack", 0, false, false, &rollback_mi);
            if (!get_owner || !merge || !raise_events) return 0;
            Il2CppObject* controller = get_owner(source_item, owner_mi);
            if (!is_il2cpp_object_likely_valid(controller)) return 0;
            const Il2CppClass* owner_class = controller->klass;
            while (owner_class && owner_class != controller_class) owner_class = owner_class->parent;
            if (!owner_class) return 0;

            constexpr int begin = 0, succeed = 1, failed = 2;
            item_operation_result planned{};
            merge(&planned, source_item, target_item, controller, true, merge_mi);
            if (planned.error || !planned.value) return 0;
            // Merge(false) mutates immediately; Execute() would perform it a second time.
            raise_events(planned.value, controller, begin, events_mi);
            if (try_get_item_stack_count(target_item) != before
                || try_get_item_stack_count(source_item) != source_count
                || try_get_item_current_address(source_item) != source_address
                || try_get_item_current_address(target_item) != target_address) {
                raise_events(planned.value, controller, failed, events_mi);
                return 0;
            }
            item_operation_result actual{};
            merge(&actual, source_item, target_item, controller, false, merge_mi);
            if (actual.error || !actual.value
                || try_get_item_stack_count(source_item) != 0
                || try_get_item_current_address(source_item)
                || static_cast<int64_t>(try_get_item_stack_count(target_item)) !=
                    static_cast<int64_t>(before) + source_count) {
                // A merge that applied its transfer and then failed a check is the one
                // state that could DUPLICATE units: the caller sees 0 and throws the
                // source, whose count has already been added to the target. The game's
                // own recovery for this is MergeResult.RollBack, which undoes the
                // recorded transfer/remove; without it, returning 0 is still better
                // than pretending the merge worked.
                if (actual.value && roll_back && rollback_mi)
                    roll_back(actual.value, rollback_mi);
                raise_events(actual.value ? actual.value : planned.value, controller,
                    failed, events_mi);
                return 0;
            }
            raise_events(actual.value, controller, succeed, events_mi);
            return source_count;
        }

        inline int stack_merge_guarded(Il2CppObject* target_item, Il2CppObject* source_item) {
            __try {
                return stack_merge_call(target_item, source_item);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }
    }

    inline int merge_item_into(Il2CppObject* target_item, Il2CppObject* source_item) {
        if (!is_il2cpp_object_likely_valid(target_item)
            || !is_il2cpp_object_likely_valid(source_item)
            || target_item == source_item) return 0;
        return detail::stack_merge_guarded(target_item, source_item);
    }

    // ---- Active-quest item filter ------------------------------------------
    // ItemTemplate.QuestItem is a static template flag — it cannot tell whether
    // the quest the item belongs to is still active, so completed/never-taken
    // quests leave "bogus" quest loot on the map (user report 2026-09-25). This
    // cache holds the item template ids targeted by the player's STARTED quests
    // (ConditionFindItem / ConditionHandoverItem / ConditionCompletableItem
    // `target` arrays); quest loot whose id is not in the set is stale.
    inline std::unordered_set<std::string> g_active_quest_item_ids;
    // THE COMPLETED TARGETS, and they are the reason the template flag can be
    // trusted again.
    //
    // ItemTemplate.QuestItem is a STATIC flag: it stays set on an item whose
    // objective the player already handed in, so trusting it alone marked and
    // teleported ghosts (2026-10-23). The answer then was to trust membership
    // ONLY, which over-corrected: measured 2026-10-31 13:56:01, 246 condition
    // ids of which only 43 are known item templates, and a press over 1816 items
    // matched ZERO of them (`quest probe: seen 1816 in-set 0 of set-size 246`).
    //
    // So the rule is now the other one: the flag is an INCLUSION signal, and a
    // completed target is the EXCLUSION. This set is that exclusion, written by
    // the same walk that decides what is active -- it is the ids of conditions
    // already satisfied, read from CompletedConditions, the progress checker,
    // IsConditionDone and Profile.GetTaskConditionCounter.
    inline std::unordered_set<std::string> g_completed_quest_item_ids;
    // THE HANDBOOK CATEGORIES A STARTED QUEST ASKS FOR, carried as categories.
    //
    // Quest conditions name a handbook category as often as they name a template:
    // "Burnables", "Savage", "common household items". Expanding one into item
    // ids would be a ~4000-row materialisation on the game thread -- and the one
    // attempt at that (2026-10-18) cost ~2M string allocations per refresh and
    // found nothing, because it looked the category id up in the ITEM dictionary.
    //
    // So the category is carried here, as the handbook's own id, and the question
    // is answered per item at predicate time by walking that item's category and
    // its parents (handbook_category_is_targeted). Two hash lookups per item, no
    // materialisation.
    inline std::unordered_set<std::string> g_active_quest_categories;
    // THE PLAYER'S QUESTS THAT NAME ITEMS, for the sidequest picker.
    //
    // The picker needs the player's quests BY NAME, and the game does not hand
    // that over: a quest's name is a localisation key ("<id> name"), and the
    // quest book holds the quest's template id. So this is the join, published
    // by the quest source -- which is the walk that already reads every quest's
    // id and every quest's status.
    //
    // The item count is the TABLE's count, not the live walk's: the table
    // carries the sidequest's expanded category, which the live walk could not
    // expand. A quest whose count is zero names no items and is not listed.
    //
    // PUBLISHED, not a plain global: the list is written on the game thread
    // and read on the render thread, and a vector being reallocated under a
    // reader is a crash rather than a stale value. The snapshot is swapped
    // whole, so a reader holds a list nothing is writing to.
    struct player_quest_entry {
        std::string id;          // the quest's template id
        std::string name;        // its localised name, or the id when it has none
        size_t item_count = 0;   // how many items the table says it wants
    };
    inline std::atomic<std::shared_ptr<const std::vector<player_quest_entry>>> g_player_item_quests;
    inline void publish_player_item_quests(std::shared_ptr<const std::vector<player_quest_entry>> list) {
        g_player_item_quests.store(std::move(list), std::memory_order_release);
    }
    inline std::shared_ptr<const std::vector<player_quest_entry>> player_item_quests_snapshot() {
        return g_player_item_quests.load(std::memory_order_acquire);
    }
    // THE SPAWNED SET, and it is separate because it has a different lifetime and a
    // different authority.
    //
    // g_active_quest_item_ids is what the player's STARTED QUESTS name, and it is
    // rebuilt from the quest conditions on a throttle. g_spawned_quest_item_ids is
    // what the GAME says it spawned as a quest item, read from
    // GameWorld.QuestItemsList.
    //
    // THEY DISAGREE, and the disagreement is the whole sidequest bug. Measured
    // 2026-10-20 14:38, 20 started quests:
    //
    //   our condition set knows 0 of the 6 quest items the game spawned
    //   our condition set: 1 id, from 1 ConditionCompletableItem
    //   all 6 of the game's are KNOWN ITEM TEMPLATES ("known templates 6")
    //
    // So the handover items are named by the game's own spawn table and by NO
    // condition we can see -- the 52 rejected strings are all non-item classes
    // (ConditionQuest=40, ConditionGlobalVariableValue=10, ConditionKills=2).
    //
    // SEPARATE, not merged into one set, because the condition refresh REBUILDS its
    // set from scratch on every throttle tick. Merging into it would have the
    // spawned ids wiped by the next refresh -- the same class of bug as the
    // raid-stamp keying comment above describes. Two sets with a union answer is
    // the shape that survives both writers.
    // THE HANDBOOK TABLE, and it is the thing the ESP dropdown, the loot
    // teleport filter and the quest-category expansion all read.
    //
    // Built once, when the probe finds the handbook (2026-10-20 18:37: "FOUND via
    // RagFair._handbook -- categories 90 items 5220"). The ids are the game's own:
    // Handbook.Items[i].Id is the item TEMPLATE id and Handbook.Items[i].ParentId is
    // the handbook CATEGORY id, which is the 597a... range the quest conditions
    // name.
    //
    // Why it is worth having, in the order the value arrives: a quest condition that
    // names a CATEGORY is asking for "a wide variety of items at once", and that is
    // the sidequest handover shape the quest teleport has been missing since
    // 2026-10-17. Expanding one is a lookup, not a guess.
    // THE HANDBOOK TABLE, as ONE immutable snapshot.
    //
    // It is published rather than mutated because it is written on the GAME thread
    // (the probe) and read on the RENDER thread (the dropdown rebuilds its labels
    // there). A map that is written under one thread and read under another is a
    // race, and the reader here is the one that would crash.
    //
    // The pattern is the one this codebase already uses for the item search's
    // matched set: build the whole thing, then swap the pointer. A reader that
    // took the old pointer keeps reading a table nobody is writing to.
    struct handbook_table {
        std::unordered_map<std::string, std::string> item_category;   // item id -> category id
        std::unordered_map<std::string, std::string> category_name;   // category id -> display name
        std::unordered_map<std::string, std::vector<std::string>> category_items;  // category id -> item ids
        // The categories in the GAME'S order, which is the order of the
        // Handbook.Categories array. The dropdown uses it, so the list is the
        // handbook's rather than an alphabetical accident.
        std::vector<std::string> category_order;
        // EACH CATEGORY'S OWN PARENT, and this is the level the quest conditions
        // name.
        //
        // The handbook's category tree is two deep: a top category ("Burnables",
        // "Common household items", "Savage") and, under it, the display
        // categories the player sees ("Дробовики" -- shotgun shells). The ITEMS
        // point at the DISPLAY categories, so the item -> category map is keyed
        // by those -- and the 2026-10-21 measurement said the quest's targets
        // were in neither list:
        //
        //   quest source: category targets -- expanded 0, no-table 0,
        //                     not-in-table 283, known-but-empty 0
        //   [not-in-table ids: 6a20540cf1b67a977cc5a088, ..., Savage, ...]
        //
        // 6a20... and "Savage" are the PARENTS. The table read the items'
        // parents and the categories' ids and never the categories' parents, so a
        // target at that level had nothing to expand into and every one of the
        // 283 was rejected as "not an item template".
        std::unordered_map<std::string, std::string> category_parent;
        // The items the PLAYER KNOWS -- the ones in Handbook.StructuredKnownItems.
        //
        // The handbook carries every item that EXISTS, and the ones the player
        // has not found are in the same array, marked by the node tree rather
        // than by their absence. So the set difference IS the "exists but the
        // player has not found it" set, and that is worth keeping: an item
        // catalogue that shows only what you have already found is a catalogue
        // of what you already knew.
        std::unordered_set<std::string> known_items;
        // EVERY item the handbook holds, known or not.
        //
        // Read from the node tree (Handbook.StructuredItems) rather than from
        // Handbook.Items, because which of the two is the full list is not
        // something to guess at: the difference between them IS the set of items
        // the player has not found, and the tree is the one that has both.
        std::unordered_set<std::string> all_items;
        // The Handbook instance itself, so the known-tree can be rebuilt without
        // a reboot. Handbook.UpdateProfile(Profile) is PUBLIC and rebuilds it,
        // so the reveal does not need the game restarted.
        Il2CppObject* handbook = nullptr;
    };

    inline std::atomic<std::shared_ptr<const handbook_table>> g_handbook_snapshot;

    inline void publish_handbook_table(std::shared_ptr<const handbook_table> table) {
        g_handbook_snapshot.store(std::move(table), std::memory_order_release);
    }

    inline std::shared_ptr<const handbook_table> handbook_table_snapshot() {
        return g_handbook_snapshot.load(std::memory_order_acquire);
    }
    inline std::unordered_set<std::string> g_spawned_quest_item_ids;
    // The union's size, cached because active_quest_item_id_count() is called per
    // item by the loot scan and the probes, and computing a union per call would be
    // O(n) per item.
    inline size_t g_quest_item_union_count = 0;
inline std::unordered_set<std::string> g_hideout_required_item_ids;

// HOW MANY OF EACH ARE STILL WANTED, because a SET cannot say "7 more".
//
// The hideout's item requirements carry a count: EFT.Hideout.ItemRequirement
// has TemplateId (0x48), UserItemsCount (0x54), IntCount (0x58) and BaseCount
// (0x5C), and read_upgrade_requirement reads all of them into need/have.
// The SET kept only the id, so "10 x Bolts, you have 3" became "Bolts are
// wanted" -- and the teleporter then moved every bolt it could find, seven
// more than the hideout asked for.
//
// The value is HOW MANY ARE STILL MISSING: need - have when the game has
// evaluated the stash, and need when it has not (the UserItemsCount < 0
// sentinel). A requirement whose need is not known is absent from the map,
// which is the honest answer: it is not shown as wanted by count.
inline std::unordered_map<std::string, int> g_hideout_required_item_counts;

// The OUTSTANDING requirement: the requirement less what the stash already
// holds. This is the number the ESP shows ("need 7").
//
// What the player is CARRYING IN THE RAID is deliberately NOT subtracted. The
// hideout is a profile-side goal, and a count that moved as loot crossed into a
// backpack read as the addon losing track of the requirement -- it also made
// the teleporter stop after "enough" had been carried, which is the opposite of
// what the button promises ("take all of this item"). The requirement is stable
// during a raid, so this label is too.
inline int hideout_outstanding_count(const std::string& template_id) {
    const auto it = g_hideout_required_item_counts.find(template_id);
    if (it == g_hideout_required_item_counts.end()) return 0;
    return it->second > 0 ? it->second : 0;
}
    inline ULONGLONG g_active_quest_ids_ms = 0;
    inline bool g_active_quest_ids_refreshed = false;

    // The item's HANDBOOK CATEGORY, or empty when the handbook does not know it.
    //
    // This is the axis the new dropdown filters on, and it is a CROSS-CUT of the
    // template-class taxonomy: "Instruments" is a handbook notion, not a class, and
    // an item's class says nothing about which handbook category it lands in.
    inline std::string handbook_category_of(const std::string& template_id) {
        if (template_id.empty()) return {};
        const auto table = handbook_table_snapshot();
        if (!table) return {};
        const auto found = table->item_category.find(template_id);
        return found == table->item_category.end() ? std::string{} : found->second;
    }

    // A quest condition's CATEGORY target, resolved to the handbook's own id -- or
    // empty when the string is not a category at all.
    //
    // The quest JSON spells a category three ways and all three are in the
    // 2026-10-21 measurement: the id ("6a20540cf1b67a977cc5a088"), the display
    // name ("Дробовики"), and the TOP category's name ("Savage", "Burnables")
    // which is the level the condition actually names. So: id first, then a name
    // compare over the 90-row table -- once per refresh, not per item.
    inline std::string handbook_category_id_for_target(const std::string& target) {
        if (target.empty()) return {};
        const auto table = handbook_table_snapshot();
        if (!table) return {};
        if (table->category_name.count(target) > 0) return target;
        for (const auto& pair : table->category_name)
        {
            if (pair.second == target) return pair.first;
        }
        return {};
    }

    // Is this item's handbook category -- or one of its PARENTS -- one the player's
    // quests ask for?
    //
    // The parent walk is the whole point: an item points at a DISPLAY category
    // ("Дробовики") and the condition names the top one ("Savage"), so comparing
    // the leaf alone answers "no" for every item in a category target. The
    // handbook's tree is two deep, and the loop is bounded anyway because a
    // malformed table must not spin.
    inline bool handbook_category_is_targeted(const std::string& item_category,
        const std::unordered_set<std::string>& targets) {
        if (item_category.empty() || targets.empty()) return false;
        const auto table = handbook_table_snapshot();
        if (!table) return false;
        std::string current = item_category;
        for (int depth = 0; depth < 8 && !current.empty(); ++depth)
        {
            if (targets.count(current) > 0) return true;
            const auto parent = table->category_parent.find(current);
            if (parent == table->category_parent.end()) break;
            current = parent->second;
        }
        return false;
    }

    // =========================================================================
    // THE HANDBOOK DUMP. One-shot, INFO, and it exists to settle a DESIGN
    // question with the game's own numbers: the Loot Teleporter offers two
    // category axes -- the eight template-class buckets (item_categories::loot)
    // and the game's own handbook shelves -- and whether the second can absorb
    // the first is a question about data, not taste.
    //
    // INFO rather than DEBUG because the Debug Log module is off by default, and
    // a dump nobody enabled cannot answer anything. Both halves run ONCE per
    // session: the probe is one-shot, and the cross-tab is behind a bool.
    //
    // THE SPLIT BETWEEN THE TWO IS A TIMING FACT, not a preference. The handbook
    // is often reached while the player is in the hideout, where the item
    // database does not exist yet -- that comes from ItemFactory at raid level
    // init. So the tree is dumped by the probe, which has the table in hand, and
    // the cross-tab waits for the first frame where BOTH the published handbook
    // and a non-empty item database exist (see the gate below).
    // =========================================================================

    // The tree: how deep it is, what each category holds, and which categories
    // are empty or unnamed. Printed in the game's own order, indented by depth,
    // so the two-level structure the quest conditions name is visible as shape.
    inline void log_handbook_tree(const handbook_table& table) {
        std::unordered_set<std::string> in_categories;
        in_categories.reserve(table.category_order.size() * 2);
        for (const auto& id : table.category_order) in_categories.insert(id);

        std::unordered_map<std::string, std::vector<std::string>> children;
        std::vector<std::string> roots;
        std::vector<std::string> stray_parents;
        size_t unnamed = 0;
        size_t empty = 0;
        for (const auto& id : table.category_order) {
            const auto pit = table.category_parent.find(id);
            const std::string parent =
                pit == table.category_parent.end() ? std::string{} : pit->second;
            if (parent.empty()) {
                roots.push_back(id);
            } else if (!in_categories.contains(parent)) {
                // A parent id the Categories array does not carry. The category is
                // printed as a root anyway -- it has to be somewhere -- and the
                // miss is named, because a silently promoted category reads as a
                // top level that is not one.
                roots.push_back(id);
                stray_parents.push_back(id + " -> " + parent);
            } else {
                children[parent].push_back(id);
            }
            if (table.category_name.find(id) == table.category_name.end()) ++unnamed;
            if (table.category_items.find(id) == table.category_items.end()) ++empty;
        }

        const auto name_of = [&table](const std::string& id) -> std::string {
            const auto it = table.category_name.find(id);
            return it == table.category_name.end() ? std::string("(unnamed)") : it->second;
        };
        const auto parent_of = [&table](const std::string& id) -> std::string {
            const auto it = table.category_parent.find(id);
            return it == table.category_parent.end() ? std::string{} : it->second;
        };
        const auto items_of = [&table](const std::string& id) -> size_t {
            const auto it = table.category_items.find(id);
            return it == table.category_items.end() ? 0 : it->second.size();
        };

        logger::info(std::format(
            "handbook tree: {} categor(ies) -- {} root(s), {} under a parent, "
            "{} unnamed, {} with no direct item(s) -- {} item row(s), {} item(s) in the node tree",
            table.category_order.size(), roots.size(),
            table.category_order.size() - roots.size(), unnamed, empty,
            table.item_category.size(), table.all_items.size()));

        std::function<void(const std::string&, int)> emit = [&](const std::string& id, int depth) {
            if (depth > 8) return; // a parent cycle is not expected; this bounds it anyway
            const std::string parent = parent_of(id);
            const auto cit = children.find(id);
            const size_t child_count = cit == children.end() ? 0 : cit->second.size();
            logger::info(std::format(
                "handbook tree:{}{} \"{}\" ({}) | parent {} | {} item(s) | {} child categor(ies)",
                std::string(static_cast<size_t>(depth) * 2, ' '),
                depth == 0 ? " [root]" : "",
                name_of(id), id,
                parent.empty() ? std::string("(none)")
                               : "\"" + name_of(parent) + "\" (" + parent + ")",
                items_of(id), child_count));
            if (cit == children.end()) return;
            for (const auto& child : cit->second) emit(child, depth + 1);
        };
        for (const auto& root : roots) emit(root, 0);

        if (!stray_parents.empty()) {
            std::string list;
            for (const auto& s : stray_parents) {
                if (!list.empty()) list += ", ";
                list += s;
            }
            logger::info(std::format(
                "handbook tree: {} categor(ies) name a parent that is NOT in Categories "
                "(printed as roots, child -> parent): {}", stray_parents.size(), list));
        }
        if (empty != 0) {
            std::string list;
            for (const auto& id : table.category_order) {
                if (items_of(id) != 0) continue;
                if (!list.empty()) list += ", ";
                list += "\"" + name_of(id) + "\" (" + id + ")";
            }
            logger::info("handbook tree: " + std::to_string(empty)
                + " categor(ies) with no items: " + list);
        }
        if (unnamed != 0) {
            std::string list;
            for (const auto& id : table.category_order) {
                if (table.category_name.find(id) != table.category_name.end()) continue;
                if (!list.empty()) list += ", ";
                list += id;
            }
            logger::info("handbook tree: " + std::to_string(unnamed)
                + " categor(ies) with no display name: " + list);
        }

        size_t no_row = 0;
        for (const auto& id : table.all_items)
            if (table.item_category.find(id) == table.item_category.end()) ++no_row;
        size_t row_not_in_tree = 0;
        for (const auto& row : table.item_category)
            if (!table.all_items.contains(row.first)) ++row_not_in_tree;
        logger::info(std::format(
            "handbook tree: {}/{} item(s) in the node tree carry a category row; "
            "{} item row(s) name an item the tree does not hold",
            table.all_items.size() - no_row, table.all_items.size(), row_not_in_tree));
    }

    // Where each class bucket's items actually sit in the handbook, and what the
    // handbook does not hold at all. The per-category lines are the decisive ones:
    // "Weapon parts & mods" reading all-`barter` is the class table saying nothing
    // useful, while the handbook shelf itself is exactly the bucket a player wants.
    inline void log_handbook_loot_crosstab(const handbook_table& table) {
        const auto db = game_items::current_snapshot();
        if (!db || db->index.empty()) return;

        constexpr size_t kBuckets = static_cast<size_t>(item_categories::loot::count);

        struct bucket_counts {
            size_t by_bucket[kBuckets]{};
            size_t not_in_db = 0;
            [[nodiscard]] size_t total() const {
                size_t t = not_in_db;
                for (const size_t n : by_bucket) t += n;
                return t;
            }
        };

        const auto add = [&db](bucket_counts& counts, const std::string& id) {
            const auto it = db->index.find(id);
            if (it == db->index.end()) { ++counts.not_in_db; return; }
            const size_t k = static_cast<size_t>(db->entries[it->second].loot_kind);
            if (k < kBuckets) ++counts.by_bucket[k];
        };

        // Only NON-ZERO buckets, so a line is readable at a glance. The two
        // non-enum outcomes are named rather than folded in: an item the class
        // table could not classify and an item the item db does not hold are
        // different gaps, with different fixes.
        const auto describe = [](const bucket_counts& c) {
            std::string s;
            for (size_t k = 1; k < kBuckets; ++k) {
                if (c.by_bucket[k] == 0) continue;
                if (!s.empty()) s += ' ';
                s += item_categories::loot_name(static_cast<item_categories::loot>(k));
                s += '=';
                s += std::to_string(c.by_bucket[k]);
            }
            const auto append = [&s](const char* key, const size_t n) {
                if (n == 0) return;
                if (!s.empty()) s += ' ';
                s += key;
                s += '=';
                s += std::to_string(n);
            };
            append("unmapped-class", c.by_bucket[0]);
            append("not-in-db", c.not_in_db);
            return s.empty() ? std::string("(none)") : s;
        };

        bucket_counts all;
        for (const auto& row : table.item_category) add(all, row.first);
        logger::info(std::format(
            "handbook/loot: item db {} entr(ies); {} of {} item row(s) resolved in the db "
            "(the rest are not-in-db): {}",
            db->entries.size(), all.total() - all.not_in_db, table.item_category.size(),
            describe(all)));

        // Per category, in the game's order, with its parent -- the parent is the
        // layer a two-level dropdown would group on.
        for (const auto& cid : table.category_order) {
            const auto hit = table.category_items.find(cid);
            if (hit == table.category_items.end() || hit->second.empty()) continue;
            bucket_counts c;
            for (const auto& id : hit->second) add(c, id);
            const auto name_it = table.category_name.find(cid);
            const std::string name =
                name_it == table.category_name.end() ? std::string("(unnamed)") : name_it->second;
            std::string parent = "(root)";
            const auto pit = table.category_parent.find(cid);
            if (pit != table.category_parent.end() && !pit->second.empty()) {
                const auto pn = table.category_name.find(pit->second);
                parent = "\"" + (pn == table.category_name.end() ? std::string("(unnamed)") : pn->second)
                    + "\" (" + pit->second + ")";
            }
            logger::info(std::format("handbook/loot \"{}\" ({}) | parent {} | {} item(s): {}",
                name, cid, parent, hit->second.size(), describe(c)));
        }

        // DOES THE HANDBOOK'S QUEST SHELF MEAN THE SAME THING AS THE TEMPLATE FLAG?
        // They are two unrelated mechanisms: the shelf is curated game data, while
        // `quest_item` is ItemTemplate.QuestItem, a static per-template flag. The
        // teleport filter that asks for quest items reads the FLAG (through the quest
        // target tables), so if the two disagree it cannot be handed to the shelf --
        // and the disagreement is measurable rather than arguable, because both
        // answers are already in hand here.
        //
        // Printed as a per-category ranking rather than one number for "the quest
        // shelf", because nothing here may assume which shelf that is: the display
        // name is localized and the id belongs to the game build, so a hardcoded
        // either would silently measure nothing on a different version.
        {
            const auto cat_name_of = [&table](const std::string& id) -> std::string {
                const auto it = table.category_name.find(id);
                return it == table.category_name.end() ? std::string("(unnamed)") : it->second;
            };
            size_t quest_total = 0;
            size_t quest_in_categories = 0;
            std::unordered_map<std::string, size_t> quest_by_category;
            for (const auto& e : db->entries) {
                if (e.node_type == game_items::NodeType::node || !e.quest_item) continue;
                ++quest_total;
                const auto cat = table.item_category.find(e.id);
                if (cat == table.item_category.end()) continue;
                ++quest_in_categories;
                ++quest_by_category[cat->second];
            }
            std::vector<std::pair<std::string, size_t>> ranked(
                quest_by_category.begin(), quest_by_category.end());
            std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
                if (a.second != b.second) return a.second > b.second;
                return a.first < b.first;
            });
            std::string line;
            for (const auto& [cid, count] : ranked) {
                if (!line.empty()) line += ", ";
                line += "\"" + cat_name_of(cid) + "\" (" + cid + ")=" + std::to_string(count);
            }
            logger::info(std::format(
                "handbook/loot quest: {} non-node entr(ies) carry ItemTemplate.QuestItem; {} of "
                "them sit in a handbook category, {} in none | by category: {}",
                quest_total, quest_in_categories, quest_total - quest_in_categories,
                line.empty() ? std::string("(none)") : line));

            // AND NAME THE EXCEPTIONS. A category that is MAJORITY quest-flagged is a
            // quest shelf by measurement rather than by name, and its unflagged members
            // are the ones a shelf-only filter would admit and the flag would reject --
            // the other half of the disagreement, which the per-category ranking above
            // can only show as a subtraction. Named rather than counted: "20" cannot be
            // checked and a name can.
            //
            // The half-or-more rule is written down rather than tuned. On the build this
            // was written against it selects one category (167 of 187); the neighbours
            // are 9 of 45, 6 of 83 and 2 of 53, so no threshold near the middle would
            // change the answer, and a shelf that drifts below half is then genuinely
            // not a quest shelf any more.
            for (const auto& cid : table.category_order) {
                const auto hit = table.category_items.find(cid);
                if (hit == table.category_items.end() || hit->second.empty()) continue;
                const auto qit = quest_by_category.find(cid);
                const size_t flagged_in = qit == quest_by_category.end() ? 0 : qit->second;
                const size_t total_in = hit->second.size();
                if (flagged_in == 0 || flagged_in * 2 < total_in) continue;
                logger::info(std::format(
                    "handbook/loot quest-shelf \"{}\" ({}) | {}/{} member(s) carry the flag; the "
                    "rest follow",
                    cat_name_of(cid), cid, flagged_in, total_in));
                for (const auto& id : hit->second) {
                    const auto it = db->index.find(id);
                    if (it == db->index.end()) {
                        logger::info(std::format(
                            "handbook/loot quest-shelf member ({}) unnamed -- not in the item db", id));
                        continue;
                    }
                    const auto& e = db->entries[it->second];
                    if (e.quest_item) continue;
                    logger::info(std::format(
                        "handbook/loot quest-shelf member [{}] \"{}\" ({}) bucket={}",
                        e.class_name ? e.class_name : "(no class)", e.name, e.id,
                        item_categories::loot_name(e.loot_kind)));
                }
            }
        }

        // The inverse view: for each class bucket, the shelves that hold it. This is
        // the line a decision about REPLACING the bucket is read off -- a bucket
        // spread over thirty shelves is doing work no single shelf does, while one
        // that sits in a shelf or two can be that shelf.
        {
            const auto name_of = [&table](const std::string& id) -> std::string {
                const auto it = table.category_name.find(id);
                return it == table.category_name.end() ? std::string("(unnamed)") : it->second;
            };
            std::unordered_map<std::string, std::vector<size_t>> per_category;
            for (const auto& cid : table.category_order) {
                const auto hit = table.category_items.find(cid);
                if (hit == table.category_items.end()) continue;
                for (const auto& id : hit->second) {
                    const auto it = db->index.find(id);
                    if (it == db->index.end()) continue;
                    const size_t k = static_cast<size_t>(db->entries[it->second].loot_kind);
                    if (k >= kBuckets) continue;
                    auto& counts = per_category[cid];
                    if (counts.empty()) counts.assign(kBuckets, 0);
                    ++counts[k];
                }
            }
            for (size_t k = 1; k < kBuckets; ++k) {
                std::vector<std::pair<size_t, std::string>> shelves;
                size_t total = 0;
                for (const auto& row : per_category) {
                    const size_t n = row.second[k];
                    if (n == 0) continue;
                    total += n;
                    shelves.emplace_back(n, row.first);
                }
                if (shelves.empty()) continue;
                std::sort(shelves.begin(), shelves.end(),
                    [](const auto& a, const auto& b) { return a.first > b.first; });
                std::string top;
                for (size_t i = 0; i < shelves.size() && i < 6; ++i) {
                    if (!top.empty()) top += ", ";
                    top += "\"" + name_of(shelves[i].second) + "\" (" + shelves[i].second + ")="
                        + std::to_string(shelves[i].first);
                }
                logger::info(std::format(
                    "handbook/loot bucket {} | {} item(s) across {} categor(ies) | top: {}",
                    item_categories::loot_name(static_cast<item_categories::loot>(k)),
                    total, shelves.size(), top));
            }
        }

        // Top level totals, so the coarse grouping is visible without summing the
        // lines above. The tree is two deep, so a root plus its children is the
        // whole of it; the walk still handles deeper shapes.
        {
            std::unordered_set<std::string> in_categories;
            for (const auto& id : table.category_order) in_categories.insert(id);
            std::unordered_map<std::string, std::vector<std::string>> children;
            std::vector<std::string> roots;
            for (const auto& id : table.category_order) {
                const auto pit = table.category_parent.find(id);
                const std::string parent =
                    pit == table.category_parent.end() ? std::string{} : pit->second;
                if (parent.empty() || !in_categories.contains(parent)) roots.push_back(id);
                else children[parent].push_back(id);
            }
            for (const auto& root_id : roots) {
                bucket_counts c;
                std::vector<std::string> stack{root_id};
                while (!stack.empty()) {
                    const std::string cur = stack.back();
                    stack.pop_back();
                    const auto hit = table.category_items.find(cur);
                    if (hit != table.category_items.end())
                        for (const auto& id : hit->second) add(c, id);
                    const auto cit = children.find(cur);
                    if (cit != children.end())
                        for (const auto& child : cit->second) stack.push_back(child);
                }
                const auto name_it = table.category_name.find(root_id);
                const auto cit = children.find(root_id);
                logger::info(std::format(
                    "handbook/loot root \"{}\" ({}) | {} child categor(ies) | {} item(s) "
                    "including descendants: {}",
                    name_it == table.category_name.end() ? std::string("(unnamed)") : name_it->second,
                    root_id, cit == children.end() ? 0 : cit->second.size(), c.total(),
                    describe(c)));
            }
        }

        // WHAT THE HANDBOOK DOES NOT HOLD, by class bucket AND by name. This is the
        // cost of making the handbook the only taxonomy: an item with no handbook row
        // is not in any shelf, so a handbook-only filter could not show it. A count
        // answers "how many" and nothing else, and the earlier version of this block
        // stopped there -- which left the one question that decides anything
        // unanswered: WHICH items, and what are they really. So the rows come out
        // too, grouped by their concrete template class, which is the fact the bucket
        // threw away.
        //
        // Node rows are skipped -- grouping templates, never loot. Presets are NOT
        // skipped, because whether a preset counts as loot is exactly the question
        // this list answers; they carry `preset=1` so the answer is readable without
        // a second dump.
        bucket_counts absent;
        std::vector<const game_items::entry*> absent_rows;
        size_t absent_quest = 0;
        size_t absent_presets = 0;
        size_t node_rows = 0;
        std::unordered_map<std::string, size_t> absent_by_class;
        for (const auto& e : db->entries) {
            if (e.node_type == game_items::NodeType::node) { ++node_rows; continue; }
            if (table.item_category.find(e.id) != table.item_category.end()) continue;
            absent_rows.push_back(&e);
            if (e.quest_item) ++absent_quest;
            if (e.node_type == game_items::NodeType::preset) ++absent_presets;
            ++absent_by_class[e.class_name ? e.class_name : "(no class)"];
            const size_t k = static_cast<size_t>(e.loot_kind);
            if (k < kBuckets) ++absent.by_bucket[k];
        }
        logger::info(std::format(
            "handbook/loot: {} non-node item db entr(ies) have NO handbook category, {} of "
            "them quest items, {} presets ({} NodeType.Node rows skipped): {}",
            absent_rows.size(), absent_quest, absent_presets, node_rows, describe(absent)));

        // Which template classes the gap is made of, largest first. A gap concentrated
        // in one or two classes is a RULE about those classes (variants, dev rows,
        // info items); a gap spread across the loot classes would mean a handbook-only
        // filter silently hides real loot, and that is a different decision entirely.
        const auto class_of = [](const game_items::entry& e) {
            return e.class_name ? e.class_name : "(no class)";
        };
        {
            std::vector<std::pair<std::string, size_t>> ranked(
                absent_by_class.begin(), absent_by_class.end());
            std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
                if (a.second != b.second) return a.second > b.second;
                return a.first < b.first;
            });
            std::string line;
            for (const auto& [cls, count] : ranked) {
                if (!line.empty()) line += ", ";
                line += cls + "=" + std::to_string(count);
            }
            logger::info(std::format("handbook/loot absent: {} class(es) -- {}",
                ranked.size(), line));
        }

        // One line per item, grouped by class so a class can be read end to end. The
        // id is included because the name alone cannot be searched for in the game or
        // matched against a dump; `bucket` is the class-table answer and `quest` is the
        // template flag, kept on the row so neither has to be joined back by hand.
        std::sort(absent_rows.begin(), absent_rows.end(),
            [&class_of](const game_items::entry* a, const game_items::entry* b) {
                const int by_class = std::strcmp(class_of(*a), class_of(*b));
                if (by_class != 0) return by_class < 0;
                return a->name < b->name;
            });
        for (const auto* e : absent_rows) {
            // DEBUG, not INFO: this is the per-item detail behind the two summary lines
            // above, and it is ~660 rows written inside one second. At INFO it was 39% of
            // every line a normal-play session produced, and the flush per line made it a
            // visible hitch when the handbook table published.
            logger::debug(
                "handbook/loot absent [{}] \"{}\" ({}) bucket={} quest={} preset={}",
                class_of(*e), e->name, e->id, item_categories::loot_name(e->loot_kind),
                e->quest_item ? 1 : 0, e->node_type == game_items::NodeType::preset ? 1 : 0);
        }
    }

    // One-shot and cheap enough to call every frame: an atomic load and, until it
    // fires, a shared_ptr copy. It waits for BOTH tables because the cross-tab
    // needs both -- see the timing note on the dump above.
    inline void log_handbook_loot_crosstab_if_ready() {
        static std::atomic<bool> s_logged{false};
        if (s_logged.load(std::memory_order_acquire)) return;
        if (!game_items::g_built.load(std::memory_order_acquire)) return;
        const auto table = handbook_table_snapshot();
        if (!table) return;
        const auto db = game_items::current_snapshot();
        if (!db || db->entries.empty()) return;
        s_logged.store(true, std::memory_order_release);
        log_handbook_loot_crosstab(*table);
    }

    // REBUILD THE HANDBOOK'S KNOWN-TREE, so the reveal does not need a reboot.
    //
    // Handbook.Init(Profile) calls Handbook.UpdateProfile(Profile), and
    // UpdateProfile is what calls CreateNodesTree(onlyKnown: true) -- the tree of
    // items the player has found. UpdateProfile is PUBLIC, so calling it again
    // rebuilds that tree, and the CreateNodesTree hook turns the onlyKnown flag
    // off, which makes the rebuilt tree contain everything.
    //
    // The profile is the one the player is logged in with; a null profile means
    // there is nothing to rebuild against and the answer is the honest one.
    // The guarded call, ISOLATED because __try is illegal in a frame that has
    // destructible objects (AGENTS.md, MSVC traps) and the caller below holds a
    // shared_ptr. Nothing here owns anything.
    inline bool call_update_profile_guarded(Il2CppObject* handbook,
        const MethodInfo* update, Il2CppObject* profile) {
        __try {
            il2utils::bind_method<void (*)(Il2CppObject*, Il2CppObject*)>(update)(handbook, profile);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        return true;
    }

    // Forward declaration: this header is ORDER DEPENDENT and says so, and it has
    // cost a build more than once.
    inline bool rebuild_handbook_known_tree(Il2CppObject* profile);
    inline Il2CppObject* handbook_profile(Il2CppObject* preferred = nullptr);
    inline int fix_unknown_handbook_item_names(Il2CppObject* handbook);
    inline std::string try_get_item_short_name_for_template_id(const std::string& template_id);

    // APPLY THE REVEAL, if it is wanted and there is something to apply it to.
    //
    // This is a FUNCTION rather than something the probe does once, because the two
    // events it depends on are independent and arrive in either order:
    //
    //   - the handbook is FOUND (the probe), and
    //   - the switch is ON (the player).
    //
    // The 2026-10-21 log had the switch on at 10:25:42 and the handbook at
    // 10:31:09, so a rebuild asked at the first event had nothing to rebuild and
    // nothing ever asked again. And the reverse order is just as possible: the
    // PrepareGameJob probe has no Profile, so it can publish the table and then
    // have no way to rebuild the tree, and the probe's "already done" state would
    // stop the in-raid path from trying.
    //
    // So the rule is: whenever the switch is on and the table is published and a
    // profile is in hand, rebuild -- ONCE, and again whenever the switch is
    // turned back on. The flag is cleared when the switch goes off, so a second
    // toggle re-applies it.
    inline void apply_handbook_reveal_if_wanted(Il2CppObject* profile) {
        static bool applied = false;
        static bool announced_wait = false;
        const bool wanted = game_state::handbook_reveal_unknown_query
            && game_state::handbook_reveal_unknown_query();
        if (!wanted) {
            applied = false;
            announced_wait = false;
            return;
        }
        if (applied) return;
        profile = handbook_profile(profile);
        if (!profile || !handbook_table_snapshot()) {
            // SAY SO, ONCE. A switch that appears to do nothing is the worst
            // outcome there is, and the reason it cannot act is not something a
            // player can be expected to work out: the handbook has not been
            // reached yet. The line says that, and says that it is not lost.
            if (!announced_wait) {
                announced_wait = true;
                logger::info(std::string("handbook reveal: waiting for the handbook to be "
                    "reached -- the known-items tree is rebuilt as soon as it is"));
            }
            return;
        }
        announced_wait = false;
        // THE ONE-SHOT FLAG, set for the rebuild and cleared after it.
        //
        // The reveal is a REBUILD, and the rebuild is what the game's own
        // known-items tree is made of. So the flag is what keeps the two apart:
        // every tree the game builds on its own is the KNOWN tree, and only
        // this one -- the one we asked for -- is the full one.
        //
        // It is cleared even if the call faults, because a flag left set would
        // make every LATER tree build a reveal, and that is the bug the one-shot
        // exists to prevent. The guarded call swallows the fault, so this clear
        // has to be unconditional.
        game_state::handbook_reveal_pending = true;
        applied = rebuild_handbook_known_tree(profile);
        game_state::handbook_reveal_pending = false;

        // AND THE CARDS' NAMES, because a revealed item whose card still says
        // "unknown item" is not revealed as far as a player is concerned.
        if (applied) {
            const auto table = handbook_table_snapshot();
            if (table && table->handbook) {
                const int named = fix_unknown_handbook_item_names(table->handbook);
                if (named > 0) {
                    logger::info(std::string("handbook reveal: named ")
                        + std::to_string(named) + " item card(s) the game called unknown");
                }
            }
        }
        logger::info(std::string("handbook reveal: known-tree rebuild ")
            + (applied ? "requested" : "NOT requested -- UpdateProfile is not where it was expected"));
    }

    // THE PROFILE, and the handbook already has one.
    //
    // Handbook.cs says:
    //
    //   private Profile _profile; //Field offset: 0x10
    //
    // and UpdateProfile ASSIGNS it (`Move this._profile, profile`). So the
    // handbook carries the profile it was last updated with, and the rebuild
    // does not need the player at all.
    //
    // That matters because the player is only reachable IN a raid, and the
    // handbook exists in the main menu too -- so with the player as the only
    // source, the reveal would work in a raid and not in the menu, for no
    // reason a player could see.
    //
    // The caller's profile wins when there is one; the handbook's own is the
    // fallback.
    inline Il2CppObject* handbook_profile(Il2CppObject* preferred) {
        if (preferred) return preferred;
        const auto table = handbook_table_snapshot();
        if (!table || !table->handbook) return nullptr;
        const FieldInfo* field =
            il2utils::resolve_field(table->handbook->klass, "_profile");
        if (!field || field->offset <= 0) return nullptr;
        Il2CppObject* profile = nullptr;
        if (!il2utils::try_read_field<Il2CppObject*>(table->handbook, field, profile))
            return nullptr;
        return profile;
    }

    // THE CARDS STILL SAID "UNKNOWN ITEM", and the fix is a FIELD WRITE.
    //
    // The reveal puts every item in the handbook's tree, so the cards are
    // THERE -- and each card still said "unknown item", because the card
    // reads the row's name and the row's name is the game's placeholder for
    // an item the player has not examined.
    //
    // The placeholder is not a missing string: the game substitutes an
    // EFT.InventoryLogic.UnknownItem for an unexamined item (the profile's
    // serializer news one up, and the card localises item.Name, which for
    // that class IS the literal "Unknown item").
    //
    // So the name has to be REPLACED, and it can be: EntityListElement reads
    // `v217.Name` -- the HandbookData's Name FIELD at 0x40 -- and localises
    // it. A field write, and a localised value that is not a key is shown
    // verbatim, which is how "Unknown item" manages to appear on a card at
    // all.
    //
    // The real name comes from the mod's own item database, so the two
    // cannot disagree about what an item is called.
    inline int fix_unknown_handbook_item_names(Il2CppObject* handbook) {
        if (!handbook || !handbook->klass) return 0;

        // THE TREE the reveal filled, and the same walk the probe does.
        const FieldInfo* nodes_field = il2utils::resolve_field(handbook->klass,
            "<StructuredKnownItems>k__BackingField");
        if (!nodes_field || nodes_field->offset <= 0) return 0;
        Il2CppObject* nodes = nullptr;
        if (!il2utils::try_read_field<Il2CppObject*>(handbook, nodes_field, nodes))
            return 0;
        if (!nodes || !nodes->klass) return 0;
        const FieldInfo* cached = il2utils::resolve_field(nodes->klass, "_cachedNodes");
        if (!cached || cached->offset <= 0) return 0;
        using dict_t = unity::dict<Il2CppString*, Il2CppObject*>;
        dict_t* dict = nullptr;
        if (!il2utils::try_read_field<dict_t*>(nodes, cached, dict))
            return 0;
        if (!dict || !dict->m_p_entries) return 0;

        int fixed_count = 0;
        for (int i = 0; i < dict->m_i_count; ++i) {
            if (!dict->index_in_range(i)) continue;
            Il2CppObject* node = dict->get_value_by_index(i);
            if (!node || !node->klass) continue;
            const FieldInfo* data_f = il2utils::resolve_field(node->klass, "Data");
            if (!data_f || data_f->offset <= 0) continue;
            Il2CppObject* data = nullptr;
            if (!il2utils::try_read_field<Il2CppObject*>(node, data_f, data))
                continue;
            if (!data || !data->klass) continue;

            // Hold the write target through a weak oracle: `data` is walked out
            // of the handbook dict, so its slot may be GC-recycled before the
            // Name write below, and try_write_field's klass-compare gate cannot
            // tell a recycled slot from a live object. Attach at obtain time
            // (while alive), pin for the write's duration. Untracked
            // (older-profile) degrade -> pin() returns the raw pointer and
            // try_write_field's own liveness gate stays the check.
            il2cpp::weak_object_handle data_held;
            data_held.attach(data);

            const FieldInfo* name_f = il2utils::resolve_field(data->klass, "Name");
            const FieldInfo* id_f = il2utils::resolve_field(data->klass, "Id");
            if (!name_f || name_f->offset <= 0 || !id_f || id_f->offset <= 0) continue;

            Il2CppString* name = nullptr;
            il2utils::try_read_field<Il2CppString*>(data, name_f, name);
            const std::string current = name ? il2utils::conv_string(name) : std::string{};
            // IS IT THE PLACEHOLDER? The card LOCALISES the row's name, so
            // the placeholder is whatever that localisation says -- and the
            // literal is one of the ways it can arrive, because a string that
            // is not a key is shown verbatim.
            const std::string localized = current.empty()
                ? std::string{}
                : try_localize_game_key(current);
            const bool is_placeholder = current.empty()
                || current == "Unknown item"
                || localized == "Unknown item";
            if (!is_placeholder) continue;

            Il2CppString* id = nullptr;
            il2utils::try_read_field<Il2CppString*>(data, id_f, id);
            const std::string template_id = id ? il2utils::conv_string(id) : std::string{};
            if (template_id.empty()) continue;

            std::string real = try_get_item_short_name_for_template_id(template_id);
            if (real.empty()) real = try_localize_game_key(template_id + " ShortName");
            if (real.empty()) continue;

            // The new string is HELD BY THE ROW, which the profile holds, so
            // it is a GC root and the collector will not take it.
            Il2CppString* s = il2cpp::il2cpp_string_new(real.c_str());
            if (!s) continue;
            Il2CppObject* held = data_held.pin();
            if (!held) continue;
            il2utils::try_write_field(held, name_f, s);  // ABI-ATTR(D): resolve_field()->offset write — hardened via try_write_field
            ++fixed_count;
        }
        return fixed_count;
    }

    inline bool rebuild_handbook_known_tree(Il2CppObject* profile) {
        const auto table = handbook_table_snapshot();
        if (!table || !table->handbook) return false;
        profile = handbook_profile(profile);
        if (!profile) return false;
        const MethodInfo* update =
            il2utils::resolve_method(table->handbook->klass, "UpdateProfile", 1);
        if (!update || !update->methodPointer) return false;
        return call_update_profile_guarded(table->handbook, update, profile);
    }

    // Has the PLAYER found this item?
    //
    // True for everything when the handbook has not been reached, because the
    // honest answer then is "we do not know", and a caller that treats unknown
    // as unknown will do the safe thing.
    inline bool handbook_item_is_known(const std::string& template_id) {
        if (template_id.empty()) return false;
        const auto table = handbook_table_snapshot();
        if (!table || table->known_items.empty()) return true;
        return table->known_items.count(template_id) > 0;
    }



    // Is this an item that EXISTS but that the player has NOT found?
    //
    // The difference between the two sets, and it is the interesting one: an item
    // catalogue that shows only what you have already found is a catalogue of
    // what you already knew.
    //
    // FALSE when the handbook is not loaded, and false when the item is not in the
    // handbook at all -- an item the handbook does not know is not an "unknown
    // handbook item", it is an item the handbook has no opinion on.
    inline bool handbook_item_is_unknown(const std::string& template_id) {
        if (template_id.empty()) return false;
        const auto table = handbook_table_snapshot();
        if (!table || table->all_items.empty() || table->known_items.empty()) return false;
        if (table->all_items.count(template_id) == 0) return false;
        return table->known_items.count(template_id) == 0;
    }

    // Does this item belong to the selected handbook category?
    //
    // AN EMPTY SELECTION ADMITS EVERYTHING. That is the safe direction: the
    // dropdown is empty until the handbook is reached, and a filter that hid
    // everything would look like a broken ESP rather than an absent feature.
    //
    // An item the handbook does not know is NOT in the selected category. It has to
    // be that way round: the 5220 handbook items are a subset of the 6006 templates,
    // so "not in the handbook" means "not in this category" and saying otherwise
    // would put every template the handbook skipped into whichever category was
    // picked.
    inline bool handbook_category_allows(const std::string& template_id,
        const std::string& selected_category) {
        if (selected_category.empty()) return true;
        const auto table = handbook_table_snapshot();
        if (!table) return true;   // no handbook yet: no restriction
        const auto found = table->item_category.find(template_id);
        if (found == table->item_category.end()) return false;
        return found->second == selected_category;
    }
    // Recompute the union count. Called only when one of the two sets changes,
    // which is on the order of once per raid for the spawned set and once per
    // throttle tick for the condition set.
    inline void refresh_quest_item_union_count() {
        std::unordered_set<std::string> u = g_active_quest_item_ids;
        u.insert(g_spawned_quest_item_ids.begin(), g_spawned_quest_item_ids.end());
        g_quest_item_union_count = u.size();
    }

    // ADOPT the game's own quest-item list.
    //
    // This is the "merge QuestItemsList into the quest set" option, and the
    // measurement above is what justifies it: the game's list is all known item
    // TEMPLATES, so unlike the 386 rejected condition targets -- which are quest
    // ids, kill archetypes and trader ids, and would be garbage in a set compared
    // against template ids -- these belong.
    //
    // REPLACES rather than accumulates, because the list is the game's current
    // view: an item collected two minutes ago is no longer in it, and the set
    // should say so.
    inline void merge_spawned_quest_item_ids(const std::vector<std::string>& ids) {
        std::unordered_set<std::string> next;
        next.reserve(ids.size());
        for (const std::string& id : ids) {
            if (!id.empty()) next.insert(id);
        }
        if (next == g_spawned_quest_item_ids) return;   // no change, no line
        g_spawned_quest_item_ids = std::move(next);
        refresh_quest_item_union_count();
        std::string line;
        for (const std::string& id : g_spawned_quest_item_ids) {
            line += (line.empty() ? "" : ",") + id;
        }
        logger::info("quest source: spawned set -- " + line);
    }

    // WORLD-RESET for the spawned quest-item set. Clears it the same way the raid boundary
    // already does (merge with an empty list), so the union count and the log line stay
    // consistent. Registered on the world_reset registry so the set is dropped at every world
    // boundary, not only when WorldModule::reset_loot_raid_state happens to run. Idempotent:
    // merge_spawned_quest_item_ids early-returns when the set is already empty.
    inline void reset_spawned_quest_item_ids() {
        std::vector<std::string> none;
        merge_spawned_quest_item_ids(none);
    }

    // A string field, read by name. The handbook's rows are all string fields and
    // this is the only way they are read.
    inline std::string read_string_field(Il2CppObject* obj, const char* name) {
        if (!obj || !obj->klass) return {};
        const FieldInfo* f = il2utils::resolve_field(obj->klass, name);
        if (!f) return {};
        const UINT64 addr = reinterpret_cast<UINT64>(obj) + f->offset;
        if (!is_readable_address_cached(reinterpret_cast<void*>(addr), sizeof(Il2CppString*)))
            return {};
        Il2CppString* s = *reinterpret_cast<Il2CppString* const*>(addr);
        // A NULL string is possible on a half-built row -- the game is still
        // filling the array -- and conv_string does not null-check its argument.
        if (!s) return {};
        return il2utils::conv_string(s);
    }

    // A method resolved up the inheritance chain.
    //
    // Needed because the two members on the route are declared on BASE classes:
    // `ClientApplication<T>.Session` is protected, and `RagFair._handbook` is
    // private. resolve_method does not walk parents by itself, so this does.
    // Deliberately does NOT force il2cpp_runtime_class_init -- see the note on
    // quest_objectives.h's resolve_up, which is the same hazard this avoids.
    inline const MethodInfo* resolve_method_up(const Il2CppClass* klass, const char* name, int args) {
        for (const Il2CppClass* c = klass; c; c = c->parent) {
            if (const MethodInfo* m = il2utils::resolve_method(c, name, args)) return m;
        }
        return nullptr;
    }

    // THE HANDBOOK PROBE, and it is a PROBE: it reports whether the handbook is
    // reachable and what is in it, and it is expected to fail until it does not.
    //
    // THE ROUTE, each step read out of the game's own dump:
    //
    //   EFT.TarkovApplication           concrete, sealed, and a MonoBehaviour
    //                                    (AbstractApplication : MonoBehaviour), so
    //                                    it is a SCENE OBJECT and
    //                                    find_objects_of_type can see it.
    //   .get_Session()                  IEftSession, declared protected on
    //                                    ClientApplication<T> -- hence resolve_up.
    //   .get_RagFair()                  IEftSession.RagFair, a public property.
    //   RagFair._handbook               private field at 0x2D0, read by
    //                                    resolve_field, which walks the chain.
    //
    //   The alternative tail is IEftSession.WeaponBuildsStorage ->
    //   WeaponBuildsStorage.get_Handbook() (a private property, so again resolve_up),
    //   and it is tried too because it is a different code path and one of the two
    //   will be null in a given state.
    //
    // WHAT IT BUYS, and it is more than the dropdown:
    //
    //   Handbook.Categories  HandbookData[]  -- category id + display NAME
    //   Handbook.Items       HandbookData[]  -- item template id + ParentId
    //
    //   so an item's handbook category becomes a lookup instead of a guess, AND a
    //   quest condition that names a CATEGORY can be EXPANDED into the item ids
    //   inside it -- which is "hand over a wide variety of items at once", the
    //   sidequest handover shape the quest teleport has been missing.
    //
    // The handbook is SERVER data (EFT.TarkovApplication+HandbookDataLoader.Load
    // takes an IEftSession), so there is no offline copy to read: it has to be
    // reached live.
    // A zero-argument managed call, guarded.
    //
    // The probe must not be able to kill the game. A managed call that throws
    // arrives as 0xE06D7363 and a raw access violation arrives as 0xC0000005, and
    // a probe that can take the process down is worse than no probe -- it is a
    // probe that stops the measurement it exists for. The frames here hold only
    // raw pointers, because __try is illegal in a frame with destructible objects
    // (AGENTS.md) and the strings and vectors live in the caller.
    inline Il2CppObject* guarded_call_0(Il2CppObject* self, const MethodInfo* mi) {
        if (!self || !mi || !mi->methodPointer) return nullptr;
        __try {
            return il2utils::bind_method<Il2CppObject* (*)(Il2CppObject*)>(mi)(self);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return nullptr;
        }
    }

    // A scene search, guarded, and with the 1-ARGUMENT form first.
    //
    // The 1-argument FindObjectsOfType(Type) is the path the container pass has
    // used successfully for the whole project. The 2-argument overload is a
    // different method with a different signature and it is the one the probe was
    // reaching for first, so it is tried LAST.
    inline Il2CppObject** guarded_find_objects(Il2CppObject* type, size_t* amount) {
        *amount = 0;
        if (!type) return nullptr;
        __try {
            return unity::find_objects_of_type(type, amount, false);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            *amount = 0;
            return nullptr;
        }
    }
    // app_hint: the TarkovApplication, if the caller already has it.
    //
    // The caller that matters is always_on.h's PrepareGameJob hook, whose state
    // machine carries a validated <>4__this -- the application -- so the probe can
    // skip the scene search entirely. That is the single most crash-prone call in
    // here, and at PrepareGameJob it is also the one with nothing left to learn.
    //
    // THE FIRST ATTEMPT IS DELAYED, and only on the SCENE-SEARCH path. When the
    // caller supplies the application the game is already fully loaded -- it is
    // preparing a raid -- so there is nothing to wait for.
    //
    // The delay is a MEASUREMENT now, not a guess: at 3 s the probe crashed the
    // game, and at 10 s it did not. What it was waiting for was the scene to
    // finish building.
    // trigger: where the attempt came from, for the log. "PrepareGameJob",
    // "application_update" or "gameworld_update".
    // ---- resumable handbook table build -------------------------------------
    //
    // probe_handbook locates and validates the handbook once, then builds the
    // table a bounded number of rows per call. The ~5220-item pass is spread over
    // ticks instead of one wall when the hideout opens, and the table is still
    // published in ONE piece at the end -- no reader ever sees a half-built map.
    struct handbook_build_state {
        enum phase_t { known_items, all_items, item_map, category_names };
        phase_t phase = known_items;
        int cursor = 0;
        Il2CppObject* handbook = nullptr;
        std::shared_ptr<handbook_table> table;
        // Cached at locate time; the handbook is built once per session, so these
        // stay valid for the few ticks the build spans.
        unity::dict<Il2CppString*, Il2CppObject*>* known_dict = nullptr;
        unity::dict<Il2CppString*, Il2CppObject*>* all_dict = nullptr;
        int known_count = 0;
        int all_count = 0;
        Il2CppArray* cats = nullptr;
        Il2CppArray* items = nullptr;
        int cat_count = 0;
        int item_count = 0;
        // Log-line pieces, captured during the build and printed once at the end.
        std::string tail;
        std::string trigger;
        bool app_hint_supplied = false;
        std::string sample_cat;
        std::string sample_item;
        std::string sample_parent;
        int named_categories = 0;
        std::string first_named;
    };

    inline handbook_build_state& handbook_build() {
        static handbook_build_state state;
        return state;
    }

    // Process one bounded chunk of the table build. Returns true when the WHOLE
    // table is built and ready for the final log + publish. Each phase advances to
    // the next with its cursor reset, and a phase with no backing data is skipped.
    inline bool handbook_build_step() {
        auto& b = handbook_build();
        auto& table = b.table;
        constexpr size_t kRowChunk = 512;

        if (b.phase == handbook_build_state::known_items) {
            if (!b.known_dict) {
                b.phase = handbook_build_state::all_items;
                b.cursor = 0;
            } else {
                const int end = (std::min)(b.cursor + (int)kRowChunk, b.known_count);
                for (; b.cursor < end; ++b.cursor) {
                    if (!b.known_dict->index_in_range(b.cursor)) continue;
                    Il2CppString* key = b.known_dict->get_key_by_index(b.cursor);
                    if (!key) continue;
                    const std::string id = il2utils::conv_string(key);
                    if (!id.empty()) table->known_items.insert(id);
                }
                if (b.cursor < b.known_count) return false;
                b.phase = handbook_build_state::all_items;
                b.cursor = 0;
            }
        }

        if (b.phase == handbook_build_state::all_items) {
            if (!b.all_dict) {
                b.phase = handbook_build_state::item_map;
                b.cursor = 0;
            } else {
                const int end = (std::min)(b.cursor + (int)kRowChunk, b.all_count);
                for (; b.cursor < end; ++b.cursor) {
                    if (!b.all_dict->index_in_range(b.cursor)) continue;
                    Il2CppObject* node = b.all_dict->get_value_by_index(b.cursor);
                    if (!node || !node->klass) continue;
                    const FieldInfo* data_f = il2utils::resolve_field(node->klass, "Data");
                    if (!data_f || data_f->offset <= 0) continue;
                    Il2CppObject* data = *reinterpret_cast<Il2CppObject**>(
                        reinterpret_cast<UINT64>(node) + data_f->offset);
                    if (!data) continue;
                    const std::string id = read_string_field(data, "Id");
                    if (!id.empty()) table->all_items.insert(id);
                }
                if (b.cursor < b.all_count) return false;
                b.phase = handbook_build_state::item_map;
                b.cursor = 0;
            }
        }

        if (b.phase == handbook_build_state::item_map) {
            if (!b.items) {
                b.phase = handbook_build_state::category_names;
                b.cursor = 0;
            } else {
                const int n = static_cast<int>(b.items->max_length);
                const auto rows = il2cpp_array_elements<Il2CppObject*>(b.items, b.items->max_length);
                const int end = (std::min)(b.cursor + (int)kRowChunk, n);
                for (; b.cursor < end; ++b.cursor) {
                    Il2CppObject* row = rows[b.cursor];
                    if (!row) continue;
                    const std::string id = read_string_field(row, "Id");
                    const std::string parent = read_string_field(row, "ParentId");
                    if (id.empty() || parent.empty()) continue;
                    const FieldInfo* type_field = il2utils::resolve_field(row->klass, "Type");
                    if (type_field && type_field->offset > 0) {
                        const auto* slot = reinterpret_cast<const uint8_t*>(row) + type_field->offset;
                        if (*reinterpret_cast<const int*>(slot) != 1 /* Item */) continue;
                    }
                    table->item_category.emplace(id, parent);
                    table->category_items[parent].push_back(id);
                    if (b.sample_item.empty()) {
                        b.sample_item = id;
                        b.sample_parent = parent;
                    }
                }
                if (b.cursor < n) return false;
                b.phase = handbook_build_state::category_names;
                b.cursor = 0;
            }
        }

        // category_names phase — bounded, so a malformed table cannot turn it into
        // an unbounded localisation pass.
        if (b.phase == handbook_build_state::category_names) {
            constexpr size_t kCatChunk = 128;
            if (b.cats) {
                const int n = static_cast<int>(b.cats->max_length);
                const auto rows = il2cpp_array_elements<Il2CppObject*>(b.cats, b.cats->max_length);
                const int end = (std::min)(b.cursor + (int)kCatChunk, n);
                for (; b.cursor < end; ++b.cursor) {
                    Il2CppObject* row = rows[b.cursor];
                    if (!row) continue;
                    const std::string cid = read_string_field(row, "Id");
                    if (cid.empty()) continue;
                    table->category_order.push_back(cid);
                    const std::string parent = read_string_field(row, "ParentId");
                    if (!parent.empty()) table->category_parent.emplace(cid, parent);
                    std::string nm = read_string_field(row, "Name");
                    if (nm.empty()) nm = try_localize_game_key(cid);
                    if (nm.empty()) continue;
                    ++b.named_categories;
                    table->category_name.emplace(cid, nm);
                    if (b.first_named.empty()) b.first_named = cid + "=" + nm;
                }
                if (b.cursor < n) return false;
            }
            return true; // all phases complete
        }

        return true; // unreachable; every phase above advances or returns
    }

    // Publish the finished handbook table: one log line, the tree dump, the whole
    // table in one pointer store, then the reveal if it is wanted. Called only when
    // handbook_build_step() has returned true, so no half-built table is published.
    inline void handbook_publish_finished(Il2CppObject* profile, size_t attempts) {
        auto& b = handbook_build();
        auto table = b.table;
        logger::info("handbook probe: FOUND via " + b.tail + " (app "
            + (b.app_hint_supplied ? std::string("supplied by the caller")
                                   : std::string("found in the scene"))
            + ", trigger " + b.trigger
            + ") -- categories " + std::to_string(b.cat_count)
            + " items " + std::to_string(b.item_count)
            + " | sample category " + (b.sample_cat.empty() ? "(none)" : b.sample_cat)
            + " | sample item " + (b.sample_item.empty() ? "(none)" : b.sample_item)
            + " parent " + (b.sample_parent.empty() ? "(none)" : b.sample_parent)
            + " | table " + std::to_string(table->item_category.size())
            + " item(s) in " + std::to_string(table->category_items.size())
            + " categor(ies), " + std::to_string(b.named_categories) + " named"
            + ", known to the player " + std::to_string(table->known_items.size())
            + " of " + std::to_string(table->all_items.size()) + " in the handbook"
            + " of " + std::to_string(b.cat_count) + " categor(y/ies)"
            + (b.first_named.empty() ? std::string{} : ", first " + b.first_named)
            + " | after " + std::to_string(attempts) + " attempt(s)");
        table->handbook = b.handbook;
        log_handbook_tree(*table);
        publish_handbook_table(std::move(table));
        apply_handbook_reveal_if_wanted(profile);
    }

    inline void probe_handbook(Il2CppObject* app_hint = nullptr,
        const char* trigger = "application_update", Il2CppObject* profile = nullptr) {
        // 0 = not tried, 1 = failed (retry), 2 = got it, 3 = located + building the
        // table across ticks (see handbook_build_step).
        static int s_state = 0;
        static size_t s_attempts = 0;   // locate attempts, for the final log line
        if (s_state == 3) {
            // The handbook is located and validated; advance the table build one
            // bounded chunk per call -- no floor, no retry cadence. Publish only
            // when the WHOLE table is done, so a half-built table is never visible.
            if (handbook_build_step()) {
                handbook_publish_finished(profile, s_attempts);
                s_state = 2;
            }
            return;
        }
        if (s_state == 2) return;

        const ULONGLONG now = GetTickCount64();

        // THE GATE IS THE HANDBOOK'S OWN "FINISHED BUILDING" SIGNAL, not a
        // wall-clock floor. Handbook..ctor(categories, items, session, profile)
        // (called from HandbookDataLoader.Apply) stores this.Items from the
        // already-fully-loaded array in one atomic step, so Items is null until
        // the game finishes building the handbook and non-null forever after.
        // The "IS IT BUILT?" block below turns an unbuilt handbook (Items null /
        // empty) into a FAILURE that the retry cadence retries -- which a blind
        // floor could not do, because it could not tell an unbuilt handbook from
        // a missing one.
        if (!app_hint) {
            static ULONGLONG s_first_call_ms = 0;
            if (s_first_call_ms == 0) s_first_call_ms = now;
            if (now - s_first_call_ms < 10000) return;
        }

        // THE RETRY CADENCE DEPENDS ON THE TRIGGER, and the reason is cost.
        //
        // The scene-search path runs a scene-wide FindObjectsOfType, which the
        // repo has measured at 8.4 ms average and 135 ms PEAK -- so a 10 s cadence
        // is 6 of those a minute, and the peak ones are the hitch you feel. The
        // player asked for 30 s here and the number is right for this path.
        //
        // The app-hint path (PrepareGameJob) has no scene search at all -- it is
        // a method call on an object the caller already holds -- so it can retry
        // every 10 s for free. And it is the path that gets the answer FIRST,
        // because the raid is being prepared and the session is live.
        //
        // So: 30 s where the search is, 10 s where it is not.
        static ULONGLONG s_last_try = 0;
        const ULONGLONG retry_ms = app_hint ? 10000 : 30000;
        if (s_state == 1 && now - s_last_try < retry_ms) return;
        s_last_try = now;

        // THE FAILURE IS LOGGED ONCE PER DISTINCT REASON, and then summarised every
        // 60 s. A per-attempt log would be six lines a minute for a whole menu
        // session, which is how a log becomes unreadable -- and the summary carries
        // the attempt count, so a reader can tell "failed once" from "failed 400
        // times" without counting.
        static std::string s_last_reason;
        static ULONGLONG s_last_summary_ms = 0;
        ++s_attempts;
        const auto fail = [&](const char* reason) {
            if (s_last_reason != reason) {
                s_last_reason = reason;
                logger::warn(std::string("handbook probe: ") + reason);
                s_last_summary_ms = now;
            } else if (now - s_last_summary_ms >= 60000) {
                s_last_summary_ms = now;
                logger::warn("handbook probe: still failing after " + std::to_string(s_attempts)
                    + " attempt(s), last reason: " + s_last_reason);
            }
            s_state = 1;
        };

        const Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image) { fail("Assembly-CSharp.dll not resolved"); return; }

        Il2CppObject* app = app_hint;
        if (!app) {
            Il2CppObject* app_type = il2utils::get_system_type(image, "EFT", "TarkovApplication");
            if (!app_type) { fail("EFT.TarkovApplication not found"); return; }
            size_t app_count = 0;
            Il2CppObject** apps = guarded_find_objects(app_type, &app_count);
            if (!apps || app_count == 0) { fail("no TarkovApplication in the scene"); return; }
            app = apps[0];
            if (!app) { fail("no TarkovApplication in the scene"); return; }
        }
        const MethodInfo* get_session = resolve_method_up(app->klass, "get_Session", 0);
        if (!get_session || !get_session->methodPointer) {
            fail("get_Session not found on TarkovApplication");
            return;
        }
        Il2CppObject* session = guarded_call_0(app, get_session);
        if (!session) { fail("session is null"); return; }

        // Two tails to the same handbook.
        Il2CppObject* handbook = nullptr;
        std::string tail;
        // WHY the last attempt failed, precisely. The two tails are different
        // failures with different fixes, and "no handbook" said neither.
        std::string why;
        {
            const MethodInfo* get_ragfair = resolve_method_up(session->klass, "get_RagFair", 0);
            if (get_ragfair && get_ragfair->methodPointer) {
                Il2CppObject* ragfair = guarded_call_0(session, get_ragfair);
                if (!ragfair) {
                    why = "the session has no RagFair";
                } else {
                    const FieldInfo* hb = il2utils::resolve_field(ragfair->klass, "_handbook");
                    if (!hb) {
                        why = "RagFair has no _handbook field";
                    } else {
                        const UINT64 addr = reinterpret_cast<UINT64>(ragfair) + hb->offset;
                        if (!is_readable_address_cached(reinterpret_cast<void*>(addr), sizeof(void*))) {
                            why = "the RagFair._handbook address is unreadable";
                        } else {
                            handbook = *reinterpret_cast<Il2CppObject* const*>(addr);
                            if (handbook) tail = "RagFair._handbook";
                            else why = "RagFair._handbook is null";
                        }
                    }
                }
            }
        }
        if (!handbook) {
            const MethodInfo* get_wbs = resolve_method_up(session->klass, "get_WeaponBuildsStorage", 0);
            if (get_wbs && get_wbs->methodPointer) {
                Il2CppObject* wbs = guarded_call_0(session, get_wbs);
                if (!wbs) {
                    if (why.empty()) why = "the session has no WeaponBuildsStorage";
                } else {
                    const MethodInfo* get_hb = resolve_method_up(wbs->klass, "get_Handbook", 0);
                    if (!get_hb || !get_hb->methodPointer) {
                        if (why.empty()) why = "WeaponBuildsStorage has no get_Handbook";
                    } else {
                        handbook = guarded_call_0(wbs, get_hb);
                        if (handbook) tail = "WeaponBuildsStorage.get_Handbook";
                        else if (why.empty()) why = "WeaponBuildsStorage.get_Handbook is null";
                    }
                }
            }
        }
        if (!handbook) {
            fail(("no handbook -- " + (why.empty() ? std::string("both tails were empty") : why)
                 + " (from " + trigger + ")").c_str());
            return;
        }

        // IS IT BUILT? This is the check the blind ten-second floor was
        // standing in for, and it is the one that actually matters.
        //
        // The game builds the handbook from SERVER data, in the background.
        // The OBJECT exists well before the data is in it, so a handbook found
        // at this moment can have an empty Items array.
        //
        // Reading it then would publish an EMPTY table and mark the probe
        // DONE -- which is worse than waiting, because nothing would ever ask
        // again and the table would stay empty for the whole session. That is
        // exactly the symptom the log showed on 2026-10-21: "table 0 item(s)
        // in 0 categor(ies)".
        //
        // So an unbuilt handbook is a FAILURE with its own reason, and the
        // probe retries -- which is what the floor could not do, because the
        // floor could not tell an unbuilt handbook from a missing one.
        {
            const FieldInfo* items_field =
                il2utils::resolve_field(handbook->klass, "Items");
            if (!items_field || items_field->offset <= 0) {
                fail("the handbook has no Items field");
                return;
            }
            const UINT64 addr = reinterpret_cast<UINT64>(handbook) + items_field->offset;
            if (!is_readable_address_cached(reinterpret_cast<void*>(addr), sizeof(void*))) {
                fail("the handbook's Items address is unreadable");
                return;
            }
            Il2CppArray* items = *reinterpret_cast<Il2CppArray* const*>(addr);
            if (!items) {
                fail("the handbook is not built yet -- Items is null");
                return;
            }
            if (items->max_length <= 0) {
                fail("the handbook is not built yet -- Items is empty");
                return;
            }
        }

        // The table is built in BOUNDED CHUNKS across ticks (handbook_build_step),
        // and published at the end in ONE piece, so no reader ever sees a half-built
        // map. This block only locates the arrays/dicts and arms the build.
        {
            auto& b = handbook_build();
            b.handbook = handbook;
            b.tail = tail;
            b.trigger = trigger;
            b.app_hint_supplied = app_hint != nullptr;
            b.table = std::make_shared<handbook_table>();

            // THE KNOWN SET: Handbook.StructuredKnownItems, whose keys are the item
            // ids the player has already found. It must come from the tree, not
            // _examineData -- the dump strips that dictionary's generic arguments, so
            // its entry stride is a guess and a wrong stride reads garbage keys (the
            // 2026-10-21 11:55 crash). The reveal is arranged NOT to overwrite the
            // tree until we have read it.
            const FieldInfo* known_field =
                il2utils::resolve_field(handbook->klass, "<StructuredKnownItems>k__BackingField");
            if (known_field && known_field->offset > 0) {
                Il2CppObject* nodes = *reinterpret_cast<Il2CppObject**>(
                    reinterpret_cast<UINT64>(handbook) + known_field->offset);
                if (nodes && nodes->klass) {
                    const FieldInfo* cached = il2utils::resolve_field(nodes->klass, "_cachedNodes");
                    if (cached && cached->offset > 0) {
                        using known_dict_t = unity::dict<Il2CppString*, Il2CppObject*>;
                        known_dict_t* dict = *reinterpret_cast<known_dict_t**>(
                            reinterpret_cast<UINT64>(nodes) + cached->offset);
                        if (dict && dict->m_p_entries) {
                            b.known_dict = dict;
                            b.known_count = dict->m_i_count;
                        }
                    }
                }
            }

            // THE FULL ITEM LIST, from the node tree. Handbook.StructuredItems is the
            // tree the handbook UI walks, and every node carries its HandbookData with
            // the item id. The set difference between this and the known set IS the
            // "exists but not discovered" set.
            const FieldInfo* items_field =
                il2utils::resolve_field(handbook->klass, "<StructuredItems>k__BackingField");
            if (items_field && items_field->offset > 0) {
                Il2CppObject* nodes = *reinterpret_cast<Il2CppObject**>(
                    reinterpret_cast<UINT64>(handbook) + items_field->offset);
                if (nodes && nodes->klass) {
                    const FieldInfo* cached = il2utils::resolve_field(nodes->klass, "_cachedNodes");
                    if (cached && cached->offset > 0) {
                        using known_dict_t = unity::dict<Il2CppString*, Il2CppObject*>;
                        known_dict_t* dict = *reinterpret_cast<known_dict_t**>(
                            reinterpret_cast<UINT64>(nodes) + cached->offset);
                        if (dict && dict->m_p_entries) {
                            b.all_dict = dict;
                            b.all_count = dict->m_i_count;
                        }
                    }
                }
            }

            // WHAT IS IN IT. Two arrays; the counts and the first-row samples are
            // what the log line prints.
            const FieldInfo* f_cats = il2utils::resolve_field(handbook->klass, "Categories");
            const FieldInfo* f_items = il2utils::resolve_field(handbook->klass, "Items");
            if (f_cats) {
                const UINT64 addr = reinterpret_cast<UINT64>(handbook) + f_cats->offset;
                if (is_readable_address_cached(reinterpret_cast<void*>(addr), sizeof(void*))) {
                    if (Il2CppArray* arr = *reinterpret_cast<Il2CppArray* const*>(addr)) {
                        b.cats = arr;
                        b.cat_count = static_cast<int>(arr->max_length);
                        if (b.cat_count > 0) {
                            Il2CppObject* row = il2cpp_array_elements<Il2CppObject*>(
                                arr, arr->max_length)[0];
                            if (row) {
                                b.sample_cat = read_string_field(row, "Id") + "=" +
                                    read_string_field(row, "Name");
                            }
                        }
                    }
                }
            }
            if (f_items) {
                const UINT64 addr = reinterpret_cast<UINT64>(handbook) + f_items->offset;
                if (is_readable_address_cached(reinterpret_cast<void*>(addr), sizeof(void*))) {
                    if (Il2CppArray* arr = *reinterpret_cast<Il2CppArray* const*>(addr)) {
                        b.items = arr;
                        b.item_count = static_cast<int>(arr->max_length);
                    }
                }
            }

            b.phase = handbook_build_state::known_items;
            b.cursor = 0;
        }

        // Armed: build the table across ticks. The publish only happens when the
        // whole build finishes (handbook_build_step returns true), so a half-built
        // table is never visible.
        s_state = 3;
        if (handbook_build_step()) {
            handbook_publish_finished(profile, s_attempts);
            s_state = 2;
        }
    }

    // Forward declaration: this header is ORDER DEPENDENT and says so, and it has
    // cost a build more than once. The handover-item logging below needs the item
    // short name, and the definition is further down.
    inline std::string try_get_item_short_name_for_template_id(const std::string& template_id);

    // IS THIS CONDITION'S TARGET A CATEGORY, according to the game?
    //
    // ConditionFindItem.get_TargetIsCategory is a PROPERTY (no arguments) that
    // classifies the condition's OWN target. It is a READ of the condition,
    // and it answers the question the id pattern could not: \"is this target
    // one of the game's CATEGORIES?\" -- which tells a category apart from a
    // kill target or a quest id, three things sharing one rejection bucket.
    inline bool target_is_a_category(Il2CppObject* condition) {
        if (!condition || !condition->klass) return false;
        const char* cls = condition->klass->name ? condition->klass->name : "";
        if (!std::strstr(cls, "ConditionFindItem")) return false;
        const MethodInfo* m = il2utils::resolve_method(condition->klass,
            "get_TargetIsCategory", 0);
        if (!m || !m->methodPointer) return false;
        const auto fn = il2utils::bind_method<bool (*)(Il2CppObject*)>(m);
        __try {
            return fn(condition);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // THE CONDITION'S OWN TEXT, and it is where the answer is.
    //
    // The 2026-10-21 census settled what the TARGETS are not. The by-class line
    // said
    //
    //   ConditionGlobalVariableValue=39 [6a59f3ba...]
    //   ConditionKills=16 [Savage]
    //   ConditionTraderLoyalty=27 [54cb5777...]
    //   ConditionQuest=210 [5979f9ba...]
    //   ConditionShots=2 [Any]
    //
    // -- global-variable ids, a kill target, a trader id, QUEST IDS and a
    // wildcard. Not one category. And ConditionFindItem is absent from the list
    // entirely, so every one of ITS targets was accepted as an item id.
    //
    // So the category the sidequest names ("hand over burnables and common
    // household items") is not in the target at all. It is in the TEXT -- the
    // quest's own description, which the quest ESP already reads and which this
    // collector never looked at.
    //
    // So: dump the text. The condition's class, its target, the game's
    // TARGET-IS-CATEGORY field, and the game's own FormattedDescription -- which
    // is where the category is named.
    // The call is ISOLATED, because __try is illegal in a frame that holds a
    // destructible object -- and the function that uses it returns a std::string.
    inline Il2CppString* call_formatted_description_guarded(Il2CppObject* condition) {
        if (!condition || !condition->klass) return nullptr;
        const MethodInfo* m = il2utils::resolve_method(condition->klass,
            "get_FormattedDescription", 0);
        if (!m || !m->methodPointer) return nullptr;
        const auto fn = il2utils::bind_method<Il2CppString* (*)(Il2CppObject*)>(m);
        __try {
            return fn(condition);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return nullptr;
        }
    }

    inline std::string condition_formatted_description(Il2CppObject* condition) {
        Il2CppString* s = call_formatted_description_guarded(condition);
        if (!s) return {};
        const std::string key = il2utils::conv_string(s);
        if (key.empty()) return {};
        // IT IS A LOCALISATION KEY, not the text. The game hands back the key and
        // resolves it itself when it draws -- and the key is useless to a reader.
        //
        // So it is resolved HERE, through the same table the rest of the
        // codebase uses (try_localize_game_key), and what the log prints is the
        // sentence the player reads. That matters here because the sentence is
        // where the CATEGORY is named: "Hand over the found in raid items from
        // the Household goods category".
        const std::string text = try_localize_game_key(key);
        return text.empty() ? key : text;
    }
    
    // THE RAW TARGET-IS-CATEGORY FIELD, and it is a Nullable<bool>: a byte of
    // "has a value" and then the value. The quest's JSON carries it, and the
    // property falls back to computing it from the target when it is absent -- so
    // reading the FIELD tells us what the quest actually said, and reading the
    // property tells us what the game concluded. Both are worth having.
    inline std::string condition_target_is_category_field(Il2CppObject* condition) {
        if (!condition || !condition->klass) return {};
        const FieldInfo* f = il2utils::resolve_field(condition->klass, "_targetIsCategory");
        if (!f || f->offset <= 0) return {};
        const UINT64 addr = reinterpret_cast<UINT64>(condition) + f->offset;
        if (!is_readable_address_cached(reinterpret_cast<void*>(addr), 2)) return {};
        const bool has_value = *reinterpret_cast<const uint8_t*>(addr) != 0;
        if (!has_value) return "unset";
        const bool value = *reinterpret_cast<const uint8_t*>(addr + 1) != 0;
        return value ? "true" : "false";
    }
    
    inline void refresh_active_quest_item_ids(Il2CppObject* main_player) {
        // Zoned 2026-10-12, at the CALLEE and not at a call site, because there are
        // two callers (WorldModule::gameworld_update and EspModule) and a zone at
        // either one would attribute a shared cost to whichever happened to be read.
        //
        // It self-throttles two lines down: 10 s once a refresh has succeeded, 1 s
        // while it keeps failing. The throttle is what makes this a cheap row — the
        // early return is a REGIME, and a cheap mean across a 10 s period hides the
        // cost of the refresh itself. If this ever reads as a large share, the
        // throttle is not doing what it says.
        TA_ZONE_N("world::refresh_active_quest_item_ids");
        const ULONGLONG now = GetTickCount64();
        // 1 s on failure, not next-frame: the walk is several get_method lookups, and
        // a persistent failure (method missing after a game update, quest controller
        // briefly null during load-in) must not turn into a per-frame busy loop.
        const ULONGLONG retry_interval = g_active_quest_ids_refreshed ? 10000 : 1000;
        if (now - g_active_quest_ids_ms < retry_interval) return;

        if (!main_player || !main_player->klass) return;

        g_active_quest_ids_ms = now;

        // Build into a local set first; only swap into the global on success. A failed
        // walk leaves the previous (possibly empty-but-valid) set intact and does NOT
        // set the refreshed flag, so the next call retries instead of being throttled
        // on a half-populated clear.
        std::unordered_set<std::string> new_ids;
        // The handbook categories the started quests ask for, by the handbook's own
        // id. Carried rather than expanded: see the header comment on
        // g_active_quest_categories for why materialising ~4000 ids was the wrong
        // shape and what the measurement cost.
        std::unordered_set<std::string> new_categories;
        size_t started_quests = 0;
        size_t skipped_completed = 0;

        // Conditions whose `target` was NOT read, by leaf class name. The exclusion is a
        // decision someone has to be able to check, so what it drops is counted and
        // named rather than assumed. Expected population is ConditionPlaceBeacon /
        // ConditionLeaveItemAtLocation (both ConditionZone) and the place/location
        // conditions; anything with "Item" in its name appearing here is a BUG.
        std::unordered_map<std::string, int> excluded_conditions;
        // Target strings the item-template dictionary does not know: quest ids,
        // achievement ids, handbook-category ids, condition ids. Counted here at
        // function scope so the summary line after the walk can report it.
        size_t rejected_not_a_template = 0;
        // WHICH condition class each rejected string came from, and one example id per
        // class.
        //
        // Added 2026-10-19 because a bare total of 360 was being read as a conclusion.
        // It is not one. The log names exactly two things about those strings -- that
        // ConditionQuest's `target` is a quest id, from the game's own exception text --
        // and nothing at all about the other ~350. "Hand over items", the condition the
        // player actually cares about, could have been any of quest ids, handbook
        // categories, achievement ids, or the right answer wearing the wrong shape.
        //
        // Those need different fixes and a total cannot choose between them, so this is
        // the measurement that chooses: one extra map on a once-per-raid walk, and the
        // log line below answers in a single raid what an afternoon of reading the dump
        // did not.
        std::unordered_map<std::string, size_t> rejected_by_class;
        std::unordered_map<std::string, std::string> rejected_sample;
        // How many quest targets named a HANDBOOK CATEGORY and were CARRIED as one.
        // Not "expanded": expanding a category is ~4000 ids materialised on the
        // game thread, and the 2026-10-18 attempt at it found nothing because it
        // looked the category id up in the ITEM dictionary. Carried by id, the
        // question is answered per item at predicate time
        // (handbook_category_is_targeted) for two hash lookups.
        size_t category_targets_carried = 0;
        // WHY A TARGET WAS NOT CARRIED, split into the two answers that mean
        // different things: the handbook was not reachable when the walk ran, or
        // the string is neither an item template nor a category -- a quest id, a
        // trader id, "AnyPmc".
        size_t category_targets_no_table = 0;
        size_t category_targets_not_in_table = 0;
        std::vector<std::string> category_no_table_sample;
        std::vector<std::string> category_not_in_table_sample;

        // A census of EVERY condition class the walk saw, and what became of each.
        //
        // Added 2026-10-19 after the QuestItemsList line reported "our condition set knows
        // 0" of the 2 quest items the game actually spawned. The two diagnostics above
        // describe only conditions that FAILED -- rejected, excluded -- so between them
        // they account for nothing that succeeded, and the most interesting class of all
        // (ConditionHandoverItem, whose `target` is a string[] of item template ids at
        // 0xE0 per the dump, and which therefore contributed successfully) was invisible
        // in both. "Is this ConditionHandover?" was being answered by inference from an
        // absence.
        //
        // This makes it a reading: every class, how many were seen, how many of their
        // targets became ids, and two example ids for the ones that did.
        //
        // Samples capped at 2 per class, because a raid has ~30 classes and a log nobody
        // reads to the end is a log nobody reads.
        struct condition_census {
            size_t seen = 0;
            size_t kept = 0;
            std::vector<std::string> sample;
            // EVERY id this class kept, not a sample of them.
            //
            // This is what makes "which item am I supposed to find" answerable:
            // the handover items are named, and the player can hunt for them by
            // name instead of by a 24-hex id.
            std::vector<std::string> kept_ids;
            
            // THE CONDITION'S OWN TEXT, and it is the one thing the census was
            // missing. The ids say what the quest WANTS; the text says what it
            // ASKS FOR, and for a sidequest the second is where the category is
            // -- "hand over burnables and common household items".
            //
            // The game's own FormattedDescription, and the raw TARGET-IS-CATEGORY
            // field beside it: the field is what the quest's JSON said, and the
            // property is what the game concluded from it.
            std::string description;
            std::string target_is_category;
            // HOW MANY the condition wants -- its `value` field, and it is the count the
            // quest asks for ("hand over FIVE Household goods"). The SPT quest dump
            // says so: a HandoverItem condition carries `target` (the item ids) and
            // `value` (how many of them).
            //
            // A per-CONDITION count, not a per-item one, and that is not a detail: the
            // condition names TEN items and wants FIVE of them, so "5" belongs to the
            // group and no individual item can be said to be wanted five times.
            int count = 0;
            };
        std::unordered_map<std::string, condition_census> census;

        const auto note_census_seen = [&](const char* leaf) {
            if (leaf) ++census[leaf].seen;
        };
        // The condition comes along, because the census's job is to say what the
        // quest ASKS FOR and only the condition knows that.
        const auto note_census_kept = [&](const char* leaf, const std::string& id,
            Il2CppObject* cond) {
            if (!leaf) return;
            auto& c = census[leaf];
            ++c.kept;
            if (c.sample.size() < 2) c.sample.push_back(id);
            c.kept_ids.push_back(id);
            // The text, ONCE per class: the descriptions are long and a raid
            // has dozens of conditions, so one per class is enough to see what
            // each one asks for.
            if (c.description.empty() && cond) {
                // The count, from the condition's own `value` field.
                const FieldInfo* vf = il2utils::resolve_field(cond->klass, "value");
                if (vf && vf->offset > 0) {
                    const UINT64 va = reinterpret_cast<UINT64>(cond) + vf->offset;
                    if (is_readable_address_cached(reinterpret_cast<void*>(va), sizeof(int)))
                        c.count = *reinterpret_cast<const int*>(va);
                }                c.description = condition_formatted_description(cond);
                c.target_is_category = condition_target_is_category_field(cond);
            }
        };

        // get_QuestController is a pure field return (`mov rax,[rcx+0B58h];
        // ret`, 1.4.0.0.49581): Player._questController sits at 0xB58,
        // so read the field directly. main_player was null/klass-checked above.
        Il2CppObject* quest_controller = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(main_player)
            + game_structs::Player::quest_controller);
        if (!quest_controller) return;
        // get_Quests is a compiler-generated auto-property: its
        // <Quests>k__BackingField sits at 0x68 (dump.cs:638062), so the managed
        // getter is a pure field return. Read the field directly instead of
        // resolving and invoking the getter on every refresh. The receiver was
        // null-checked immediately above.
        Il2CppObject* quest_book = *reinterpret_cast<Il2CppObject**>(
            reinterpret_cast<uintptr_t>(quest_controller)
            + game_structs::QuestController::quests);
        if (!quest_book) return;
        // How the nested walk went, because "0 nested quests walked" and "the lookup
        // never resolved" are different failures and the log has to tell them apart.
        size_t nested_quest_targets = 0;
        size_t nested_quest_unresolved = 0;
        size_t nested_quests_walked = 0;
        // The player's quests, by status. EQuestStatus has eleven values and the
        // twelfth bucket is "a status this build does not have".
        //
        // A quest the walk SKIPS leaves no trace anywhere else: not in the set,
        // not in the censuses, not in the "started quest(s)" count. So "the sidequest's
        // items are not marked" had no way to say whether the quest was at a status
        // the walk skips or whether its conditions were read and rejected. This
        // counts them, so the next log answers it.
        int status_census[12] = {0};
        size_t available_quests = 0;
        // The player's quests, by template id, for the TARGET TABLE pass.
        std::vector<std::string> player_quest_ids;
        // The status of each entry in `player_quest_ids`, same index. The table
        // pass needs it because a quest at AvailableForFinish (3) has ALREADY
        // completed the objectives its AvailableForFinish conditions name, and
        // its table ids are therefore ghosts: keeping them marks and teleports
        // items from an objective the player is done with.
        std::vector<int> player_quest_status;
        // Item ids named by conditions that the live walk found to be already
        // completed (CompletedConditions Contains). The table pass must not
        // re-add them: that is exactly the "completed objective's item still
        // marked and teleported" report, because the table carries the whole
        // phase including the done ones.
        std::unordered_set<std::string> completed_quest_item_ids;
        // How many of the skipped completed conditions actually named an item
        // (vs. a quest, trader, kill target, ...). If this is small, the
        // completed-item filter cannot do much and the report is about something
        // else (e.g. the sidequest filter, which is user-driven).
        size_t skipped_completed_item = 0;
        // What the TARGET TABLE contributed, for the log line that says whether
        // it was consulted at all: how many of the player's quests it knows, and
        // how many ids it added that the live walk had not.
        size_t quest_table_quests = 0;
        size_t quest_table_new_ids = 0;
        // Quests the table pass skipped because they are at AvailableForFinish:
        // their objectives are done, so their ids would be ghosts.
        size_t quest_table_skipped_finished = 0;
        // The table's kept-id total split by quest status, because the walk
        // deliberately visits AvailableForStart as well as Started and the log
        // has never said what that costs. If the available share is large, the
        // next change is to stop walking it; if it is small, this line says the
        // question is closed rather than leaving it to be re-argued.
        size_t table_kept_started = 0;
        size_t table_kept_available = 0;
        unity::list* quests_data =
            Il2CppObjectInstance(quest_book).get_field<unity::list*>("_questsData");
        if (!quests_data || !quests_data->m_p_list_array) return;

        // THE WORK LIST, and it GROWS -- which is the whole point of this change.
        //
        // A quest's item conditions can live on ANOTHER quest. `ConditionQuest` is a
        // ConditionOneTarget whose `target` is a QUEST id (dump.cs: `public sealed
        // class ConditionQuest : ConditionOneTarget`, and ConditionOneTarget.target is
        // `public string target` at 0xE0), and a SideQuest reaches its sub-quests
        // through it. The collector read that string and REJECTED it -- correctly, it is
        // a quest id and not a template id -- and then never went to the quest it
        // named.
        //
        // So the handover items, which the player has been chasing since 2026-10-17,
        // sat on quests the walk never visited: the nested quest behind a
        // ConditionQuest, whose OWN status is not Started (it is a part of its parent's
        // chain), and the walk's `Status != 2` filter dropped it.
        //
        // The game's own error text said so and we read it as noise: "quest
        // 597a0f5686f774273b74f676 (SideQuest), condition ConditionQuest, stage
        // text_of: managed exception: Cannot find template with id
        // 597a0e5786f77426d66c0636" -- the game trying to name a QUEST as if it were
        // an item template, which is exactly what a ConditionQuest target is.
        //
        // The status filter applies ONLY to the SEED. A nested quest is relevant
        // because its parent is started, whatever its own status says.
        std::vector<Il2CppObject*> quests_to_walk;
        std::vector<Il2CppObject*> quest_completed_sets;
        std::unordered_set<uintptr_t> visited_quests;
        // The quest ids a ConditionQuest pointed at, collected while the walk reads
        // the conditions and resolved afterwards.
        std::vector<std::string> nested_quest_ids;
        // The id -> quest map, built HERE rather than by calling the game's
        // GetConditional -- see the note at the resolution site for why that method
        // must not be called. It covers EVERY quest in the book, not just the
        // started ones, because a ConditionQuest can name a quest that is not itself
        // started, and the Status filter is exactly what hid those.
        std::unordered_map<std::string, Il2CppObject*> quest_by_id;
        quests_to_walk.reserve(64);

        for (size_t i = 0; i < quests_data->m_p_list_array->max_length; ++i)
        {
            Il2CppObject* quest_data =
                il2cpp_array_elements<Il2CppObject*>(quests_data->m_p_list_array, quests_data->m_p_list_array->max_length)[i];
            if (!quest_data) continue;
            Il2CppObjectInstance qd(quest_data);
            Il2CppObject* quest = qd.get_field<Il2CppObject*>("Quest");
            if (!quest)
                quest = qd.get_field<Il2CppObject*>("<Quest>k__BackingField");
            if (!quest) continue;
            Il2CppObjectInstance q(quest);

            // THE ID, for every quest, started or not. The quest's template id is
            // what a ConditionQuest names, so the map is keyed on it.
            //
            // One managed call per quest, on a walk that already reads every
            // quest's conditions, so it is not a new cost class -- but it is a
            // managed call that can throw, so it is guarded: a quest whose template
            // is missing simply has no entry, and the walk carries on.
            //
            // The id is ALSO kept, for the TARGET TABLE pass below: the table is
            // keyed by the quest's template id, and it is the only source for a
            // quest whose conditions the live book does not expose.
            std::string quest_template_id;
            {
                Il2CppObject* tmpl = q.get_field<Il2CppObject*>("_template");
                if (tmpl) {
                    // QuestTemplate.get_Id is a compiler-generated auto-property:
                    // <Id>k__BackingField at 0x10 (dump.cs:639129). One field read
                    // per quest instead of a resolved managed call that can throw.
                    Il2CppString* qid = *reinterpret_cast<Il2CppString**>(
                        reinterpret_cast<uintptr_t>(tmpl) + game_structs::QuestTemplate::id);
                    if (qid) {
                        const std::string id_str = il2utils::conv_string(qid);
                        if (!id_str.empty()) {
                            quest_by_id.emplace(id_str, quest);
                            quest_template_id = id_str;
                        }
                    }
                }
            }
            // The quests that still need their items, and the STATUS is what says
            // so -- but it is THREE statuses, and the third one is the sidequest.
            //
            //   1 = AvailableForStart  -- the quest is offered and the player has not
            //                             taken it yet. Its items are still the items
            //                             the player is going to have to go and get.
            //   2 = Started
            //   3 = AvailableForFinish -- the player can HAND IT IN
            //
            // The first version walked only status 2, and its comment said
            // "AvailableForFinish (3) means every finish condition is already
            // satisfied". That is a misreading: a quest in status 3 is one the
            // player can COMPLETE, and the conditions that say what to hand in
            // are in its AvailableForFinish collection -- which the quest ESP
            // has always read ("Collections keyed by Started or AvailableForFinish
            // ... on every quest at one of those two statuses").
            //
            // So the sidequest's handover conditions -- a ConditionHandoverItem
            // naming TEN items and wanting FIVE of them -- were never visited,
            // because the quest is in the very state the walk skipped. The
            // SPT quest dump says what they look like:
            //
            //   === quest 5a0327ba86f77456b9154236  type=PickUp ===
            //   NAME: Fuel Shortage
            //   DESC: Hand over the found in raid items from the Household goods
            //         category
            //   [AvailableForFinish] HandoverItem target=[10 item ids] value=5
            //
            // and the census confirmed it from the other side: the only class
            // that YIELDED ids was ConditionCompletableItem, and
            // ConditionHandoverItem never appeared at all.
            //
            // AND STATUS 1 WAS WALKED THEN -- it is not any more, see the
            // SUPERSEDED note below. It was the 2026-10-22 measurement. The
            // 08:54 log read "14 active-quest item id(s) from 79 started quest(s)"
            // with 434 conditions walked, and the censuses accounted for every one
            // of them:
            //
            //   yielded 28 (ConditionCompletableItem) + rejected 310 + skipped 96
            //
            // -- and the 310 were exactly ConditionQuest=224,
            // ConditionGlobalVariableValue=48, ConditionTraderLoyalty=24 and
            // ConditionKills=14. There was no room for ConditionHandoverItem
            // anywhere in that accounting, so it was never walked: the quest that
            // named the sidequest's items is at a status the walk skipped.
            //
            // SUPERSEDED 2026-10-25 by 7c2c3e94c, and the paragraph above is kept
            // because it is why the walk reached the right quests at all. Status 1
            // used to be walked on the theory that a quest the player is about to
            // take is a quest whose items they are about to need. In practice it put
            // the items of every OFFERED quest into the active set, so the ESP marked
            // loot for quests the player had not accepted -- the second half of the
            // "still magenta after the quest is done" report. ONLY Started (2)
            // contributes now. AvailableForFinish (3) is out for the opposite
            // reason: its conditions are already met, so its items are not needed.
            Il2CppObject* status_data = q.get_field<Il2CppObject*>("_statusData");
            if (!status_data)
                status_data = q.get_field<Il2CppObject*>("<StatusData>k__BackingField");
            if (!status_data) continue;
            const int quest_status = Il2CppObjectInstance(status_data).get_field<int>("Status");
            // THE STATUS CENSUS, because a quest that is not walked leaves no
            // trace at all. EQuestStatus has eleven values, and the twelfth
            // bucket is "a status this build does not have" -- which is a
            // different fact from any of the eleven and worth its own count.
            if (quest_status >= 0 && quest_status <= 10) ++status_census[quest_status];
            else ++status_census[11];
            if (quest_status != 2) continue;
            ++started_quests;
            if (!quest_template_id.empty())
            {
                player_quest_ids.push_back(quest_template_id);
                player_quest_status.push_back(quest_status);
            }
            visited_quests.insert(reinterpret_cast<uintptr_t>(quest));
            quests_to_walk.push_back(quest);
            // Read CompletedConditions (persisted objective completion) so the
            // condition walk can skip already-completed objectives below.
            Il2CppObject* completed_set = nullptr;
            {
                Il2CppObjectInstance qd_inst(quest_data);
                completed_set = qd_inst.get_field<Il2CppObject*>("CompletedConditions");
            }
            quest_completed_sets.push_back(completed_set);
            if (!completed_set)
                logger::debug("quest source: CompletedConditions null for quest idx={}", quests_to_walk.size() - 1);
        }

        for (size_t qi = 0; qi < quests_to_walk.size(); ++qi)
        {
            Il2CppObject* quest = quests_to_walk[qi];
            Il2CppObjectInstance q(quest);

            const auto get_conditions = q.get_method<Il2CppObject* (*)(Il2CppObject*)>(
                "get_Conditions", 0, false);
            if (!get_conditions) continue;
            Il2CppObject* conditions_obj = get_conditions(quest);
            auto* cond_dict = reinterpret_cast<unity::dict<int, Il2CppObject*>*>(conditions_obj);
            if (!cond_dict || !cond_dict->m_p_entries) continue;

            for (int di = 0; di < cond_dict->m_i_count; ++di)
            {
                Il2CppObject* collection = cond_dict->get_value_by_index(di);
                if (!collection) continue;
                unity::list* clist =
                    Il2CppObjectInstance(collection).get_field<unity::list*>("List");
                if (!clist || !clist->m_p_list_array) continue;
                for (size_t ci = 0; ci < clist->m_p_list_array->max_length; ++ci)
                {
                    Il2CppObject* condition =
                        il2cpp_array_elements<Il2CppObject*>(clist->m_p_list_array, clist->m_p_list_array->max_length)[ci];
                    if (!condition || !condition->klass || !condition->klass->name) continue;
                    const char* cname = condition->klass->name;
                    if (!cname) continue;

                    // AV hardening (09-25 evening crash): `target` is only read
                    // when its declared element type is System.String — condition
                    // classes declare it as MongoID[]/other types too, and reading
                    // those as Il2CppString* is a wild-pointer deref.
                    // WHICH CONDITIONS' `target` HOLDS ITEM TEMPLATE IDS.
                    //
                    // `target` is declared on ConditionMultipleTargets (GameDump 115147510,
                    // EFT.Quests, string[] @0xE0), so every subclass HAS the field -- but
                    // only some of them mean an item by it. Exactly four derive from it:
                    //
                    //   ConditionItem               ITEM TEMPLATE IDS. Its only three
                    //                               subclasses are ConditionFindItem,
                    //                               ConditionHandoverItem and
                    //                               ConditionWeaponAssembly.
                    //   ConditionSellItemToTrader   ITEM TEMPLATE IDS (it has its own
                    //                               separate `trader` field @0xE8).
                    //   ConditionSearchAndDestroy   enemy archetypes.
                    //   ConditionZone               ZONE NAMES.
                    //
                    // The last two are why the collector used to file "gazel" into the
                    // active-quest ITEM set. It is a ConditionPlaceBeacon zone id -- the
                    // log proves it: `quest esp: place condition ConditionPlaceBeacon
                    // zoneIds=1 id=gazel`. It can never match a template id, so it was
                    // harmless in the set, but it inflated the "unresolved categories"
                    // count and made that number lie about how many categories were
                    // actually missed.
                    //
                    // The gate walks the ANCESTOR chain rather than matching the leaf
                    // name, for the same reason item_categories::loot_from_ancestry does:
                    // three named leaves today, and a new ConditionItem subclass must not
                    // require editing here. Bounded by the same 24-deep slack that walk
                    // uses, so a malformed image cannot turn this into a spin.
                    // A WHITELIST IS THE WRONG SHAPE HERE, and this file has the scar to prove
                    // it. The first version whitelisted `ConditionItem` +
                    // `ConditionSellItemToTrader` and collected ZERO ids from 83 started
                    // quests -- because ConditionCompletableItem, which is THE
                    // hand-in-an-item condition, descends from ConditionOneTarget and
                    // from neither. 19 of them in one raid:
                    //
                    //   2026-10-18 13:32 quest source: 0 active-quest item id(s) from 83
                    //   started quest(s); skipped 412 non-item condition(s) [...,
                    //   ConditionCompletableItem=19, ...]
                    //
                    // and filter 1 teleported 29 quest items flagged on the object and
                    // nothing else. The failure modes are NOT symmetric:
                    //
                    //   including a non-item target -> one string in a set that never
                    //                                   matches a template id. Harmless.
                    //   excluding an item target   -> a quest item silently stops being
                    //                                   teleportable. Silent, and total.
                    //
                    // So: collect by default, and exclude only the five bases named
                    // below. Four are excluded because their `target` is demonstrably
                    // a place, a zone, or an archetype rather than an item; the fifth
                    // names item ids but is not a set of items to OBTAIN (see the
                    // measured note on it). `target` is declared
                    // on ConditionMultipleTargets (string[] @0xE0) AND on
                    // ConditionOneTarget (string @0xE0) -- two separate bases, which is
                    // precisely what the whitelist missed.
                    const auto target_is_not_a_required_item_set = [](const Il2CppObject* cond) {
                        for (const Il2CppClass* k = cond->klass; k && k != k->parent;
                             k = k->parent) {
                            const char* n = k->name;
                            if (!n) continue;
                            if (std::strcmp(n, "ConditionZone") == 0
                                || std::strcmp(n, "ConditionSearchAndDestroy") == 0
                                || std::strcmp(n, "ConditionVisitPlace") == 0
                                || std::strcmp(n, "ConditionLocationTrigger") == 0
                                // Item ids, and excluded anyway: this condition asks
                                // for a COUNT ("sell 75 items"), and its target is
                                // everything the trader buys. Measured against
                                // quests.json 2026-10-28: the five SellItemToTrader
                                // conditions carry 3927/106/4172/3984/3929 targets and
                                // their union is 4,195 distinct ids -- 92.4% of every
                                // distinct target id in the dump. Collected, nearly the
                                // whole item database would enter the set and every
                                // loot item would go magenta. The static table excludes
                                // this class for the same reason and records the same
                                // finding as 4,215 ids added (tools/build_quest_
                                // targets.py, "THE CONDITION TYPES").
                                || std::strcmp(n, "ConditionSellItemToTrader") == 0)
                                return true;
                        }
                        return false;
                    };

                    // `add_target` is now just the insert. The category-expansion branch
                    // that used to live here is GONE, and that is a measured removal, not
                    // a revert: the 2026-10-18 12:05 log read
                    //   0 expanded, 0 template id(s) added, 325 unresolved
                    // while reporting `db parent-link misses 0` -- the ItemTemplate tree
                    // read was perfect and the handbook category ids (the 597a... range)
                    // simply are not keys in the template dictionary. Two disjoint
                    // hierarchies. So the branch could only ever cost: each miss ran a
                    // full 6,006-row name scan with a std::string allocated per
                    // comparison, ~2M allocations per refresh on the game thread, to
                    // discover nothing. The tree read it depended on is kept and still
                    // measured -- see game_items::template_tree_nodes -- because "the
                    // template dictionary has N category nodes" is the fact any future
                    // route needs, and it is the fact that disproved this one.
                    // THE CLASS GATE IS NOT THE FILTER. It is a coarse pre-pass, and it is not
                    // sufficient on its own -- measured, twice, the hard way.
                    //
                    // A blacklist (collect by default, exclude four bases) fixed the
                    // whitelist bug that dropped ConditionCompletableItem and took the
                    // set from 0 to 286. It was too permissive in the other direction,
                    // and the template cross-reference says exactly how much:
                    //
                    //   quest source: 14/286 active-quest ids are known item templates
                    //   (db has 6006); unknown sample=[6a4b9c9a60b56d421cceea18,
                    //   597a0f5686f774273b74f676, 67c07b03354fca26a0008082, ...]
                    //
                    // Read the unknowns. 597a... is the handbook-CATEGORY range and 67b...
                    // is the QUEST range, so 272 of 286 entries are not item ids at all:
                    // they are the `target` of ConditionQuest, ConditionCompleteCondition,
                    // ConditionAchievementUnlocked, ConditionTraderLoyalty and the rest --
                    // real, readable strings that simply do not name an item.
                    //
                    // Both approaches were wrong in the same way: they tried to decide
                    // "does this string name an item?" from the CONDITION CLASS, when
                    // the answer is knowable from the STRING itself. An item that spawns
                    // in a raid necessarily has an ItemTemplate, and the mod already
                    // builds the whole 6,006-entry template dictionary. So ask the
                    // dictionary. A class-name table can never be complete; this is.
                    //
                    // FAIL-OPEN, deliberately, and not merely as a nicety. If the item db
                    // is not up yet, we cannot tell an item id from a quest id, and
                    // committing a garbage set would be worse than committing none:
                    // `is_active_quest_item_id` returns TRUE for everything before its
                    // first successful refresh, so an early empty-but-committed set
                    // would silently turn every item in the raid into a quest item for
                    // both ESP and the teleporter. Instead the refresh declines to
                    // commit, `refreshed` stays false, and both consumers keep the old
                    // flag-only behaviour until the db is available.
                    const game_items::db_snapshot_ptr item_db = game_items::snapshot();
                    const bool item_db_usable = item_db && !item_db->entries.empty();
                    const auto add_target = [&](const std::string& entry, const char* leaf,
                        Il2CppObject* cond) {
                        if (entry.empty()) return;
                        // Skip conditions that are already completed -- their item ids
                        // must not stay in the active set after the objective is done,
                        // otherwise completed quest items are still marked on ESP and
                        // teleported (ghost items).
                        if (qi < quest_completed_sets.size() && quest_completed_sets[qi])
                        {
                            mongo_id cond_id{};
                            {
                                Il2CppObjectInstance cond_inst(cond);
                                cond_id = cond_inst.get_field<mongo_id>("<id>k__BackingField");
                            }
                            if (!(cond_id.time_stamp == 0 && cond_id.counter == 0 && cond_id.string_id == nullptr))
                            {
                                bool is_completed = false;
                                // Progress checker: catches HandoverItem whose required count
                                // has been met even though CompletedConditions is only
                                // persisted on some transitions.
                                {
                                    // get_ProgressCheckers is a pure field return
                                    // (`mov rax,[rcx+40h]; ret`): read Conditional's
                                    // backing field directly (see game_structs).
                                    Il2CppObject* co = quest
                                        ? *reinterpret_cast<Il2CppObject**>(
                                              reinterpret_cast<uintptr_t>(quest)
                                              + game_structs::Conditional::progress_checkers)
                                        : nullptr;
                                    if (co) {
                                        auto* dict = reinterpret_cast<unity::dict<Il2CppObject*, Il2CppObject*>*>(co);
                                        if (dict && dict->m_p_entries) {
                                            Il2CppObject* checker = dict->get_value_by_key(cond);
                                                if (checker && checker->klass) {
                                                    const auto ic = il2utils::get_method<bool (*)(Il2CppObject*)>(checker->klass, "IsCompleted", 0, false);
                                                    if (ic && ic(checker)) is_completed = true;
                                                    if (!is_completed) {
                                                        const auto gic = il2utils::get_method<bool (*)(Il2CppObject*)>(checker->klass, "get_IsCompleted", 0, false);
                                                        if (gic && gic(checker)) is_completed = true;
                                                    }
                                                    if (!is_completed) {
                                                        FieldInfo* cv_field = il2utils::resolve_field(checker->klass, "_currentValue");
                                                        if (cv_field) {
                                                            char* base = reinterpret_cast<char*>(checker) + cv_field->offset;
                                                            bool has = *reinterpret_cast<bool*>(base);
                                                            if (has) {
                                                                double cur = *reinterpret_cast<double*>(base + 8);
                                                                FieldInfo* val_field = il2utils::resolve_field(cond->klass, "_value_k__BackingField");
                                                                float req = 0.f;
                                                                if (val_field) req = *reinterpret_cast<float*>(reinterpret_cast<char*>(cond) + val_field->offset);
                                                                if (req > 0.f && cur >= (double)req) is_completed = true;
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                    }
                                }
                                // CompletedConditions HashSet (persisted objective completion).
                                if (!is_completed) {
                                    const MethodInfo* contains_method =
                                        il2utils::resolve_method(quest_completed_sets[qi]->klass, "Contains", 1);
                                    if (contains_method && contains_method->methodPointer) {
                                        mongo_id id_copy = cond_id;
                                        is_completed =
                                            il2utils::bind_method<bool (*)(Il2CppObject*, void*, const MethodInfo*)>(contains_method)(quest_completed_sets[qi], &id_copy, contains_method);
                                    }
                                }
                                // Quest.IsConditionDone (live progress, before turn-in).
                                if (!is_completed) {
                                    const MethodInfo* done_method = il2utils::resolve_method(quest->klass, "IsConditionDone", 1);
                                    if (done_method && done_method->methodPointer) {
                                        is_completed = il2utils::bind_method<bool (*)(Il2CppObject*, Il2CppObject*, const MethodInfo*)>(done_method)(quest, cond, done_method);
                                    }
                                }
                                // Profile.GetTaskConditionCounter(quest, conditionId) — official API
                                // to look up TaskConditionCounter with _value reflecting live
                                // progress. MongoID (24 bytes) is passed by reference.
                                if (!is_completed) {
                                    Il2CppObject* profile = try_get_field_object(main_player, "Profile");
                                    if (profile && profile->klass) {
                                        auto method = il2utils::resolve_method(profile->klass, "GetTaskConditionCounter", 2);
                                        if (method && method->methodPointer) {
                                            using Fn = Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, const mongo_id*, const MethodInfo*);
                                            Fn fn = reinterpret_cast<Fn>(method->methodPointer);
                                            Il2CppObject* counter = fn(profile, quest, &cond_id, method);
                                            if (counter && counter->klass) {
                                                int32_t counter_val = *reinterpret_cast<int32_t*>(reinterpret_cast<char*>(counter) + 0x40);
                                                FieldInfo* val_field = il2utils::resolve_field(cond->klass, "_value_k__BackingField");
                                                float req = 0.f;
                                                if (val_field) req = *reinterpret_cast<float*>(reinterpret_cast<char*>(cond) + val_field->offset);
                                                if (req > 0.f && (float)counter_val >= req) is_completed = true;
                                            }
                                        }
                                    }
                                }
                                if (is_completed) {
                                    ++skipped_completed;
                                    if (leaf && std::strstr(leaf, "Item") != nullptr) ++skipped_completed_item;
                                    // Record the completed target so the table pass can drop it.
                                    if (item_db_usable && item_db->index.find(entry) == item_db->index.end()) {
                                        const auto hb = handbook_table_snapshot();
                                        if (hb) {
                                            const auto cat = hb->category_items.find(entry);
                                            if (cat != hb->category_items.end())
                                                for (const std::string& m : cat->second)
                                                    completed_quest_item_ids.insert(m);
                                            for (const auto& pair : hb->category_parent) {
                                                if (pair.second != entry) continue;
                                                const auto sub = hb->category_items.find(pair.first);
                                                if (sub == hb->category_items.end()) continue;
                                                for (const std::string& m : sub->second)
                                                    completed_quest_item_ids.insert(m);
                                            }
                                        }
                                    } else {
                                        completed_quest_item_ids.insert(entry);
                                    }
                                    return;
                                }
                            }
                        }
                        // Not completed: the target is something the player still
                        // has to hand in. Decide WHAT it names, once, here.
                        //
                        // AN ITEM TEMPLATE goes in the id set. Anything else used
                        // to go in as well, which is how a "246 quest item id"
                        // set came to hold 43 item templates and 203 strings the
                        // dictionary has never heard of (measured 2026-10-31
                        // 13:56:01: `43/249 active-quest ids are known item
                        // templates`). A string that is not an item cannot match
                        // an item; it only made the set look healthy while the
                        // press matched nothing.
                        if (item_db_usable && item_db->index.find(entry) != item_db->index.end())
                        {
                            note_census_kept(leaf, entry, cond);
                            new_ids.insert(entry);
                            return;
                        }

                        // A HANDBOOK CATEGORY is the other thing a quest names, and
                        // it is CARRIED rather than expanded. The category id goes
                        // into a second set and the per-item question is asked at
                        // predicate time; "Burnables" is ~4000 materialised ids if
                        // it is expanded and one hash lookup if it is not.
                        //
                        // The two counts below are separate because "the handbook
                        // was not there yet" and "this string is a quest id" need
                        // different fixes, and a single total cannot say which.
                        const bool have_handbook = static_cast<bool>(handbook_table_snapshot());
                        if (have_handbook)
                        {
                            const std::string category = handbook_category_id_for_target(entry);
                            if (!category.empty())
                            {
                                if (new_categories.insert(category).second)
                                    ++category_targets_carried;
                                note_census_kept(leaf, entry, cond);
                                return;
                            }
                        }

                        // Neither: a quest id, a trader id, a kill target
                        // ("AnyPmc"). Counted by class so the population stays
                        // attributable, and counted in total so the summary's
                        // "rejected as non-templates" is a measurement rather
                        // than the constant 0 it was before this change.
                        if (!have_handbook)
                        {
                            ++category_targets_no_table;
                            if (category_no_table_sample.size() < 6)
                                category_no_table_sample.push_back(entry);
                            return;
                        }
                        ++category_targets_not_in_table;
                        if (category_not_in_table_sample.size() < 6)
                            category_not_in_table_sample.push_back(entry);
                        ++rejected_not_a_template;
                        if (rejected_by_class[leaf]++ == 0)
                            rejected_sample[leaf] = entry;
                    };

                    const auto collect_string_targets =
                        [&](Il2CppObject* cond) {
                            // Hoisted out of the exclusion branch below so the four
                            // add_target calls can attribute a rejection. It is the same
                            // expression that branch already used.
                            const char* leaf = cond && cond->klass && cond->klass->name
                                ? cond->klass->name : "?";
                            note_census_seen(leaf);
                            if (target_is_not_a_required_item_set(cond)) {
                                // Counted by leaf name so the exclusion is measurable
                                // rather than merely present. This line is what named
                                // ConditionCompletableItem after it had already been
                                // dropped -- a gate that silently skips conditions is
                                // exactly how quest items go missing with every count
                                // looking healthy.
                                ++excluded_conditions[leaf];
                                return;
                            }
                            const FieldInfo* tf =
                                il2utils::resolve_field(cond->klass, "target");
                            if (!tf || !tf->type) return;

                            // Single plain string target. ConditionOneTarget declares
                            // `public string target;` @0xE0, and ConditionCompletableItem
                            // / ConditionQuest / ConditionTraderLoyalty derive from it.
                            if (tf->type->type == IL2CPP_TYPE_STRING)
                            {
                                Il2CppString* str = *reinterpret_cast<Il2CppString**>(
                                    reinterpret_cast<uintptr_t>(cond) + tf->offset);
                                add_target(il2utils::conv_string(str), leaf, cond);
                                return;
                            }

                            // `string[]` -- THE SHAPE THAT CARRIES THE ITEM IDS, AND THE
                            // ONE THAT WAS NEVER READ.
                            //
                            // ConditionMultipleTargets declares
                            // `public string[] target;` @0xE0, and ConditionItem derives
                            // from it, so ConditionFindItem and ConditionHandoverItem --
                            // the two classes that name ITEM TEMPLATE IDS most often --
                            // are BOTH this shape. The quest dump has 447 HandoverItem and
                            // 378 FindItem conditions, against 109 ConditionCompletableItem.
                            //
                            // A `string[]` is IL2CPP_TYPE_SZARRAY, not GENERICINST: an
                            // array of System.String, not a List<T>. There was no branch
                            // for it, so every one of those conditions fell through to the
                            // GENERICINST test at the bottom and returned having read
                            // nothing. The only class that DID yield ids was
                            // ConditionCompletableItem, which descends from
                            // ConditionOneTarget -- a single `string` -- and the census
                            // said so for months without anyone reading it that way:
                            //
                            //   quest source: conditions that YIELDED ids --
                            //   ConditionTraderLoyalty seen 21 kept 18, ...,
                            //   ConditionCompletableItem seen 26 kept 25
                            //
                            // No ConditionFindItem, no ConditionHandoverItem. And it stayed
                            // invisible because that census line SKIPS classes with
                            // kept == 0, so a condition that contributed nothing printed no
                            // row at all -- "absent from the census" read as "never walked",
                            // which sent three separate investigations after the walk and
                            // the completion checks instead of after the field.
                            //
                            // What it cost, measured 2026-10-28: quest 64f731ab83cfca080a361e42
                            // wants 5 medical items from a 63-id HandoverItem, all 5 were
                            // handed over, and the 63 ids stayed in the active set -- the
                            // table pass had supplied them (it reads the SPT dump, which
                            // knows the target array) and NOTHING in the live walk could
                            // mark them completed, because the live walk never evaluated
                            // that condition at all.
                            if (tf->type->type == IL2CPP_TYPE_SZARRAY)
                            {
                                const Il2CppType* elem = tf->type->data.type;
                                if (!elem || elem->type != IL2CPP_TYPE_STRING) return;
                                auto* arr = *reinterpret_cast<Il2CppArray**>(
                                    reinterpret_cast<uintptr_t>(cond) + tf->offset);
                                const auto elems = il2cpp_array_range<Il2CppString*>(arr);
                                for (il2cpp_array_size_t ti = 0; ti < elems.size(); ++ti)
                                    add_target(il2utils::conv_string(elems[ti]), leaf, cond);
                                return;
                            }

                            // A SINGLE MongoID, declared as a bare value type rather
                            // than an array. This shape reaches here and is dropped by
                            // the GENERICINST test below, so a condition whose `target`
                            // is one MongoID contributed nothing to the set and its item
                            // was caught only by the OR'd get_QuestItem() flag -- which
                            // covers quest keys, not plain handover items.
                            // quest_objective_text.h records that ConditionFindItem's
                            // target "is not always an array", so the shape is real.
                            //
                            // NOT gated on the type's NAME: this tree has no type->name
                            // helper (il2cpp's typeHandle carries no name), so the VALUE
                            // is validated instead. Bounds-check the 24-byte struct, then
                            // read _stringID through try_read_il2cpp_string, which rejects
                            // an unreadable pointer or an out-of-range length BEFORE
                            // dereferencing it. A non-MongoID value type therefore yields
                            // "" and inserts nothing -- not the wild-pointer deref the
                            // AV-hardening note above this lambda exists to prevent.
                            //
                            // Same shape as the MongoID fallback in
                            // try_get_template_string_id (this file, below): bounds-check
                            // 0x18, read +0x10. IL2CPP_TYPE_CLASS is deliberately NOT
                            // handled: a boxed MongoID would put _stringID at +0x20 (object
                            // header), and that is an unverifiable read against a shape
                            // nothing in the dump is known to use.
                            if (tf->type->type == 0x11 /* IL2CPP_TYPE_VALUETYPE */)
                            {
                                const UINT64 field_addr =
                                    reinterpret_cast<UINT64>(cond) + tf->offset;
                                if (!is_readable_address_cached(
                                        reinterpret_cast<void*>(field_addr), 0x18))
                                    return;
                                Il2CppString* tid = *reinterpret_cast<Il2CppString**>(
                                    field_addr + 0x10);
                                add_target(try_read_il2cpp_string(tid), leaf, cond);
                                return;
                            }

                            if (tf->type->type != 0x15 /* GENERICINST */) return;
                            const auto* gc = static_cast<const Il2CppGenericClass*>(
                                tf->type->data.generic_class);
                            if (!gc || !gc->context.class_inst
                                || gc->context.class_inst->type_argc != 1)
                                return;
                            const Il2CppType* elem =
                                gc->context.class_inst->type_argv[0];
                            if (!elem) return;

                            auto* tv = *reinterpret_cast<Il2CppArray**>(
                                reinterpret_cast<uintptr_t>(cond) + tf->offset);
                            if (!tv || tv->max_length == 0) return;

                            if (elem->type == IL2CPP_TYPE_STRING) {
                                const auto tid_elems = il2cpp_array_range<Il2CppString*>(tv);
                                for (il2cpp_array_size_t ti = 0; ti < tid_elems.size(); ++ti)
                                {
                                    Il2CppString* tid =
                                    tid_elems[ti];
                                    add_target(il2utils::conv_string(tid), leaf, cond);
                                }
                            } else if (elem->type == 0x11 /* IL2CPP_TYPE_VALUETYPE */) {
                                // MongoID[] target (or another value type): each element
                                // is a struct, and MongoID (0x18 bytes) has _stringID at
                                // offset 0x10. Read it as a string pointer and let the
                                // readability check filter out non-MongoID arrays.
                                // MongoID[] target: each element is a 24-byte MongoID struct
                                // (0x0 timeStamp uint, 0x8 counter ulong, 0x10 _stringID
                                // string*). Read _stringID directly -- the MongoID's
                                // string id IS the template id convention the rest of this
                                // code uses (eft_api.h:3270, "id + ShortName"). MongoID.ToString()
                                // would also work but costs a managed call per element.
                                constexpr size_t mongo_id_size = 24;
                                for (il2cpp_array_size_t ti = 0; ti < tv->max_length; ++ti)
                                {
                                    const char* elem_ptr =
                                        reinterpret_cast<const char*>(&tv->data)
                                        + ti * mongo_id_size;
                                    Il2CppString* tid =
                                        *reinterpret_cast<Il2CppString* const*>(
                                            elem_ptr + 0x10);
                                    add_target(il2utils::conv_string(tid), leaf, cond);
                                }
                            }
                        };

                    // CounterCreator wraps its conditions in a nested
                    // ConditionCounterTemplate — recurse via get_Conditions()
                    // (returns a single ConditionCollection).
                    if (strstr(cname, "ConditionCounterCreator"))
                    {
                        const auto get_cc =
                            il2utils::get_method<Il2CppObject* (*)(Il2CppObject*)>(
                                condition->klass, "get_Conditions", 0, false);
                        if (!get_cc) continue;
                        Il2CppObject* coll = get_cc(condition);
                        if (!coll) continue;
                        unity::list* clist2 =
                            Il2CppObjectInstance(coll).get_field<unity::list*>("List");
                        if (!clist2 || !clist2->m_p_list_array) continue;
                        for (size_t ci2 = 0; ci2 < clist2->m_p_list_array->max_length; ++ci2)
                        {
                            Il2CppObject* inner =
                                il2cpp_array_elements<Il2CppObject*>(clist2->m_p_list_array, clist2->m_p_list_array->max_length)[ci2];
                            if (!inner || !inner->klass) continue;
                            collect_string_targets(inner);
                        }
                        continue;
                    }

                    // All other Condition* classes: collect `target` when it is a
                    // validated string array (FindItem/HandoverItem/...).
                    collect_string_targets(condition);
                }
            }

            // FOLLOW THE ConditionQuest TARGETS. This quest named other quests, and
            // THEIR conditions may be the ones that name the items.
            //
            // THE LOOKUP IS OURS, NOT THE GAME'S, and that is not a style choice.
            //
            // The game's own is ConditionalBook<TConditional>.GetConditional(string
            // id) -- and GetConditional is OVERLOADED. The dump has two display
            // classes for it: <>c__DisplayClass6_0 with `public string id` and
            // <>c__DisplayClass7_0 with `public int id`. So there is a
            // GetConditional(string) AND a GetConditional(int), and BOTH have
            // parameters_count == 1.
            //
            // Which is fatal, because il2utils::get_method resolves by
            // (class, name, argc) and only checks parameters_count when
            // allow_any_argc is FALSE -- and the arity check could not tell these two
            // apart anyway, because they are the same arity. The first version of this
            // called the game method with a string pointer, took the int overload,
            // and the game DIED: "crash probe: ACCESS_VIOLATION READ of
            // 0x00000000000000C0" with GameAssembly.dll+0x3E5AFF0 -- which is exactly
            // ConditionalBook<object>.GetConditional -- in the stack. The repo's own
            // note on get_method says it: "wrong arity crashes Unity".
            //
            // So the id -> quest map is built HERE, from the quest book's own
            // _questsData list, which this function already reads. One extra managed
            // call per quest (its template id) and no overloaded method at all.
            if (!nested_quest_ids.empty())
            {
                for (const std::string& nid : nested_quest_ids)
                {
                    ++nested_quest_targets;
                    if (nid.empty()) continue;
                    const auto found = quest_by_id.find(nid);
                    if (found == quest_by_id.end()) { ++nested_quest_unresolved; continue; }
                    Il2CppObject* nested = found->second;
                    if (!nested) { ++nested_quest_unresolved; continue; }
                    const uintptr_t key = reinterpret_cast<uintptr_t>(nested);
                    if (!visited_quests.insert(key).second) continue;   // already walked
                    ++nested_quests_walked;
                    quests_to_walk.push_back(nested);
                    // Read CompletedConditions for the nested quest too
                    {
                        Il2CppObject* nested_status = nullptr;
                        Il2CppObjectInstance nested_inst(nested);
                        nested_status = nested_inst.get_field<Il2CppObject*>("_statusData");
                        if (!nested_status)
                            nested_status = nested_inst.get_field<Il2CppObject*>("<StatusData>k__BackingField");
                        Il2CppObject* nested_completed = nullptr;
                        if (nested_status)
                        {
                            Il2CppObjectInstance ns_inst(nested_status);
                            nested_completed = ns_inst.get_field<Il2CppObject*>("CompletedConditions");
                        }
                        quest_completed_sets.push_back(nested_completed);
                    }
                }  // close for loop
                nested_quest_ids.clear();
            }
        }

        // THE TARGET TABLE PASS, and it is the pass that makes the SIDEQUEST's
        // items reachable.
        //
        // The live walk above reads a quest's conditions from the LIVE quest
        // book, and that has two gaps the 2026-10-22 log measures:
        //
        //   1. A quest's conditions are stored PER PHASE. The sidequest that
        //      wants "hand over these five things" keeps them in its
        //      AvailableForFinish collection -- the phase it has not reached
        //      yet -- so a quest the player has but has not handed in can have
        //      its handover targets invisible to the live walk.
        //
        //   2. The quest's condition can name a CATEGORY rather than the items,
        //      and expanding a category into its items is the one thing the
        //      live walk cannot do. The log says so:
        //
        //        quest source: category targets -- expanded 0, no-table 0,
        //        not-in-table 310
        //
        //      -- and the sidequest's own description is "hand over the found in
        //      raid items from the Household goods category". The server
        //      EXPANDED that category for us: the dump's handover condition
        //      lists thirty-seven ITEM TEMPLATE IDS, one for each thing in the
        //      category. So the table carries the expanded list, and the
        //      expansion that failed at runtime does not have to happen at
        //      runtime at all.
        //
        // The table is consulted for the player's quests -- the ones the walk
        // visits -- and its ids go through the SAME item dictionary gate as
        // everything else, so a string that is not an item template is still
        // rejected. The table is a source, not an authority: it adds ids the
        // live walk missed, and it never adds an id the game does not have.
        {
            const game_items::db_snapshot_ptr table_db = game_items::snapshot();
            const bool table_db_usable = table_db && !table_db->entries.empty();
            size_t table_quests = 0;
            size_t table_ids = 0;
            std::vector<std::string> table_items;
            std::vector<player_quest_entry> player_quests;
            for (size_t pqi = 0; pqi < player_quest_ids.size(); ++pqi) {
                const std::string& quest_id = player_quest_ids[pqi];
                const bool is_started = (pqi >= player_quest_status.size()) || (player_quest_status[pqi] == 2);
                if (!quest_targets::items_for(quest_id, table_items)) continue;
                ++table_quests;
                size_t kept = 0;
                for (const std::string& id : table_items) {
                    if (!table_db_usable) continue;
                    if (table_db->index.find(id) == table_db->index.end()) continue;
                    if (completed_quest_item_ids.count(id)) continue;  // completed objective -> ghost
                    ++kept;
                    if (is_started && new_ids.insert(id).second) ++table_ids;
                }
                if (kept == 0) continue;
                if (is_started)
                    table_kept_started += kept;
                else
                    table_kept_available += kept;
                player_quest_entry entry;
                entry.id = quest_id;
                // The quest's name is a LOCALISATION KEY, and the dump spells it
                // "<id> name" -- the same key the game's own quest list uses. The
                // id is the fallback, so a quest with no localised name is still
                // listable rather than invisible.
                entry.name = try_localize_game_key(quest_id + " name");
                if (entry.name.empty()) entry.name = quest_id;
                entry.item_count = kept;
                player_quests.push_back(std::move(entry));
            }
            quest_table_quests = table_quests;
            quest_table_new_ids = table_ids;
            // The picker's list, sorted BY NAME, because a player looks for a
            // quest by its name and not by its id.
            std::sort(player_quests.begin(), player_quests.end(),
                [](const player_quest_entry& a, const player_quest_entry& b) {
                    if (a.name != b.name) return a.name < b.name;
                    return a.id < b.id;
                });
            publish_player_item_quests(
                std::make_shared<const std::vector<player_quest_entry>>(std::move(player_quests)));
        }

        // Commit only after a successful walk. If we bailed out early at any point,
        // the global set keeps its previous contents and `refreshed` stays false,
        // so the next call retries instead of being throttled on an empty set.
        //
        // ONE MORE WAY TO FAIL CLOSED, added with the template filter: if the item db is
        // not usable, `add_target` could not tell an item id from a quest id, and
        // committing what it collected would put quest ids in a set consulted once per
        // loot item. Declining to commit leaves `refreshed` false, which is the state
        // `is_active_quest_item_id` already defines as "not ready yet, fail open" --
        // both ESP and the teleporter keep the old QuestItem-flag-only behaviour, and
        // the 1 s/10 s throttle retries. This is the difference between "the raid has
        // no outstanding quest items" and "we could not tell which strings are items",
        // and the two used to be indistinguishable.
        {
            const game_items::db_snapshot_ptr probe_db = game_items::snapshot();
            if (!probe_db || probe_db->entries.empty()) {
                g_active_quest_ids_ms = now; // keep the throttle honest about the attempt
                logger::warn("quest source: item template db not ready -- keeping the "
                    "previous set and the flag-only fallback, will retry");
                return;
            }
        }
        const size_t committed_ids = new_ids.size();
        g_active_quest_item_ids = std::move(new_ids);
        g_active_quest_categories = std::move(new_categories);
        // The completed set is COPIED, not moved: the summary below still prints a
        // sample of it. It is a few hundred short strings, once per refresh.
        g_completed_quest_item_ids = completed_quest_item_ids;
        g_active_quest_ids_refreshed = true;
        // The union count has to follow the condition set's rebuild, or
        // active_quest_item_id_count() would keep reporting the previous union.
        refresh_quest_item_union_count();

        // One line per CHANGED refresh, not per refresh: a stable raid costs a single
        // line, and the split is the diagnostic every fail-closed consumer of this set
        // leans on. "0 ids while started quests were seen" names a broken parse; "0
        // started quests" names a raid state. Without this line both look identical
        // from the outside, which is how quest items vanished from Quest ESP.
        static size_t s_last_logged_id_count = SIZE_MAX;
        if (committed_ids != s_last_logged_id_count) {
            s_last_logged_id_count = committed_ids;

            // The one-line census, inside the same changed gate as the set dump below.
            // It used to print on every 1 s/10 s refresh, so a stable raid repeated the
            // same counts for twenty minutes. The INFO census below carries the same
            // numbers and more; this DEBUG summary is now change-gated too.
            logger::debug("quest source: {} active-quest item id(s) from {} started quest(s); {} completed-condition id(s) skipped", committed_ids, started_quests, skipped_completed);

            // THE SET ITSELF, spelled out, and INSIDE the changed gate.
            //
            // Added 2026-10-19 because the census says ConditionCompletableItem yielded
            // ids and the QuestItemsList line says the game's quest item is a known
            // template that our set does not contain -- and nothing on disk said
            // whether those two sets overlap. If they do, the membership test is wrong.
            // If they do not, the game's quest item comes from somewhere we never walk.
            //
            // INSIDE THE GATE, which the first version was NOT. It printed on every
            // throttle tick, so a raid with a stable set produced the same line every
            // ten seconds for twenty minutes -- 120 lines saying the same thing, which
            // is how a log becomes unreadable. The 2026-10-20 log shows exactly that:
            // "the set -- 68dbc04cd700686fbf0d77bd" repeated from 14:37:16 to 14:48:41.
            //
            // ALL of them, not a sample: the set is 1-20 ids, which is a few hundred
            // characters on a line that now only appears when the set CHANGES.
            std::string ids;
            for (const auto& id : g_active_quest_item_ids) {
                ids += (ids.empty() ? "" : ",") + id;
            }
            logger::info("quest source: the set -- " + ids);

            // THE HANDOVER ITEMS, BY NAME.
            //
            // The ids alone do not tell a player anything. What a player needs is
            // "the quest wants a Лист. МЧС and a ЛичД.Таран", and now that the
            // handbook is reachable the item names are too.
            //
            // Only the two classes that name what the player must hand in are
            // listed: ConditionCompletableItem (a single id) and
            // ConditionHandoverItem (a `string[]`). The other classes contribute
            // quest keys and the like, which the game already spawns and the
            // teleporter already moves.
            //
            // ConditionHandoverItem joined this list on 2026-10-28, the day its
            // `target` was read at all -- before that the class could not appear
            // here because it never yielded an id (see the SZARRAY branch above).
            //
            // The names come from the game's own localisation, and a name that
            // does not resolve is reported as the id rather than dropped, so a
            // missing name is visible instead of silent.
            {
                static constexpr const char* k_handover_leaves[] = {
                    "ConditionCompletableItem", "ConditionHandoverItem"};
                for (const char* hleaf : k_handover_leaves) {
                    const auto found = census.find(hleaf);
                    if (found == census.end() || found->second.kept_ids.empty()) continue;
                    std::string line;
                    for (const std::string& id : found->second.kept_ids) {
                        if (line.size() > 1200) { line += ", ..."; break; }
                        std::string nm = try_get_item_short_name_for_template_id(id);
                        if (nm.empty()) nm = try_localize_game_key(id + " ShortName");
                        line += (line.empty() ? "" : ", ");
                        line += nm.empty() ? id : nm;
                    }
                    logger::info("quest source: handover items (" + std::string(hleaf)
                        + ", " + std::to_string(found->second.kept_ids.size())
                        + ") -- " + line);
                }

                // THE CONDITIONS THEMSELVES, and this is the dump that answers what
                // the sidequest actually ASKS FOR.
                //
                // The census already settled what the TARGETS are not: the by-class
                // line says ConditionGlobalVariableValue, ConditionKills,
                // ConditionTraderLoyalty, ConditionQuest and ConditionShots -- and
                // NOT ONE category. So the category the quest names ("burnables",
                // "common household items") is not in a target at all. It is in the
                // text, and the text is the game's own FormattedDescription.
                {
                    size_t dumped = 0;
                    for (const auto& pair : census) {
                        if (dumped >= 8) break;
                        const auto& c = pair.second;
                        if (c.description.empty()) continue;
                        ++dumped;
                        logger::info("quest source: condition " + pair.first
                            + " -- target " + (c.sample.empty() ? std::string{} : c.sample[0])
                            + " -- target-is-category " + c.target_is_category
                            + " -- wants " + std::to_string(c.count)
                            + " -- text: " + c.description);
                    }
                }
            }

            logger::info("quest source: " + std::to_string(committed_ids)
                + " active-quest item id(s) from " + std::to_string(started_quests)
                + " started quest(s) and " + std::to_string(available_quests)
                + " available quest(s), "
                + std::to_string(rejected_not_a_template)
                + " target string(s) rejected as non-templates"
                // THE NESTED WALK, and it is on the same line because it is part of
                // the same answer: how many ConditionQuest targets were followed, how
                // many of them the game could not resolve, and how many nested quests
                // were actually walked.
                //
                // "0 nested quests walked" and "the lookup never resolved" are
                // different failures, and the difference is whether the id lookup
                // works -- which is the one thing this change could have got wrong.
                + ", handbook categories carried " + std::to_string(category_targets_carried)
                + ", nested targets " + std::to_string(nested_quest_targets)
                + " unresolved " + std::to_string(nested_quest_unresolved)
                + " walked " + std::to_string(nested_quests_walked)
                // THE TARGET TABLE, and it is on the same line because it is part
                // of the same answer: how many of the player's quests the table
                // knows, and how many ids it contributed that the live walk had
                // not found. "table quests 0" says the table was never consulted
                // for this player's quests, and "table ids 0" says it was
                // consulted and had nothing the live walk did not already have.
                + ", table quests " + std::to_string(quest_table_quests)
                + " table ids " + std::to_string(quest_table_new_ids)
                + " finished quests skipped " + std::to_string(quest_table_skipped_finished)
                + " completed item ids recorded " + std::to_string(completed_quest_item_ids.size())
                + " (completed item conditions=" + std::to_string(skipped_completed_item) + ")"
                + " sample " + [&]() {
                    std::string s;
                    size_t n = 0;
                    for (const auto& id : completed_quest_item_ids) {
                        if (n++ >= 8) break;
                        if (!s.empty()) s += ",";
                        s += id;
                    }
                    return s;
                }()
                + " table kept (started=" + std::to_string(table_kept_started)
                + ", available=" + std::to_string(table_kept_available) + ")");

            // THE STATUS CENSUS, on its own line, because it answers the question
            // every other line leaves open: "the quest I am asking about is not in
            // the set" -- and the two reasons for that are completely different.
            //
            //   * the quest is at a status the walk SKIPS, so its conditions were
            //     never read. The fix is to walk that status.
            //   * the quest IS walked and its conditions were read, and the targets
            //     were rejected. The fix is in the reading.
            //
            // Nothing else in the log distinguishes them, because a skipped quest
            // contributes to no census at all. The 2026-10-22 measurement is the
            // case: 434 conditions walked, every one of them accounted for
            // (28 yielded + 310 rejected + 96 skipped), and ConditionHandoverItem
            // in NONE of the three -- so the quest that named the sidequest's
            // items was never read, and the log could not say so.
            {
                static const char* k_status_names[] = {
                    "Locked", "AvailableForStart", "Started", "AvailableForFinish",
                    "Success", "Fail", "FailRestartable", "MarkedAsFailed",
                    "Expired", "AvailableAfter", "AutoStart", "Unknown" };
                std::string census_line;
                for (int s = 0; s < 12; ++s) {
                    if (status_census[s] == 0) continue;
                    if (!census_line.empty()) census_line += ", ";
                    census_line += std::string(k_status_names[s]) + "="
                        + std::to_string(status_census[s]);
                }
                logger::info("quest source: status census -- " + census_line);
            }

            // WHY A CATEGORY TARGET WAS NOT CARRIED, when one was not, and it is
            // its own line because it is a different question from the one above.
            //
            // The old reading here was "handbook categories expanded 0" in every
            // session -- and it was the symptom of a lookup that could never match:
            // it did not expand, and the counter was never even incremented. A
            // category is now CARRIED by id (the predicate asks per item), so the
            // remaining answers are "the handbook was not there yet" and "the
            // string is neither an item template nor a category", and the ids are
            // printed because naming them is the only way to find the list they
            // belong to.
            if (category_targets_no_table > 0 || category_targets_not_in_table > 0) {
                const auto join = [](const std::vector<std::string>& v) {
                    std::string j;
                    for (const std::string& s : v) j += (j.empty() ? "" : ",") + s;
                    return j;
                };
                logger::info("quest source: category targets -- carried "
                    + std::to_string(category_targets_carried)
                    + ", no-table " + std::to_string(category_targets_no_table)
                    + ", not-in-table " + std::to_string(category_targets_not_in_table)
                    + " [not-in-table ids: " + join(category_not_in_table_sample)
                    + "] [no-table ids: " + join(category_no_table_sample) + "]");
            }

            // WHO rejected them. The total above says how many; this says which
            // condition classes they came from, with one example id each.
            //
            // The reason this is not folded into the line above is that the two answer
            // different questions and the first one was being read as the second. "360
            // rejected" reads like a verdict -- these are all the same kind of useless
            // thing -- and on 2026-10-19 it was quoted as "the 360 are quest ids" when
            // the only evidence for that was ConditionQuest specifically.
            //
            // Unsorted, because std::map would import <map> into a header this size for
            // a once-per-raid diagnostic. A handful of classes makes the order stable
            // enough in practice, and if it ever is not, that is a cosmetic change to a
            // log line and not a correctness one.
            if (!rejected_by_class.empty()) {
                std::string breakdown;
                for (const auto& [leaf, count] : rejected_by_class) {
                    const auto sample = rejected_sample.find(leaf);
                    breakdown += (breakdown.empty() ? "" : ", ");
                    breakdown += std::string(leaf) + "=" + std::to_string(count);
                    if (sample != rejected_sample.end())
                        breakdown += " [" + sample->second + "]";
                }
                logger::info("quest source: rejected-by-condition " + breakdown);
            }

            // THE CENSUS, and the line that makes "is it ConditionHandover?" a reading.
            //
            // The two lines above both describe FAILURES. Nothing logged what succeeded,
            // which is why the most consequential fact of 2026-10-19 -- that handover
            // conditions contribute fine and our set still knows 0 of what the game
            // spawned -- had to be reconstructed from the dump instead of read off the
            // log.
            //
            // DEBUG, not INFO: ~30 classes of census on every rebuild, and only
            // interesting while something is wrong. The two lines above stay INFO
            // because a steady raid must cost one line each.
            //
            // TWO LINES, and the second one is the point. A class the walk REACHED
            // and got nothing out of used to print no row at all -- so "absent from
            // the census" read as "never walked", and three separate investigations
            // went after the walk and the completion checks when the real fault was
            // a `target` shape nobody read (see the SZARRAY branch above). A checker
            // that goes quiet on failure cannot fail, so the zero rows are printed
            // too, on their own line, where they read as a fault instead of a void.
            {
                std::string c;
                std::string nothing;
                for (const auto& [leaf, e] : census) {
                    std::string& line = e.kept == 0 ? nothing : c;
                    line += (line.empty() ? "" : ", ");
                    line += std::string(leaf) + " seen " + std::to_string(e.seen)
                        + " kept " + std::to_string(e.kept);
                    if (e.kept == 0) continue;
                    line += " [";
                    for (size_t i = 0; i < e.sample.size(); ++i)
                        line += (i ? "," : "") + e.sample[i];
                    line += "]";
                }
                logger::debug("quest source: conditions that YIELDED ids -- {}", c);
                if (!nothing.empty())
                    logger::debug("quest source: conditions that yielded NOTHING -- {}", nothing);
            }
        }

        // ARE THOSE IDS ITEM TEMPLATES AT ALL?
        //
        // The container probe answered the question it was built for, and the answer
        // moved the problem rather than solving it. 2026-10-18 18:31:
        //
        //   quest probe: seen 1063 in-set 0 of set-size 285, empty-id 0
        //   filter 1/quest containers: 0 moved / 0 matched / 435 of 435 boxes
        //
        // Every container in the raid, 1,063 distinct loot items, and not one of them
        // is in a set of 285 ids. With `empty-id 0` the id READ is proven good, so the
        // walk is working and the set is not matching anything. Which leaves two
        // possibilities, and they need opposite fixes:
        //
        //   a) the 285 ids are not item template ids -- the collector is harvesting
        //      something else (a CompletableItem id that has no template, a condition
        //      id, a field read off the wrong object). Then the fix is in the collector.
        //   b) they are item template ids and this raid's crates hold none of them.
        //      Then the container pass is correct and the "quest teleport is broken"
        //      report is about WHERE the items are, not about this code.
        //
        // Nothing logged so far can tell (a) from (b), so this cross-references the
        // set against the 6,006-entry template dictionary the mod already builds. It
        // costs one hash lookup per id, once per refresh, on the game thread, and it
        // settles the question in one line instead of one raid.
        //
        // The unknown ids are printed because "240/285 known" is a number and "what
        // the other 45 look like" is the diagnosis.
        static size_t s_last_logged_db_crossref = SIZE_MAX;
        {
            const game_items::db_snapshot_ptr db = game_items::snapshot();
            size_t known = 0;
            std::vector<std::string> unknown_sample;
            for (const std::string& id : g_active_quest_item_ids) {
                if (db && db->index.find(id) != db->index.end()) { ++known; continue; }
                if (unknown_sample.size() < 6) unknown_sample.push_back(id);
            }
            const size_t total = g_active_quest_item_ids.size();
            const size_t shape = (total << 12) | known;
            if (shape != s_last_logged_db_crossref) {
                s_last_logged_db_crossref = shape;
                std::string names;
                for (size_t i = 0; i < unknown_sample.size(); ++i)
                    names += (i ? "," : "") + unknown_sample[i];
                logger::info("quest source: " + std::to_string(known) + "/" + std::to_string(total)
                    + " active-quest ids are known item templates (db has "
                    + std::to_string(db ? db->entries.size() : 0) + ")"
                    + (names.empty() ? std::string{} : "; unknown sample=[" + names + "]"));
            }
        }

        // The class-gate line. It replaced a "quest source categories" line that
        // reported expansion hits/misses, which measured a hypothesis the 2026-10-18
        // 12:05 log disproved (0 expanded, 325 unresolved, db parent-link misses 0).
        //
        // What is worth knowing now is a different thing: which conditions had their
        // `target` IGNORED, and why. A gate that silently skips conditions is exactly
        // how quest items go missing with every count looking healthy, so the excluded
        // population is printed with its class names.
        static size_t s_last_logged_excluded = SIZE_MAX;
        {
            size_t excluded_total = 0;
            for (const auto& kv : excluded_conditions) excluded_total += kv.second;
            if (excluded_total != s_last_logged_excluded) {
                s_last_logged_excluded = excluded_total;
                std::vector<std::pair<std::string, int>> rows(
                    excluded_conditions.begin(), excluded_conditions.end());
                std::sort(rows.begin(), rows.end(),
                    [](const std::pair<std::string, int>& a,
                       const std::pair<std::string, int>& b) {
                        return a.second != b.second ? a.second > b.second : a.first < b.first;
                    });
                std::string names;
                for (size_t r = 0; r < rows.size(); ++r) {
                    if (r == 6) {
                        names += ", +" + std::to_string(rows.size() - 6) + " more";
                        break;
                    }
                    names += (names.empty() ? "" : ", ") + rows[r].first
                        + "=" + std::to_string(rows[r].second);
                }
                logger::info("quest source: skipped " + std::to_string(excluded_total)
                    + " condition(s) whose `target` is not a required-item set [" + names
                    + "] - excluded bases: ConditionZone / ConditionSearchAndDestroy /"
                      " ConditionVisitPlace / ConditionLocationTrigger /"
                      " ConditionSellItemToTrader");
            }
        }
    }

    // True when the template id is targeted by a started quest. Fail-open while
    // the cache has never been refreshed (pre-first-frame ordering) so behavior
    // degrades to the old template-flag-only filter, never to hiding everything.
    inline bool is_active_quest_item_id(const std::string& template_id) {
        if (!g_active_quest_ids_refreshed) return true;
        // Only the condition set (g_active_quest_item_ids) is authoritative now.
        // It skips completed conditions (see refresh_active_quest_item_ids), so
        // completed objectives' item ids are not in it. The spawned set
        // (g_spawned_quest_item_ids, from GameWorld.QuestItemsList) keeps items
        // forever even after their objective is done, so it must not be used --
        // otherwise completed quest items stay marked on ESP and teleported.
        return g_active_quest_item_ids.count(template_id) > 0;
    }

    // How big the active-quest set currently is. Exists so a caller can log
    // "in-set 0 of set-size 285" rather than "in-set 0" -- the first is a statement
    // about a raid, the second is consistent with the collector having produced
    // nothing at all, which is a completely different bug.
    inline size_t active_quest_item_id_count() {
        return g_active_quest_ids_refreshed ? g_quest_item_union_count : 0;
    }

    inline bool try_get_item_is_quest(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_likely_valid(item_obj)) return false;

        // Item.QuestItem is VIRTUAL (dump.cs 451788) and CompletableItem OVERRIDES it
        // (Slot 6, get_QuestItem, dump.cs 449883). Calling the method on the ITEM
        // (not the template) resolves the override. Reading the QuestItem FIELD on the
        // template always missed — it's a plain bool at ItemTemplate+0x34, but the
        // override can return true while the template field says false (that's the
        // whole point of the override for keys).
        const MethodInfo* mi = il2utils::resolve_method(item_obj->klass, "get_QuestItem", 0);
        if (!mi || !mi->methodPointer) return false;

        using get_quest_item_fn = bool (*)(Il2CppObject*);
        auto fn = reinterpret_cast<get_quest_item_fn>(mi->methodPointer);
        return fn(item_obj);
    }

    // "Is this item something one of the player's STARTED quests still requires?"
    // -- the question the Loot Teleporter's quest filter is actually asking, and
    // the question the ESP's magenta treatment asks.
    //
    // THE RULE, in order, and each line is a measured correction of the one above
    // it rather than a preference:
    //
    //   1. membership of g_active_quest_item_ids  -- precise, current, and the
    //      only signal that knows a quest's CONDITION was read.
    //   2. g_completed_quest_item_ids             -- a hard NO. This is the ghost
    //      the template flag cannot see: the flag is static, so it stays set on
    //      an item whose objective the player already handed in.
    //   3. a carried HANDBOOK CATEGORY            -- "Burnables", "Savage". The
    //      item's own category, walked up to its parent, is compared against the
    //      set; the alternative was materialising ~4000 ids.
    //   4. the template's ItemTemplate.QuestItem flag -- the game's own "this is
    //      a quest item" designation, which is what a player reads off the item
    //      in a corpse. Included again since 2026-10-31 because excluding it
    //      (2026-10-23) left the filter matching nothing: 246 condition strings
    //      of which 43 are item templates, against 1816 scanned items and
    //      `in-set 0`.
    //   5. the item's virtual get_QuestItem()       -- CompletableItem OVERRIDES
    //      it (Slot 6, dump.cs 449883), and the override is what makes a quest
    //      KEY read as a quest item while the template field says false.
    //
    // Pre-refresh the sets are empty and fail-open, so the flag alone is used
    // until the refresh has actually run -- otherwise every loose item would read
    // as a quest item.
    //
    // Declared AFTER try_get_item_is_quest because this header is order-dependent
    // and says so: the first attempt at this helper sat above the flag reader and
    // was a C3861 on every TU that includes it.
    inline bool is_quest_required_item(const std::string& template_id, Il2CppObject* item_obj) {
        if (template_id.empty() || !g_active_quest_ids_refreshed)
            return try_get_item_is_quest(item_obj);

        if (g_active_quest_item_ids.count(template_id) > 0) return true;
        // The one exclusion that outranks every inclusion below it.
        if (g_completed_quest_item_ids.count(template_id) > 0) return false;

        if (!g_active_quest_categories.empty()) {
            const auto table = handbook_table_snapshot();
            if (table) {
                const auto category = table->item_category.find(template_id);
                if (category != table->item_category.end()
                    && handbook_category_is_targeted(category->second, g_active_quest_categories))
                    return true;
            }
        }

        if (game_items::is_quest_item_id(template_id)) return true;
        return try_get_item_is_quest(item_obj);
    }

    // A quest-designated item NO STARTED QUEST WANTS ANY MORE -- the ghost the
    // ESP hides and the teleporter refuses. It is the ONLY ghost rule; the
    // spawned-set test it replaced was deleted on 2026-11-03 because the raid
    // log for the report that produced this (21:29-21:41, 22 started quests)
    // never printed a spawned-set line -- g_spawned_quest_item_ids stayed
    // empty, so that test answered false for every item on the map while the
    // card counted ghosts the press would move.
    //
    // It is also the reason this is NOT is_quest_required_item:
    //
    // Measured 2026-11-03 (log 21:29-21:41, 22 started quests, 2 of them
    // AvailableForFinish): the lens filled with quest documents (Папка,
    // Посылка, Письмо, Отчёт, Флешка УЗ ...) in the QUEST colour, over ground
    // where the game rendered nothing. Those templates are flagged QuestItem
    // forever, so is_quest_required_item answers true through its static
    // fallbacks no matter what the player's quest state is. Asking it is why
    // the 2026-11-03 demotion never fired: every leftover stayed pink.
    //
    // The authority here is the STARTED-QUEST set (is_active_quest_item_id):
    // the condition walk plus the started-quest target table, with completed
    // objectives skipped. Anything a started quest still names is in that set;
    // what is left out belongs to a quest that is finished, awaiting turn-in,
    // or never started. The game keeps such loot objects in the world and
    // does not render them, so a label points at nothing grabbable.
    //
    // MONEY / BOLTS / HOSE ARE NOT TOUCHED: they carry no QuestItem flag, and
    // this predicate has no other way to say yes. The 2026-11-03 "Деньги"
    // incident (581 piles refused) came from the deleted quest_targets
    // fallback, a GLOBAL target table; it is not consulted here.
    //
    // FAIL-OPEN before the first refresh -- is_active_quest_item_id answers
    // true then -- so an early frame cannot hide the whole world.
    inline bool is_unwanted_quest_item(const std::string& template_id,
                                       Il2CppObject* item_obj = nullptr) {
        if (template_id.empty()) return false;
        if (is_active_quest_item_id(template_id)) return false;
        // The flag read on the INSTANCE first (CompletableItem overrides
        // get_QuestItem, which is how a quest key reads as quest loot), then
        // the template's own flag for callers that only hold the template id.
        return try_get_item_is_quest(item_obj) || game_items::is_quest_item_id(template_id);
    }

    inline bool try_get_item_is_provision(Il2CppObject* item_obj) {
        if (!item_obj || !item_obj->klass || !item_obj->klass->name) return false;
        const char* cls_name = item_obj->klass->name;
        return strstr(cls_name, "Food") != nullptr || strstr(cls_name, "Drink") != nullptr;
    }

    inline std::string try_get_template_string_id(Il2CppObject* template_obj) {
        if (!is_il2cpp_object_likely_valid(template_obj)) return {};

        static const MethodInfo* get_string_id = nullptr;
        static const Il2CppClass* get_string_id_class = nullptr;
        // Re-resolve only when the template klass differs from the cached one — other
        // ItemTemplate subclasses must not inherit a stale method pointer (audit 09-25).
        if ((!get_string_id || get_string_id_class != template_obj->klass) && template_obj->klass)
        {
            get_string_id = il2utils::resolve_method(template_obj->klass, "get_StringId", 0);
            get_string_id_class = template_obj->klass;
        }

        if (get_string_id && get_string_id->methodPointer)
        {
            Il2CppString* str = il2utils::bind_method<Il2CppString* (*)(Il2CppObject*, const MethodInfo*)>(get_string_id)(template_obj, get_string_id);
            const std::string id = try_read_il2cpp_string(str);
            if (!id.empty()) return id;
        }

        const FieldInfo* id_field = cached_field(template_obj->klass, "<_id>k__BackingField");
        if (!id_field) return {};

        const UINT64 mongo_base = reinterpret_cast<UINT64>(template_obj) + id_field->offset;
        if (!is_readable_address_cached(reinterpret_cast<void*>(mongo_base), 0x18)) return {};

        // MongoID._stringID is at +0x10 inside the struct (dump 1.0.6.0.46010).
        Il2CppString* str = *reinterpret_cast<Il2CppString**>(mongo_base + 0x10);
        return try_read_il2cpp_string(str);
    }

    // (The reader below is here rather than beside the set because
    // try_get_item_template_id is declared further down this header, and this
    // file is order dependent -- it says so, and it has already cost a build
    // once: a C3861 in every TU.)


    inline std::string try_get_item_template_id(Il2CppObject* item_obj) {
        return try_get_template_string_id(try_get_item_template(item_obj));
    }
    // The template ids the GAME has spawned as quest items, read from
    // GameWorld.QuestItemsList.
    //
    // The game's own answer to "which items are quest items right now", and the
    // one the condition walk cannot reproduce: measured 2026-10-20, the conditions
    // named 1 quest item and the game had spawned 6, all of them known templates
    // that no condition we can see named.
    //
    // Reads the Item out of each LootItem and its template id, which is the same
    // pair of steps the teleporter's QuestItemsList walk and the ESP's quest-item
    // scan already do -- so this is the shared reader rather than a fourth copy.
    inline void read_spawned_quest_item_ids(Il2CppObject* game_world,
        std::vector<std::string>& out) {
        out.clear();
        if (!game_world) return;
        Il2CppObjectInstance gw(game_world);
        auto* quest_set = gw.get_field<unity::hashset<Il2CppObject*>*>("QuestItemsList");
        if (!quest_set || !quest_set->m_p_slots) return;
        auto* slots = quest_set->get_slots();
        const int last = quest_set->m_i_last_index;
        if (last <= 0) return;
        out.reserve(static_cast<size_t>(last));
        for (int i = 0; i < last; ++i) {
            if (slots[i].m_i_hash_code < 0) continue;
            Il2CppObject* loot_obj = slots[i].m_t_value;
            if (!loot_obj || !is_il2cpp_object_likely_valid(loot_obj)) continue;
            Il2CppObjectInstance li(loot_obj);
            Il2CppObject* item_obj = li.get_field<Il2CppObject*>("_item");
            if (!item_obj) continue;
            const std::string id = try_get_item_template_id(item_obj);
            if (!id.empty()) out.push_back(id);
        }
    }

    inline std::string mongo_id_string(const mongo_id& id) {
        if (!id.string_id) return {};
        return try_read_il2cpp_string(reinterpret_cast<Il2CppString*>(id.string_id));
    }

    // Walk Dictionary<MongoID, EWishlistGroup|byte> entries (hashCode >= 0 = occupied).
    template <typename TValue>
    inline void foreach_mongo_dict(Il2CppObject* dict_obj,
        const std::function<void(const std::string& tid, TValue group)>& fn) {
        if (!is_il2cpp_object_likely_valid(dict_obj) || !fn) return;
        auto* d = reinterpret_cast<unity::dict<mongo_id, TValue>*>(dict_obj);
        if (!d || !d->m_p_entries || d->m_p_entries->max_length == 0) return;

        const int n = static_cast<int>(d->m_p_entries->max_length);
        auto* entries = d->get_entry();
        if (!entries) return;

        for (int i = 0; i < n; ++i)
        {
            if (entries[i].m_i_hash_code < 0) continue;
            const std::string tid = mongo_id_string(entries[i].m_t_key);
            if (tid.empty()) continue;
            fn(tid, entries[i].m_t_value);
        }
    }

    // Profile.WishlistManager → wishlist / hideout template-id sets (dump 1.0.6.5.46221).
    inline void refresh_wishlist_filter_sets(Il2CppObject* profile, item_categories::filter_sets& out) {
        out = {};
        if (!is_il2cpp_object_likely_valid(profile) || !profile->klass) return;

        Il2CppObject* wm = nullptr;
        if (FieldInfo* f = il2utils::resolve_field(profile->klass, "WishlistManager"))
        {
            if (f->offset > 0)
                wm = *reinterpret_cast<Il2CppObject**>(reinterpret_cast<uintptr_t>(profile) + f->offset);
        }
        if (!is_il2cpp_object_likely_valid(wm) || !wm->klass) return;

        auto ingest_dict = [&](Il2CppObject* dict_obj) {
            size_t before = out.wishlist.size() + out.hideout.size();
            // The group is ALREADY in hand here: foreach_mongo_dict hands it to the callback
            // and the old body compared it to k_group_hideout and then dropped it. So this is
            // a routing change -- no new field read, no new managed call. add() writes the
            // per-group set and the matching union together, which is what keeps the
            // `before` comparison below meaningful.
            foreach_mongo_dict<int>(dict_obj, [&](const std::string& tid, int group) {
                out.add(tid, static_cast<item_categories::wishlist_group>(group));
            });
            if (out.wishlist.size() + out.hideout.size() == before)
            {
                // Retry at BYTE width. The entry stride happens to match for an int and a
                // byte value -- MongoID is 24 bytes and the entry pads to 40 either way --
                // so the int read gets the right keys even when the value is a byte. Left
                // alone on purpose: changing the width is a behaviour change and this is not
                // the task.
                foreach_mongo_dict<unsigned char>(dict_obj, [&](const std::string& tid, unsigned char group) {
                    out.add(tid, static_cast<item_categories::wishlist_group>(group));
                });
            }
        };

        for (const char* fname : {"_wishlistItems", "_userItems"})
        {
            if (FieldInfo* f = il2utils::resolve_field(wm->klass, fname))
            {
                if (f->offset > 0)
                {
                    Il2CppObject* dict = *reinterpret_cast<Il2CppObject**>(
                        reinterpret_cast<uintptr_t>(wm) + f->offset);
                    ingest_dict(dict);
                }
            }
        }

        if (out.wishlist.empty() && out.hideout.empty())
        {
            Il2CppObjectInstance wmi(wm);
            if (const auto get_wl = wmi.get_method<Il2CppObject* (*)(Il2CppObject*)>("GetWishlist", 0, false))
                ingest_dict(get_wl(wm));
        }

        if (const MethodInfo* get_qol = il2utils::resolve_method(wm->klass, "GetHideoutQolItems", 0))
        {
            if (get_qol->methodPointer)
            {
                Il2CppObject* hs = il2utils::bind_method<Il2CppObject* (*)(Il2CppObject*, const MethodInfo*)>(get_qol)(wm, get_qol);
                if (is_il2cpp_object_likely_valid(hs))
                {
                    auto* set = reinterpret_cast<unity::hashset<mongo_id>*>(hs);
                    if (set && set->m_p_slots)
                    {
                        auto* slots = set->get_slots();
                        const int last = set->m_i_last_index;
                        for (int i = 0; i < last; ++i)
                        {
                            if (slots[i].m_i_hash_code < 0) continue;
                            const std::string tid = mongo_id_string(slots[i].m_t_value);
                            if (!tid.empty())
                            // GetHideoutQolItems returns a plain HashSet<MongoID> with no group
                            // value attached, so Hideout here is not an inference -- it is what
                            // the method returns.
                            out.add(tid, item_categories::wishlist_group::hideout);
                        }
                    }
                }
            }
        }

        out.ready = !out.wishlist.empty() || !out.hideout.empty();
    }

    // Cash stacks (RUB/USD/EUR). Flea has no sell price for these; face value = stack count * unit.
    inline bool try_get_item_is_money(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_likely_valid(item_obj) || !item_obj->klass || !item_obj->klass->name)
            return false;
        // EFT.InventoryLogic.Money
        if (strstr(item_obj->klass->name, "Money") != nullptr)
            return true;

        const std::string tid = try_get_item_template_id(item_obj);
        return tid == "5449016a4bdc2d6f028b456f"  // Roubles
            || tid == "5696686a4bdc2da3298b456a"  // Dollars
            || tid == "569668774bdc2da2298b4568"; // Euros
    }

    // Approximate face value in RUB per currency unit (for min-value filters / display).
    inline int money_unit_value_rub(const std::string& template_id) {
        if (template_id == "5449016a4bdc2d6f028b456f") return 1;   // RUB
        if (template_id == "5696686a4bdc2da3298b456a") return 150; // USD ~rub
        if (template_id == "569668774bdc2da2298b4568") return 160; // EUR ~rub
        return 1;
    }

    inline bool class_name_contains(Il2CppObject* obj, const char* needle) {
        if (!needle || !needle[0]) return false;
        if (!is_il2cpp_object_likely_valid(obj) || !obj->klass || !obj->klass->name) return false;
        return strstr(obj->klass->name, needle) != nullptr;
    }

    inline bool is_inventory_equipment_item(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_likely_valid(item_obj) || !item_obj->klass || !item_obj->klass->name)
            return false;

        const char* item_class = item_obj->klass->name;
        return strcmp(item_class, "InventoryEquipment") == 0
            || strcmp(item_class, "Equipment") == 0;
    }

    inline bool is_player_inventory_item(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_likely_valid(item_obj) || !item_obj->klass || !item_obj->klass->name)
            return false;

        if (is_inventory_equipment_item(item_obj))
            return true;

        const char* item_class = item_obj->klass->name;
        if (strcmp(item_class, "Inventory") == 0)
            return true;

        if (!strstr(item_class, "CompoundItem") && !strstr(item_class, "Inventory"))
            return false;

        Il2CppArray* slots = try_get_array_field(item_obj, "Slots");
        Il2CppArray* grids = try_get_array_field(item_obj, "Grids");
        if (!slots || !grids || slots->max_length < 4 || grids->max_length < 2)
            return false;

        return try_get_item_template_id(item_obj).empty();
    }

    inline Il2CppObject* try_find_player_by_profile_id(Il2CppObject* game_world, const std::string& profile_id) {
        if (!is_il2cpp_object_strict(game_world) || profile_id.empty()) return nullptr;

        Il2CppObject* dict_obj = try_get_field_object(game_world, "_allPlayersEverExistedByProfileId");
        if (!dict_obj) return nullptr;

        auto* players_dict = reinterpret_cast<unity::dict<Il2CppString*, Il2CppObject*>*>(dict_obj);
        if (!players_dict || players_dict->m_i_count <= 0) return nullptr;

        for (int i = 0; i < players_dict->m_i_count; ++i)
        {
            Il2CppString* key = players_dict->get_key_by_index(i);
            if (!key) continue;
            if (try_read_il2cpp_string(key) != profile_id) continue;

            Il2CppObject* player = players_dict->get_value_by_index(i);
            if (is_il2cpp_object_strict(player)) return player;
        }

        return nullptr;
    }

    inline bool try_player_is_ai(Il2CppObject* player_obj) {
        if (!is_il2cpp_object_strict(player_obj)) return false;

        Il2CppObjectInstance player(player_obj);
        const auto get_is_ai = player.get_method<bool (*)(Il2CppObject*)>("get_IsAI", 0);
        if (!get_is_ai) return false;

        return get_is_ai(player_obj);
    }

    inline void collect_ai_profile_ids(Il2CppObject* game_world, std::unordered_set<std::string>& out) {
        out.clear();
        if (!is_il2cpp_object_strict(game_world)) return;

        Il2CppObject* dict_obj = try_get_field_object(game_world, "_allPlayersEverExistedByProfileId");
        if (!dict_obj) return;

        auto* players_dict = reinterpret_cast<unity::dict<Il2CppString*, Il2CppObject*>*>(dict_obj);
        if (!players_dict || players_dict->m_i_count <= 0) return;

        out.reserve(static_cast<size_t>(players_dict->m_i_count) / 2 + 1);
        for (int i = 0; i < players_dict->m_i_count; ++i)
        {
            Il2CppString* key = players_dict->get_key_by_index(i);
            Il2CppObject* player = players_dict->get_value_by_index(i);
            if (!key || !try_player_is_ai(player)) continue;

            const std::string profile_id = try_read_il2cpp_string(key);
            if (!profile_id.empty())
                out.insert(profile_id);
        }
    }

    inline bool try_is_bot_corpse(
        Il2CppObject* corpse_obj,
        Il2CppObject* game_world,
        const std::unordered_set<std::string>* ai_profile_ids = nullptr) {
        if (!corpse_obj || !class_name_contains(corpse_obj, "Corpse")) return false;

        const std::string profile_id = try_read_string_field(corpse_obj, "PlayerProfileID");
        if (profile_id.empty() || !game_world) return false;

        if (ai_profile_ids)
            return ai_profile_ids->count(profile_id) > 0;

        Il2CppObject* player = try_find_player_by_profile_id(game_world, profile_id);
        return player && try_player_is_ai(player);
    }

    // The nickname a profile id belonged to while it was alive. Both corpse shapes below
    // start from an id and end here, so this is the one place the name is read from --
    // Player.Profile.Info.Nickname, out of the collection the world already keeps.
    inline std::string try_nickname_for_profile_id(Il2CppObject* game_world, const std::string& profile_id) {
        if (profile_id.empty() || !is_il2cpp_object_strict(game_world)) return {};

        Il2CppObject* player = try_find_player_by_profile_id(game_world, profile_id);
        if (!player) return {};

        Il2CppObject* profile = try_get_player_profile(player);
        return profile ? get_info_nickname(profile) : std::string{};
    }

    // The name the corpse's owner carried while alive: its profile nickname.
    //
    // A Corpse stores only `PlayerProfileID` (dump.cs: `public string PlayerProfileID`),
    // and its inventory root is the generic "Default Inventory" item, so anything read
    // off the corpse's own items names the CONTAINER and every body reads
    // "Default Inventory". The world still remembers the Player under that profile id in
    // `_allPlayersEverExistedByProfileId` -- the same collection try_is_bot_corpse trusts
    // for dead AIs -- so the name is one field walk away: Player.Profile.Info.Nickname.
    //
    // Field reads only, no managed call: the profile object outlives the body, but a
    // getter is a jump into code that may have torn the transform down already.
    inline std::string try_get_corpse_owner_nickname(Il2CppObject* corpse_obj, Il2CppObject* game_world) {
        if (!corpse_obj || !class_name_contains(corpse_obj, "Corpse")) return {};

        return try_nickname_for_profile_id(game_world, try_read_string_field(corpse_obj, "PlayerProfileID"));
    }

    // THE LABEL FOR A DEAD PLAYER, whichever of the two objects the world hands out.
    //
    // A body appears twice. GameWorld.LootItems holds the `Corpse` component, and the
    // body's GameObject also carries a `LootableContainer` (scene name
    // `Corpse_*_LOOTABLE`, or `corpse_scav_03_LOOTABLE`) that drives the loot
    // interaction -- so the ground-loot scan and the container scan each see the body,
    // by different fields. `Corpse.PlayerProfileID` and
    // `CorpseItemController.KilledProfileID` (the controller behind
    // `LootableContainer.ItemOwner`, which is what Corpse.Init constructs) are the same
    // profile id, and neither object carries a usable name of its own: the corpse's
    // `_item` is the generic "Default Inventory" inventory root, and the scaffold
    // container's root item is that same equipment item. Reading a name off the body
    // itself therefore labels the CONTAINER, which is why every body read
    // "Default Inventory" in both ESPs.
    //
    // Empty means "this is not a body", so a caller keeps its own naming. "Corpse"
    // means "a body whose owner is no longer in the world's player map" -- still enough
    // for a caller that would otherwise print the container's name.
    inline std::string try_get_corpse_label(Il2CppObject* obj, Il2CppObject* game_world) {
        if (!is_il2cpp_object_likely_valid(obj)) return {};

        std::string profile_id;
        if (class_name_contains(obj, "Corpse"))
        {
            profile_id = try_read_string_field(obj, "PlayerProfileID");
        }
        else
        {
            Il2CppObject* item_owner = try_get_container_item_owner(obj);
            if (!class_name_contains(item_owner, "CorpseItemController"))
                return {};
            profile_id = try_read_string_field(item_owner, "KilledProfileID");
        }

        const std::string nickname = try_nickname_for_profile_id(game_world, profile_id);
        return nickname.empty() ? std::string("Corpse") : nickname;
    }

    inline bool is_bot_corpse_loot(Il2CppObject* loot_obj, Il2CppObject* item_obj) {
        if (class_name_contains(loot_obj, "Corpse"))
            return true;

        return is_player_inventory_item(item_obj);
    }

    inline std::string try_get_item_display_name(Il2CppObject* item_obj) {
        Il2CppObject* template_obj = try_get_item_template(item_obj);
        if (template_obj)
        {
            std::string name = try_read_string_field(template_obj, "ShortName");
            if (!name.empty()) return name;

            name = try_read_string_field(template_obj, "Name");
            if (!name.empty()) return name;
        }

        if (is_il2cpp_object_likely_valid(item_obj))
            return item_obj->klass->name;

        return "Item";
    }

    // The weapon a player is holding, as the ITEM -- the caller names it.
    //
    // Player -> HandsController -> Item.
    //
    // The controller is the game's own, so this covers every weapon type
    // without a list of them: a FirearmController for a rifle, a
    // GrenadeHandsController for a grenade, an EmptyHandsController for
    // nothing at all -- and that last one has a null Item, which is the
    // "nothing in hands" case and yields nullptr.
    //
    // WHY THE ITEM AND NOT A NAME. The template's ShortName field is the
    // DESIGN name, not the localized one: read it and the ESP says
    // "weapon_izhmash_saiga_9_9x19" under a player holding a Saiga-9. The
    // localized name is keyed by the template id in the game's locale table,
    // which is the same one every other item label goes through
    // (EspModule::resolve_localized_item_name) -- so this returns the item and
    // lets that one resolver name it.
    //
    // The same two accessors the lens-renderer path uses, so this is a
    // known-good chain and not a new one.
    //
    // log_fail=false on both resolves: this runs per player per frame, and a
    // resolve that misses on some controller class would otherwise write a
    // warning line per player per frame -- the log-flood failure this repo
    // has already had once.
    inline Il2CppObject* try_get_equipped_weapon_item(Il2CppObject* player_obj) {
        if (!player_obj || !player_obj->klass) return nullptr;

        Il2CppObjectInstance player(player_obj);
        const auto get_hands = player.get_method<Il2CppObject* (*)(Il2CppObject*)>(
            "get_HandsController", 0, false);
        if (!get_hands) return nullptr;

        Il2CppObject* hands_controller = get_hands(player_obj);
        if (!hands_controller || !hands_controller->klass) return nullptr;

        Il2CppObjectInstance controller(hands_controller);
        const auto get_item = controller.get_method<Il2CppObject* (*)(Il2CppObject*)>(
            "get_Item", 0, false);
        if (!get_item) return nullptr;

        return get_item(hands_controller);
    }

    // Localizer for game_items::prewarm, keyed by the 24-hex MongoID string the
    // live item db stores.
    //
    // FULL display name, not ShortName: ShortName is abbreviated and is heavily
    // occluded/ambiguous in several localisations (items sharing a prefix or
    // differing only by a truncated word), which makes it a poor label and a poor
    // search key. Note the SEPARATOR: the game's key is "<MongoID> Name" with a
    // SPACE, not "<id>/Name" with a slash. try_localize_with_suffix builds the slash
    // form, so passing a bare id never tries the key the game actually uses -- that
    // was why the db kept falling back to the raw `_name` slug.
    //
    // REJECTED ALTERNATIVE — do not "optimize" this into a direct call to
    // EFT.LocalizationExtensions.LocalizedShortName(EFT.MongoID):
    //   - Two 1-arg overloads exist (ISIL: Item @1035, MongoID @1182), so
    //     name+arg-count resolution is a coin flip.
    //   - MongoID is a VALUE TYPE, not a class. Proof from the db's own verified
    //     dictionary layout: entry stride 40 = {int32 hash; int32 next; MongoID
    //     key; ItemTemplate* value}, so the key occupies bytes 8..32 inline. A
    //     reference-type key would be 8 bytes and give stride 24. A 24-byte
    //     struct crosses the x64 call boundary by hidden-pointer, so calling it
    //     with a boxed heap object (il2cpp_object_new) would pass a bad pointer
    //     and corrupt the callee's copy.
    // The localization-key route needs no ABI assumptions at all.
    //
    // EXACT key first, then the generic chain as a fallback. Evidence for the exact
    // form: ItemTemplate.get_NameLocalizationKey() reads a 24-byte MongoID at
    // this+0xE0 and stringifies it (ISIL: movups xmm0,[rbx+0E0h] / movsd
    // xmm1,[rbx+0F0h] -> MongoID.ToString()); that MongoID is the one the live db
    // already holds. Same SPACE convention as the working secret-extract path
    // (`id + " ShortName"`).
    inline std::string try_get_item_name_for_template_id(const std::string& template_id) {
        if (template_id.empty()) return {};
        // The EXACT key, not the chain: the chain's first step tries
        // "<id> Name/Name", which no build has, and the db resolves ~6000 of
        // these per raid. See try_localize_exact_game_key.
        if (const std::string exact = try_localize_exact_game_key(template_id + " Name"); !exact.empty())
        {
            return exact;
        }
        return try_localize_game_key(template_id);
    }

    // ShortName variant for in-world ESP labels where screen space is tight.
    //
    // The same EXACT key route as the full name, for the same reason: the
    // chain's first step would try "<id> ShortName/Name", which no build has.
    //
    // This is the SECOND name the item db now carries. It was the one the ESP
    // drew and the search box did not accept, which is why the search and the
    // screen disagreed about what an item was called.
    //
    // "AN EMPTY SHORT NAME" IS NOT "NO SHORT NAME". The locale table ships
    // "<id> ShortName": "" for 1062 of the 6844 ids in the measured Russian
    // dump, and 717 of those carry a real "<id> Name". An empty answer from the
    // exact key therefore falls back to the localized FULL name, whose key is
    // the same shape and demonstrably present. Without this step the caller
    // gets nothing back, reads the template's own field instead, and that field
    // holds the DESIGN name -- "g_..." -- for exactly those items.
    //
    // The full name is tried BEFORE the generic chain: the chain is keyed by a
    // bare id and its "Name"/"Description" suffixed steps are built with a
    // separator no build uses, so for a template id it can only miss.
    inline std::string try_get_item_short_name_for_template_id(const std::string& template_id) {
        if (template_id.empty()) return {};
        if (const std::string exact = try_localize_exact_game_key(template_id + " ShortName"); !exact.empty())
        {
            return exact;
        }
        if (const std::string full = try_localize_exact_game_key(template_id + " Name"); !full.empty())
        {
            return full;
        }
        return try_localize_game_key(template_id);
    }

    inline std::string try_get_item_localized_short_name(
        Il2CppObject* item_obj,
        Il2CppString* (*localized_short_name)(Il2CppObject*)) {
        if (!item_obj || !localized_short_name) return {};

        Il2CppString* name_str = localized_short_name(item_obj);
        if (!name_str) return {};

        std::string name = to_display_utf8(il2utils::conv_wstring(name_str));
        return name.empty() ? "Item" : name;
    }

    inline std::string try_get_item_localized_name(
        Il2CppObject* item_obj,
        Il2CppString* (*localized_short_name)(Il2CppObject*),
        Il2CppString* (*localized_name)(Il2CppObject*)) {
        std::string name = try_get_item_localized_short_name(item_obj, localized_short_name);
        if (!name.empty() && name != "Item") return name;

        if (!item_obj || !localized_name) return name.empty() ? "Item" : name;

        Il2CppString* name_str = localized_name(item_obj);
        if (!name_str) return name.empty() ? "Item" : name;

        name = to_display_utf8(il2utils::conv_wstring(name_str));
        return name.empty() ? "Item" : name;
    }

    inline void collect_compound_grid_items_recursive(Il2CppObject* compound_item, std::vector<Il2CppObject*>& out,
        const int depth = 0) {
        if (!is_il2cpp_object_likely_valid(compound_item) || depth > 3
            || static_cast<int>(out.size()) >= 256) return;

        if (Il2CppArray* grids = try_get_array_field(compound_item, "Grids"))
        {
            const size_t grid_count = (std::min)(grids->max_length, static_cast<size_t>(16));
            const auto grid_elems = il2cpp_array_range<Il2CppObject*>(grids, static_cast<size_t>(16));
            for (size_t i = 0; i < grid_elems.size(); ++i)
            {
                Il2CppObject* grid = grid_elems[i];
                if (!is_il2cpp_object_likely_valid(grid)) continue;

                Il2CppObject* collection = try_get_backing_field_object(
                    grid, "<ItemCollection>k__BackingField", "ItemCollection");
                if (!collection) continue;

                const size_t before = out.size();
                append_list_items(
                    try_get_field_object(collection, "ItemsList"), out, 128);

                for (size_t j = before; j < out.size(); ++j)
                {
                    if (static_cast<int>(out.size()) >= 256) return;
                    if (is_nested_compound_item(out[j]))
                        collect_compound_grid_items_recursive(out[j], out, depth + 1);
                }
            }
        }
    }

    inline Il2CppObject* try_get_inventory_equipment(Il2CppObject* inventory_obj) {
        if (!is_il2cpp_object_likely_valid(inventory_obj) || !inventory_obj->klass || !inventory_obj->klass->name)
            return nullptr;
        if (strcmp(inventory_obj->klass->name, "Inventory") != 0)
            return nullptr;
        return try_get_field_object(inventory_obj, "Equipment");
    }

    inline Il2CppObject* try_get_slot_contained_item(Il2CppObject* slot_obj) {
        if (Il2CppObject* value = try_get_backing_field_object(
                slot_obj, "<ContainedItem>k__BackingField", "ContainedItem"))
            return value;

        if (!is_il2cpp_object_likely_valid(slot_obj) || !slot_obj->klass)
            return nullptr;

        Il2CppObjectInstance slot(slot_obj);
        const auto get_contained = slot.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_ContainedItem", 0);
        if (!get_contained) return nullptr;
        return get_contained(slot_obj);
    }

    inline void append_contained_loot_items(Il2CppObject* contained, std::vector<Il2CppObject*>& out,
        const bool grid_contents_only) {
        if (!is_il2cpp_object_likely_valid(contained)) return;

        if (grid_contents_only)
        {
            const size_t before = out.size();
            collect_compound_grid_items_recursive(contained, out);
            if (out.size() == before && is_inventory_item_valid(contained))
                out.push_back(contained);
        }
        else if (is_inventory_item_valid(contained))
        {
            out.push_back(contained);
        }
    }

    inline Il2CppObject* try_get_equipment_slot_by_enum(Il2CppObject* equipment_like, const int slot_index) {
        if (!is_il2cpp_object_likely_valid(equipment_like) || !equipment_like->klass)
            return nullptr;

        Il2CppObjectInstance eq(equipment_like);
        const auto get_slot = eq.get_method<Il2CppObject* (*)(Il2CppObject*, int)>("GetSlot", 1);
        if (!get_slot) return nullptr;
        return get_slot(equipment_like, slot_index);
    }

    inline Il2CppObject* try_get_equipment_slot_object(Il2CppObject* loot_item, const int slot_index) {
        if (is_inventory_equipment_item(loot_item))
            return try_get_equipment_slot_by_enum(loot_item, slot_index);

        if (Il2CppObject* equipment = try_get_inventory_equipment(loot_item))
            return try_get_equipment_slot_by_enum(equipment, slot_index);

        return nullptr;
    }

    inline void collect_corpse_slot_items(Il2CppObject* loot_item, const int slot_index,
        std::vector<Il2CppObject*>& out, const bool grid_contents_only) {
        Il2CppObject* slot = try_get_equipment_slot_object(loot_item, slot_index);
        if (!is_il2cpp_object_likely_valid(slot)) return;
        append_contained_loot_items(try_get_slot_contained_item(slot), out, grid_contents_only);
    }

    inline bool is_corpse_lootable_inventory(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_likely_valid(item_obj)) return false;
        if (is_inventory_equipment_item(item_obj)) return true;
        if (try_get_inventory_equipment(item_obj)) return true;
        return is_player_inventory_item(item_obj);
    }

    inline Il2CppObject* try_resolve_corpse_inventory_root(Il2CppObject* loot_obj, Il2CppObject* item_obj) {
        if (is_corpse_lootable_inventory(item_obj))
            return item_obj;

        if (!is_il2cpp_object_likely_valid(loot_obj))
            return nullptr;

        Il2CppObject* item_owner = try_get_container_item_owner(loot_obj);
        Il2CppObject* root_item = try_get_controller_root_item(item_owner);
        if (is_corpse_lootable_inventory(root_item))
            return root_item;

        return nullptr;
    }

    inline bool foreach_corpse_lootable_item(
        Il2CppObject* inventory_root,
        const std::function<bool(Il2CppObject*)>& visitor) {
        if (!visitor || !is_corpse_lootable_inventory(inventory_root)) return false;

        std::vector<Il2CppObject*> items;
        items.reserve(32);

        // EquipmentSlot from dump: FirstPrimary=0, SecondPrimary=1, Holster=2, Scabbard=3,
        // Backpack=4, TacticalVest=6, Pockets=8
        collect_corpse_slot_items(inventory_root, 0, items, true);
        collect_corpse_slot_items(inventory_root, 1, items, true);
        collect_corpse_slot_items(inventory_root, 2, items, true);
        collect_corpse_slot_items(inventory_root, 3, items, true);
        collect_corpse_slot_items(inventory_root, 4, items, true);
        collect_corpse_slot_items(inventory_root, 6, items, true);
        collect_corpse_slot_items(inventory_root, 8, items, true);

        for (Il2CppObject* item_obj : items)
        {
            if (!is_il2cpp_object_likely_valid(item_obj)) continue;
            if (!visitor(item_obj)) return true;
        }
        return !items.empty();
    }

    // OUTERMOST MATCH WINS, on a container tree.
    //
    // `matches` decides; `visitor` is called only for the items the walk decides to
    // OFFER. A child that matches is offered and NOT descended into: its contents
    // travel inside it, and offering them as well would move the container and then
    // tear its contents out of it one by one -- a body stripped, a rig arriving
    // empty, and two copies' worth of work for one item. Only an unmatched child is
    // descended into, which is what still finds a rig named by a by-name filter
    // inside a backpack whose own name was not asked for.
    //
    // `root` is NEVER offered: it is the crate, or a worn item's inventory, not loot.
    // Grids and Slots are both walked -- rigs and backpacks keep their contents in
    // grids, armour and weapons keep plates and mods in slots -- which is the same
    // pair collect_compound_items_recursive reads.
    //
    // Returns true when `visitor` asked to stop.
    inline bool foreach_outermost_container_item(
        Il2CppObject* root_item,
        const std::function<bool(Il2CppObject*)>& matches,
        const std::function<bool(Il2CppObject*)>& visitor,
        const int depth = 0) {
        if (!matches || !visitor) return false;
        if (!is_il2cpp_object_likely_valid(root_item) || depth > 3) return false;

        const auto offer_child = [&](Il2CppObject* child) -> bool {
            if (!is_il2cpp_object_likely_valid(child)) return false;
            if (matches(child)) return !visitor(child);
            if (!is_nested_compound_item(child)) return false;
            return foreach_outermost_container_item(child, matches, visitor, depth + 1);
        };

        if (Il2CppArray* grids = try_get_array_field(root_item, "Grids"))
        {
            const auto grid_elems = il2cpp_array_range<Il2CppObject*>(grids, static_cast<size_t>(16));
            for (size_t i = 0; i < grid_elems.size(); ++i)
            {
                Il2CppObject* grid = grid_elems[i];
                if (!is_il2cpp_object_likely_valid(grid)) continue;

                Il2CppObject* collection = try_get_backing_field_object(
                    grid, "<ItemCollection>k__BackingField", "ItemCollection");
                if (!collection) continue;

                std::vector<Il2CppObject*> children;
                children.reserve(32);
                append_list_items(try_get_field_object(collection, "ItemsList"), children, 128);
                for (Il2CppObject* child : children)
                    if (offer_child(child)) return true;
            }
        }

        if (Il2CppArray* slots = try_get_array_field(root_item, "Slots"))
        {
            const auto slot_elems = il2cpp_array_range<Il2CppObject*>(slots, static_cast<size_t>(32));
            for (size_t i = 0; i < slot_elems.size(); ++i)
            {
                Il2CppObject* slot = slot_elems[i];
                if (!is_il2cpp_object_likely_valid(slot)) continue;

                Il2CppObject* contained = try_get_backing_field_object(
                    slot, "<ContainedItem>k__BackingField", "ContainedItem");
                if (offer_child(contained)) return true;
            }
        }
        return false;
    }

    // A CORPSE'S LOOT, outermost match first.
    //
    // The gear slots are the answer to "what is worn", and each worn item is a
    // container in its own right: a rig or backpack that MATCHES is offered whole,
    // with everything still inside it, and its contents are not walked. The 2026-11-01
    // report is why this exists at all -- a rig named by a by-name filter never moved,
    // because the only corpse walk yielded a worn container's contents and only fell
    // back to the container itself when its grid was empty. Adding those contents
    // alone would have swung the other way under "all loot": the rig would move AND
    // every item inside it be torn out separately, leaving the body stripped and the
    // rig empty. Outermost-first is the rule that makes both cases right.
    //
    // POCKETS (8) are never offered -- the pockets container belongs to the character,
    // so only what is INSIDE them can be taken -- and SECURED (5) is not walked at
    // all, because its contents are not lootable in a raid.
    //
    // EquipmentSlot, from the dump (ChamsModule.cpp:1076 records the same table):
    //   0 FirstPrimary  1 SecondPrimary  2 Holster   3 Scabbard    4 Backpack
    //   5 Secured       6 TacticalVest   7 ArmorVest 8 Pockets
    //   9 Eyewear      10 FaceCover     11 Headwear  12 Earpiece
    //  13 Dogtag       14 ArmBand
    //
    // Returns true when `visitor` asked to stop.
    inline bool foreach_corpse_outermost_item(
        Il2CppObject* inventory_root,
        const std::function<bool(Il2CppObject*)>& matches,
        const std::function<bool(Il2CppObject*)>& visitor) {
        if (!matches || !visitor || !is_corpse_lootable_inventory(inventory_root))
            return false;

        const auto offer_worn = [&](Il2CppObject* worn) -> bool {
            // The container walk's mover asks for a template before throwing
            // (try_get_item_template, "Prefab is null"). Asking one step earlier
            // keeps a template-less carrier out of the candidate list entirely.
            if (!is_inventory_item_valid(worn)) return false;
            if (matches(worn)) return !visitor(worn);
            return foreach_outermost_container_item(worn, matches, visitor);
        };

        static constexpr int kGearSlots[] = { 0, 1, 2, 3, 4, 6, 7, 9, 10, 11, 12, 13, 14 };
        for (const int slot_index : kGearSlots)
        {
            Il2CppObject* slot = try_get_equipment_slot_object(inventory_root, slot_index);
            if (!is_il2cpp_object_likely_valid(slot)) continue;
            if (offer_worn(try_get_slot_contained_item(slot))) return true;
        }

        Il2CppObject* pockets_slot = try_get_equipment_slot_object(inventory_root, 8);
        if (is_il2cpp_object_likely_valid(pockets_slot))
        {
            Il2CppObject* pockets = try_get_slot_contained_item(pockets_slot);
            if (foreach_outermost_container_item(pockets, matches, visitor)) return true;
        }
        return false;
    }

    inline bool foreach_container_item(
        Il2CppObject* root_item,
        const std::function<bool(Il2CppObject*)>& visitor) {
        if (!visitor || !is_il2cpp_object_likely_valid(root_item)) return false;

        std::vector<Il2CppObject*> items;
        items.reserve(32);
        collect_compound_items_recursive(root_item, items);

        for (Il2CppObject* item_obj : items)
        {
            if (item_obj == root_item) continue;
            if (!is_il2cpp_object_likely_valid(item_obj)) continue;
            if (!visitor(item_obj)) return true;
        }
        return !items.empty();
    }

    inline std::atomic<bool>& external_loot_inventory_open_cached() {
        static std::atomic<bool> value{false};
        return value;
    }

    inline std::atomic<bool>& ui_blocking_screen_open_cached() {
        static std::atomic<bool> value{false};
        return value;
    }

    inline bool query_external_loot_inventory_open() {
        static const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!assembly) return false;

        static const Il2CppClass* screen_manager_class =
            il2utils::resolve_class(assembly, "EFT.UI.Screens", "EftScreenManager");
        if (!screen_manager_class) return false;

        static auto get_screen_manager = il2utils::get_method<Il2CppObject* (*)()>(
            screen_manager_class, "get_Instance", 0);
        if (!get_screen_manager) return false;

        Il2CppObject* screen_manager = get_screen_manager();
        if (!is_il2cpp_object_likely_valid(screen_manager)) return false;

        static auto get_current_controller = il2utils::get_method<Il2CppObject* (*)(Il2CppObject*)>(
            screen_manager_class, "get_CurrentScreenController", 0);
        if (!get_current_controller) return false;

        Il2CppObject* controller = get_current_controller(screen_manager);
        if (!is_il2cpp_object_likely_valid(controller)) return false;

        Il2CppObjectInstance controller_inst(controller);
        const auto get_closed = controller_inst.get_method<bool (*)(Il2CppObject*)>("get_Closed", 0);
        if (get_closed && get_closed(controller)) return false;

        const auto get_screen_type = controller_inst.get_method<int (*)(Il2CppObject*)>("get_ScreenType", 0);
        if (!get_screen_type) return false;

        const int screen_type = get_screen_type(controller);
        // Re-derived 2026-10-14 against every dump on disk (110146911, 115047242,
        // 115047426, 115047473, 115147510, 120047888, 120047965): all six say
        // Inventory = 16 and TransferItemsInRaid = 43. The 15/42 this line used
        // to carry matches no build available here -- 15 is
        // HideoutCircleOfCultists, which is why the minimap never hid over an
        // open inventory: the screen it was looking for is the cultist one.
        // The enum's entry count grew 58 -> 60 across those dumps and these two
        // values did not move, but that is an observation about six builds, not
        // a guarantee; tools/tests/test_screen_type_constants.py re-derives both
        // from a dump when one is present.
        constexpr int inventory_screen = 16;       // EEftScreenType.Inventory
        constexpr int transfer_items_in_raid = 43; // EEftScreenType.TransferItemsInRaid

        if (screen_type == transfer_items_in_raid)
            return true;

        if (screen_type != inventory_screen)
            return false;

        // Tab inventory: LootItem is null and ShowAsGridContent is false.
        // Corpse/container/bag loot: LootItem is set or grid loot view is active.
        Il2CppObject* loot_item = try_get_field_object(controller, "LootItem");
        if (is_il2cpp_object_likely_valid(loot_item))
            return true;

        const auto get_show_as_grid = controller_inst.get_method<bool (*)(Il2CppObject*)>(
            "get_ShowAsGridContent", 0);
        return get_show_as_grid && get_show_as_grid(controller);
    }

    inline void update_external_loot_inventory_open_cached() {
        external_loot_inventory_open_cached().store(
            query_external_loot_inventory_open(), std::memory_order_relaxed);
    }

    inline bool is_external_loot_inventory_open_cached() {
        return external_loot_inventory_open_cached().load(std::memory_order_relaxed);
    }

    // Broader than query_external_loot_inventory_open(): that one only fires for
    // looting (TransferItemsInRaid, or Inventory with LootItem/grid). This one
    // fires for ANY Inventory or TransferItemsInRaid screen, so opening your
    // own backpack also suppresses the minimap. Deliberately a separate
    // function rather than widening the existing one -- its name and every
    // call site say "external loot", and quietly making it mean "any screen"
    // would lie to the next reader.
    inline bool query_ui_blocking_screen_open() {
        static const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!assembly) return false;

        static const Il2CppClass* screen_manager_class =
            il2utils::resolve_class(assembly, "EFT.UI.Screens", "EftScreenManager");
        if (!screen_manager_class) return false;

        static auto get_screen_manager = il2utils::get_method<Il2CppObject* (*)()>(
            screen_manager_class, "get_Instance", 0);
        if (!get_screen_manager) return false;

        Il2CppObject* screen_manager = get_screen_manager();
        if (!is_il2cpp_object_likely_valid(screen_manager)) return false;

        static auto get_current_controller = il2utils::get_method<Il2CppObject* (*)(Il2CppObject*)>(
            screen_manager_class, "get_CurrentScreenController", 0);
        if (!get_current_controller) return false;

        Il2CppObject* controller = get_current_controller(screen_manager);
        if (!is_il2cpp_object_likely_valid(controller)) return false;

        Il2CppObjectInstance controller_inst(controller);
        const auto get_screen_type = controller_inst.get_method<int (*)(Il2CppObject*)>("get_ScreenType", 0);
        if (!get_screen_type) return false;

        const int screen_type = get_screen_type(controller);
        // 16/43, re-derived 2026-10-14 from all six dumps on disk; the 15/42
        // this carried before matched HideoutCircleOfCultists and nothing else,
        // which is why an open inventory never suppressed the radar. See the
        // longer note on the same constants in query_external_loot_inventory_open.
        constexpr int inventory_screen = 16;       // EEftScreenType.Inventory
        constexpr int transfer_items_in_raid = 43; // EEftScreenType.TransferItemsInRaid

        return screen_type == inventory_screen || screen_type == transfer_items_in_raid;
    }

    inline void update_ui_blocking_screen_open_cached() {
        ui_blocking_screen_open_cached().store(
            query_ui_blocking_screen_open(), std::memory_order_relaxed);
    }

    inline bool is_ui_blocking_screen_open_cached() {
        return ui_blocking_screen_open_cached().load(std::memory_order_relaxed);
    }

    // is_bot_corpse_inventory_open() was removed: a one-line alias for
    // is_external_loot_inventory_open_cached() above, which has real callers.
    namespace detail {
        // Dump 46221: all of these take MethodInfo* tail (IL2CPP ABI).
        using localization_instance_fn_t = Il2CppObject* (*)(const MethodInfo*);
        using parse_localization_fn_t = Il2CppString* (*)(Il2CppString*, const MethodInfo*);

        inline const MethodInfo*& parse_localization_mi() {
            static const MethodInfo* mi = nullptr;
            return mi;
        }

        inline parse_localization_fn_t parse_localization_fn() {
            static parse_localization_fn_t fn = nullptr;
            static bool resolved = false;
            if (!resolved)
            {
                resolved = true;
                const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
                if (!assembly) return fn;
                const Il2CppClass* cls = il2utils::resolve_class(assembly, "EFT", "LocalizationExtensions");
                if (!cls) return fn;
                const MethodInfo* mi = il2utils::resolve_method(cls, "ParseLocalization", 1);
                if (mi && mi->methodPointer)
                {
                    parse_localization_mi() = mi;
                    fn = reinterpret_cast<parse_localization_fn_t>(mi->methodPointer);
                }
            }
            return fn;
        }

        inline const MethodInfo*& localization_manager_instance_mi() {
            static const MethodInfo* mi = nullptr;
            return mi;
        }

        inline localization_instance_fn_t localization_manager_instance_fn() {
            static localization_instance_fn_t fn = nullptr;
            static bool resolved = false;
            if (!resolved)
            {
                resolved = true;
                const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
                if (!assembly) return fn;
                const Il2CppClass* cls = il2utils::resolve_class(assembly, "EFT", "LocalizationManager");
                if (!cls) return fn;
                const MethodInfo* mi = il2utils::resolve_method(cls, "get_Instance", 0);
                if (mi && mi->methodPointer)
                {
                    localization_manager_instance_mi() = mi;
                    fn = reinterpret_cast<localization_instance_fn_t>(mi->methodPointer);
                }
            }
            return fn;
        }

        // LocalizationManager.HasValidLocalization(string) -> bool. Instance method, hence the
        // (manager, key, methodInfo) shape and hence the trailing-MethodInfo convention
        // every other resolver here already uses.
        using localization_valid_fn_t = bool (*)(Il2CppObject*, Il2CppString*, const MethodInfo*);

        inline const MethodInfo*& has_valid_localization_mi() {
            static const MethodInfo* mi = nullptr;
            return mi;
        }

        inline localization_valid_fn_t& has_valid_localization_fn() {
            static localization_valid_fn_t fn = nullptr;
            return fn;
        }

        // ---- negative-cache guard -------------------------------------------
        //
        // The lookup caches below conflate two very different empty results:
        //
        //   (a) the localization subsystem was AVAILABLE and genuinely has no
        //       entry for this key  -> a real negative. Worth caching: it saves
        //       re-issuing the call for every key on every raid.
        //
        //   (b) a dependency was MISSING (LocalizationManager singleton not yet
        //       constructed, method pointer unresolved, Il2CppString alloc
        //       failed)  -> the lookup never actually ran. Caching this turns a
        //       transient outage into a PERMANENT miss: the next call hits the
        //       cache entry and can never retry, even once the manager is back.
        //
        // (b) is what produced the "56 still show the raw template slug" tail
        // being stuck: prewarm's own comment claims "snapshot() keeps retrying",
        // and the NAME handling does degrade gracefully, but the cache silently
        // defeated the retry. During a raid transition the manager is briefly
        // absent, so a whole pass could poison itself.
        //
        // Rule: only cache a negative that came from an actual lookup. Use
        // provisional_miss() for the "could not attempt" case -- it returns empty
        // and leaves the cache untouched, so the next caller retries.
        inline std::atomic<uint64_t>& localization_miss_count() {
            static std::atomic<uint64_t> n{0};
            return n;
        }

        inline std::string provisional_miss() {
            const uint64_t n = localization_miss_count().fetch_add(1, std::memory_order_relaxed) + 1;
            // A single unavailable window can miss thousands of keys (one full pass
            // over the template db is ~6000 lookups, each tried under two key forms),
            // so this is rate-limited: the FIRST one is the actionable signal, since
            // it means the subsystem was not up at that moment. After that, report
            // only occasionally so a raid transition cannot flood the log.
            // DEBUG, not WARN (2026-11-30): with the LocalizationManager pinned
            // session-lifetime and reusable, a provisional miss is now the NORMAL
            // first-pass state -- the locale table is present but has not answered a
            // key yet, or is briefly being rebuilt -- rather than "the subsystem is
            // absent". The gate/retry still leaves the entry UNCACHED so a later call
            // resolves it; the WARN read as a fault that no longer exists.
            if (n == 1)
                logger::debug("localization unavailable: lookup skipped and left UNCACHED so a "
                              "later call retries (further occurrences suppressed)");
            else if (n % 10000 == 0)
                logger::debug("localization unavailable: {} lookups skipped so far",
                                          n);
            return {};
        }

        // ---- "was the table actually up?" -------------------------------------
        //
        // An EMPTY locale table answers every key with the key itself, which is
        // exactly what "no such entry" answers. The two are identical in the
        // result, so they can only be told apart from outside the answer -- and
        // they were not: a lookup issued while the game was rebuilding the table
        // (the raid transition, which is when the memo tables are cleared) cached
        // its empty answer as a real negative, and that key could never retry for
        // the rest of the raid. Observed symptom: the ESP's "item_mod" labels from
        // the SECOND raid of a session onward -- the first raid inherits the table
        // the menu loaded at boot, every later one re-enters through a rebuild.
        //
        // A miss is cacheable only when BOTH hold:
        //
        //   (a) the manager carries a locale table object, and
        //   (b) at least one lookup has resolved IN THIS PROCESS.
        //
        // (b) is a latch, and it is re-armed at the raid boundary rather than
        // kept: the string it records cannot become untrue, but the question it
        // answers is "has the table the manager holds NOW answered", and the
        // transition REPLACES that table. Keeping the latch would let a lookup
        // issued during the rebuild cache an empty answer as a real negative
        // against a table that had not started answering yet -- and, because
        // the name caches are now held for the process, that negative would be
        // final. See clear_object_display_caches(). It covers the windows in
        // which an empty answer is meaningless: process start, and the rebuild.
        //
        // (a) reads the table field of the manager. The field is
        // LocalizationManager._locales (Dictionary<string, Locale>), the table
        // TryGetLocalization queries (`mov rcx,[rsi+38h]; test rcx,rcx` before
        // the Dictionary.TryGetValue, ISIL 135148982). It is read by offset and
        // checked for plausibility rather than trusted: on a build that moved the
        // field the check fails, which costs RETRIES and never a name -- a value
        // that DID resolve is cached and returned without asking this predicate.
        //
        // 1.3.5.1.48982 moved the table to +0x38. +0x70 is now
        // <Culture>k__BackingField (a string), not the table; reading it made
        // this predicate report "table present" as soon as the culture was set,
        // so a miss during the locale rebuild was cached as a real negative and
        // the key stayed unlocalized for the raid.
        inline std::atomic<bool>& localization_has_resolved() {
            static std::atomic<bool> flag{false};
            return flag;
        }

        inline bool localization_manager_has_table(Il2CppObject* manager) {
            if (!manager) return false;
            Il2CppObject* table = *reinterpret_cast<Il2CppObject**>(
                reinterpret_cast<uintptr_t>(manager) + 0x38);
            return table != nullptr && is_il2cpp_object_likely_valid(table);
        }

        // "This empty answer is a real negative." Asked at the only places that
        // cache one, so the rule lives here rather than at each call site.
        inline bool localization_miss_is_conclusive(Il2CppObject* manager) {
            if (!localization_manager_has_table(manager)) return false;
            return localization_has_resolved().load(std::memory_order_relaxed);
        }

        // "The locale table is actually POPULATED", not merely present. A table
        // OBJECT can exist (localization_manager_has_table) while still empty
        // during the raid-transition rebuild, and an empty table answers every
        // key the same way a genuine miss does -- NULL (ParseLocalization) or the
        // key itself (the direct read). "Ready to answer" is the stronger
        // observation: at least one locale has loaded, which is
        // Dictionary<string, Locale>::_count > 0 at +0x20 (see string_dict
        // below; the field order is the same for every reference TKey/TValue).
        //
        // This is the gate the ParseLocalization retry and the item-db rebuild
        // wait on, observe-only, instead of a blind sleep. The manager is already
        // pinned/validated by the callers (try_get_raid_localization_manager /
        // try_get_localization_manager), so only the table's own fields are
        // re-checked here.
        inline bool localization_locales_populated(Il2CppObject* manager) {
            if (!manager) return false;
            Il2CppObject* table = *reinterpret_cast<Il2CppObject**>(
                reinterpret_cast<uintptr_t>(manager) + 0x38);
            if (!table || !is_il2cpp_object_likely_valid(table)) return false;
            if (!is_readable_address_cached(
                    reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(table) + 0x20),
                    sizeof(int))) return false;
            const int count = *reinterpret_cast<const int*>(
                reinterpret_cast<uintptr_t>(table) + 0x20);
            return count > 0;
        }

        // ---- direct _locales read ---------------------------------------------
        //
        // LocalizedValue(id) (the managed method try_localize_key used to call)
        // is gone: its CultureInfo/klass slot was being corrupted (the
        // 0xD0000001 crash). Instead we read the locale table out of managed
        // memory, mirroring exactly what the game's own TryGetLocalization does
        // (ISIL 135148982):
        //
        //     LocalizedValue(id):
        //         gate: id != null && id.Trim().Length > 0   (the trimmed COPY is
        //               DISCARDED; the ORIGINAL id is looked up)
        //         TryGetLocalization(id, this.<Culture>k__BackingField, out v)
        //     TryGetLocalization(id, locale, out v):
        //         _locales.TryGetValue(locale, out Locale)   // _locales at +0x38
        //         locale.TryGetValue(id, out v)              // EXACT, ordinal
        //
        // _locales is Dictionary<string, Locale> and Locale : Dictionary<string,string>,
        // so the value is two nested Dictionary<string,X> lookups: (1) locale id
        // -> the Locale dictionary, (2) key -> the string. There is NO
        // ToUpperInvariant in this method -- the casing helpers live in
        // LocalizationExtensions.Localized (the EStringCase path) and in
        // ParseTag, which this code does not use. Dictionary<string,X>'s default
        // comparer is ordinal, so the key is compared EXACTLY, case-sensitively.
        //
        // Generic Dictionary<TKey,TValue> layout (Unity 6 / IL2CPP; the field
        // order below is the metadata order in this build's dump.cs):
        //     +0x10 _buckets  int[]   (Il2CppArray*)
        //     +0x18 _entries  Entry[] (Il2CppArray*)
        //     +0x20 _count    int
        //     +0x24 _freeList int
        //     +0x28 _freeCount int
        //     +0x2C _version  int
        //     +0x30 _comparer
        //     Entry { int hashCode; int next; TKey key; TValue value; } -- for a
        //     reference TKey/TValue the stride is 24: key at +8, value at +16. A
        //     free slot has hashCode < 0. Only _entries is read here; the int
        //     fields are irrelevant to a by-key scan (and are listed for the
        //     layout only).
        struct string_dict_entry
        {
            int32_t hash;
            int32_t next;
            Il2CppString* key = nullptr;
            Il2CppObject* value = nullptr;
        };
        static_assert(sizeof(string_dict_entry) == 24, "Dictionary<string,X> entry stride");
        static_assert(offsetof(string_dict_entry, key) == 8, "Dictionary<string,X> key offset");
        static_assert(offsetof(string_dict_entry, value) == 16, "Dictionary<string,X> value offset");

        struct string_dict : Il2CppObject
        {
            Il2CppArray* buckets = nullptr;   // 0x10
            Il2CppArray* entries = nullptr;   // 0x18
            int count;              // 0x20
            int free_list;          // 0x24
            int free_count;         // 0x28
            int version;            // 0x2C
            void* comparer = nullptr;         // 0x30
            void* keys = nullptr;             // 0x38
            void* values = nullptr;           // 0x40
        };
        static_assert(offsetof(string_dict, buckets) == 0x10, "Dictionary _buckets at 0x10");
        static_assert(offsetof(string_dict, entries) == 0x18, "Dictionary _entries at 0x18");
        static_assert(offsetof(string_dict, count) == 0x20, "Dictionary _count at 0x20");
        static_assert(offsetof(string_dict, free_list) == 0x24, "Dictionary _freeList at 0x24");
        static_assert(offsetof(string_dict, free_count) == 0x28, "Dictionary _freeCount at 0x28");
        static_assert(offsetof(string_dict, version) == 0x2C, "Dictionary _version at 0x2C");
        static_assert(offsetof(string_dict, comparer) == 0x30, "Dictionary _comparer at 0x30");

        // Exact, in-place comparison of an Il2CppString against an ASCII
        // std::string key. Localization keys ("<hex-id> Name", "en", "ru", ...)
        // are ASCII, so each UTF-8 byte is one UTF-16 code unit and no
        // WideCharToMultiByte allocation is needed. This is the ordinal
        // comparison Dictionary<string,string>'s default comparer performs on
        // these inputs.
        inline bool il2cpp_string_equals_ascii(Il2CppString* str, const std::string& key) {
            if (!str || key.empty()) return false;
            if (!is_readable_address_cached(str, sizeof(Il2CppString))) return false;
            const int len = str->length;
            if (len <= 0 || static_cast<size_t>(len) != key.size()) return false;
            if (!is_readable_address_cached(str->chars, static_cast<size_t>(len) * sizeof(wchar_t)))
                return false;
            for (int i = 0; i < len; ++i)
                if (str->chars[i] != static_cast<unsigned char>(key[static_cast<size_t>(i)]))
                    return false;
            return true;
        }

        // Read a Dictionary<string, X> directly and return the value object whose
        // key equals `key` (exact ordinal), or null. Works for both
        // Dictionary<string, Locale> (the outer table) and Dictionary<string,string>
        // (the Locale itself): the value pointer sits at the same +16 offset for
        // every reference-type X, and Locale adds no fields of its own.
        //
        // The entries array is read through the shared accessor, not ->data
        // (docs/ARRAY_ACCESS.md). There is deliberately no klass-name gate here:
        // the inner dict's klass is "Locale", not "Dictionary`2", so a name check
        // would reject the exact object we must read. A wrong field offset reads
        // some other object's +0x18 as the entries array; the accessor's checks
        // then fail closed (empty range) rather than dereferencing garbage.
        inline Il2CppObject* try_read_string_dict_value(Il2CppObject* dict, const std::string& key) {
            if (!dict || key.empty()) return nullptr;
            // Readability FIRST: is_readable_address_cached does not dereference,
            // so a garbage pointer (a field that moved, or a collected object)
            // is rejected before the klass walk in is_il2cpp_object_likely_valid.
            if (!is_readable_address_cached(dict, sizeof(string_dict))) return nullptr;
            if (!is_il2cpp_object_likely_valid(dict)) return nullptr;
            auto* d = reinterpret_cast<string_dict*>(dict);
            const auto entries = il2cpp_array_range<string_dict_entry>(d->entries);
            for (size_t i = 0; i < entries.size(); ++i)
            {
                const string_dict_entry& e = entries[i];
                if (e.hash < 0) continue; // free-list slot
                if (il2cpp_string_equals_ascii(e.key, key)) return e.value;
            }
            return nullptr;
        }

        // The full direct localisation lookup: locale id (the manager's
        // <Culture>k__BackingField at +0x70) -> Locale dict, then key -> value.
        // Returns the UTF-8 value, or empty on any miss/unreadable step.
        inline std::string try_read_locales_value(Il2CppObject* manager, const std::string& key) {
            if (!manager || key.empty()) return {};
            // LocalizedValue reads this.<Culture>k__BackingField (+0x70), NOT
            // _currentApplicationCulture (+0x48), and hands it to
            // TryGetLocalization as the `locale` key (ISIL: `mov rsi,[rcx+70h]`).
            Il2CppString* culture = *reinterpret_cast<Il2CppString**>(
                reinterpret_cast<uintptr_t>(manager) + 0x70);
            const std::string locale = try_read_il2cpp_string(culture);
            if (locale.empty()) return {};
            Il2CppObject* locales = *reinterpret_cast<Il2CppObject**>(
                reinterpret_cast<uintptr_t>(manager) + 0x38);
            Il2CppObject* locale_dict = try_read_string_dict_value(locales, locale);
            if (!locale_dict) return {};
            Il2CppObject* value = try_read_string_dict_value(locale_dict, key);
            return try_read_il2cpp_string(reinterpret_cast<Il2CppString*>(value));
        }

        // Guarded by localization_cache_mutex(), declared in the detail block
        // above role_label_cache().
        inline std::unordered_map<std::string, std::string>& localization_lookup_cache() {
            static std::unordered_map<std::string, std::string> cache;
            return cache;
        }

        inline std::unordered_map<std::string, std::string>& game_key_cache() {
            static std::unordered_map<std::string, std::string> cache;
            return cache;
        }

        inline std::unordered_map<uintptr_t, std::string>& exfil_display_cache() {
            static std::unordered_map<uintptr_t, std::string> cache;
            return cache;
        }

        inline std::unordered_map<uintptr_t, std::string>& transit_display_cache() {
            static std::unordered_map<uintptr_t, std::string> cache;
            return cache;
        }

        inline std::unordered_map<uintptr_t, std::string>& container_display_cache() {
            static std::unordered_map<uintptr_t, std::string> cache;
            return cache;
        }

        inline std::unordered_map<std::string, std::string>& template_display_cache() {
            static std::unordered_map<std::string, std::string> cache;
            return cache;
        }

        inline std::unordered_map<std::string, std::string>& location_display_cache() {
            static std::unordered_map<std::string, std::string> cache;
            return cache;
        }

        // FORGET THE MISSES, KEEP THE NAMES.
        //
        // A cached name is an observation of the game's DATA; a cached EMPTY is
        // an observation of the locale TABLE. The data cannot change while the
        // process runs, but the table is rebuilt at every raid transition, and
        // an empty answer is indistinguishable between "no such key" and "this
        // table has not started answering yet". Kept across a transition, a
        // negative taken during the rebuild is a name that never resolves.
        //
        // So the emptied entries go at the boundary and the resolved ones stay,
        // which is what makes holding these tables safe at all.
        //
        // The caller must already hold localization_cache_mutex(): this is one
        // operation over tables the ESP and the db read from other threads.
        template <typename Map>
        inline void drop_cached_misses(Map& cache) {
            for (auto it = cache.begin(); it != cache.end();)
            {
                if (it->second.empty())
                    it = cache.erase(it);
                else
                    ++it;
            }
        }

        // ---- miss-cache TTL --------------------------------------------------
        //
        // A "could not attempt" miss (manager absent, Il2CppString alloc failed,
        // or the table has not proven itself yet) used to be left UNCACHED via
        // provisional_miss(), so the next caller retried -- and because the next
        // frame retried too, a key the game had simply not loaded yet was
        // re-allocated and re-asked EVERY frame (a per-frame GC-pressure loop;
        // the ptr-registry saw hundreds of OBJECT allocations at
        // try_localize_key right before an NPCEyeLookBlendshapes crash).
        //
        // Such a miss is now cached EMPTY with a GetTickCount64 stamp, and the
        // next caller re-asks only after kLocalizationMissRetryMs. A genuine
        // negative -- the game answered the key ITSELF, so the lookup DID run --
        // still stores a plain empty entry with NO stamp, which stays until the
        // raid boundary drops it (clear_object_display_caches). The stamp map is
        // per cache, because the same key string can be a miss in
        // localization_lookup_cache and in game_key_cache with different kinds.
        inline constexpr uint64_t kLocalizationMissRetryMs = 2000;

        inline std::unordered_map<std::string, uint64_t>& localization_lookup_miss_stamp() {
            static std::unordered_map<std::string, uint64_t> cache;
            return cache;
        }

        inline std::unordered_map<std::string, uint64_t>& game_key_miss_stamp() {
            static std::unordered_map<std::string, uint64_t> cache;
            return cache;
        }

        // Store a "could not attempt" miss (empty + stamp), then report it
        // through provisional_miss() so the shared miss counter still moves --
        // the fallback chains key their "a step could not run" decision on that
        // counter. Returns the empty string such a miss is meant to.
        inline std::string cache_provisional_miss(
                std::unordered_map<std::string, std::string>& cache,
                std::unordered_map<std::string, uint64_t>& stamps,
                const std::string& key) {
            const uint64_t now = GetTickCount64();
            {
                std::lock_guard<std::mutex> lock(localization_cache_mutex());
                cache[key] = {};
                stamps[key] = now;
            }
            return provisional_miss();
        }

        // What a localization memo lookup found. The caller must already hold
        // localization_cache_mutex().
        struct localization_memo_hit {
            std::string value; // resolved text on a hit; empty on a served miss
            bool retry = false; // true -> no entry or TTL elapsed: re-ask
        };

        inline localization_memo_hit localization_memo_find(
                std::unordered_map<std::string, std::string>& cache,
                std::unordered_map<std::string, uint64_t>& stamps,
                const std::string& key) {
            const auto cached = cache.find(key);
            if (cached == cache.end())
                return {std::string{}, true};
            if (!cached->second.empty())
                return {cached->second, false};
            // Cached empty: a miss.
            const auto stamp = stamps.find(key);
            if (stamp == stamps.end())
                return {std::string{}, false}; // genuine negative, held
            if ((GetTickCount64() - stamp->second) < kLocalizationMissRetryMs)
            {
                // A transient miss still inside its retry window. A caller above
                // must still be able to tell "could not attempt" from "genuine
                // negative", so move the shared counter even on this cache hit.
                localization_miss_count().fetch_add(1, std::memory_order_relaxed);
                return {std::string{}, false};
            }
            cache.erase(cached);
            stamps.erase(stamp);
            return {std::string{}, true}; // TTL elapsed: re-ask
        }

        using localized_item_fn_t = Il2CppString* (*)(Il2CppObject*);

        inline localized_item_fn_t localized_short_name_fn() {
            static localized_item_fn_t fn = nullptr;
            static bool resolved = false;
            if (!resolved)
            {
                resolved = true;
                const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
                if (!assembly) return fn;
                const Il2CppClass* cls = il2utils::resolve_class(assembly, "EFT", "LocalizationExtensions");
                if (!cls) return fn;
                // AMBIGUOUS BY NAME: LocalizationExtensions declares TWO 1-arg
                // overloads (ISIL dump):
                //   LocalizedShortName(EFT.InventoryLogic.Item)  line 1035
                //   LocalizedShortName(EFT.MongoID)              line 1182
                // resolve_method(name, arg_count) cannot tell them apart, so this
                // picks whichever comes first — a coin flip. Callers must not rely
                // on it for a specific overload: MongoID is a value type whose
                // by-value call crosses the x64 boundary by hidden pointer, so a
                // mismatched binding corrupts the callee's copy. Item-name lookups
                // go through the localization-key path instead
                // (try_get_item_name_for_template_id).
                fn = il2utils::get_method<localized_item_fn_t>(cls, "LocalizedShortName", 1);
            }
            return fn;
        }

        inline localized_item_fn_t localized_name_fn() {
            static localized_item_fn_t fn = nullptr;
            static bool resolved = false;
            if (!resolved)
            {
                resolved = true;
                const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
                if (!assembly) return fn;
                const Il2CppClass* cls = il2utils::resolve_class(assembly, "EFT", "LocalizationExtensions");
                if (!cls) return fn;
                fn = il2utils::get_method<localized_item_fn_t>(cls, "LocalizedName", 1);
            }
            return fn;
        }
    } // namespace detail

    // WHAT A RAID TRANSITION INVALIDATES: an OBJECT's identity, never a NAME.
    //
    // This used to empty all eight memo tables. Five of them are keyed by
    // something the game's DATA defines -- a locale key, a template id, a
    // location id, a role number -- and map it to a string. Those strings are
    // the game's own localisation text: they cannot change while the process
    // runs, because changing one takes a new game build, and a new build takes
    // a new process (the DLL is mapped into it). A raid transition republishes
    // the same resource; the thing that is replaced is the _locales TABLE the
    // session-lifetime manager holds (field +0x38), not the manager object, so
    // try_get_localization_manager() pins the manager once and re-reads the
    // table field fresh on each call.
    //
    // So those five are held for the life of the process, exactly as
    // game_items' template names are. Re-resolving them per raid bought
    // nothing and cost a full pass over the item db -- ~6000 keys -- every
    // time the player entered a raid.
    //
    // The three below are keyed by a raw IL2CPP OBJECT ADDRESS, and an address
    // is reused by a different object next raid. Those MUST go: a stale entry
    // would label this raid's exfil point with last raid's name. The profile-role
    // memo in get_wild_spawn_role is keyed the same way and cannot be cleared
    // here (it is thread_local), so this bumps the generation it watches instead.
    //
    // AND THE MISSES GO WITH THEM. A name is a fact about the game's data; an
    // EMPTY entry is a fact about the locale TABLE, which is the one thing a
    // raid transition replaces. The transition is exactly when an empty answer
    // means least -- the new table is still filling -- so a negative cached
    // there would outlive the reason it was wrong. The resolved entries stay;
    // the latch is re-armed so the rebuilt table has to prove itself again.
    inline void clear_object_display_caches() {
        std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
        detail::exfil_display_cache().clear();
        detail::transit_display_cache().clear();
        detail::container_display_cache().clear();
        detail::drop_cached_misses(detail::localization_lookup_cache());
        detail::drop_cached_misses(detail::game_key_cache());
        detail::localization_lookup_miss_stamp().clear();
        detail::game_key_miss_stamp().clear();
        detail::localization_has_resolved().store(false, std::memory_order_relaxed);
        profile_role_cache_generation().fetch_add(1, std::memory_order_relaxed);
    }

    // Forget the localization NEGATIVES, keep the resolved names.
    //
    // The item-db localization pass can run against a partially-loaded locale
    // table (see game_item_db::prewarm): the outer _locales dictionary is
    // non-empty while the CURRENT locale's key dictionary is still being
    // deserialized, so a pass answers "not loaded yet" for keys a later pass
    // would resolve. Once any key has resolved, localization_miss_is_conclusive
    // caches those empties as REAL negatives, so a re-run would never re-read
    // them. This drops those empty entries (keeping the resolved names, which
    // are game data and cannot change) and re-arms the has-resolved latch, so
    // the next pass re-reads the table instead of the stale empty. Observe-only:
    // it writes only our caches, never the game's table.
    inline void clear_localization_misses() {
        std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
        detail::drop_cached_misses(detail::localization_lookup_cache());
        detail::drop_cached_misses(detail::game_key_cache());
        detail::localization_lookup_miss_stamp().clear();
        detail::game_key_miss_stamp().clear();
        detail::localization_has_resolved().store(false, std::memory_order_relaxed);
    }

    // ---- ONE-SHOT PER CONTAINER CLASS: what does each resolve step actually return? ----
    //
    // Three redesigns of try_get_lootable_container_display_name have now failed to fix the
    // label, and all three were static reasoning about `container_id` -- a value that has
    // never been observed at runtime. get_Id() can return empty, can return a per-TYPE
    // string rather than a per-INSTANCE one, or can return a value whose "<id> Name" key
    // is absent from the locale table, and the three cases need three different fixes.
    // The dump cannot tell them apart: it says what the getter does, not what it returns.
    //
    // So this reports it. Once per distinct klass->name, so a raid with three container
    // types produces three lines and then nothing, for the life of the process.
    //
    // The classification is decided by RE-DERIVING each step, not by trusting the cached
    // label: the whole bug class here has been a caller believing a downstream stage
    // answered when an upstream one returned empty.

    inline bool is_plausible_localized_result(const std::string& key, const std::string& result) {
        if (result.empty() || result == key) return false;
        if (!result.empty() && result.front() == '/') return false;
        if (result.find("/Name/") != std::string::npos) return false;
        if (result.find("/Description/") != std::string::npos) return false;

        // Failed Localized(id, "Name") / LocalizedValue often returns the constructed key:
        //   "Name/<id>", "Name/Name/<id>", "<id>/Name", "<id> Name"
        // Those differ from `key` so the naive equality check accepts them — reject here.
        if (result.rfind("Name/", 0) == 0) return false;
        if (result.rfind("Description/", 0) == 0) return false;
        if (result.size() >= 5 && result.compare(result.size() - 5, 5, "/Name") == 0) return false;
        if (result.size() >= 5 && result.compare(result.size() - 5, 5, " Name") == 0
            && result.find(' ') == result.size() - 5)
            return false;

        if (!key.empty())
        {
            if (result == "Name/" + key) return false;
            if (result == "Name/Name/" + key) return false;
            if (result == key + "/Name") return false;
            if (result == key + " Name") return false;
            if (result == "Description/" + key) return false;
            // Any "Name/.../<key>" miss path
            if (result.size() > key.size()
                && result.compare(result.size() - key.size(), key.size(), key) == 0
                && result.find("Name/") != std::string::npos)
                return false;
        }

        // Path-only ASCII keys with no letters outside Name/hex (still untranslated).
        {
            bool has_slash = result.find('/') != std::string::npos;
            bool only_keyish = true;
            for (unsigned char c : result)
            {
                if (std::isalnum(c) || c == '/' || c == '_' || c == '-' || c == ' ')
                    continue;
                only_keyish = false;
                break;
            }
            // Human text usually has spaces or non-ASCII; pure "Name/Name/hex" is not human.
            if (has_slash && only_keyish && result.find("Name") != std::string::npos)
                return false;
        }

        return true;
    }

    inline Il2CppObject* try_get_localization_manager() {
        // PINNED ONCE FOR THE SESSION. The LocalizationManager is a game-session
        // singleton: it lives for the whole run, and a hideout->raid transition
        // does NOT recreate it. What the transition replaces is the _locales
        // table the manager HOLDS (field +0x38 in 1.3.5.1.48982), which
        // localization_manager_has_table re-reads by offset on every call -- so
        // the manager object itself can be pinned once and reused, and re-calling
        // get_Instance per lookup was buying nothing.
        //
        // The first non-null, strict-valid resolve is pinned with a strong
        // gchandle_owner, which roots it in the IL2CPP handle table and keeps it
        // at a fixed address for the session. Every later call returns that
        // pinned pointer WITHOUT re-calling get_Instance -- the per-call managed
        // getter was the ~40k-lookup warmup cost this removes. The pin is
        // re-acquired only if the pinned object genuinely dies
        // (is_il2cpp_object_strict fails), which a strong pin makes effectively
        // impossible; the path still exists as the degrade-to-raw-pointer
        // fallback for a profile whose GC-handle exports predate the pin.
        //
        // Thread-safe: the memo tables this serves are reached from the game,
        // render and item-db prewarm threads, so the pin is guarded by a
        // dedicated mutex. The validity check is memoised (is_readable_address_cached)
        // and no get_Instance runs on the hot path, so the lock costs far less
        // than the managed call it replaces.
        static il2cpp::gchandle_owner pinned;
        static std::mutex pin_mutex;

        std::lock_guard<std::mutex> lock(pin_mutex);

        Il2CppObject* manager = pinned.get();
        if (manager && is_il2cpp_object_strict(manager))
            return manager;

        detail::localization_instance_fn_t get_instance = detail::localization_manager_instance_fn();
        if (!get_instance) return nullptr;

        manager = get_instance(detail::localization_manager_instance_mi());
        if (!manager) return nullptr;
        if (!is_il2cpp_object_strict(manager)) return nullptr;

        pinned = manager;   // pin once; release+re-pin only when the old one died
        return manager;
    }

    // ------------------------------------------------- try_get_raid_localization_manager
    //
    // The localization manager worth asking: the manager AND a loaded locale table.
    //
    // try_get_localization_manager() alone is NOT a readiness gate for the
    // allocation below. The manager (a game-session singleton) exists in the
    // main menu, so a lookup that passed on the manager alone would allocate an
    // Il2CppString per key -- ~6000 keys -- against a table the raid transition
    // is about to rebuild. That is the pre-raid GC-pressure loop (the
    // ptr-registry saw a string allocation per try_localize_key call right
    // before an NPCEyeLookBlendshapes crash).
    //
    // The gate must block only the LOADING/transition storm -- where the locale
    // table is still being rebuilt -- not the stable hideout. The Handbook
    // renders its item tree in the hideout, where is_in_raid is false, so the
    // is_in_raid-only gate made every name resolve "could not attempt" and the
    // whole tree went unnamed. The follow-up is_in_raid || live_game_is_hideout()
    // gate still blocked it, because live_game_is_hideout() is not reliably true
    // when the Handbook renders: it reads live_game_type, which is only set to 2
    // once refresh_live_game_state has walked to the hideout's AbstractGame on a
    // DoWorldTick -- that lags the HideoutController.HideoutAwake signal that
    // actually opens the Handbook, so the one-shot handbook probe runs (and the
    // names are resolved) while live_game_type is still -1. Game-state flags are
    // the wrong oracle here; the Handbook renders in a live hideout and the flags
    // cannot tell that apart from the pre-hideout menu.
    //
    // The reliable readiness signal is the locale table the manager holds. The
    // manager is pinned once and lives for the whole session; the hideout->raid
    // transition replaces only its _locales table (+0x38), which
    // localization_manager_has_table re-reads by offset on every call. When that
    // table is present the game can answer, in the hideout and in the raid alike;
    // when it is absent (the transition storm) the caller gets a TTL-limited miss
    // WITHOUT allocating, and re-asks once the table has loaded. The game-state
    // flags are logged (below) for diagnosis, but they no longer decide the gate.
    inline Il2CppObject* try_get_raid_localization_manager() {
        Il2CppObject* manager = try_get_localization_manager();
        const bool table_present = manager && detail::localization_manager_has_table(manager);
        if (table_present)
            return manager;

        // The gate is closed. Report the WHOLE decision surface, rate-limited so a
        // transition storm (table absent for seconds) cannot flood the log: the
        // first block fires immediately, then at most once every couple of seconds
        // while the block persists. The game-state flags are logged even though
        // they no longer decide the gate, so a hideout-vs-menu-vs-storm failure is
        // readable from one line. DEBUG-gated and throttled: when the Debug Log
        // toggle is off the variadic logger::debug builds nothing.
        {
            static uint64_t s_last_block_log_ms = 0;
            static bool s_logged_first_block = false;
            const uint64_t now = GetTickCount64();
            if (!s_logged_first_block || now - s_last_block_log_ms >= 2000)
            {
                s_logged_first_block = true;
                s_last_block_log_ms = now;
                const int type = game_state::live_game_type.load(std::memory_order_relaxed);
                const int status = game_state::live_game_status.load(std::memory_order_relaxed);
                logger::debug(
                    "localization gate blocked: manager={} table={} is_in_raid={} "
                    "live_game_type={} live_game_status={} live_game_is_hideout={} live_game_is_raid={}",
                    manager ? 1 : 0, table_present ? 1 : 0,
                    game_state::is_in_raid.load(std::memory_order_relaxed) ? 1 : 0,
                    type, status,
                    game_state::live_game_is_hideout() ? 1 : 0,
                    game_state::live_game_is_raid() ? 1 : 0);
            }
        }
        return nullptr;
    }

    // The localization manager is READY to answer: its _locales table is
    // POPULATED (non-empty), observed directly (never forced). This is the
    // readiness signal the item-db one-shot localization pass waits on instead
    // of a blind Sleep backoff: an empty-but-present table is the raid-transition
    // rebuild, and answering against it resolves nothing.
    inline bool localization_locales_ready() {
        Il2CppObject* manager = try_get_localization_manager();
        return detail::localization_locales_populated(manager);
    }

    // ---- LOCALE-LOAD SIGNAL (UpdateLocales hook) --------------------------------
    //
    // The producer signal for "a locale table just landed in _locales".
    // Measured in GameDump/135148982 (dump.cs:330105, RVA 0xB389A0):
    // LocalizationLoader.<LoadLocale>d__1.MoveNext awaits the deserialized
    // Dictionary<string,string>, then calls
    // LocalizationManager.UpdateLocales(localeId, dict, isMainLocale), which
    // ConvertToLocale-builds a COMPLETE Locale and tail-calls UpdateLocale to
    // insert it or Locale.Merge it into the existing entry (0xB34240). Neither
    // fires _onLocaleUpdatedEvent: that event is raised only by
    // UpdateApplicationLanguage (0xB37940) when the culture CHANGES, so
    // AddLocaleUpdateListener is not a load-complete signal (and a first menu
    // load fires it long before the raid-time prewarm subscribes). The hook
    // below therefore signals from UpdateLocales itself, AFTER the original
    // returns -- the table is updated by then. Signature: [this] + [string] +
    // [Dictionary] + [bool], 3 declared args, trailing MethodInfo* dropped per
    // the set_Status convention in hk_exfil_set_status.
    //
    // The hook body is game-thread work and stays minimal: forward, bump the
    // generation, wake waiters. No managed calls, no string building. Any
    // UpdateLocales call bumps the generation (main-menu and finals loads
    // included); a spurious wake costs the waiter one readiness re-check.
    namespace detail {
        inline std::atomic<unsigned long long>& localization_load_generation() {
            static std::atomic<unsigned long long> gen{0};
            return gen;
        }
        inline std::mutex& localization_load_mutex() {
            static std::mutex m;
            return m;
        }
        inline std::condition_variable& localization_load_cv() {
            static std::condition_variable cv;
            return cv;
        }
    }

    inline unsigned long long localization_load_generation() {
        return detail::localization_load_generation().load(std::memory_order_acquire);
    }

    inline void note_localization_loaded() {
        {
            std::lock_guard<std::mutex> lock(detail::localization_load_mutex());
            detail::localization_load_generation().fetch_add(1, std::memory_order_acq_rel);
        }
        detail::localization_load_cv().notify_all();
    }

    // Block until the load generation moves past `since` or the timeout
    // expires. Returns true iff a load landed within the timeout.
    inline bool wait_localization_loaded_since(unsigned long long since, DWORD timeout_ms) {
        std::unique_lock<std::mutex> lock(detail::localization_load_mutex());
        return detail::localization_load_cv().wait_for(
            lock, std::chrono::milliseconds(timeout_ms), [since] {
                return detail::localization_load_generation().load(std::memory_order_acquire) != since;
            });
    }

    inline void (*o_localization_update_locales)(Il2CppObject*, Il2CppObject*, Il2CppObject*, bool) = nullptr;

    inline void hk_localization_update_locales(Il2CppObject* manager, Il2CppObject* locale_id,
                                               Il2CppObject* new_locale, bool is_main_locale) {
        if (o_localization_update_locales)
            o_localization_update_locales(manager, locale_id, new_locale, is_main_locale);
        note_localization_loaded();
    }

    // Install once, idempotently, at boot (always_on::init), like the exfil and
    // loot hooks: deferred so it lands the moment LocalizationManager's class
    // initializes, never by forcing Class::Init.
    inline void install_localization_load_hook() {
        static bool installed = false;
        if (installed) return;
        installed = true;  // one-shot: the class is resolvable at boot, so a miss is a real miss
        if (Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll"))
        {
            const Il2CppClass* klass = il2utils::resolve_class(image, "EFT", "LocalizationManager");
            if (klass)
                il2utils::hook_method_deferred(klass, "UpdateLocales", 3, hk_localization_update_locales,
                                               &o_localization_update_locales);
            else
                logger::warn("localization load hook FAILED (class): EFT.LocalizationManager");
        }
    }

    // ------------------------------------------------------------------ has_valid_localization
    //
    // "Does this key exist in the locale table?", asked of the GAME rather than answered by
    // a heuristic of ours.
    //
    // This exists because Localized(id, prefix) has NO fallback: on a miss it returns the
    // KEY ITSELF. A caller therefore cannot tell a resolved string from an unresolved one by
    // looking at what it got back -- "5dabf25c51e0590000000000 name" is a perfectly
    // plausible quest name and is also a raw locale key. LocalizationManager exposes exactly
    // the predicate needed for that, HasValidLocalization(string)
    // (dump.cs, RVA 0x2B0F720), and asking it beats inferring from the returned text.
    //
    // Returns FALSE when the manager or the method cannot be resolved. That conflates "no
    // such key" with "could not ask", which is deliberate and documented at the call site:
    // every caller here is a diagnostic whose job is to say a name looks wrong, and a probe
    // that cannot run should not read as a clean bill of health. Do NOT cache the result --
    // the locale table is not fully loaded at boot, so a key that misses early can resolve
    // minutes later, which is the same reason resolve_method memoises successes only.
    inline bool has_valid_localization(const std::string& key) {
        if (key.empty()) return false;

        static const MethodInfo*& mi = detail::has_valid_localization_mi();
        static auto& fn = detail::has_valid_localization_fn();
        static bool resolved = false;
        if (!resolved)
        {
            resolved = true;
            const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
            if (!assembly) return false;
            const Il2CppClass* cls = il2utils::resolve_class(assembly, "EFT", "LocalizationManager");
            if (!cls) return false;
            const MethodInfo* found = il2utils::resolve_method(cls, "HasValidLocalization", 1);
            if (found && found->methodPointer)
            {
                mi = found;
                fn = il2utils::bind_method<bool (*)(Il2CppObject*, Il2CppString*, const MethodInfo*)>(found);
            }
        }
        if (!fn) return false;

        // Raid-gated: no Il2CppString allocation until the game is in-raid and
        // the manager is live (pre-raid the caller gets the documented
        // "could not ask" false without allocating).
        Il2CppObject* manager = try_get_raid_localization_manager();
        if (!manager) return false;

        Il2CppString* key_str = il2cpp::il2cpp_string_new(key.c_str());
        if (!key_str) return false;

        return fn(manager, key_str, mi);
    }

    inline std::string try_localize_key(const std::string& key) {
        if (key.empty()) return {};

        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            const detail::localization_memo_hit hit = detail::localization_memo_find(
                detail::localization_lookup_cache(), detail::localization_lookup_miss_stamp(), key);
            if (!hit.retry)
                return hit.value;
        }

        // GATE BEFORE ANY ALLOCATION: pre-raid (or an absent manager) must not
        // allocate an Il2CppString per key -- return a TTL-limited miss instead.
        Il2CppObject* manager = try_get_raid_localization_manager();
        if (!manager)
        {
            // Dependency missing (or not yet in-raid) -- the lookup never ran.
            // Cache a TTL-limited miss so the next caller retries after
            // kLocalizationMissRetryMs instead of re-allocating and re-asking
            // every frame.
            return detail::cache_provisional_miss(
                detail::localization_lookup_cache(), detail::localization_lookup_miss_stamp(), key);
        }

        // Direct read of LocalizationManager._locales instead of a LocalizedValue
        // call (whose CultureInfo/klass slot was the 0xD0000001 crash). This
        // reads the deserialised JSON dictionary in place with the game's own
        // exact-ordinal key compare and allocates no managed string. The table's
        // presence is checked AFTER the read (localization_miss_is_conclusive),
        // because presence alone does not make a miss conclusive.
        const std::string localized = detail::try_read_locales_value(manager, key);
        const std::string result = is_plausible_localized_result(key, localized) ? localized : std::string{};
        if (!result.empty())
        {
            detail::localization_has_resolved().store(true, std::memory_order_relaxed);
        }
        else if (!detail::localization_miss_is_conclusive(manager))
        {
            // The empty answer proves nothing: the table may still be starting
            // up, or nothing has resolved in this process yet. Cache a
            // TTL-limited miss instead of leaving the key uncached.
            return detail::cache_provisional_miss(
                detail::localization_lookup_cache(), detail::localization_lookup_miss_stamp(), key);
        }
        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::localization_lookup_cache()[key] = result;
        }
        return result;
    }

    inline std::string try_localize_with_suffix(const std::string& id, const char* suffix) {
        if (id.empty() || !suffix || !suffix[0]) return {};
        return try_localize_key(id + "/" + suffix);
    }

    inline std::string try_parse_localization(const std::string& key) {
        if (key.empty()) return {};

        const std::string cache_key = "\x01parse:" + key;
        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            const detail::localization_memo_hit hit = detail::localization_memo_find(
                detail::localization_lookup_cache(), detail::localization_lookup_miss_stamp(), cache_key);
            if (!hit.retry)
                return hit.value;
        }

        // GATE BEFORE ANY ALLOCATION: pre-raid (or an absent manager) must not
        // allocate an Il2CppString per key.
        Il2CppObject* manager = try_get_raid_localization_manager();
        if (!manager)
        {
            // Dependency missing (or not yet in-raid) -- cache a TTL-limited
            // miss so a later call retries after kLocalizationMissRetryMs, not
            // every frame.
            return detail::cache_provisional_miss(
                detail::localization_lookup_cache(), detail::localization_lookup_miss_stamp(), cache_key);
        }

        detail::parse_localization_fn_t parse_fn = detail::parse_localization_fn();
        if (!parse_fn)
        {
            // Method not resolved (yet) -- same reasoning.
            return detail::cache_provisional_miss(
                detail::localization_lookup_cache(), detail::localization_lookup_miss_stamp(), cache_key);
        }

        // GATE ON THE TABLE BEING POPULATED (observe, never sleep): ParseLocalization
        // reads the same _locales dictionary try_localize_key reads directly, and a
        // table that has not populated yet (the raid-transition rebuild) answers every
        // key with NULL -- indistinguishable from "this key is not loaded yet". The old
        // code retried that NULL with Sleep(50); now an unpopulated table is treated as
        // a "could not attempt" miss, cached TTL-limited below so a later caller retries
        // after kLocalizationMissRetryMs instead of re-asking an absent table.
        if (!detail::localization_locales_populated(manager))
        {
            return detail::cache_provisional_miss(
                detail::localization_lookup_cache(), detail::localization_lookup_miss_stamp(), cache_key);
        }

        Il2CppString* key_str = il2cpp::il2cpp_string_new(key.c_str());
        if (!key_str)
        {
            return detail::cache_provisional_miss(
                detail::localization_lookup_cache(), detail::localization_lookup_miss_stamp(), cache_key);
        }

        // Dump: ParseLocalization(string original, const MethodInfo* method).
        // Asked ONCE now that the table is populated (the gate above): a NULL reply
        // from a populated table is a not-yet-loaded key, not a genuine miss (a
        // genuine miss returns the key ITSELF). An empty answer is cached as a
        // TTL-limited miss below, so a later call retries after the TTL.
        const std::string localized = try_read_il2cpp_string(
            parse_fn(key_str, detail::parse_localization_mi()));
        const std::string result = is_plausible_localized_result(key, localized) ? localized : std::string{};
        if (!result.empty())
        {
            detail::localization_has_resolved().store(true, std::memory_order_relaxed);
        }
        else if (!detail::localization_miss_is_conclusive(manager))
        {
            return detail::cache_provisional_miss(
                detail::localization_lookup_cache(), detail::localization_lookup_miss_stamp(), cache_key);
        }
        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::localization_lookup_cache()[cache_key] = result;
        }
        return result;
    }

    inline std::string try_localize_game_key(const std::string& key) {
        if (key.empty()) return {};

        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            const detail::localization_memo_hit hit = detail::localization_memo_find(
                detail::game_key_cache(), detail::game_key_miss_stamp(), key);
            if (!hit.retry)
                return hit.value;
        }

        // GATE BEFORE ANY ALLOCATION: the fallback chain below allocates a
        // managed string per step, so a pre-raid (or manager-absent) call must
        // not enter it.
        Il2CppObject* manager = try_get_raid_localization_manager();
        if (!manager)
        {
            // Dependency missing (or not yet in-raid) -- cache a TTL-limited
            // miss so a later call retries after kLocalizationMissRetryMs, not
            // every frame.
            return detail::cache_provisional_miss(
                detail::game_key_cache(), detail::game_key_miss_stamp(), key);
        }

        // Every step below goes through try_localize_key / try_parse_localization,
        // which report "this lookup could not run" by moving the shared miss
        // counter. An empty chain is only cacheable when no step did that AND the
        // table is proven up -- otherwise the whole chain would store the negative
        // that the steps inside it just refused to store.
        const uint64_t misses_before =
            detail::localization_miss_count().load(std::memory_order_relaxed);

        const bool looks_like_desc_key = key.find("_DESC") != std::string::npos
            || key.find("_desc") != std::string::npos;

        auto store_and_return = [&](const std::string& value) -> std::string {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::game_key_cache()[key] = value;
            return value;
        };

        if (!looks_like_desc_key)
        {
            if (const std::string by_name = try_localize_with_suffix(key, "Name");
                is_plausible_localized_result(key, by_name))
                return store_and_return(by_name);
        }

        if (const std::string direct = try_localize_key(key);
            is_plausible_localized_result(key, direct))
            return store_and_return(direct);

        if (looks_like_desc_key || key.find('_') != std::string::npos)
        {
            if (const std::string parsed = try_parse_localization(key);
                is_plausible_localized_result(key, parsed))
                return store_and_return(parsed);
        }

        if (!looks_like_desc_key)
        {
            if (const std::string by_description = try_localize_with_suffix(key, "Description");
                is_plausible_localized_result(key, by_description))
                return store_and_return(by_description);
        }

        const uint64_t misses_after =
            detail::localization_miss_count().load(std::memory_order_relaxed);
        if (misses_after != misses_before || !detail::localization_miss_is_conclusive(manager))
        {
            // A step could not run, or the table has not proven itself yet: not a
            // negative, so cache a TTL-limited miss and retry.
            return detail::cache_provisional_miss(
                detail::game_key_cache(), detail::game_key_miss_stamp(), key);
        }
        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::game_key_cache()[key] = {};
        }
        return {};
    }

    // The EXACT game key, and nothing else.
    //
    // try_localize_game_key is a fallback CHAIN: "<key>/Name", then "<key>",
    // then a parse, then "<key>/Description". That chain is right for a key
    // whose FORM is unknown -- it costs one wasted IL2CPP call per key, and it
    // is the wrong tool when the caller already knows the form.
    //
    // The item db knows both forms exactly:
    //
    //     "<id> Name"        the full display name
    //     "<id> ShortName"   the short display name
    //
    // with a SPACE, not a slash (ItemTemplate.get_NameLocalizationKey() and
    // the production panel's own string.Concat(templateId, " ShortName")).
    // So for the db's keys the chain's first step tries "<id> Name/Name",
    // which is not a key any build has -- a GUARANTEED miss, and one that
    // costs a managed call and a managed string allocation each.
    //
    // The db resolves ~6000 templates per raid, so that probe was ~6000 wasted
    // calls. Removing it is what makes the SECOND name (the short name) cost
    // nothing: two exact lookups per template cost what one chained lookup
    // cost before, so the search gained a whole name for free.
    //
    // THE CACHE IS game_key_cache, the same table try_localize_game_key uses
    // and the same key string, so the two share entries and the ESP and the db
    // do not each hold their own copy of a name.
    //
    // THE CAVEAT THAT COMES WITH A SHARED TABLE: the chain caches under the
    // key it was GIVEN, and for a bare id its second step is the real key
    // "<id>/Name" -- so game_key_cache["<id>"] can hold a different key's
    // value. This resolver must therefore only ever be asked for a key that
    // already carries its suffix ("<id> Name", "<id> ShortName"), which is
    // exactly what the callers below do.
    //
    // A MISS IS CACHED; A "COULD NOT ATTEMPT" IS NOT. The manager is pinned once
    // for the session (see try_get_localization_manager) but its _locales table
    // is briefly absent during a raid transition, so a lookup that could not run
    // must stay retryable. The
    // miss counter is how "could not attempt" is told apart from "the key is
    // not in the locale table": provisional_miss() increments it, and only a
    // provisional miss leaves the cache untouched.
    inline std::string try_localize_exact_game_key(const std::string& key) {
        if (key.empty()) return {};

        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            const detail::localization_memo_hit hit = detail::localization_memo_find(
                detail::game_key_cache(), detail::game_key_miss_stamp(), key);
            if (!hit.retry)
                return hit.value;
        }

        const uint64_t misses_before = detail::localization_miss_count().load(std::memory_order_relaxed);
        // try_localize_key applies is_plausible_localized_result itself, so the
        // value it returns is already the filtered one.
        const std::string direct = try_localize_key(key);
        const uint64_t misses_after = detail::localization_miss_count().load(std::memory_order_relaxed);
        // The counter moved AND nothing came back: the lookup could not run.
        // The counter moving on its own is not enough -- it is global, so a
        // CONCURRENT thread's provisional miss would otherwise discard a name
        // this call did resolve.
        if (direct.empty() && misses_after != misses_before)
            return detail::cache_provisional_miss(
                detail::game_key_cache(), detail::game_key_miss_stamp(), key);
        // An empty answer is only the key's absence if the table could answer.
        // The counter not moving means THIS call ran to completion, but it does
        // not mean the table was loaded: a table still being filled answers ""
        // for keys it will hold a moment later. Storing that would make the
        // miss stick for the process (game_key_cache is content-keyed and held),
        // and the caller would fall back to a design name for the whole session.
        if (direct.empty() && !detail::localization_miss_is_conclusive(try_get_localization_manager()))
            return detail::cache_provisional_miss(
                detail::game_key_cache(), detail::game_key_miss_stamp(), key);

        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::game_key_cache()[key] = direct;
        }
        return direct;
    }

    // The raid's location id, read off the GameWorld.
    //
    // ONE copy, consolidated 2026-10-14. It was written in five: EspModule,
    // RaidDashboardModule, TeleportModule, LockedDoorsModule (same file) and
    // AiLimitModule. The .map showed exactly ONE of them surviving as a symbol
    // -- the other four were inlined by LTCG, so the duplication cost ZERO
    // BYTES, which is the point AGENTS.md makes about dup_scan findings being
    // maintainability debt by default. Nothing here got smaller; six copies of
    // a probe became one.
    //
    // It is the UNION of what the copies did, and the union is deliberately the
    // careful one:
    //   - both classes are tried (the passed-in one and the instance's own),
    //     because two copies did that and one-class is a strict subset;
    //   - a field whose offset is <= 0 is SKIPPED, as three copies did. Reading
    //     at offset 0 would land on the object header and reinterpret it as a
    //     pointer -- the copies that used Il2CppObjectInstance::get_field did
    //     not have this guard, and this helper does, which is why it is not
    //     written in terms of get_field;
    //   - the value pointer is null-checked before it is dereferenced.
    //
    // The three spellings are tried in order because the first is a
    // compiler-generated backing field that has been named differently across
    // builds.
    //
    // EspModule keeps a thin wrapper of its own because it alone also falls back
    // to the get_LocationId METHOD when no field resolves -- see there.
    // The game's location id, as a string.
    //
    // TWO ways to get it, and the second one used to live only in
    // EspModule::read_location_id, which meant every other caller -- and the
    // big map -- got an EMPTY string on a build where the id is exposed only
    // through a property:
    //
    //   1. A FIELD: <LocationId>k__BackingField, LocationId, _locationId.
    //   2. The get_LocationId PROPERTY, when no field resolves. A build that
    //      exposes the id only as a property has no field to read, and the
    //      callers that only had the field scan silently saw "no location",
    //      which is a blank map rather than an error.
    //
    // The method fallback is here rather than in EspModule so that every
    // caller gets it: EspModule, the big map, RaidDashboard, Teleport and
    // AiLimit all name a location through this one function, and one of them
    // having a better reader than the others is how the big map ended up
    // unable to open on a build where the radar worked.
    //
    // The method is only reached when no field resolved, so the common path
    // costs exactly what it did before. il2utils::resolve_method memoises on
    // (class, arity, name), so the retry is a map lookup, not a scan.
    inline std::string read_location_id(const Il2CppClass* game_world_class,
        Il2CppObjectInstance& game_world_instance) {
        Il2CppObject* instance = game_world_instance.get_instance();
        if (!instance || !instance->klass) return {};

        // Per-world memo. This helper runs on the 50 Hz game thread from five modules
        // (ESP, map, dashboard, teleport, AI-limit), each of which compares the result to
        // detect a world/location change, so the id is otherwise re-read every tick: six
        // field resolutions plus a managed UTF-16 string copy, hundreds of times a second.
        // The location id is fixed for a GameWorld's lifetime, so cache it against the
        // world stamp -- the instance pointer (stable per world) plus
        // game_state::world_epoch, which also invalidates on a freed world whose address is
        // later reused. Only a NON-EMPTY id is cached: an empty read during the first frames
        // of a load keeps retrying, exactly as before. A function-local static in an inline
        // function is one per process, so all five modules share the one memo.
        static Il2CppObject* memo_instance = nullptr;
        static unsigned long long memo_epoch = 0;
        static std::string memo_id;
        const unsigned long long epoch = game_state::world_epoch.load(std::memory_order_relaxed);
        if (memo_instance == instance && memo_epoch == epoch && !memo_id.empty())
            return memo_id;

        auto memoize = [&](const std::string& id) {
            memo_instance = instance;
            memo_epoch = epoch;
            memo_id = id;
            return id;
        };

        const Il2CppClass* classes[] = { game_world_class, instance->klass };
        for (const Il2CppClass* clazz : classes) {
            if (!clazz) continue;
            for (const char* name : { "<LocationId>k__BackingField", "LocationId", "_locationId" }) {
                const FieldInfo* field = il2utils::resolve_field(clazz, name);
                // offset <= 0 is not paranoia: a resolved field at 0 would put
                // the read on the object header.
                if (!field || field->offset <= 0) continue;
                auto* value = *reinterpret_cast<Il2CppString**>(
                    reinterpret_cast<uintptr_t>(instance) + field->offset);
                if (!value) continue;
                const std::string id = il2utils::conv_string(value);
                if (!id.empty()) return memoize(id);
            }
        }

        // No field resolved. Try the property, on the same two classes.
        for (const Il2CppClass* clazz : classes) {
            if (!clazz) continue;
            const MethodInfo* location_method = il2utils::resolve_method(clazz, "get_LocationId", 0);
            if (!location_method || !location_method->methodPointer) continue;
            const auto get_location =
                il2utils::bind_method<Il2CppString* (*)(Il2CppObject*)>(location_method);
            Il2CppString* value = get_location(instance);
            if (!value) continue;
            const std::string id = il2utils::conv_string(value);
            if (!id.empty()) return memoize(id);
        }

        return {};
    }

    inline std::string normalize_location_id_for_display(const std::string& location_id) {
        if (location_id == "factory4_day" || location_id == "factory4_night")
            return "factory4";
        if (location_id == "Sandbox_high" || location_id == "Sandbox_start")
            return "Sandbox";
        return location_id;
    }

    inline Il2CppObject* try_get_raid_location_settings() {
        using location_get_fn_t = Il2CppObject* (*)(Il2CppObject*);

        static bool resolved = false;
        static const Il2CppImage* assembly = nullptr;
        static location_get_fn_t get_location_from_owner = nullptr;
        static location_get_fn_t get_location_from_local_game = nullptr;

        if (!resolved)
        {
            resolved = true;
            assembly = il2utils::resolve_image("Assembly-CSharp.dll");
            if (!assembly) return nullptr;

            if (const Il2CppClass* owner_class = il2utils::resolve_class(assembly, "EFT", "GamePlayerOwner"))
            {
                if (const MethodInfo* method = il2utils::resolve_method(owner_class, "get_Location", 0);
                    method && method->methodPointer)
                    get_location_from_owner = reinterpret_cast<location_get_fn_t>(method->methodPointer);
            }

            if (const Il2CppClass* local_game_class = il2utils::resolve_class(assembly, "EFT", "LocalGame"))
            {
                if (const MethodInfo* method = il2utils::resolve_method(local_game_class, "get_Location", 0);
                    method && method->methodPointer)
                    get_location_from_local_game = reinterpret_cast<location_get_fn_t>(method->methodPointer);
            }
        }

        const auto try_source = [&](location_get_fn_t getter, const char* class_name) -> Il2CppObject* {
            if (!assembly || !getter) return nullptr;

            Il2CppObject* type = il2utils::get_system_type(assembly, "EFT", class_name);
            if (!type) return nullptr;

            Il2CppObject* source = unity::find_object_of_type(type);
            if (!is_il2cpp_object_likely_valid(source)) return nullptr;

            Il2CppObject* location = getter(source);
            return is_il2cpp_object_likely_valid(location) ? location : nullptr;
        };

        if (Il2CppObject* location = try_source(get_location_from_owner, "GamePlayerOwner"))
            return location;

        return try_source(get_location_from_local_game, "LocalGame");
    }

    inline std::string try_read_location_localized_name(Il2CppObject* location) {
        if (!is_il2cpp_object_likely_valid(location)) return {};

        using location_localized_name_fn_t = Il2CppString* (*)(Il2CppObject*);

        static location_localized_name_fn_t get_localized_name = nullptr;
        static bool resolved = false;
        if (!resolved)
        {
            resolved = true;
            const Il2CppClass* location_class = location->klass;
            if (!location_class)
            {
                if (const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll"))
                {
                    if (const Il2CppClass* location_settings_class = il2utils::resolve_class(assembly, "", "LocationSettings"))
                        location_class = il2utils::resolve_class_nested(location_settings_class, "Location");
                }
            }

            if (location_class)
            {
                if (const MethodInfo* method = il2utils::resolve_method(location_class, "get_LocalizedName", 0);
                    method && method->methodPointer)
                    get_localized_name = reinterpret_cast<location_localized_name_fn_t>(method->methodPointer);
            }
        }

        if (!get_localized_name) return {};
        return try_read_il2cpp_string(get_localized_name(location));
    }

    inline std::string try_get_location_display_name(const std::string& location_id) {
        if (location_id.empty()) return {};

        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            const auto& cache = detail::location_display_cache();
            if (const auto cached = cache.find(location_id); cached != cache.end())
                return cached->second;
        }

        const std::string normalized = normalize_location_id_for_display(location_id);
        std::string display_name;

        if (Il2CppObject* location = try_get_raid_location_settings())
        {
            if (const std::string runtime_name = try_read_location_localized_name(location);
                is_plausible_localized_result(location_id, runtime_name))
                display_name = runtime_name;

            if (display_name.empty())
            {
                const std::string name_key = try_read_string_field(location, "Name");
                if (!name_key.empty())
                {
                    if (const std::string localized = try_localize_game_key(name_key); !localized.empty())
                        display_name = localized;
                }
            }
        }

        const auto try_candidates = [&](const std::vector<std::string>& ids) {
            for (const std::string& id : ids)
            {
                if (id.empty()) continue;

                if (const std::string by_name = try_localize_with_suffix(id, "Name");
                    is_plausible_localized_result(id, by_name))
                {
                    display_name = by_name;
                    return true;
                }

                if (const std::string localized = try_localize_game_key(id); !localized.empty())
                {
                    display_name = localized;
                    return true;
                }
            }
            return false;
        };

        if (display_name.empty() && !try_candidates({normalized, location_id}))
            display_name = normalized.empty() ? location_id : normalized;

        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::location_display_cache()[location_id] = display_name;
        }
        return display_name;
    }

    inline std::string try_get_exfil_display_name(Il2CppObject* exfil_point) {
        if (!is_il2cpp_object_likely_valid(exfil_point)) return {};

        const uintptr_t point_key = reinterpret_cast<uintptr_t>(exfil_point);
        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            const auto& cache = detail::exfil_display_cache();
            if (const auto cached = cache.find(point_key); cached != cache.end())
                return cached->second;
        }

        Il2CppObject* settings = try_get_field_object(exfil_point, "Settings");
        const std::string code_name = settings ? try_read_string_field(settings, "Name") : std::string{};
        if (code_name.empty()) return {};

        std::string display_name = code_name;
        if (const std::string localized = try_localize_game_key(code_name); !localized.empty())
            display_name = localized;

        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::exfil_display_cache()[point_key] = display_name;
        }
        return display_name;
    }
    inline exfil_label_parts try_get_exfil_label_parts(Il2CppObject* exfil_point,
        const exfil_raid_clock& raid_clock) {
        exfil_label_parts out;
        if (!is_il2cpp_object_likely_valid(exfil_point)) return out;

        out.name = try_get_exfil_display_name(exfil_point);

        // Settings is read ONCE here, because both time gates anchor to its StartTime and
        // a second walk of the point per frame is exactly what this function exists to
        // avoid. `start_known` is field resolution, not a value test: StartTime 0 is a
        // legitimate route start, while a missing field is not a schedule at all.
        int start_s = 0;
        bool start_known = false;
        if (Il2CppObject* settings = try_get_field_object(exfil_point, "Settings"))
        {
            if (const FieldInfo* sf = il2utils::resolve_field(settings->klass, "StartTime"))
            {
                start_s = *reinterpret_cast<const int*>(reinterpret_cast<uintptr_t>(settings) + sf->offset);
                start_known = start_s >= 0;
            }
        }
        if (start_known) out.opens_at_s = start_s;

        // SECRET: decided by the CLASS, not by which array the point came from. The caller
        // knows the array (it iterates both), but the class is the property of the object and
        // survives being handed to a different caller.
        if (exfil_point->klass && exfil_point->klass->name
            && strstr(exfil_point->klass->name, "SecretExfiltrationPoint"))
        {
            out.secret = true;
            // The requirement ITSELF is picked up in the Requirements walk below.
            // It used to be read here via try_get_field_object(exfil_point,
            // "SecretTransferItemRequirement") -- but that is a computed PROPERTY
            // (Requirements.OfType<SecretExitTransferItemRequirement>()
            // .FirstOrDefault(), ISIL SecretExfiltrationPoint.txt), so the field
            // read never resolved and secret exits listed no requirement at all.
        }

        // ONE walk of Requirements, answering every question the label has about them:
        // item + amount, scav partner, the two time gates, and manual activation.
        //
        // The requirement's own `Requirement` field (ExfiltrationRequirement +0x10, an
        // ERequirementState) is the authoritative kind; the class name is consulted for
        // the behaviour that lives in the subclass (train state, timer) and as a fallback
        // where the kind was never written.
        float train_arrive_at_s = -1.f;
        float train_depart_at_s = -1.f;

        Il2CppObjectInstance inst(exfil_point);
        if (Il2CppArray* reqs = inst.get_field<Il2CppArray*>("Requirements"))
        {
            const auto req_elems = il2cpp_array_range<Il2CppObject*>(reqs);
            for (il2cpp_array_size_t k = 0; k < req_elems.size(); ++k)
            {
                Il2CppObject* req = req_elems[k];
                if (!req || !req->klass || !req->klass->name) continue;
                const char* cn = req->klass->name;
                Il2CppObjectInstance ri(req);
                const int kind = ri.get_field<int>("Requirement");

                if (!out.requirement_kinds.empty()) out.requirement_kinds += ", ";
                out.requirement_kinds += std::format("{}#{}", cn, kind);

                // ScavCooperationRequirement is the game's own marker for "this exit needs a
                // scav partner" (Assembly-CSharp/EFT/Interactive/ScavCooperationRequirement.txt).
                // Matching on the class name rather than guessing from eligibility, because
                // "not eligible for a PMC" has several causes and only one of them is this.
                if (strstr(cn, "ScavCooperationRequirement"))
                {
                    out.scav_coop = true;
                    continue;
                }

                // Time gate: see exfil_label_parts. StartTime was read once, above, from
                // the same Settings object try_get_exfil_display_name already walks.
                if (strstr(cn, "TimerRequirement"))
                {
                    out.timer_gated = true;
                    continue;
                }

                // The Armored train. TrainRequirement keeps its Locomotive in a private
                // field at +0x38; the schedule it drives is documented on the struct.
                if (strstr(cn, "TrainRequirement"))
                {
                    out.train_gated = true;
                    Il2CppObject* loco = try_get_field_object(req, "Locomotive");
                    if (loco && is_il2cpp_object_likely_valid(loco))
                    {
                        if (Il2CppObject* state_obj = try_get_field_object(loco, "TravelState");
                            state_obj && is_il2cpp_object_likely_valid(state_obj))
                        {
                            out.train_state = *reinterpret_cast<const int*>(
                                reinterpret_cast<uintptr_t>(state_obj) + 0x10);
                        }

                        // `_travelStateTiming` (+0x128) holds the route-clock second at
                        // which each state begins. Element 2 is Arrived (GetArrivedTiming),
                        // element 3 is Departing -- the moment TrainRequirement.Met turns
                        // true. A shorter array leaves the corresponding ETA unknown.
                        if (Il2CppArray* timing =
                                Il2CppObjectInstance(loco).get_field<Il2CppArray*>("_travelStateTiming"))
                        {
                            const auto times = il2cpp_array_range<float>(timing);
                            if (times.size() > 2) train_arrive_at_s = times[2];
                            if (times.size() > 3) train_depart_at_s = times[3];
                        }
                    }
                    continue;
                }

                if (strstr(cn, "AwaitsManualActivationRequirement"))
                {
                    out.manual_activation = true;
                    continue;
                }

                // SecretExitTransferItemRequirement (ERequirementState 13,
                // SecretTransferItem): the item a SECRET exit needs. Its Id is a
                // raw item template id, not a locale key, so it goes through the
                // template-id name resolver with the id verbatim as fallback. The
                // branch sits ahead of the regular transfer test because the
                // class name also contains "TransferItemRequirement".
                if (strstr(cn, "SecretExitTransferItemRequirement"))
                {
                    out.item_transfer = true;
                    const int count = ri.get_field<int>("Count");
                    if (count > 0) out.item_count = count;
                    if (out.item.empty())
                    {
                        const std::string id =
                            il2utils::conv_string(ri.get_field<Il2CppString*>("Id"));
                        if (!id.empty())
                        {
                            const std::string named =
                                try_get_item_short_name_for_template_id(id);
                            out.item = named.empty() ? id : named;
                        }
                    }
                    continue;
                }

                // A regular point's item. TransferItemRequirement and friends carry an
                // `Id` that IS a locale key, so unlike the secret case this one does need
                // localizing. The kind is checked first because
                // SecretExitTransferItemRequirement's class name also contains
                // "TransferItemRequirement" while its state is SecretTransferItem (13).
                const bool transfer = kind == 2
                    || (kind == 0 && strstr(cn, "TransferItemRequirement") != nullptr);
                if (transfer)
                {
                    out.item_transfer = true;
                    const int count = ri.get_field<int>("Count");
                    if (count > 0) out.item_count = count;
                    if (out.item.empty())
                    {
                        const std::string id =
                            il2utils::conv_string(ri.get_field<Il2CppString*>("Id"));
                        if (!id.empty())
                        {
                            const std::string localized = try_localize_game_key(id + " Name");
                            out.item = localized.empty() ? id : localized;
                        }
                    }
                }
            }
        }

        // `Settings` is an ExitTriggerSettings (+0x98 on the point) with StartTime as an int
        // at +0x38 (dump.cs TypeDefIndex 13737; TimerRequirement.Met loads exactly that
        // offset). TimerRequirement.Met is `past > StartTime`, strictly, so a remaining of 0
        // means the gate has passed. `-1` is "gate known, clock unknown": the label says so
        // rather than inventing a time.
        if (out.timer_gated && start_known && start_s > 0 && raid_clock.valid())
        {
            const float remaining_s = static_cast<float>(start_s) - raid_clock.past_s;
            if (remaining_s > 0.f)
            {
                out.open_in_s = static_cast<int>(std::ceil(remaining_s));
                out.opens_after_raid = raid_clock.left_s >= 0.f && remaining_s > raid_clock.left_s;
            }
            else
                out.open_in_s = 0;
        }

        // The train ETA. Route time 0 is raid time StartTime, so the seconds until route
        // time `t` is `(StartTime - past) + t`. While the train is on its way (state 0/1)
        // the useful moment is Arrived (2); while it stands at the platform (state 2) it is
        // Departing (3), which is when TrainRequirement.Met turns true and the exit opens.
        // States 3+ are already past both, so no countdown is computed for them.
        if (out.train_gated && out.train_state >= 0 && out.train_state <= 2
            && start_known && start_s >= 0 && raid_clock.valid())
        {
            out.train_departs = out.train_state == 2;
            const float target_s = out.train_departs ? train_depart_at_s : train_arrive_at_s;
            if (target_s >= 0.f)
            {
                const float remaining_s =
                    (static_cast<float>(start_s) - raid_clock.past_s) + target_s;
                if (remaining_s > 0.f)
                {
                    out.train_in_s = static_cast<int>(std::ceil(remaining_s));
                    out.train_after_raid = raid_clock.left_s >= 0.f && remaining_s > raid_clock.left_s;
                }
                else
                    out.train_in_s = 0;
            }
        }
        return out;
    }

    inline std::string try_get_transit_display_name(Il2CppObject* transit_point) {
        if (!is_il2cpp_object_likely_valid(transit_point)) return {};

        const uintptr_t point_key = reinterpret_cast<uintptr_t>(transit_point);
        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            const auto& cache = detail::transit_display_cache();
            if (const auto cached = cache.find(point_key); cached != cache.end())
                return cached->second;
        }

        Il2CppObject* parameters = try_get_field_object(transit_point, "parameters");
        if (!parameters) return {};

        const std::string description_key = try_read_string_field(parameters, "description");
        const std::string location_id = try_read_string_field(parameters, "location");
        const std::string name_key = try_read_string_field(parameters, "name");

        std::string display_name;
        for (const std::string& candidate : {description_key, location_id})
        {
            if (candidate.empty()) continue;

            if (const std::string localized = try_localize_game_key(candidate);
                is_plausible_localized_result(candidate, localized))
            {
                display_name = localized;
                break;
            }
        }

        if (display_name.empty())
        {
            if (!description_key.empty())
                display_name = description_key;
            else if (!location_id.empty())
                display_name = location_id;
            else
                display_name = name_key;
        }

        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::transit_display_cache()[point_key] = display_name;
        }
        return display_name;
    }

    inline std::string try_read_localized_item_fn(Il2CppObject* item_obj, detail::localized_item_fn_t localized_fn) {
        if (!item_obj || !localized_fn) return {};

        Il2CppString* name_str = localized_fn(item_obj);
        if (!name_str) return {};

        const std::string name = to_display_utf8(il2utils::conv_wstring(name_str));
        if (name.empty() || name == "Item") return {};
        return name;
    }

    inline std::string try_get_item_localized_full_name(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_strict(item_obj)) return {};

        const std::string template_id = try_get_item_template_id(item_obj);
        if (!template_id.empty())
        {
            if (const std::string name = try_get_item_name_for_template_id(template_id); !name.empty())
                return name;
        }
        return try_get_item_display_name(item_obj);
    }

    inline std::string try_resolve_caliber_display_name(const std::string& caliber_key) {
        if (caliber_key.empty()) return {};

        using get_caliber_name_fn_t = Il2CppString* (*)(Il2CppString*);
        static get_caliber_name_fn_t fn = nullptr;
        static bool resolved = false;
        if (!resolved)
        {
            resolved = true;
            const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
            if (assembly)
            {
                const Il2CppClass* cls = il2utils::resolve_class(assembly, "EFT.Builds", "MagBuildsStorage");
                if (cls)
                    fn = il2utils::get_method<get_caliber_name_fn_t>(cls, "GetCaliberName", 1);
            }
        }

        if (fn)
        {
            Il2CppString* result = fn(il2cpp::il2cpp_string_new(caliber_key.c_str()));
            if (result)
            {
                const std::string localized = to_display_utf8(il2utils::conv_wstring(result));
                if (!localized.empty())
                    return localized;
            }
        }

        if (const std::string localized = try_localize_game_key(caliber_key); !localized.empty())
            return localized;

        return caliber_key;
    }

    inline bool is_generic_bullet_ammo_type(const std::string& ammo_type_key) {
        if (ammo_type_key.empty()) return false;

        std::string lower = ammo_type_key;
        std::transform(lower.begin(), lower.end(), lower.begin(),
            [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return lower == "bullet";
    }

    inline std::string try_get_ammo_type_suffix(Il2CppObject* template_obj) {
        if (!template_obj) return {};

        const std::string ammo_type_key = try_read_string_field(template_obj, "ammoType");
        if (ammo_type_key.empty() || is_generic_bullet_ammo_type(ammo_type_key)) return {};

        if (const std::string localized = try_localize_game_key(ammo_type_key); !localized.empty())
            return localized;

        return ammo_type_key;
    }

    inline std::string try_get_ammo_display_name(Il2CppObject* ammo_or_template) {
        if (!is_il2cpp_object_strict(ammo_or_template)) return {};

        Il2CppObject* template_obj = nullptr;
        Il2CppObject* item_obj = ammo_or_template;
        if (ammo_or_template->klass && ammo_or_template->klass->name
            && strstr(ammo_or_template->klass->name, "Template") != nullptr)
        {
            template_obj = ammo_or_template;
            item_obj = nullptr;
        }
        else
        {
            template_obj = try_get_item_template(ammo_or_template);
        }

        std::string caliber_key;
        if (template_obj)
            caliber_key = try_read_string_field(template_obj, "Caliber");

        if (caliber_key.empty() && item_obj && item_obj->klass && item_obj->klass->name
            && strcmp(item_obj->klass->name, "Ammo") == 0)
        {
            Il2CppObjectInstance ammo_inst(item_obj);
            if (const auto get_caliber = ammo_inst.get_method<Il2CppString* (*)(Il2CppObject*)>("get_Caliber", 0))
            {
                if (Il2CppString* cal_str = get_caliber(item_obj))
                    caliber_key = to_display_utf8(il2utils::conv_wstring(cal_str));
            }
        }

        const std::string caliber_display = try_resolve_caliber_display_name(caliber_key);

        std::string short_display;
        const std::string short_template_id = try_get_item_template_id(item_obj ? item_obj : template_obj);
        if (!short_template_id.empty())
            short_display = try_get_item_name_for_template_id(short_template_id);

        const std::string type_suffix = try_get_ammo_type_suffix(template_obj);
        if (!type_suffix.empty() && short_display.find(type_suffix) == std::string::npos)
        {
            if (!short_display.empty())
                short_display += ' ';
            short_display += type_suffix;
        }

        if (!caliber_display.empty() && !short_display.empty())
            return caliber_display + " " + short_display;
        if (!caliber_display.empty())
            return caliber_display;
        if (!short_display.empty())
            return short_display;

        if (item_obj)
            return try_get_item_localized_full_name(item_obj);

        return {};
    }

    inline std::string try_get_item_localized_display_name(Il2CppObject* item_obj) {
        if (!is_il2cpp_object_strict(item_obj)) return {};

        const std::string template_id = try_get_item_template_id(item_obj);
        if (!template_id.empty())
        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            const auto& cache = detail::template_display_cache();
            const auto cached = cache.find(template_id);
            if (cached != cache.end())
                return cached->second;
        }

        // Use the key-based path: LocalizedShortName(Item)/LocalizedName(Item) each
        // have a MongoID overload, and il2cpp_class_get_method_from_name matches by
        // name+arg_count only — a coin flip which one binds. If MongoID wins, passing
        // an Item* corrupts the 24-byte value type and every name reads raw (build
        // 1.2.5.0.48146). try_get_item_name_for_template_id uses try_localize_game_key
        // which is ABI-safe.
        const std::string localized = template_id.empty()
            ? std::string{}
            : try_get_item_name_for_template_id(template_id);

        // A NAME IS CACHED, A STAND-IN IS NOT. template_display_cache is keyed by
        // template id and held for the process (see clear_object_display_caches),
        // so anything stored here is that item's label until the game restarts.
        // try_get_item_display_name reads the template's own field, which holds
        // the DESIGN name -- "g_..." -- whenever the locale entry is blank, so it
        // is returned for this call and never stored.
        if (localized.empty() || localized == "Item")
            return try_get_item_display_name(item_obj);

        if (!template_id.empty())
        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::template_display_cache()[template_id] = localized;
        }

        return localized;
    }

// ---------------------------------------------------------------------------------
// Container-label probe. PLACEMENT IS LOAD-BEARING, TWICE OVER.
//
// (1) ORDER. This must come AFTER try_get_item_localized_display_name (
//     declared ~line 5900) and after has_valid_localization (~line 6500), or the header
//     does not compile: C3861 'identifier not found'. The first attempt parked this inside
//     namespace detail, right after container_display_cache(), where neither exists yet.
//     A header is order-dependent and the compiler is the only thing that reports it.
//
// (2) LOCK. The body needs localization_cache_mutex(), but only TRANSITIVELY -- via
//     try_localize_game_key -> try_localize_key. That mutex is a plain std::mutex, not
//     recursive, so the CALL SITE in try_get_lootable_container_display_name must sit
//     OUTSIDE the cache's lock_guard block. It does, and there is a comment there.

    inline void probe_container_label_steps(Il2CppObject* container_obj) {
        static std::unordered_map<std::string, int> seen;
        static int s_reports = 0;
        static constexpr int kMaxReports = 24;

        const char* klass_name = (container_obj && container_obj->klass && container_obj->klass->name)
            ? container_obj->klass->name : "<null klass>";
        std::string kname = klass_name ? klass_name : "<null>";

        // Count sightings; only the first few distinct classes get reported.
        const int nth = ++seen[kname];
        if (nth > 1) return;
        if (s_reports >= kMaxReports) return;
        ++s_reports;

        // --- step 1: ItemOwner -> RootItem -> item db ---
        std::string step1;
        Il2CppObject* item_owner = try_get_container_item_owner(container_obj);
        Il2CppObject* root_item = item_owner ? try_get_controller_root_item(item_owner) : nullptr;
        if (root_item)
        {
            step1 = try_get_item_localized_display_name(root_item);
            if (step1 == "Item") step1.clear();
        }

        // --- step 2: get_Id(), raw, plus what each key form localizes to ---
        std::string raw_id;
        bool got_getter = false;
        {
            Il2CppObjectInstance inst(container_obj);
            const auto get_id = inst.get_method<Il2CppString* (*)(Il2CppObject*)>(
                "get_Id", 0, false, /*allow_any_argc=*/false);
            got_getter = (get_id != nullptr);
            if (get_id) raw_id = try_read_il2cpp_string(get_id(container_obj));
        }
        const std::string id_space = try_localize_game_key(raw_id + " Name");
        const std::string id_bare = raw_id.empty() ? std::string{} : try_localize_game_key(raw_id);
        // Ask the GAME whether the key exists, rather than inferring from what came back.
        const bool key_exists = !raw_id.empty() && has_valid_localization(raw_id + " Name");

        // --- step 3: get_TypeKey() ---
        std::string type_key;
        {
            Il2CppObjectInstance inst(container_obj);
            const auto get_tk = inst.get_method<Il2CppString* (*)(Il2CppObject*)>(
                "get_TypeKey", 0, false, /*allow_any_argc=*/false);
            if (get_tk) type_key = try_read_il2cpp_string(get_tk(container_obj));
        }

        // --- verdict: which stage is the one that is empty ---
        const char* where = step1.empty() ? "1:ItemOwner/RootItem" : "";
        if (step1.empty() && raw_id.empty())
            where = got_getter ? "2:get_Id returned EMPTY" : "2:get_Id DID NOT RESOLVE";
        else if (step1.empty() && id_space.empty() && id_bare.empty() && !key_exists)
            where = "2:locale has no key for this id";
        else if (step1.empty() && id_space.empty() && id_bare.empty() && key_exists)
            where = "2:key EXISTS but lookup+plausibility filter rejected it";
        if (step1.empty() && !where[0])
            where = "?";
    }

    inline std::string try_get_lootable_container_display_name(Il2CppObject* container_obj) {
        // PROBE FIRST, and deliberately OUTSIDE the cache lock below.
        //
        // The mutex the probe needs is taken TRANSITIVELY, which is why this placement is
        // load-bearing and not cosmetic:
        //
        //     probe_container_label_steps
        //       -> try_localize_game_key / has_valid_localization
        //         -> try_localize_key
        //           -> std::lock_guard(localization_cache_mutex())
        //
        // localization_cache_mutex() is a plain std::mutex, NOT recursive. Calling the probe
        // from inside the cache block below self-deadlocks the game thread on the first
        // container of the first raid. The first version of this patch did exactly that and
        // compiled clean, because the lock is three calls away and nowhere in the probe's own
        // text. This comment exists so the next person does not 'tidy' the call back inside.
        probe_container_label_steps(container_obj);

        const uintptr_t cache_key = reinterpret_cast<uintptr_t>(container_obj);
        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            const auto& cache = detail::container_display_cache();
            if (const auto cached = cache.find(cache_key); cached != cache.end())
                return cached->second;
        }

        std::string display_name;

        // ---- 1. THE CONTAINER'S OWN TEMPLATE ---------------------------------------------
        // dump.cs 1.2.0.0, EFT.Interactive.LootableContainer:
        //
        //     public string Template;    // 0x180
        //
        // This is the only always-present, actually-localizable identity on the object. It is
        // a [SerializeField], so the level prefab fills it in at load; it is never null the
        // way ItemOwner is, because ItemOwner is assigned by Init(ItemController) when the
        // loot spawner decides this container is real -- which for an unspawned one is never.
        //
        // ORDER MATTERS, and getting it wrong is what produced the permanent generic label.
        // Template must be tried BEFORE get_Id(), because get_Id() succeeds on EVERY
        // container and returns the SCENE OBJECT NAME --
        //
        //     container_City_SW_02_LexOs_blockpost_00024
        //
        // which is not a locale key, so every localization of it misses and the resolver
        // falls through to TypeKey, whose value is the literal string "container". Reading
        // Template only when get_Id() came back EMPTY therefore never ran: get_Id() is never
        // empty. That is the whole regression.
        {
            Il2CppObject* tmpl_obj = try_get_field_object(container_obj, "Template");
            if (tmpl_obj)
            {
                const std::string tmpl =
                    try_read_il2cpp_string(reinterpret_cast<Il2CppString*>(tmpl_obj));
                if (!tmpl.empty())
                {
                    if (const std::string localized =
                            try_localize_game_key(tmpl + " Name"); !localized.empty())
                    {
                        display_name = localized;
                    }
                    else if (const std::string localized =
                                 try_localize_game_key(tmpl); !localized.empty())
                    {
                        display_name = localized;
                    }
                }
            }
        }

        // ---- 2. the item behind the container ---------------------------------------------
        // ItemOwner is the ItemController Init() handed this container. Preferred over
        // Template, because the root item is what is actually inside the box this raid.
        if (display_name.empty())
        {
            if (Il2CppObject* item_owner = try_get_container_item_owner(container_obj))
            {
                if (Il2CppObject* root_item = try_get_controller_root_item(item_owner))
                {
                    display_name = try_get_item_localized_display_name(root_item);
                    if (display_name == "Item")
                        display_name.clear();
                }
            }
        }

        if (!display_name.empty())
        {
            std::lock_guard<std::mutex> lock(detail::localization_cache_mutex());
            detail::container_display_cache()[cache_key] = display_name;
            return display_name;
        }

        // ---- 3. get_Id(): the SCENE OBJECT NAME, as a last-resort label --------------------
        // dump.cs: `public string Id { get; set; }` / `get_Id()` RVA 0x6E8900 Slot: 69.
        //
        // It is a distinct object, not a key -- it does not localize. But it is far more
        // informative to a player than "Container", so it is used verbatim as the label
        // rather than discarded.
        //
        // NOTE call_or supplies `self` itself, so a 0-arg getter takes NO call_args. Passing
        // the instance as an argument deduces FP with an extra Il2CppObject* parameter and so
        // resolves a signature that does not exist.
        {
            Il2CppObjectInstance container_inst(container_obj);
            if (const auto get_id = container_inst.call_or<StrPtr>("get_Id", 0, StrPtr{}))
            {
                const std::string container_id = try_read_il2cpp_string(get_id);
                if (!container_id.empty())
                    return container_id;
            }
        }

        // ---- 4. TypeKey: the literal "container". DELIBERATELY NOT CACHED. ----------------
        // A class constant, identical for every container on the map, whose localized value
        // is the generic word. Last resort, nothing more.
        //
        // This used to be cached, which is what made the generic label PERMANENT for the
        // whole raid: the entry survived even after ItemOwner was populated and a real name
        // existed, because the cache is consulted first and is keyed by object address.
        {
            Il2CppObjectInstance container_inst(container_obj);
            if (const auto get_type_key =
                    container_inst.call_or<StrPtr>("get_TypeKey", 0, StrPtr{}))
            {
                const std::string type_key = try_read_il2cpp_string(get_type_key);
                if (!type_key.empty())
                {
                    if (const std::string localized =
                            try_localize_game_key(type_key); !localized.empty())
                    {
                        return localized;
                    }
                    return type_key;
                }
            }
        }

        // ---- 5. nothing at all -------------------------------------------------------------
        if (container_obj->klass && container_obj->klass->name && *container_obj->klass->name)
            return std::string("#") + container_obj->klass->name;
        return "Container";
    }

    // (Old radial-fit optic declarations removed — the lens pipeline in
    // optics_lens_pipeline.h plus the radial fallback in world_to_screen_optic
    // are the single projection path; see util/linalg.h for shared math.)
    struct weapon_ammo_state
    {
        bool active = false;
        int mag_count = 0;
        int mag_max = 0;
        int chamber_count = 0;
        float initial_speed = 0.f;
        // The weapon's ACTUAL muzzle velocity, in m/s: the round's own speed times
        // the weapon's velocity factor.
        // That is the game's own expression, verified end to end in the game's code
        // rather than inferred: EFT.Ballistics.BallisticsCalculator.CreateShot
        // computes the launch speed as `Ammo.get_InitialSpeed(ammo) * speedFactor`
        // and hands it to Shot.Create as both `initialSpeed` and `speed`; the
        // `speedFactor` it is given is threaded down from the FirearmController,
        // and `Weapon.get_SpeedFactor()` is `1 + VelocityDelta` -- VelocityDelta
        // being the sum of the velocity modifiers of the weapon's installed mods
        // (a suppressor reduces it).
        //
        // So: round speed x weapon factor. The weapon also exposes the product
        // directly as `get_TotalVelocity()` (`CurrentAmmoTemplate.InitialSpeed *
        // (1 + VelocityDelta)`), and that is the fallback -- but it uses the
        // weapon's CURRENT ammo template, not the round that will actually be
        // fired, and those differ when the chamber holds another round from the
        // magazine.
        //
        // 0 = not read; callers fall back to `initial_speed`.
        float muzzle_velocity = 0.f;
        // The round's own ballistic coefficient, for the trajectory solve.
        //
        // The coefficient is the only one of the round's ballistics that the
        // drag law uses: the game's acceleration cancels the mass and the
        // diameter against each other, so the trajectory depends on the BC and
        // the speed and nothing else.
        float bullet_bc = 0.f;  // Ammo.get_BallisticCoeficient()
        int penetration_power = 0;        // AmmoTemplate.PenetrationPower (1..~70 class scale)
        float obstacle_pen_chance = -1.f; // AmmoTemplate.PenetrationChanceObstacle (0..1); -1 = unknown
        // AmmoTemplate.RicochetChance. Only its SIGN matters: ISIL's
        // BallisticCollider.Deflects gates on `shot.RicochetChance <= 0 -> never
        // deflects`, and the magnitude cancels out of P(deflect) entirely (the roll
        // range is scaled by the same total it is compared against). -1 = unknown,
        // which is treated as "can deflect" so a missing getter never silently
        // disables ricochet reporting.
        float ricochet_chance = -1.f;
        // Display name of the round the fields above describe. Named for the chamber
        // because that is where it was read from for most of this file's life, which is
        // no longer true: see round_source below and the magazine fallback in
        // try_read_weapon_ammo.
        std::string chamber_name;

        // Which object `chamber_name` and the ballistics fields were read from.
        //
        // Recorded because the chamber is no longer the only source a round can come
        // from, and `ammo_template` is strictly weaker evidence than a loaded round: it
        // names the ammo the weapon WOULD take, not one it is holding. Anything
        // presenting these fields to a human wants this distinction -- the aimbot's
        // ammo diagnostic prints it so a mag-fed weapon can be told apart from a
        // failed read.
        // `ammo_template` rather than `template`, which is a keyword and cannot be an
        // enumerator -- the build says so in four languages and one of them is C++.
        enum class round_source { none, chamber, magazine, ammo_template };
        round_source source = round_source::none;

        // Can the weapon fire right now? A tri-state, and the third state is the
        // point: `false` would fold "both count getters resolved and said 0" together
        // with "neither getter resolved", and those mean opposite things to a caller.
        // The aimbot stops solving on `empty` and must NOT stop on a failed read --
        // that is the silent-guard failure the warns above exist for, one level up.
        enum class ammo_presence : unsigned char { unknown, empty, loaded };
        ammo_presence presence = ammo_presence::unknown;
    };

    // Log/diagnostic spelling of weapon_ammo_state::round_source. `no_round` rather
    // than `none` for the empty case, because "none" is a word that reads like a
    // weapon type and this line's whole job is to be unambiguous about why a read
    // produced what it did.
    inline const char* to_string(weapon_ammo_state::round_source source) {
        switch (source) {
        case weapon_ammo_state::round_source::chamber:  return "chamber";
        case weapon_ammo_state::round_source::magazine: return "magazine";
        case weapon_ammo_state::round_source::ammo_template: return "ammo_template";
        case weapon_ammo_state::round_source::none:     break;
        }
        return "no_round";
    }

    // Log/diagnostic spelling of weapon_ammo_state::ammo_presence. `unknown` is a
    // first-class outcome here, not an error: it is what a weapon in a class with no
    // count getters, or a failed resolve, honestly produces.
    inline const char* to_string(weapon_ammo_state::ammo_presence presence) {
        switch (presence) {
        case weapon_ammo_state::ammo_presence::empty:  return "empty";
        case weapon_ammo_state::ammo_presence::loaded: return "loaded";
        case weapon_ammo_state::ammo_presence::unknown: break;
        }
        return "unknown";
    }

    // -------------------------------------------------------------------------
    // PER-FRAME MEMO FOR THE AMMO READ.
    //
    // 2026-11-04 capture: `aimbot::ammo_cache` measured 15.20 s over 83,673 calls
    // (181.7 us mean, 102 us median, 331 us p90) -- 3.8% of all addon self time and
    // 79% of AimbotModule's entire cost. What it produces is five constants of the
    // round plus one string: they change when the ROUND changes, not when a frame
    // passes.
    //
    // The five getters are a resolve and a call each. The NAME is the expensive half:
    // `try_get_ammo_display_name` resolves the item template, asks it for
    // `get_StringId`, converts that UTF-16 to a std::string and looks the display
    // name up under the key built from it -- several conversions and database
    // lookups, per frame, for a string whose only consumers are the ammo HUD and the
    // DEBUG diagnostic in AimbotModule.cpp (which does not run while DEBUG is off,
    // as it is by default).
    //
    // So the traits and the name are memoised on the object they were read from. The
    // COUNTS are not memoised: the ammo HUD shows them live, and they are int
    // getters. The weapon's velocity pair is not memoised either -- `SpeedFactor`
    // moves when an attachment is mounted and `TotalVelocity` follows the loaded
    // round, so a cache keyed on the weapon alone would go stale mid-raid.
    //
    // Identity has the bone cache's shape -- address, klass, and a per-instance
    // string pointer -- because an ammo item that despawns can hand its address to
    // another ammo item, and every ammo item shares one klass. `<Id>k__BackingField`
    // is the item instance id and is read RAW: converting it to std::string just to
    // compare it would reintroduce the allocation this exists to remove.
    //
    // Game thread only, like the readers it wraps.
    struct ammo_traits
    {
        int penetration_power = 0;
        float obstacle_pen_chance = -1.f;
        float ricochet_chance = -1.f;
        float initial_speed = 0.f;
        float bullet_bc = 0.f;
    };

    struct ammo_object_memo
    {
        Il2CppObject* obj = nullptr;
        Il2CppClass* klass = nullptr;
        Il2CppString* item_id = nullptr;
        ammo_traits traits;
        std::string name;        // empty = not cached; see ammo_name_for
        bool traits_known = false;
        bool valid = false;
    };

    inline constexpr int kAmmoMemoSlots = 8;

    inline ammo_object_memo* ammo_memo_table() {
        static ammo_object_memo table[kAmmoMemoSlots];
        return table;
    }

    inline unsigned& ammo_memo_cursor() {
        static unsigned cursor = 0;
        return cursor;
    }

    // The instance id without decoding it. `try_read_string_field` would convert the
    // UTF-16 to a std::string, which is exactly the cost being removed here.
    inline Il2CppString* try_get_item_id_raw(Il2CppObject* item_obj) {
        if (!item_obj || !item_obj->klass) return nullptr;
        const FieldInfo* field = cached_field(item_obj->klass, "<Id>k__BackingField");
        if (!field) return nullptr;
        return *reinterpret_cast<Il2CppString**>(
            reinterpret_cast<uintptr_t>(item_obj) + field->offset);
    }

    inline ammo_object_memo* find_ammo_memo(Il2CppObject* ammo_obj, Il2CppString* item_id) {
        ammo_object_memo* table = ammo_memo_table();
        for (int i = 0; i < kAmmoMemoSlots; ++i)
        {
            ammo_object_memo& e = table[i];
            if (e.valid && e.obj == ammo_obj && e.klass == ammo_obj->klass
                && e.item_id == item_id)
                return &e;
        }
        return nullptr;
    }

    inline ammo_object_memo& claim_ammo_memo(Il2CppObject* ammo_obj, Il2CppString* item_id) {
        ammo_object_memo& e = ammo_memo_table()[ammo_memo_cursor()++ % kAmmoMemoSlots];
        e.obj = ammo_obj;
        e.klass = ammo_obj->klass;
        e.item_id = item_id;
        e.traits = {};
        e.name.clear();
        e.traits_known = false;
        e.valid = true;
        return e;
    }

    // The five getters, paid once per object.
    //
    // The mass and the diameter are NOT read: the game's drag law cancels them against
    // each other, so they are not in the answer. They were being read on this path --
    // twice per ammo source, up to three sources per frame -- and nothing read them.
    //
    // The round's own ballistic coefficient getter is the game's; the spelling of the
    // coefficient is EFT's (one "i"), which is why it is not spelled correctly here
    // either.
    inline ammo_traits read_ammo_traits_uncached(Il2CppObject* ammo_obj) {
        TA_ZONE_N("eft_api::ammo:traits");
        Il2CppObjectInstance ammo_inst(ammo_obj);
        ammo_traits read{};
        if (const auto get_initial_speed =
                ammo_inst.get_method<float (*)(Il2CppObject*)>("get_InitialSpeed", 0))
        {
            // Guarded like the three float traits below: a NaN InitialSpeed
            // would otherwise flow into muzzle_velocity (and the ammo
            // diagnostic) as NaN. It cannot produce a vanished bullet on its
            // own -- the muzzle-velocity gate and the solver both fail closed --
            // but a finite-or-zero read is the contract every other trait keeps.
            const float v = get_initial_speed(ammo_obj);
            read.initial_speed = std::isfinite(v) ? v : 0.f;
        }
        // Penetration model inputs (verified: AmmoTemplate fields via getters).
        if (const auto get_pen_power =
                ammo_inst.get_method<int (*)(Il2CppObject*)>("get_PenetrationPower", 0))
            read.penetration_power = get_pen_power(ammo_obj);
        if (const auto get_pen_obst =
                ammo_inst.get_method<float (*)(Il2CppObject*)>("get_PenetrationChanceObstacle", 0))
        {
            const float ch = get_pen_obst(ammo_obj);
            read.obstacle_pen_chance = (std::isfinite(ch) && ch >= 0.f) ? ch : -1.f;
        }
        if (const auto get_ric = ammo_inst.get_method<float (*)(Il2CppObject*)>(
                "get_RicochetChance", 0))
        {
            const float rc = get_ric(ammo_obj);
            read.ricochet_chance = std::isfinite(rc) ? rc : -1.f;
        }
        if (const auto get_bc =
                ammo_inst.get_method<float (*)(Il2CppObject*)>("get_BallisticCoeficient", 0))
        {
            const float bc = get_bc(ammo_obj);
            read.bullet_bc = std::isfinite(bc) && bc > 0.f ? bc : 0.f;
        }
        return read;
    }

    // Reads the round's ballistics once per object. Returns false for an object that
    // is not a valid il2cpp object, matching the old lambda's early return -- the
    // caller skips the apply rather than writing defaults over a source it already
    // has.
    inline bool try_get_ammo_traits(Il2CppObject* ammo_obj, ammo_traits& out) {
        if (!is_il2cpp_object_strict(ammo_obj)) return false;

        Il2CppString* item_id = try_get_item_id_raw(ammo_obj);
        ammo_object_memo* entry = find_ammo_memo(ammo_obj, item_id);
        // An entry with traits_known false exists because the NAME was read first;
        // it is the same object, so fill it rather than claiming a second slot.
        if (entry && entry->traits_known)
        {
            out = entry->traits;
            return true;
        }

        const ammo_traits read = read_ammo_traits_uncached(ammo_obj);
        if (!entry)
            entry = &claim_ammo_memo(ammo_obj, item_id);
        entry->traits = read;
        entry->traits_known = true;
        out = read;
        return true;
    }

    // `only_if_missing` is what separates the sources: a real round is authoritative
    // for every field, whereas the template (the weakest source: an item that may not
    // even be loaded) may only fill what nobody else supplied.
    inline void apply_ammo_traits(const ammo_traits& t, weapon_ammo_state& out,
        const bool only_if_missing) {
        if (!only_if_missing || out.initial_speed <= 0.f) out.initial_speed = t.initial_speed;
        if (!only_if_missing || out.penetration_power <= 0) out.penetration_power = t.penetration_power;
        if (!only_if_missing || out.obstacle_pen_chance < 0.f) out.obstacle_pen_chance = t.obstacle_pen_chance;
        if (!only_if_missing || out.ricochet_chance < 0.f) out.ricochet_chance = t.ricochet_chance;
        if (!only_if_missing || out.bullet_bc <= 0.f) out.bullet_bc = t.bullet_bc;
    }

    // -------------------------------------------------------------------------
    // THE WEAPON'S VELOCITY FACTOR, MEMOISED FOR 250 ms.
    //
    // 2026-11-04 capture: `eft_api::ammo:velocity` measured 159.5 us per call and
    // 95% of the whole ammo read. It was TWO getters, `get_SpeedFactor` and
    // `get_TotalVelocity`, and in the game's own code both walk the same sum:
    //
    //     get_SpeedFactor()   = get_VelocityDelta() + 1.0f
    //     get_TotalVelocity() = (get_VelocityDelta() + 1.0f) * CurrentAmmoTemplate.InitialSpeed
    //
    // (ISIL dump, `EFT/InventoryLogic/Weapon.txt`, 13568 and 13586.) VelocityDelta is
    // `Enumerable.Sum(Enumerable.Select(Weapon.get_Mods(), ...))` -- a LINQ iterator
    // and a delegate call per installed mod -- so calling both getters per frame paid
    // that walk twice for one number. Here it is walked ONCE.
    //
    // Why a TTL rather than caching the delta for the life of the weapon: mounting an
    // attachment changes VelocityDelta, and a cache that never expired would keep the
    // old factor until the weapon was re-drawn. 250 ms removes ~99% of the calls at
    // 60 fps and is short enough that a mount is accounted for by the next shot.
    // Identity is (object, klass): a despawned weapon can hand its address to another
    // object, which is why the bone cache carries the klass too.
    //
    // Game thread only, like everything else here.
    struct weapon_velocity_memo
    {
        Il2CppObject* weapon = nullptr;
        Il2CppClass* klass = nullptr;
        ULONGLONG stamp_ms = 0;
        float speed_factor = 1.f;
        bool valid = false;
    };

    inline constexpr int kWeaponVelocitySlots = 4;
    inline constexpr ULONGLONG kWeaponVelocityTtlMs = 250;

    inline weapon_velocity_memo* weapon_velocity_table() {
        static weapon_velocity_memo table[kWeaponVelocitySlots];
        return table;
    }

    inline unsigned& weapon_velocity_cursor() {
        static unsigned cursor = 0;
        return cursor;
    }

    inline float read_weapon_speed_factor_uncached(Il2CppObject* weapon_obj) {
        Il2CppObjectInstance weapon(weapon_obj);
        const auto get_velocity_delta =
            weapon.get_method<float (*)(Il2CppObject*)>("get_VelocityDelta", 0);
        if (!get_velocity_delta) return 1.f;
        const float delta = get_velocity_delta(weapon_obj);
        if (!std::isfinite(delta)) return 1.f;
        const float factor = 1.f + delta;
        // A suppressor moves this down, not through zero; a degenerate read can.
        return factor > 0.f ? factor : 1.f;
    }

    inline float weapon_speed_factor_for(Il2CppObject* weapon_obj) {
        if (!is_il2cpp_object_strict(weapon_obj)) return 1.f;

        const ULONGLONG now_ms = GetTickCount64();
        weapon_velocity_memo* table = weapon_velocity_table();
        for (int i = 0; i < kWeaponVelocitySlots; ++i)
        {
            const weapon_velocity_memo& e = table[i];
            if (e.valid && e.weapon == weapon_obj && e.klass == weapon_obj->klass
                && now_ms - e.stamp_ms < kWeaponVelocityTtlMs)
                return e.speed_factor;
        }

        // The zone is on the MISS path only, deliberately: it now measures the walk
        // that costs ~80 us, and its call count is the cache's hit rate from the
        // outside. A zone around the whole function would be mostly a four-slot scan.
        TA_ZONE_N("eft_api::ammo:velocity");
        const float factor = read_weapon_speed_factor_uncached(weapon_obj);
        weapon_velocity_memo& e = table[weapon_velocity_cursor()++ % kWeaponVelocitySlots];
        e.weapon = weapon_obj;
        e.klass = weapon_obj->klass;
        e.stamp_ms = now_ms;
        e.speed_factor = factor;
        e.valid = true;
        return factor;
    }

    // `Weapon.get_TotalVelocity()`, rebuilt from its parts instead of re-walking the
    // mods: it is `(VelocityDelta + 1) * CurrentAmmoTemplate.InitialSpeed` in the
    // game's own code (see the memo above), and `speed_factor` is already the first
    // half. The template's `InitialSpeed` is a public FIELD -- `AmmoTemplate` has no
    // getters at all -- so this is one cached_field lookup and a float read.
    //
    // Only reached when no round could be read (the caller passes through only then),
    // so the extra template resolve is not on the chambered path.
    inline float weapon_total_velocity_for(Il2CppObject* weapon_obj, float speed_factor) {
        Il2CppObjectInstance weapon(weapon_obj);
        if (const auto get_template = weapon.get_method<Il2CppObject* (*)(Il2CppObject*)>(
                "get_CurrentAmmoTemplate", 0))
        {
            if (Il2CppObject* tmpl = get_template(weapon_obj))
            {
                if (tmpl->klass)
                {
                    const FieldInfo* field = cached_field(tmpl->klass, "InitialSpeed");
                    if (field)
                    {
                        const float v = *reinterpret_cast<float*>(
                            reinterpret_cast<uintptr_t>(tmpl) + field->offset);
                        if (std::isfinite(v) && v > 0.f) return v * speed_factor;
                    }
                }
            }
        }
        // Fallback, and the same "unknown" the game itself produces with a null
        // template: get_TotalVelocity() reads InitialSpeed off nothing and yields 0.
        if (const auto get_total_velocity =
                weapon.get_method<float (*)(Il2CppObject*)>("get_TotalVelocity", 0))
        {
            const float v = get_total_velocity(weapon_obj);
            if (std::isfinite(v) && v > 0.f) return v;
        }
        return 0.f;
    }

    // The display name is the expensive half and is a pure function of the round. An
    // EMPTY name is deliberately not cached: the log's "localization unavailable"
    // window would otherwise pin the empty answer for the life of the round.
    inline const std::string& ammo_name_for(Il2CppObject* ammo_obj) {
        static const std::string no_name;
        if (!is_il2cpp_object_strict(ammo_obj)) return no_name;

        Il2CppString* item_id = try_get_item_id_raw(ammo_obj);
        ammo_object_memo* entry = find_ammo_memo(ammo_obj, item_id);
        if (entry && !entry->name.empty()) return entry->name;

        TA_ZONE_N("eft_api::ammo:name");
        std::string name = try_get_ammo_display_name(ammo_obj);
        if (name.empty()) return no_name;
        if (!entry)
            entry = &claim_ammo_memo(ammo_obj, item_id);
        entry->name = std::move(name);
        return entry->name;
    }

    // ---- SHARED HANDS / FIREARMS-ANIMATOR ACCESSOR ---------------------------
    //
    // Lazy, identity-validated reuse for the two getter walks every
    // PlayerActions tick and every is_local_animator fallback used to pay
    // (`get_HandsController` -> `get_FirearmsAnimator`). get_HandsController
    // is a pure field return (ISIL: `mov rax,[rcx+0xB30]; ret`), so the cache
    // validates with one memoised _handsController field read and only pays
    // the managed getter when the identity actually changed (weapon switch,
    // new raid, collected controller). The animator is cached per hands
    // identity and validated against its _firearmsAnimator backing field
    // where the hands class has one. Single local-player slot; weak links
    // throughout, epoch-bound. Game-thread only, like its callers.
    namespace hands_state {

        struct slot {
            il2cpp::weak_link player_link;
            il2cpp::weak_link hands_link;
            il2cpp::weak_link animator_link;
            bool animator_known = false;
        };

        inline slot& current() {
            static slot s;
            return s;
        }

        inline std::atomic<unsigned long long> bound_epoch{ 0 };

        inline void drop_stale_epoch() {
            const unsigned long long epoch_now =
                game_state::world_epoch.load(std::memory_order_relaxed);
            if (epoch_now != bound_epoch.load(std::memory_order_relaxed)) {
                current() = slot{};
                bound_epoch.store(epoch_now, std::memory_order_relaxed);
            }
        }

        inline Il2CppObject* live_hands_controller(Il2CppObject* player_obj) {
            if (!player_obj || !player_obj->klass) return nullptr;
            drop_stale_epoch();
            slot& s = current();
            const Il2CppObject* field_hands =
                Il2CppObjectInstance(player_obj).get_field<Il2CppObject*>("_handsController");
            if (field_hands && s.player_link.get() == player_obj && s.hands_link.get() == field_hands)
                return const_cast<Il2CppObject*>(field_hands);
            // Identity changed (or first resolve): the managed getter, as before.
            Il2CppObjectInstance player(player_obj);
            const auto get_hands =
                player.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_HandsController", 0);
            Il2CppObject* hands = get_hands ? get_hands(player_obj) : nullptr;
            if (!hands)
                hands = const_cast<Il2CppObject*>(field_hands);
            if (hands) {
                s.player_link.acquire(player_obj);
                if (s.hands_link.get() != hands) {
                    s.hands_link.acquire(hands);
                    s.animator_known = false;
                }
            }
            return hands;
        }

        inline Il2CppObject* live_firearms_animator(Il2CppObject* player_obj) {
            Il2CppObject* hands = live_hands_controller(player_obj);
            if (!hands) return nullptr;
            slot& s = current();
            if (s.animator_known && s.hands_link.get() == hands) {
                if (Il2CppObject* anim = s.animator_link.get()) {
                    // Validate against the backing field when this hands
                    // class has one; field-less controllers re-check below.
                    const Il2CppObject* field_anim =
                        Il2CppObjectInstance(hands).get_field<Il2CppObject*>("_firearmsAnimator");
                    if (!field_anim || field_anim == anim)
                        return anim;
                }
            }
            Il2CppObjectInstance controller(hands);
            Il2CppObject* anim = controller.call_or<Il2CppObject*>("get_FirearmsAnimator", 0, nullptr);
            if (anim) {
                s.animator_link.acquire(anim);
                s.animator_known = true;
            }
            return anim;
        }

    } // namespace hands_state

    // ---- WEAPON/AMMO SNAPSHOT STORE -----------------------------------------
    //
    // The last successful try_read_weapon_ammo, keyed by the identity pair it
    // was read from (hands controller + weapon), both weak-linked. Served
    // only while the pair still matches, no shot has dirtied it, and the heal
    // is inside the TTL; anything else falls through to the full walk, which
    // re-seeds. Single local-player slot: both consumers read the local
    // player's gun. Only successful reads seed -- a failed read carries no
    // snapshot worth serving. Game-thread only (the Aimbot/AmmoHud ticks and
    // the InitiateShot hook all run there).
    namespace weapon_state {

        struct slot {
            uintptr_t hands_key = 0;
            il2cpp::weak_link hands_link;
            uintptr_t weapon_key = 0;
            il2cpp::weak_link weapon_link;
            weapon_ammo_state snapshot{};
            ULONGLONG healed_ms = 0;
            bool known = false;
        };

        inline slot& current() {
            static slot s;
            return s;
        }

        inline std::atomic<unsigned long long> bound_epoch{ 0 };
        inline std::atomic<bool> shot_dirty{ false };

        // Bounds staleness for the edges note_shot cannot see (a shot fired
        // with aim off never reaches the hook's local-shot gate; a magazine
        // swapped in inventory changes traits under the same weapon).
        inline constexpr ULONGLONG kFreshMs = 250;

        inline void drop_stale_epoch() {
            const unsigned long long epoch_now =
                game_state::world_epoch.load(std::memory_order_relaxed);
            if (epoch_now != bound_epoch.load(std::memory_order_relaxed)) {
                current() = slot{};
                bound_epoch.store(epoch_now, std::memory_order_relaxed);
                shot_dirty.store(false, std::memory_order_relaxed);
            }
        }

        inline void note_shot() {
            shot_dirty.store(true, std::memory_order_relaxed);
        }

        inline void note_read(Il2CppObject* hands_controller, Il2CppObject* weapon_obj,
                              const weapon_ammo_state& snapshot) {
            if (!hands_controller || !weapon_obj) return;
            drop_stale_epoch();
            slot& s = current();
            s.hands_key = reinterpret_cast<uintptr_t>(hands_controller);
            s.hands_link.acquire(hands_controller);
            s.weapon_key = reinterpret_cast<uintptr_t>(weapon_obj);
            s.weapon_link.acquire(weapon_obj);
            s.snapshot = snapshot;
            s.healed_ms = GetTickCount64();
            s.known = true;
            shot_dirty.store(false, std::memory_order_relaxed);
        }

        inline bool try_cached(Il2CppObject* hands_controller, Il2CppObject* weapon_obj,
                               weapon_ammo_state& out) {
            if (!hands_controller || !weapon_obj) return false;
            drop_stale_epoch();
            if (shot_dirty.load(std::memory_order_relaxed)) return false;
            slot& s = current();
            if (!s.known) return false;
            if (s.hands_link.get() != hands_controller || s.weapon_link.get() != weapon_obj)
                return false;
            if (GetTickCount64() - s.healed_ms >= kFreshMs) return false;
            out = s.snapshot;
            return true;
        }

    } // namespace weapon_state

    inline bool try_read_weapon_ammo(Il2CppObject* player_obj, weapon_ammo_state& out, bool* hands_not_firearm = nullptr) {
        if (hands_not_firearm)
            *hands_not_firearm = false;
        if (!player_obj) return false;

        Il2CppObjectInstance player(player_obj);
        // Resolved into a local and tested, not invoked inline. See the note at
        // get_scope_zoom: a miss here is a call to 0x0, and both of these run on
        // the Aimbot's per-player, per-frame path.
        const auto get_hands_fn =
            player.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_HandsController", 0);
        if (!get_hands_fn)
        {
            // Silent-guard failure #3 from AGENTS_TODO 5.7ad: a miss here makes the ammo
            // readouts vanish with nothing in the log. `false` is also the honest "no ammo
            // data", so callers cannot tell a resolve failure from an empty magazine.
            // Capped, because this is on the Aimbot's per-player, per-frame path.
            static std::atomic<int> s_warned{ 0 };
            if (s_warned.fetch_add(1, std::memory_order_relaxed) < 3)
                logger::warn("try_read_weapon_ammo: get_HandsController did not resolve --"
                             " ammo readouts report \"no data\", indistinguishable from an"
                             " empty magazine");
            return false;
        }
        Il2CppObject* hands_controller = get_hands_fn(player_obj);
        if (!hands_controller || !hands_controller->klass) return false;
        if (strcmp(hands_controller->klass->name, "FirearmController") != 0)
        {
            // Not a firearm, so "can it fire" is not a question about this object.
            // Reset the presence rather than leave the last gun's answer standing: a
            // stale `empty` from a magazine that was emptied before holstering would
            // otherwise keep the aimbot off while a knife or a grenade is in hand, and
            // nothing in this read would ever correct it. The rest of `out` is left
            // alone, as it always has been.
            out.presence = weapon_ammo_state::ammo_presence::unknown;
            if (hands_not_firearm)
                *hands_not_firearm = true;
            return false;
        }

        out = {};

        Il2CppObjectInstance firearm_controller(hands_controller);
        const auto get_item_fn =
            firearm_controller.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_Item", 0);
        if (!get_item_fn)
        {
            static std::atomic<int> s_warned{ 0 };
            if (s_warned.fetch_add(1, std::memory_order_relaxed) < 3)
                logger::warn("try_read_weapon_ammo: get_Item did not resolve --"
                             " ammo readouts report \"no data\"");
            return false;
        }
        Il2CppObject* weapon_obj = get_item_fn(hands_controller);
        if (!weapon_obj) return false;

        // Identity known (hands + weapon resolved above, every failure path
        // kept verbatim): serve the snapshot while it still names this pair.
        {
            weapon_ammo_state cached{};
            if (weapon_state::try_cached(hands_controller, weapon_obj, cached))
            {
                out = cached;
                return true;
            }
        }

        Il2CppObjectInstance weapon(weapon_obj);

        bool counts_known = true;
        {
            TA_ZONE_N("eft_api::ammo:counts");
            if (const auto get_mag_count = weapon.get_method<int (*)(Il2CppObject*)>("GetCurrentMagazineCount", 0))
                out.mag_count = get_mag_count(weapon_obj);
            else
                counts_known = false;
            if (const auto get_mag_max = weapon.get_method<int (*)(Il2CppObject*)>("GetMaxMagazineCount", 0))
                out.mag_max = get_mag_max(weapon_obj);
            if (const auto get_chamber_count = weapon.get_method<int (*)(Il2CppObject*)>("get_ChamberAmmoCount", 0))
                out.chamber_count = get_chamber_count(weapon_obj);
            else
                counts_known = false;
        }

        // The weapon's velocity factor: `1 + VelocityDelta`, the multiplier the game
        // passes into its ballistics calculator as `speedFactor`. One walk plus a
        // 250 ms memo -- see weapon_speed_factor_for for why this used to be two
        // calls and where the second one went.
        const float speed_factor = weapon_speed_factor_for(weapon_obj);

        if (const auto get_first_chamber = weapon.get_method<Il2CppObject* (*)(Il2CppObject*)>(
                "get_FirstLoadedChamberSlot", 0))
        {
            if (Il2CppObject* slot_obj = get_first_chamber(weapon_obj))
            {
                if (Il2CppObject* ammo_item = try_get_slot_contained_item(slot_obj))
                {
                    out.chamber_name = ammo_name_for(ammo_item);
                    ammo_traits traits;
                    if (try_get_ammo_traits(ammo_item, traits))
                        apply_ammo_traits(traits, out, /*only_if_missing=*/false);
                    out.source = weapon_ammo_state::round_source::chamber;
                }
            }
        }

        // ---- no chamber round: read the magazine instead ---------------------------
        //
        // THE CHAMBER IS NOT ALWAYS WHERE THE ROUND IS. A number of EFT weapons have no
        // chamber at all and feed straight out of the magazine -- `Weapon.HasChambers`
        // is false for them. For those, `get_FirstLoadedChamberSlot` returns nothing
        // useful, `ChamberAmmoCount` is 0, and this whole read collapsed to "no ammo":
        // penetration_power 0. The aimbot's wall check reads that 0 and answers
        // `pen_stop::no_ammo` -> BLOCKED for EVERY candidate
        // (skeleton_visibility.h, `ammo_power <= 0`), so with one full magazine drawn
        // the penetration feature was not mis-graded on those weapons -- it was dead.
        //
        // `Weapon.GetCurrentMagazine()` -> `Magazine.Cartridges` is the game's own
        // answer; `Cartridges` is `<Cartridges>k__BackingField`, a plain field read.
        // `StackSlot.get_Last()` is the top of the stack, i.e. the round that fires next.
        // A magazine holds one ammo type throughout, so every entry carries the same
        // PenetrationPower and the choice of position does not affect the verdict.
        //
        // Gated on `penetration_power <= 0`, which is precisely "no valid round was
        // found", and NOT on `HasChambers`: a weapon that HAS chambers but is mid-reload
        // (chamber empty, magazine full) reads identically, and the magazine's round is
        // the right answer there too. The common case -- chambered round found -- costs
        // exactly what it did before this block existed.
        if (out.penetration_power <= 0)
        {
            if (const auto get_magazine =
                    weapon.get_method<Il2CppObject* (*)(Il2CppObject*)>("GetCurrentMagazine", 0))
            {
                if (Il2CppObject* mag = get_magazine(weapon_obj))
                {
                    Il2CppObjectInstance mag_inst(mag);
                    if (const auto get_cartridges =
                            mag_inst.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_Cartridges", 0))
                    {
                        if (Il2CppObject* cartridges = get_cartridges(mag))
                        {
                            Il2CppObjectInstance stack(cartridges);
                            if (const auto get_top =
                                    stack.get_method<Il2CppObject* (*)(Il2CppObject*)>("get_Last", 0))
                            {
                                if (Il2CppObject* round = get_top(cartridges))
                                {
                                    if (out.chamber_name.empty())
                                        out.chamber_name = ammo_name_for(round);
                                    ammo_traits traits;
                                    if (try_get_ammo_traits(round, traits))
                                        apply_ammo_traits(traits, out, /*only_if_missing=*/false);
                                    out.source = weapon_ammo_state::round_source::magazine;
                                }
                            }
                        }
                    }
                }
            }
        }

        // Last resort: the weapon's current AmmoTemplate, which exposes the same getters
        // without a loaded round. Kept last and weakest for that reason. The gate counts
        // the magazine as "loaded" because that is the chamberless case this whole block
        // exists for -- with a full magazine and no resolvable round, giving up here
        // reproduces exactly the no_ammo dead wall check above.
        if (out.penetration_power <= 0 && (out.chamber_count > 0 || out.mag_count > 0))
        {
            if (const auto get_template = weapon.get_method<Il2CppObject* (*)(Il2CppObject*)>(
                    "get_CurrentAmmoTemplate", 0))
            {
                if (Il2CppObject* tmpl = get_template(weapon_obj))
                {
                    if (out.chamber_name.empty())
                        out.chamber_name = ammo_name_for(tmpl);
                    ammo_traits traits;
                    if (try_get_ammo_traits(tmpl, traits))
                        apply_ammo_traits(traits, out, /*only_if_missing=*/true);
                    out.source = weapon_ammo_state::round_source::ammo_template;
                }
            }
        }

        // The muzzle velocity, now that the round is known: the round's own speed
        // times the weapon's factor, which is what the game launches the bullet
        // at. Falls back to the weapon's own combined value when no round could be
        // read, and to the ammo's unmodified speed when the weapon would not say.
        out.muzzle_velocity = out.initial_speed > 0.f
            ? out.initial_speed * speed_factor
            : weapon_total_velocity_for(weapon_obj, speed_factor);

        // ---- can this weapon fire? ---------------------------------------------
        //
        // A round that was physically read out of a slot outranks a count: if the
        // counts say 0 but the chamber walk produced a round, believe the round.
        // Otherwise the counts are the answer, but ONLY when both getters resolved.
        // A failed getter leaves this `unknown`, and `unknown` is not `empty` --
        // see the enum for why those must not be the same value.
        if (out.source != weapon_ammo_state::round_source::none)
            out.presence = weapon_ammo_state::ammo_presence::loaded;
        else if (counts_known)
            out.presence = (out.chamber_count > 0 || out.mag_count > 0)
                ? weapon_ammo_state::ammo_presence::loaded
                : weapon_ammo_state::ammo_presence::empty;

        out.active = true;
        weapon_state::note_read(hands_controller, weapon_obj, out);
        return true;
    }

} // namespace eft_api
