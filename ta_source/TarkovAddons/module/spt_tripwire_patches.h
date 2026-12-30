#pragma once
#include <cstdint>

#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/exports.h"
#include "../il2cpp/il2utils.h"
#include "../util/logger.h"

// spt_tripwire_patches.h -- creates the tripwire manager in a local raid.
//
// Ported from SPTushonka TripwireManagerPatch (NCSA License, Copyright (c) 2026
// SPTushonka). See spt-modules/LICENSE.md.
//
// On live the raid SERVER creates the TripwireManager on the world's
// SynchronizableObjectLogicProcessor. A local raid has no server, so neither
// world factory creates one: planting a tripwire throws after the wire is set
// up (leaving it unregistered), and walking into it throws a
// NullReferenceException instead of detonating it. The SPT postfix creates the
// manager on the processor the factory returned, keeping any manager the world
// already brought (Fika host/client overrides).
//
// This is world code, not map data, so it applies on every map. Everything here
// is a deferred, observe-only postfix on ClientGameWorld's factory: it never
// forces Class::Init and it allocates nothing when the manager already exists.

namespace spt_tripwire {

    // hook_method_deferred contract: the trampoline slot's ADDRESS is passed.
    inline Il2CppObject* (*o_sync_object_processor_factory)(Il2CppObject*) = nullptr;

    inline Il2CppObject* hk_sync_object_processor_factory(Il2CppObject* instance) {
        Il2CppObject* processor = o_sync_object_processor_factory
            ? o_sync_object_processor_factory(instance)
            : nullptr;
        if (!il2utils::is_plausible_managed_pointer(processor)) return processor;

        Il2CppObjectInstance processor_inst(processor);
        // A world that already brought its own manager keeps it.
        if (processor_inst.get_field<Il2CppObject*>("TripwireManager")) return processor;

        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        const Il2CppClass* manager_class = il2utils::resolve_class(
            image, "EFT.SynchronizableObjects", "TripwireManager");
        // object_new needs the class initialised; an unobserved class is skipped,
        // never force-initialised (the boot-time corruption hazard).
        if (!manager_class || !il2cpp::il2cpp_class_initialized_observe(manager_class))
            return processor;

        Il2CppObject* manager = il2cpp::il2cpp_object_new(manager_class);
        if (!il2utils::is_plausible_managed_pointer(manager)) return processor;
        Il2CppObjectInstance(manager).call_or_void<void (*)(Il2CppObject*, Il2CppObject*)>(
            ".ctor", 1, instance);

        // set_field is liveness/type gated and idempotent: a second factory call
        // sees the manager above and leaves it alone.
        processor_inst.set_field<Il2CppObject*>("TripwireManager", manager);
        logger::info("SPT tripwire manager: created for the local raid");
        return processor;
    }

    inline void install() {
        Il2CppImage* image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image) return;
        const Il2CppClass* client_world = il2utils::resolve_class(image, "EFT", "ClientGameWorld");
        il2utils::hook_method_deferred(client_world, "SyncObjectProcessorFactory", 0,
            hk_sync_object_processor_factory, &o_sync_object_processor_factory);
        logger::info("SPT tripwire manager patch installed.");
    }

} // namespace spt_tripwire
