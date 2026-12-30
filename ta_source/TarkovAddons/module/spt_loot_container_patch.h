#pragma once
#include <cstdint>

#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "../util/logger.h"
#include "eft_api.h"
#include "scene_search.h"

// spt_loot_container_patch.h -- drop dead entries from a loot container's
// GameObjectsToDestroy list before the game walks it.
//
// Ported from SPTushonka LootContainerDestroyListPatch (NCSA License,
// Copyright (c) 2026 SPTushonka). See spt-modules/LICENSE.md.
//
// A container left out of the raid's loot has GameObjectsToDestroy hidden. A
// destroyed or missing entry in that list throws a NullReferenceException and
// the raid never loads, so dead entries are removed first. The SPT prefix uses
// Object.FindObjectsOfType<LootableContainer>(true), which needs a generic
// call this mod cannot build; scene_search's by-System.Type view is the same
// search without a generic instantiation, and the removal is the game's own
// List<T>.RemoveAt by name.
//
// Deferred + observe-only: no Class::Init is forced, a missing field or method
// fails closed, and re-running the prefix is idempotent (a list with no dead
// entries is left untouched).

namespace spt_loot_container {

    // The original returns IStaticLoot[], so the hook/trampoline must carry the
    // return value in RAX even though this prefix does not inspect it.
    inline Il2CppObject* (*o_destroy_bad_loot_containers)(
        Il2CppObject*, Il2CppObject*, Il2CppObject*) = nullptr;

    inline void remove_dead_entries(Il2CppObject* container) {
        if (!il2utils::is_plausible_managed_pointer(container)) return;
        Il2CppObject* list = Il2CppObjectInstance(container)
            .get_field<Il2CppObject*>("GameObjectsToDestroy");
        if (!il2utils::is_plausible_managed_pointer(list)) return;
        auto* entries = reinterpret_cast<unity::list*>(list);

        const auto elements = eft_api::il2cpp_array_range<Il2CppObject*>(
            entries->m_p_list_array, entries->live_count());
        for (int i = static_cast<int>(elements.size()) - 1; i >= 0; --i) {
            Il2CppObject* entry = elements[static_cast<size_t>(i)];
            // C# `GameObject != null` is Unity's overloaded operator: a destroyed
            // object is a live managed wrapper with m_CachedPtr == 0. The same
            // native-pointer test covers a genuinely null slot.
            if (il2utils::is_plausible_managed_pointer(entry)
                && unity::is_unity_object_alive(entry, "spt_loot_container")) continue;
            Il2CppObjectInstance(list)
                .call_or_void<void (*)(Il2CppObject*, int)>("RemoveAt", 1, i);
            logger::info("SPT loot container: removed a dead GameObjectsToDestroy entry");
        }
    }

    inline Il2CppObject* hk_destroy_bad_loot_containers(Il2CppObject* instance,
        Il2CppObject* loot_data, Il2CppObject* static_loot_spawns) {
        (void)instance;
        (void)loot_data;
        (void)static_loot_spawns;

        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        Il2CppObject* type = il2utils::get_system_type(image, "EFT.Interactive", "LootableContainer");
        if (type) {
            // The view's vector lives until the NEXT find_objects call, so every
            // container is handled inside this one loop.
            const scene_search::view view = scene_search::find_objects(
                type, /*include_inactive=*/true, GetTickCount64(), 0);
            for (Il2CppObject* container : view.objects) remove_dead_entries(container);
        }
        return o_destroy_bad_loot_containers
            ? o_destroy_bad_loot_containers(instance, loot_data, static_loot_spawns)
            : nullptr;
    }

    inline void install() {
        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image) return;
        const Il2CppClass* world = il2utils::resolve_class(image, "EFT", "GameWorld");
        // Two overloads exist; resolve_method matches name + arg count, so 2
        // selects DestroyBadLootContainers(LootData, IStaticLoot[]).
        il2utils::hook_method_deferred(world, "DestroyBadLootContainers", 2,
            hk_destroy_bad_loot_containers, &o_destroy_bad_loot_containers);
        logger::info("SPT loot container destroy-list patch installed.");
    }

} // namespace spt_loot_container
