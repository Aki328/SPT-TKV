#pragma once

// The locked-door core.
//
// ONE definition of "which doors on this map are locked behind which key, and
// what is that key called", shared by the ESP's keypad overlay and the Teleport
// tab's Locked Doors card.
//
// Before this file existed the card carried its own answer to that question: a
// hard-coded pair of MongoIDs with two hard-coded English room names beside
// them, in TeleportModule.cpp. The game renumbers its ids between builds, so
// that list went stale on its own -- the card kept offering two rooms that no
// longer existed, while the keypad overlay, reading the same doors live, kept
// working. Both surfaces now read the same ids off the same objects and
// resolve them through the same path, so they cannot disagree.
//
// NOTHING HERE NAMES A DOOR OR A KEY. A door is locked when the game says it
// demands a key, and the key is named by the game too: its own localization for
// that template id, and the live item database. There is no English-name
// matching in this file, and no list of ids to keep in step with a game update.
//
// GAME THREAD where a name is resolved: the resolution reads the game's
// localization table and its item factory, which are managed objects. What
// comes back is a plain string, and that is safe to hand to the render thread.

#include <cctype>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "eft_api.h"
#include "game_item_db.h"
#include "quest_esp.h"
#include "scene_search.h"

namespace locked_doors {

// The EFT.Interactive types that are doors.
//
// KeycardDoor derives from Door, and Unity's FindObjectsOfType returns the
// DERIVED types as well as the type itself -- so the "Door" query already
// brings the card doors back. Both are enumerated anyway: the second query
// is the insurance against a build whose FindObjectsOfType is exact, and the
// scan de-duplicates by object pointer, so a door is listed ONCE either way.
//
// The de-duplication is not optional. The ESP's keypad scan has kept a set of
// the object pointers it has already listed for exactly this reason, and the
// first version of this scan did not, and every card door in the Locked Doors
// list appeared TWICE.
inline constexpr const char* kDoorTypes[] = {"Door", "KeycardDoor"};

// How old a cached Door list may be before a caller that only VERIFIES the map has to walk
// the scene again. The list is static within a location -- a door being blown open changes its
// state, not its membership -- so a minute is a freshness bound rather than a discovery one,
// and it is what lets the ESP's marker check and this scan share one walk when they fire on the
// same location edge. A user action ("unlock all doors") passes 0 instead: it must not silently
// miss a door that streamed in after the last walk.
inline constexpr ULONGLONG kDoorSceneShareMs = 60000;

// One key a door-like object demands.
struct requirement
{
    std::string id;       // the game's own id for the key
    std::string label;    // the key's own name; a typed code's label is the code
    bool is_code = false; // the id is a typed door code, not an item template id
};

// One door of the loaded map, and the keys it wants.
struct door
{
    Il2CppObject* object = nullptr; // the Door / KeycardDoor component
    std::vector<requirement> requirements;
    unity::vector3 position{};
};

namespace detail {

// The resolved key names.
//
// Its own map, NOT the ESP's template_name_cache_: that one holds the loot
// item's SHORT name under the same template ids, and a key that is also lying
// in a container would hand the door a short name where it wanted the key's
// own. One cache per kind of name.
inline std::mutex& name_cache_mutex()
{
    static std::mutex m;
    return m;
}

inline std::unordered_map<std::string, std::string>& name_cache()
{
    static std::unordered_map<std::string, std::string> c;
    return c;
}

} // namespace detail

// There is deliberately no clear_name_cache(): the map is keyed by key/template
// id, and what it stores is the game's own text, which a raid transition
// republishes unchanged. Same reasoning as eft_api's
// clear_object_display_caches -- only a cache keyed by an OBJECT address
// outlives its subject.

// True when the id is a typed door code rather than an item template id.
//
// Pure numeric codes (the dorms 481516 and its neighbours) and short alnum
// ones. A code is entered on a keypad and has no item behind it, so it is
// named by its own digits.
inline bool looks_like_code(const std::string& id)
{
    if (id.empty() || id.size() > 12)
        return false;
    bool any_digit = false;
    for (unsigned char c : id)
    {
        if (std::isdigit(c))
        {
            any_digit = true;
            continue;
        }
        if (std::isalpha(c))
            continue;
        return false;
    }
    // 24-hex mongo ids never fit size <= 12; codes are typically 4-8 chars.
    return any_digit && !quest_esp::is_pure_template_id(id);
}

// The name of the key an id refers to.
//
// The chain, in order:
//   1. the item factory's display name, for a template the factory knows;
//   2. the game's own localization for that template id;
//   3. the live item database, which is every template the game published;
//   4. the id itself, so a caller always has something to show.
//
// (2) is the game's "<id> Name" key. It sits ABOVE (3) on purpose: the item
// database fills its names in a background pass, so for the first seconds of a
// raid (3) still holds the template's internal slug and (2) already holds the
// name the player sees. (1) is above both because the factory's own name goes
// through (2) anyway.
//
// The order is the ESP's, with one fix. The ESP resolved (2) with
// try_localize_with_suffix(id, "Name"), which builds "<id>/Name" -- a separator
// the game does not use -- and then only reached it if the item database came
// back empty, which it never did, because the ESP's own lookup_item_db_name
// returned the id instead of an empty string. So that fallback was DEAD, and
// the keypad overlay was naming keys after the database's slugs. Here it runs,
// and it runs before the database.
inline std::string resolve_key_name(const std::string& id)
{
    if (id.empty())
        return {};
    // A typed code has no item behind it, so it is named by its own digits.
    if (looks_like_code(id))
        return id;

    const std::string normalized =
        quest_esp::is_pure_template_id(id) ? quest_esp::normalize_template_id(id) : id;

    {
        std::lock_guard<std::mutex> lock(detail::name_cache_mutex());
        const auto it = detail::name_cache().find(normalized);
        if (it != detail::name_cache().end() && !it->second.empty())
            return it->second;
    }

    std::string name;
    // Only a LOCALIZED name (step 1 or 2) may be cached for the process. Step
    // 3's database name is a stand-in until the db's localize pass finishes
    // (it holds the template slug before that), and the final fallback is the
    // id itself -- caching either made a cold first scan's placeholder the
    // permanent label for that id, while a later map with different ids
    // resolved correctly and hid the defect (keypad same-name report,
    // 2026-12-15). Same rule template_display_cache already follows: a name
    // is cached, a stand-in is not.
    bool cacheable = false;
    if (quest_esp::is_pure_template_id(normalized))
    {
        name = quest_esp::resolve_template_display_name(normalized);
        if (!name.empty())
            cacheable = true;
        if (name.empty())
        {
            name = eft_api::try_get_item_name_for_template_id(normalized);
            if (!name.empty())
                cacheable = true;
        }
        if (name.empty())
            name = game_items::name_by_id(normalized);
    }
    if (name.empty())
        name = id;

    if (cacheable)
    {
        std::lock_guard<std::mutex> lock(detail::name_cache_mutex());
        detail::name_cache()[normalized] = name;
    }
    return name;
}

// Every key an interactive object demands, de-duplicated, in the order the
// object lists them.
//
//   WorldInteractiveObject.KeyId  -- the key the door opens with
//   KeycardDoor._additionalKeys   -- the other keys it also accepts
//   CardReader._keyMap            -- the cards a card reader accepts
inline std::vector<requirement> collect_requirements(Il2CppObject* obj)
{
    std::vector<requirement> out;
    // Liveness, not just non-null: the three requirement reads below resolve through
    // the object's class, so they must never run on a pointer cached across frames (the
    // 0x5D9121 GC-freed-parent fault). resolve_field_trusted observes `initialized` and
    // never forces Class::Init, but it still walks the parent chain, so a stale klass
    // here is as fatal as it is for the gated resolve_field. scan_doors and
    // consider_key_interactive already gate on this; the check lives here too so the
    // trusted reads are safe for any caller of this shared core.
    if (!eft_api::is_il2cpp_object_likely_valid(obj))
        return out;

    std::vector<std::string> ids;

    // WorldInteractiveObject.KeyId -- the key the door opens with.
    //
    // resolve_field_trusted, not resolve_field (which try_read_string_field reaches):
    // `obj` is liveness-validated above. The trusted variant still observes `initialized`
    // and never forces Class::Init (so it cannot drive the 0x5D9121 freed-parent fault),
    // but it is NOT memoised -- these reads sit on a slow clock where the memo-table lock
    // is not worth it. A not-yet-initialized class fails closed (empty key id) and is
    // retried next pass.
    if (const FieldInfo* f = il2utils::resolve_field_trusted(obj->klass, "KeyId"))
    {
        if (f->offset > 0)
        {
            const uintptr_t field_addr = reinterpret_cast<uintptr_t>(obj) + f->offset;
            if (eft_api::is_readable_address_cached(
                    reinterpret_cast<void*>(field_addr), sizeof(Il2CppString*)))
            {
                Il2CppString* key_str = nullptr;
                if (il2utils::try_read_field<Il2CppString*>(obj, f, key_str))
                {
                    const std::string primary = eft_api::try_read_il2cpp_string(key_str);
                    if (!primary.empty())
                        ids.push_back(primary);
                }
            }
        }
    }

    // KeycardDoor._additionalKeys: the other keys this door also accepts.
    // resolve_field_trusted for the same reason as KeyId above.
    if (const FieldInfo* f = il2utils::resolve_field_trusted(obj->klass, "_additionalKeys"))
    {
        if (f->offset > 0)
        {
            Il2CppArray* arr = nullptr;
            il2utils::try_read_field<Il2CppArray*>(obj, f, arr);
            if (arr && arr->max_length > 0)
            {
                auto** strings = eft_api::il2cpp_array_elements<Il2CppString*>(arr, arr->max_length);
                if (strings)
                {
                    for (il2cpp_array_size_t i = 0; i < arr->max_length; ++i)
                    {
                        if (!strings[i])
                            continue;
                        const std::string s = eft_api::try_read_il2cpp_string(strings[i]);
                        if (!s.empty())
                            ids.push_back(s);
                    }
                }
            }
        }
    }

    // CardReader._keyMap: KeyTriggerPair{string KeyId@0, string TriggerId@8,
    // bool Success@10}, stride 0x18. Only a card reader has one.
    // resolve_field_trusted for the same reason as KeyId above.
    if (const FieldInfo* f = il2utils::resolve_field_trusted(obj->klass, "_keyMap"))
    {
        if (f->offset > 0)
        {
            Il2CppArray* arr = nullptr;
            il2utils::try_read_field<Il2CppArray*>(obj, f, arr);
            if (arr && arr->max_length > 0)
            {
                constexpr size_t k_pair_stride = 0x18;
                // A stride walk is not an element read: the accessor is asked
                // for bytes, and the span it covers is the WHOLE array, not one
                // byte per element. So the readability probe covers the span.
                auto* base = eft_api::il2cpp_array_elements<uint8_t>(arr, arr->max_length);
                const size_t span = static_cast<size_t>(arr->max_length) * k_pair_stride;
                if (base && eft_api::is_readable_address_cached(base, span))
                {
                    for (il2cpp_array_size_t i = 0; i < arr->max_length; ++i)
                    {
                        uint8_t* el = base + static_cast<size_t>(i) * k_pair_stride;
                        Il2CppString* key_str = *reinterpret_cast<Il2CppString**>(el + 0);
                        if (!key_str)
                            continue;
                        const std::string s = eft_api::try_read_il2cpp_string(key_str);
                        if (!s.empty())
                            ids.push_back(s);
                    }
                }
            }
        }
    }

    // De-duplicate, keeping the first occurrence of each id: the same key can
    // be listed by two of the fields above.
    std::unordered_set<std::string> seen;
    for (const std::string& id : ids)
    {
        if (!seen.insert(id).second)
            continue;
        requirement r;
        r.id = id;
        r.is_code = looks_like_code(id);
        r.label = resolve_key_name(id);
        out.push_back(std::move(r));
    }
    return out;
}

// The label of a set of requirements: the key names joined with " / ".
//
// This is the string the keypad overlay draws at the door, and the string the
// Locked Doors card lists, so the two surfaces name the same door the same way.
inline std::string label_for(const std::vector<requirement>& reqs)
{
    std::string label;
    for (const requirement& r : reqs)
    {
        if (r.label.empty())
            continue;
        if (!label.empty())
            label += " / ";
        label += r.label;
    }
    return label;
}

// The n-th entry carrying this name, numbered so that no two entries in one
// list carry the same name.
//
// The numbering is the LAST tie-break: the key's own name is the label, the
// door's own name breaks a tie between two doors that want the same key, and
// this breaks the tie between two doors that want the same key AND are called
// the same thing -- which the game's door names do repeat.
inline std::string unique_name(const std::string& name, int nth)
{
    if (nth <= 1)
        return name;
    return name + " (" + std::to_string(nth) + ")";
}

// The component's own world position is unity::component_world_position, in
// unity.h: the ESP's keypad panels need it too, and two copies of it is what
// dup_scan finds.

// Every door of the loaded map that is locked behind a key.
//
// GAME THREAD. The scan walks every Door and KeycardDoor in the scene, so it
// runs on a map change and not per frame.
inline std::vector<door> scan_doors()
{
    std::vector<door> out;
    const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!assembly)
        return out;

