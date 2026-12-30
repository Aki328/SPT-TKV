#pragma once
//
// bundle_loader -- on-demand loading of item world-prefab bundles.
//
// When GameWorld.ThrowItem returns null because the item's prefab bundle isn't
// loaded in this raid (Player.log:112716 names the bundle explicitly), we ask
// the game to load it and retry the throw on a later frame.
//
// THE CHAIN, every link verified against GameDump/120047965/dump.cs and the
// ISIL dumps. The first version of this file was written from memory and every
// link in it was wrong:
//
//   GameWorld
//     field "ObjectsFactory"  @ 0x240          dump.cs:246161
//       field "EasyAssets"    @ 0x20           dump.cs:305934
//         get_System() -> DependencyGraph<IEasyBundle>   dump.cs:1526605
//           GetNode(bundlePath) -> Node<IEasyBundle>      dump.cs:1509366
//             field "Data" -> IEasyBundle (EasyBundle)     dump.cs:1509445
//               Load()                                  dump.cs:1526883
//
//   poll: EasyAssetsExtensions.IsAssetLoaded(easyAssets, key)  dump.cs:254955
//
// WHAT WAS WRONG BEFORE, because each of these cost a session:
//
//  1. "Token<IEasyBundle> is an 8-byte struct (an INode pointer), so it passes
//     by value in a register." IT IS NOT. Token<T> carries THREE reference
//     fields -- List<Node<T>> Nodes, CancellationToken CancellationToken, and
//     DependencyGraph<T> _graph -- on top of TokenBase<T>'s five, so it is
//     roughly 48 bytes (dump.cs:1509001-1509006). A struct that size is
//     returned through a hidden pointer and passed BY REFERENCE. Calling
//     Retain through a `uint64_t` signature wrote the return value into the
//     wrong place and handed LoadBundles a pointer to eight bytes of stack.
//
//  2. `get_Data()` on the node. Node<T>.Data is a FIELD, not a property
//     (dump.cs:1509445). There is no get_Data method to resolve.
//
//  3. `get_Value()` on the BindableState. get_Value is declared on
//     BaseBindable<T> (EasyAssetsExtensions.txt:3670), not on BindableState<T>,
//     and il2cpp_class_get_method_from_name searches ONE class's own method
//     array -- so the resolve missed.
//
//  4. `load_state == 4` for "loaded". 4 is FAILED. Loaded is 0. See
//     bundle_state.h, which is where that constant now lives.
//
//  5. FindObjectOfType(EasyAssets) to find the asset system. EasyAssets is a
//     MonoBehaviour, so that depends on the scene; GameWorld.ObjectsFactory is
//     a field on an object we already hold.
//
//  6. `Retain` + `LoadBundles` to start the load. The graph calls
//     ILoadable.Load() -- INTERFACE SLOT 1 -- when it wants a bundle loaded
//     (DependencyGraph`1.txt ISIL 240), and EasyBundle implements it as a
//     public void method (dump.cs:1526883). Calling that directly is the same
//     call the graph makes, with no Token in the way.
//
// The load is ASYNC: EasyBundle.Load() starts LoadingCoroutine() as a Task
// (EasyBundle.txt ISIL 421-468), so the bundle is not ready on the next frame.
// The caller polls.
//
// IL2CPP-dependent: not harness-testable. The decision logic it depends on
// lives in bundle_state.h, which IS harness-testable.

#include <cstdint>
#include <string>

#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "../util/logger.h"
#include "bundle_state.h"