    // The objects already listed, by pointer. The same door comes back from
    // BOTH type queries -- FindObjectsOfType returns derived types -- so
    // without this every KeycardDoor is in the list twice, and the two
    // entries have the same name and the same position, which reads as a
    // duplicate to the player.
    std::unordered_set<uintptr_t> seen;
    seen.reserve(64);

    for (const char* type_name : kDoorTypes)
    {
        Il2CppObject* type = il2utils::get_system_type(assembly, "EFT.Interactive", type_name);
        if (!type)
            continue;
        // Shared walk (module/scene_search.h): the ESP's marker check asks for the same Door
        // type on the same location edge, so whichever runs second reuses the list.
        const scene_search::view view = scene_search::find_objects(type, false,
            GetTickCount64(), kDoorSceneShareMs);
        for (size_t i = 0; i < view.objects.size(); ++i)
        {
            Il2CppObject* obj = view.objects[i];
            if (!eft_api::is_il2cpp_object_likely_valid(obj))
                continue;
            if (!seen.insert(reinterpret_cast<uintptr_t>(obj)).second)
                continue; // already listed, under the other type's query
            std::vector<requirement> reqs = collect_requirements(obj);
            if (reqs.empty())
                continue; // not locked behind anything
            door d;
            d.object = obj;
            d.requirements = std::move(reqs);
            if (!unity::component_world_position(obj, d.position))
                continue;
            out.push_back(std::move(d));
        }
    }
    return out;
}

} // namespace locked_doors