namespace bundle_loader {

// The chain, resolved step by step. Every step reports which one failed,
// because "the bundle did not load" is not a diagnosis.
//
// `game_world` is the GameWorld instance the caller already holds.
inline Il2CppObject* easy_assets_of(Il2CppObject* game_world)
{
    if (!game_world)
        return nullptr;
    const FieldInfo* f = il2utils::resolve_field(game_world->klass, "ObjectsFactory");
    if (!f)
    {
        logger::error("bundle-loader: GameWorld.ObjectsFactory field not found");
        return nullptr;
    }
    Il2CppObject* objects_factory =
        *reinterpret_cast<Il2CppObject**>(reinterpret_cast<uintptr_t>(game_world) + f->offset);
    if (!objects_factory)
    {
        logger::error("bundle-loader: GameWorld.ObjectsFactory is null");
        return nullptr;
    }
    const FieldInfo* ef = il2utils::resolve_field(objects_factory->klass, "EasyAssets");
    if (!ef)
    {
        logger::error("bundle-loader: ObjectsFactory.EasyAssets field not found");
        return nullptr;
    }
    Il2CppObject* easy_assets =
        *reinterpret_cast<Il2CppObject**>(reinterpret_cast<uintptr_t>(objects_factory) + ef->offset);
    if (!easy_assets)
        logger::error("bundle-loader: ObjectsFactory.EasyAssets is null");
    return easy_assets;
}

// The DependencyGraph<IEasyBundle> behind IEasyAssets.
inline Il2CppObject* system_graph_of(Il2CppObject* easy_assets)
{
    if (!easy_assets)
        return nullptr;
    const MethodInfo* mi = nullptr;
    auto fn = il2utils::get_method<Il2CppObject * (*)(Il2CppObject*, const MethodInfo*)>(
        easy_assets->klass, "get_System", 0, false, true, &mi);
    if (!fn || !mi)
    {
        logger::error("bundle-loader: EasyAssets.get_System not resolved");
        return nullptr;
    }
    Il2CppObject* graph = fn(easy_assets, mi);
    if (!graph)
        logger::error("bundle-loader: EasyAssets.get_System() returned null");
    return graph;
}

// The EasyBundle behind a graph node. Node<T>.Data is a FIELD.
inline Il2CppObject* bundle_of_node(Il2CppObject* node)
{
    if (!node)
        return nullptr;
    const FieldInfo* f = il2utils::resolve_field(node->klass, "Data");
    if (!f)
    {
        logger::error("bundle-loader: Node.Data field not found");
        return nullptr;
    }
    Il2CppObject* bundle =
        *reinterpret_cast<Il2CppObject**>(reinterpret_cast<uintptr_t>(node) + f->offset);
    if (!bundle)
        logger::error("bundle-loader: Node.Data is null");
    return bundle;
}

// The load state of a bundle, read the way the game reads it.
inline bundle_state::load_state state_of(Il2CppObject* bundle)
{
    if (!bundle)
        return bundle_state::load_state::failed;
    const MethodInfo* ls_mi = nullptr;
    auto ls_fn = il2utils::get_method<Il2CppObject * (*)(Il2CppObject*, const MethodInfo*)>(
        bundle->klass, "get_LoadState", 0, false, true, &ls_mi);
    if (!ls_fn || !ls_mi)
    {
        logger::error("bundle-loader: EasyBundle.get_LoadState not resolved");
        return bundle_state::load_state::failed;
    }
    Il2CppObject* bindable = ls_fn(bundle, ls_mi);
    if (!bindable)
        return bundle_state::load_state::failed;

    // get_Value lives on BaseBindable<T>, NOT on BindableState<T> -- so it has
    // to be resolved against the BINDABLE'S OWN runtime class, which for a
    // BindableState<ELoadState> is the instantiated BaseBindable-derived type
    // with the property in its own method array. Walking the class chain is
    // the only way, because il2cpp_class_get_method_from_name searches one
    // class's own methods array and does not walk parents.
    const Il2CppClass* k = bindable->klass;
    const MethodInfo* v_mi = nullptr;
    auto v_fn = il2utils::get_method<int (*)(Il2CppObject*, const MethodInfo*)>(
        k, "get_Value", 0, false, true, &v_mi);
    if (!v_fn || !v_mi)
    {
        logger::error("bundle-loader: BindableState.get_Value not resolved on "
            + std::string(k->name ? k->name : "?"));
        return bundle_state::load_state::failed;
    }
    return static_cast<bundle_state::load_state>(v_fn(bindable, v_mi));
}

// Ask the game to load a bundle. Returns the state it was in BEFORE the call.
//
// This is the game's own trigger: DependencyGraph calls ILoadable.Load()
// (interface slot 1) to start a load, and EasyBundle.Load() is the
// implementation. Calling it directly is the same call, minus the
// Retain/LoadBundles token dance.
//
// Load() is safe to call in any state: it re-reads the state and returns
// without doing anything unless the state is Unloaded(3) or Failed(4).
inline bundle_state::load_state request_load(
    Il2CppObject* game_world, const std::string& bundle_path)
{
    Il2CppObject* easy_assets = easy_assets_of(game_world);
    if (!easy_assets)
        return bundle_state::load_state::failed;

    Il2CppObject* graph = system_graph_of(easy_assets);
    if (!graph)
        return bundle_state::load_state::failed;

    const MethodInfo* node_mi = nullptr;
    auto node_fn = il2utils::get_method<Il2CppObject * (*)(Il2CppObject*, Il2CppString*, const MethodInfo*)>(
        graph->klass, "GetNode", 1, false, true, &node_mi);
    if (!node_fn || !node_mi)
    {
        logger::error("bundle-loader: DependencyGraph.GetNode not resolved");
        return bundle_state::load_state::failed;
    }
    Il2CppObject* node = node_fn(graph, il2cpp::il2cpp_string_new(bundle_path.c_str()), node_mi);
    if (!node)
    {
        logger::error("bundle-loader: no graph node for " + bundle_path
            + " -- the bundle is not in this raid's manifest");
        return bundle_state::load_state::failed;
    }

    Il2CppObject* bundle = bundle_of_node(node);
    if (!bundle)
        return bundle_state::load_state::failed;

    const bundle_state::load_state before = state_of(bundle);

    const MethodInfo* load_mi = nullptr;
    auto load_fn = il2utils::get_method<void (*)(Il2CppObject*, const MethodInfo*)>(
        bundle->klass, "Load", 0, false, true, &load_mi);
    if (!load_fn || !load_mi)
    {
        logger::error("bundle-loader: EasyBundle.Load not resolved");
        return bundle_state::load_state::failed;
    }
    load_fn(bundle, load_mi);

    logger::debug("bundle-loader: Load() called for {} (state was {})", bundle_path,
        bundle_state::name(before));
    return before;
}

// Is the bundle ready? Uses the game's own check, so the answer matches what
// the game's own code would say.
inline bool is_loaded(Il2CppObject* game_world, const std::string& bundle_path)
{
    Il2CppObject* easy_assets = easy_assets_of(game_world);
    if (!easy_assets)
        return false;

    const Il2CppImage* assembly = il2utils::resolve_image("Assembly-CSharp.dll");
    const Il2CppClass* ext_cls = il2utils::resolve_class(assembly, "EFT", "EasyAssetsExtensions");
    if (!ext_cls)
    {
        logger::error("bundle-loader: EasyAssetsExtensions class not found");
        return false;
    }
    const MethodInfo* mi = nullptr;
    auto fn = il2utils::get_method<bool (*)(Il2CppObject*, Il2CppString*, const MethodInfo*)>(
        ext_cls, "IsAssetLoaded", 2, false, true, &mi);
    if (!fn || !mi)
    {
        logger::error("bundle-loader: EasyAssetsExtensions.IsAssetLoaded not resolved");
        return false;
    }
    return fn(easy_assets, il2cpp::il2cpp_string_new(bundle_path.c_str()), mi);
}

} // namespace bundle_loader
