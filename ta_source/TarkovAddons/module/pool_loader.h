#pragma once
//
// pool_loader -- make the game build an ASSET POOL for a template whose world
// prefab it has never heard of.
//
// WHY THIS EXISTS, and it is the second wall, not the first.
//
// The 2026-10-20 run proved the first wall is down: the bundle now loads
// (the game's own "…bundle is not loaded. You should load it first." exception
// is gone, and the failure moved one stage deeper into
// EFT.Interactive.LootItem.CreateLoot). What is left is the pool.
//
// The game's own words, ObjectsFactory.txt:4412:
//
//   "Pools not initialized globally. Creating object without pool."
//
// ObjectsFactory.Pools.PopOrCreate pops a PRE-MADE object out of the raid's
// asset pool -- PopOrCreate(resourceKey, canInitializeAssetPool=false), so
// the pool is explicitly NOT allowed to create one on demand. When the pool
// has no object for that resource key, the game falls through to
// InstantiateWithoutPool, which produces a BARE GameObject with no
// AssetPoolObject on it, and LootItem.CreateLoot dereferences exactly that.
//
// The pool's contents are a per-map curated list, built at raid start. An
// item outside that list has no pool object, so the game cannot make a world
// entity for it. THE GAME'S OWN THROW HAS THE SAME DEFECT: Player.log shows
// EFT's own ThrowOperation.Dispose -> GameWorld.ThrowItem ->
// LootItem.CreateLootWithRigidbody throwing the same NullReferenceException,
// which is the "the item voids itself when I throw it" report.
//
// So this file asks the GAME to build the pool, using the game's own factory
// rather than reimplementing it:
//
//   ObjectsFactory._pools                (Dictionary<PoolsCategory, Pools>)
//     -> the Raid Pools                   (PoolsCategory has ONE value: Raid=0)
//        -> ConvertResourceInfo(keys)     -> List<PoolResourceInfo>
//        -> graph.Retain(bundlePath)      -> Token<IEasyBundle>
//        -> AddToken(resourceKey, token)  -> the bundle is bound to the key
//        -> InitAndFillPools(list, ...)   -> the pool objects are created
//
// EVERY SIGNATURE HERE IS FROM THE DUMP, and the two that are easy to get
// wrong are called out at their declaration:
//
//   ObjectsFactory.Pools.AddToken(ResourceKey, Token<IEasyBundle>)
//       dump.cs:305601
//   ObjectsFactory.Pools.InitAndFillPools(IList<PoolResourceInfo>,
//       AssemblyType, YieldDelegate, IProgress<int>, CancellationToken)
//       dump.cs:305605
//   ObjectsFactory.Pools.ConvertResourceInfo(ICollection<ResourceKey>)
//       dump.cs:305620
//   ObjectsFactory.Pools.PoolsDictionary
//       Dictionary<ResourceKey, AssetPoolData>   dump.cs:305589
//   ObjectsFactory.PoolsCategory { Raid = 0 }    dump.cs:305361-305366
//   ObjectsFactory.AssemblyType { Local=0, Online=1, Nevermind=2 }
//       dump.cs:305351-305358
//   JobYieldPriority.get_Immediate() -> YieldDelegate
//       dump.cs:1520510 -- the SAME delegate ObjectsFactory.CreateItem uses
//       (ObjectsFactory.txt ISIL 31), so no managed callback of ours is needed
//
// A PROTOTYPE. Two things are unproven and both are the next raid's business:
// that InitAndFillPools can be called on a LIVE Pools mid-raid (it was written
// for raid init), and that the pool it builds is the one PopOrCreate then
// finds. Every step below logs which one it was.

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/exports.h"
#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "../module/eft_api.h"
#include "../util/logger.h"
#include "asset_pool_state.h"
#include "bundle_state.h"

namespace pool_loader {

// ObjectsFactory.AssemblyType.Nevermind -- the default RegisterPools uses
// (dump.cs:305970: `AssemblyType defaultAssemblyType = 2`).
inline constexpr int32_t kAssemblyTypeDefault = 2;

// Find a class in ANY loaded assembly.
//
// il2cpp_class_from_name is a PER-IMAGE search (exports.h), so a class is only
// found in the assembly that actually holds it. The dump's image table is NOT a
// guide to that: Il2CppDumper puts the fifteen Diz.Jobs types into a synthetic
// "__Generated" image (dump.cs Image 145), which is a DUMPER artefact and not
// an assembly at all. So "Diz.Jobs.JobYieldPriority" is not in
// Assembly-CSharp.dll, which is where a name-based lookup looks first -- and
// the 2026-10-20 session found that the hard way, with fifty-one
// "JobYieldPriority class not found" lines in a second and a half.
//
// The scan is expensive (il2cpp_class_from_name is a linear walk of an image's
// type table -- the comment in il2utils.h calls it "the single most expensive
// resolver in this header"), so the RESULT is memoised and the scan happens at
// most once per (namespace, name).
inline const Il2CppClass* find_class_any_image(const char* namespaze, const char* name)
{
    static std::mutex cache_mutex;
    static std::unordered_map<std::string, const Il2CppClass*> cache;

    const std::string key = std::string(namespaze) + "." + name;
    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        const auto it = cache.find(key);
        if (it != cache.end())
            return it->second;
    }

    size_t count = 0;
    const Il2CppAssembly** assemblies =
        il2cpp::il2cpp_domain_get_assemblies(nullptr, &count);
    if (!assemblies)
        return nullptr;

    for (size_t i = 0; i < count; ++i)
    {
        if (!assemblies[i] || !assemblies[i]->image)
            continue;
        const Il2CppClass* cls =
            il2cpp::il2cpp_class_from_name(assemblies[i]->image, namespaze, name);
        if (cls)
        {
            std::lock_guard<std::mutex> lock(cache_mutex);
            cache.emplace(key, cls);
            return cls;
        }
    }
    return nullptr;
}

// The game's own "do it now" yield delegate.
//
// JobYieldPriority.get_Immediate() is the SAME delegate ObjectsFactory.CreateItem
// uses (ObjectsFactory.txt ISIL 31), so there is no managed callback of ours
// to construct -- which was the thing that made InitAndFillPools look
// impossible from C++.
//
// Cached, because the class lookup above is a scan and this sits on a path the
// player can repeat.
inline Il2CppObject* immediate_yield_delegate()
{
    static std::mutex cache_mutex;
    static Il2CppObject* cached = nullptr;
    static bool resolved = false;

    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        if (resolved)
            return cached;
    }

    const Il2CppClass* jy = find_class_any_image("Diz.Jobs", "JobYieldPriority");
    if (!jy)
    {
        logger::error("pool-loader: Diz.Jobs.JobYieldPriority is in none of the "
            "loaded assemblies");
        std::lock_guard<std::mutex> lock(cache_mutex);
        resolved = true;
        cached = nullptr;
        return nullptr;
    }

    const MethodInfo* mi = nullptr;
    auto imm = il2utils::get_method<Il2CppObject* (*)(const MethodInfo*)>(
        jy, "get_Immediate", 0, false, true, &mi);
    Il2CppObject* result = (imm && mi) ? imm(mi) : nullptr;

    std::lock_guard<std::mutex> lock(cache_mutex);
    resolved = true;
    cached = result;
    return result;
}

// The GameWorld's ObjectsFactory, or null.
//
// bundle_loader::easy_assets_of walks the same field one level down; every
// caller that needs the factory itself had its own copy of these four lines.
inline Il2CppObject* objects_factory_of(Il2CppObject* game_world)
{
    if (!game_world || !game_world->klass)
        return nullptr;
    const FieldInfo* f = il2utils::resolve_field(game_world->klass, "ObjectsFactory");
    if (!f)
        return nullptr;
    Il2CppObject* factory = nullptr;
    return il2utils::try_read_field<Il2CppObject*>(game_world, f, factory) ? factory : nullptr;
}

// The raid's Pools instance.
//
// ObjectsFactory._pools is a Dictionary<PoolsCategory, Pools> and
// PoolsCategory has exactly ONE value (Raid = 0), so there is no category to
// choose and no guessing to do.
inline Il2CppObject* raid_pools(Il2CppObject* objects_factory)
{
    if (!objects_factory)
        return nullptr;
    const FieldInfo* f = il2utils::resolve_field(objects_factory->klass, "_pools");
    if (!f)
    {
        logger::error("pool-loader: ObjectsFactory._pools field not found");
        return nullptr;
    }
    Il2CppObject* dict =
        *reinterpret_cast<Il2CppObject**>(reinterpret_cast<uintptr_t>(objects_factory) + f->offset);
    if (!dict)
    {
        logger::error("pool-loader: ObjectsFactory._pools is null");
        return nullptr;
    }

    // Dictionary<PoolsCategory, Pools>.TryGetValue(int32 key, out Pools value).
    //
    // The KEY is the enum, which is an int32 -- four bytes, so it goes in edx
    // and NOT in a stack slot. Getting that wrong moves every argument.
    const MethodInfo* mi = nullptr;
    auto fn = il2utils::get_method<bool (*)(Il2CppObject*, int32_t, Il2CppObject**, const MethodInfo*)>(
        dict->klass, "TryGetValue", 2, false, true, &mi);
    if (!fn || !mi)
    {
        logger::error("pool-loader: Dictionary.TryGetValue not resolved");
        return nullptr;
    }
    Il2CppObject* pools = nullptr;
    if (!fn(dict, 0 /*PoolsCategory.Raid*/, &pools, mi) || !pools)
    {
        logger::error("pool-loader: the raid Pools instance is not in ObjectsFactory._pools");
        return nullptr;
    }
    return pools;
}

// A managed ResourceKey[1], for ConvertResourceInfo(ICollection<ResourceKey>).
//
// The array is created with il2cpp_array_new and its ONE element is written
// through the shared accessor, because docs/ARRAY_ACCESS.md §4 says the accessors
// hand back a view for READING and a write has to go through the element
// pointer -- and §5 says to say so in a comment rather than invent a second
// way in.
inline Il2CppArray* resource_key_array(Il2CppObject* resource_key)
{
    if (!resource_key || !resource_key->klass)
        return nullptr;
    // Observe-only: Array::New runs Class::Init when the class is not initialised
    // (recursive parent walk). resource_key is a live object so its class is already
    // initialised, but gate anyway rather than allocate through a stale class.
    if (!il2cpp::il2cpp_class_initialized(resource_key->klass))
        return nullptr;
    Il2CppArray* arr = il2cpp::il2cpp_array_new(resource_key->klass, 1);
    if (!arr)
        return nullptr;
    // The element is a managed REFERENCE, so the array stores a pointer to it.
    Il2CppObject** elems =
        eft_api::il2cpp_array_elements<Il2CppObject*>(arr, 1);
    if (!elems)
        return nullptr;
    elems[0] = resource_key;
    return arr;
}

// Have we already asked the game to build this resource key's pool?
//
// ONCE PER TEMPLATE, because the ask is not free: InitAndFillPools builds a
// POOL -- a set of pre-made objects -- and the 2026-10-20 session clicked
// Create thirty-three times in a second and a half, which produced
// thirty-three pool requests and fifty-one error lines. The player pressing
// the button again means "I did not see it work", not "build another pool".
//
// The state is shared through accessors rather than declared in each function,
// which is what the first version did: `already_asked` and `mark_asked` then
// each owned a SEPARATE function-local set, so the reader always saw an empty
// one and every click asked again -- exactly the thirty-three-requests
// behaviour the comment above was written to prevent.
inline std::mutex& asked_mutex()
{
    static std::mutex mutex;
    return mutex;
}

inline std::unordered_set<std::string>& asked_pools()
{
    static std::unordered_set<std::string> asked;
    return asked;
}

// The key is the bundle path AND the resource key, not the path alone.
// PoolsDictionary is keyed by the ResourceKey OBJECT, and two templates can
// share one bundle -- so a path-only key lets template A's ask answer for
// template B, whose pool is then never requested while its caller waits 20 s
// for a build that was never started. Over-distinguishing only costs a repeat
// ask, which is what happened before this set worked at all; conflating costs
// the drop.
inline std::string asked_key(const std::string& bundle_path, Il2CppObject* resource_key)
{
    return std::format("{}@{:x}", bundle_path, reinterpret_cast<uintptr_t>(resource_key));
}

inline bool already_asked(const std::string& key)
{
    std::lock_guard<std::mutex> lock(asked_mutex());
    return asked_pools().count(key) != 0;
}

inline void mark_asked(const std::string& key)
{
    std::lock_guard<std::mutex> lock(asked_mutex());
    asked_pools().insert(key);
}

// Build the pool for a resource key and load its bundle.
//
// `objects_factory` is the GameWorld's ObjectsFactory; `resource_key` is the
// item's ResourceKey (ItemTemplate.Prefab); `bundle_path` is that key's path.
//
// Returns true when the game's own machinery was invoked. It does NOT mean
// the pool exists YET -- InitAndFillPools is asynchronous -- so the caller
// polls.
//
// A REPEAT ASK ALSO RETURNS TRUE, and that is not a formality. The caller's
// contract is "true means wait for the pool", and the second click of Create on
// the same template is answered about the FIRST build, which is still running.
// Returning false there told the caller the game had refused, so the throw went
// ahead against the unbuilt pool and produced a colliderless entity -- the very
// defect the readiness check above exists to prevent.
//
// "Already asked" is recorded at the AddToken below, NOT on entry: that is the
// moment the key actually gains its AssetPoolData, and every failure above it
// leaves nothing behind to wait for. Recording earlier made a resolver miss
// permanent -- the first click failed, every later click believed a build was in
// flight, and each one armed a 20 s pending instead of retrying the resolve.
using convert_resource_info_fn =
    Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, const MethodInfo*);

// ConvertResourceInfo throws for resource keys the current raid's pool config
// does not know about (LEDX on Factory is the measured case). The pool build is
// optional: returning null lets the caller keep the existing bundle-only
// fallback instead of unwinding out of ItemModule before placement. POD-only
// body, so MSVC accepts __try here without C2712.
inline Il2CppObject* try_convert_resource_info(convert_resource_info_fn fn,
    Il2CppObject* pools, Il2CppObject* keys, const MethodInfo* method, bool& threw)
{
    threw = false;
    __try {
        return fn(pools, keys, method);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        threw = true;
        return nullptr;
    }
}

inline bool ensure_pool(Il2CppObject* objects_factory, Il2CppObject* resource_key,
    const std::string& bundle_path)
{
    if (!objects_factory || !resource_key)
        return false;
    const std::string key = asked_key(bundle_path, resource_key);
    if (already_asked(key))
        return true;

    Il2CppObject* pools = raid_pools(objects_factory);
    if (!pools)
        return false;

    // ---- 1. the game's own PoolResourceInfo --------------------------------
    //
    // ConvertResourceInfo(ICollection<ResourceKey>) fills in CreatePool,
    // PoolSize and ResourceType from the raid's ObjectsFactoryConfig, which
    // is why the game is asked for it rather than it being built here.
    Il2CppArray* keys = resource_key_array(resource_key);
    if (!keys)
    {
        logger::error("pool-loader: could not build the ResourceKey[] for ConvertResourceInfo");
        return false;
    }
    const MethodInfo* convert_mi = nullptr;
    auto convert = il2utils::get_method<Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, const MethodInfo*)>(
        pools->klass, "ConvertResourceInfo", 1, false, true, &convert_mi);
    if (!convert || !convert_mi)
    {
        logger::error("pool-loader: Pools.ConvertResourceInfo not resolved");
        return false;
    }
    bool convert_threw = false;
    Il2CppObject* infos = try_convert_resource_info(
        convert, pools, keys, convert_mi, convert_threw);
    if (convert_threw)
        return false;
    if (!infos)
    {
        logger::error("pool-loader: ConvertResourceInfo returned null for " + bundle_path);
        return false;
    }

    // ---- 2. the bundle token -----------------------------------------------
    //
    // DependencyGraph<IEasyBundle>.Retain(string key, IProgress<float>)
    // returns a Token<IEasyBundle> -- and Token<T> is a CLASS
    // (dump.cs:1509001: `public sealed class DependencyGraph.Token<T>`), so it
    // is an ordinary 8-byte reference and NOT a struct. An earlier version of
    // this file treated it as an 8-byte struct and passed a value where the
    // game expected a pointer.
    Il2CppObject* graph = nullptr;
    {
        const FieldInfo* f = il2utils::resolve_field(objects_factory->klass, "EasyAssets");
        if (!f)
        {
            logger::error("pool-loader: ObjectsFactory.EasyAssets field not found");
            return false;
        }
        Il2CppObject* easy_assets =
            *reinterpret_cast<Il2CppObject**>(reinterpret_cast<uintptr_t>(objects_factory) + f->offset);
        if (!easy_assets)
        {
            logger::error("pool-loader: ObjectsFactory.EasyAssets is null");
            return false;
        }
        const MethodInfo* gs_mi = nullptr;
        auto gs = il2utils::get_method<Il2CppObject* (*)(Il2CppObject*, const MethodInfo*)>(
            easy_assets->klass, "get_System", 0, false, true, &gs_mi);
        if (!gs || !gs_mi)
        {
            logger::error("pool-loader: EasyAssets.get_System not resolved");
            return false;
        }
        graph = gs(easy_assets, gs_mi);
        if (!graph)
        {
            logger::error("pool-loader: EasyAssets.get_System() returned null");
            return false;
        }
    }

    const MethodInfo* retain_mi = nullptr;
    auto retain = il2utils::get_method<Il2CppObject* (*)(Il2CppObject*, Il2CppString*, Il2CppObject*, const MethodInfo*)>(
        graph->klass, "Retain", 2, false, true, &retain_mi);
    if (!retain || !retain_mi)
    {
        logger::error("pool-loader: DependencyGraph.Retain not resolved");
        return false;
    }
    Il2CppObject* token = retain(graph, il2cpp::il2cpp_string_new(bundle_path.c_str()),
        nullptr, retain_mi);
    if (!token)
    {
        logger::error("pool-loader: DependencyGraph.Retain returned no token for " + bundle_path);
        return false;
    }

    // ---- 3. bind the bundle to the resource key -----------------------------
    const MethodInfo* add_mi = nullptr;
    auto add_token = il2utils::get_method<void (*)(Il2CppObject*, Il2CppObject*, Il2CppObject*, const MethodInfo*)>(
        pools->klass, "AddToken", 2, false, true, &add_mi);
    if (!add_token || !add_mi)
    {
        logger::error("pool-loader: Pools.AddToken not resolved");
        return false;
    }
    add_token(pools, resource_key, token, add_mi);
    mark_asked(key);

    // ---- 4. build the pool objects -----------------------------------------
    //
    // The YieldDelegate is the game's own JobYieldPriority.get_Immediate() --
    // the same one ObjectsFactory.CreateItem uses -- so there is no managed
    // callback of ours to construct.
    Il2CppObject* yield_delegate = immediate_yield_delegate();
    if (!yield_delegate)
    {
        logger::error("pool-loader: no immediate YieldDelegate -- the game's "
            "Diz.Jobs.JobYieldPriority could not be found in any loaded assembly");
        return false;
    }

    // InitAndFillPools(IList<PoolResourceInfo>, AssemblyType, YieldDelegate,
    //                  IProgress<int>, CancellationToken)
    //
    // this, resourceInfo and assemblyType and yield take the four register
    // slots; progress and cancellationToken go on the stack, in that order.
    // CancellationToken is a single reference field, so it is one 8-byte slot
    // and a default-constructed one is a null pointer.
    const MethodInfo* fill_mi = nullptr;
    auto fill = il2utils::get_method<Il2CppObject* (*)(Il2CppObject*, Il2CppObject*, int32_t,
                                                         Il2CppObject*, Il2CppObject*, uint64_t,
                                                         const MethodInfo*)>(
        pools->klass, "InitAndFillPools", 5, false, true, &fill_mi);
    if (!fill || !fill_mi)
    {
        logger::error("pool-loader: Pools.InitAndFillPools not resolved");
        return false;
    }
    Il2CppObject* task = fill(pools, infos, kAssemblyTypeDefault, yield_delegate,
        nullptr /*IProgress<int>*/, 0 /*CancellationToken.None*/, fill_mi);
    if (!task)
    {
        logger::error("pool-loader: InitAndFillPools returned no Task for " + bundle_path);
        return false;
    }

    logger::info("pool-loader: asked the game to build a pool for " + bundle_path
        + " (AddToken + InitAndFillPools); the task is running");
    return true;
}

// The AssetPoolData record for a resource key, or null when the dictionary has
// no entry at all (AddToken has never been called for this key).
inline Il2CppObject* pool_data(Il2CppObject* objects_factory, Il2CppObject* resource_key)
{
    if (!objects_factory || !resource_key)
        return nullptr;
    Il2CppObject* pools = raid_pools(objects_factory);
    if (!pools)
        return nullptr;
    const FieldInfo* f = il2utils::resolve_field(pools->klass, "PoolsDictionary");
    if (!f)
        return nullptr;
    Il2CppObject* dict =
        *reinterpret_cast<Il2CppObject**>(reinterpret_cast<uintptr_t>(pools) + f->offset);
    if (!dict)
        return nullptr;
    const MethodInfo* mi = nullptr;
    auto fn = il2utils::get_method<bool (*)(Il2CppObject*, Il2CppObject*, Il2CppObject**, const MethodInfo*)>(
        dict->klass, "TryGetValue", 2, false, true, &mi);
    if (!fn || !mi)
        return nullptr;
    Il2CppObject* data = nullptr;
    if (!fn(dict, resource_key, &data, mi) || !data)
        return nullptr;
    return data;
}

// A resolver miss here is not "not ready yet": it is a renamed member, and it
// would make every poll answer Unknown for the rest of the raid. Said once per
// name, because both this and pool_ready sit on a polling path (logger::warn
// takes a mutex and writes a line).
inline void warn_pool_api_once(const char* what)
{
    static std::mutex mutex;
    static std::unordered_set<std::string> warned;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!warned.insert(what).second)
            return;
    }
    logger::warn(std::string("pool-loader: could not read the pool build's task (")
        + what + ") -- readiness now reads Unknown, so a drop that needs a pool is "
        "refused rather than allowed to build an entity with no colliders");
}

// The class that declares `name`, starting at `clazz` and walking its bases.
//
// il2cpp_class_get_method_from_name searches ONE class's own method array
// (exports.h:26), and Task<T> inherits `get_Status` from Task -- so a lookup on
// the task's own class misses. Property getters are not virtual here, so the
// base class's MethodInfo is valid against a derived instance.
inline const Il2CppClass* method_owner_in_chain(
    const Il2CppClass* clazz, const char* name, const int argc)
{
    for (const Il2CppClass* c = clazz; c; c = c->parent)
        if (il2utils::resolve_method(c, name, argc))
            return c;
    return nullptr;
}

// AssetPoolData.Source.Task.Status, as a System.Threading.Tasks.TaskStatus
// value; asset_pool_state::kUnknown when any step is missing.
inline int32_t pool_task_status(Il2CppObject* objects_factory, Il2CppObject* resource_key)
{
    Il2CppObject* data = pool_data(objects_factory, resource_key);
    if (!data)
        return asset_pool_state::kUnknown;

    const FieldInfo* f = il2utils::resolve_field(data->klass, "Source");
    if (!f)
    {
        warn_pool_api_once("AssetPoolData.Source");
        return asset_pool_state::kUnknown;
    }
    Il2CppObject* source = nullptr;
    if (!il2utils::try_read_field<Il2CppObject*>(data, f, source))
        return asset_pool_state::kUnknown;
    if (!source)
        return asset_pool_state::kUnknown;

    const MethodInfo* task_mi = nullptr;
    auto get_task = il2utils::get_method<Il2CppObject* (*)(Il2CppObject*, const MethodInfo*)>(
        source->klass, "get_Task", 0, false, false, &task_mi);
    if (!get_task || !task_mi)
    {
        warn_pool_api_once("TaskCompletionSource.get_Task");
        return asset_pool_state::kUnknown;
    }
    Il2CppObject* task = get_task(source, task_mi);
    if (!task || !task->klass)
        return asset_pool_state::kUnknown;

    const Il2CppClass* owner = method_owner_in_chain(task->klass, "get_Status", 0);
    if (!owner)
    {
        warn_pool_api_once("Task.get_Status");
        return asset_pool_state::kUnknown;
    }
    const MethodInfo* status_mi = nullptr;
    auto get_status = il2utils::get_method<int32_t (*)(Il2CppObject*, const MethodInfo*)>(
        owner, "get_Status", 0, false, false, &status_mi);
    if (!get_status || !status_mi)
    {
        warn_pool_api_once("Task.get_Status");
        return asset_pool_state::kUnknown;
    }
    return get_status(task, status_mi);
}

// Has the pool BUILD finished? InitAndFillPools is asynchronous, so this is how
// the caller knows the pool is ready rather than merely requested.
// PoolsDictionary is a Dictionary<ResourceKey, AssetPoolData>; asking it for
// the key is the game's own answer to "do you have a pool for this".
//
// BUT AN ENTRY IS NOT A POOL, and that distinction is this function's whole
// reason for reading past the dictionary. AddToken creates the AssetPoolData --
// and its TaskCompletionSource<IAssetPool> Source -- before the pool build has
// made a single object; the task is completed by InitializeAssetsPool /
// ExpandPoolSafe when the build finishes. The first version of this function
// stopped at "the entry exists", so a throw was allowed while the build was
// still running, and the entity the game produced had no solid collider: the
// pool object's AssetPoolObject never had CollectObjectComponents run, so
// LootItem's GetColliders(true) came back empty and the item fell through the
// floor. asset_pool_state.h carries the mechanism in full.
//
// So the answer is the TASK's status, and TaskStatus.RanToCompletion is the only
// value that means the pool is there.
inline bool pool_ready(Il2CppObject* objects_factory, Il2CppObject* resource_key)
{
    return asset_pool_state::is_ready(pool_task_status(objects_factory, resource_key));
}

// What "the pool is ready for this resource key" resolves to, as the three
// states the world-drop gate must tell apart. pool_ready() above is only the
// FIRST of them.
//
// THE THIRD STATE IS WHY pool_ready() ALONE BROKE THE SPAWN. InitAndFillPools is
// asynchronous, and for a template OUTSIDE the raid's per-map curated pool list
// (the 6.8x51 ammo box is the case that led here) it returns a Task that never
// reaches RanToCompletion: the entry appears (AddToken ran, pool_data() is
// non-null) and then nothing completes the build. The strict pool_ready() above
// therefore never answers true for such a template, and a caller that waits on
// it refuses after bundle_state::kMaxWaitMs.
//
// Before the strict gate, pool_ready() answered "the entry exists", and the drop
// went through the direct throw -- slow, because the game builds the object on
// the spot instead of popping a pre-made one, but working. That is the fallback
// the caller wants back, and it is safe for exactly one reason: it only fires
// when the entry EXISTS, so the game's PopOrCreate takes its pooled branch and
// never the entry-ABSENT InstantiateWithoutPool path that produces the
// colliderless entity the strict gate was written against (asset_pool_state.h
// carries that mechanism in full). So "entry exists and the task has not
// completed" is a state of its own -- building -- not "not ready".
//
// A status that cannot be read -- no entry, or a resolver miss (pool_task_status
// returns kUnknown for both) -- is absent, NOT building. The caller must not
// throw against a pool it cannot see: that is the same fail-closed reading
// pool_ready() has always given, and it must not be loosened along with the
// genuinely-never-completing build.
enum class pool_readiness
{
    ready,    // task RanToCompletion -- the fast pooled pop
    building, // AddToken ran, task not done -- slow-but-working direct throw
    absent,   // no entry, or the status could not be read -- do not throw
};

inline pool_readiness pool_state(Il2CppObject* objects_factory, Il2CppObject* resource_key)
{
    const int32_t status = pool_task_status(objects_factory, resource_key);
    if (asset_pool_state::is_ready(status))
        return pool_readiness::ready;
    if (status == asset_pool_state::kUnknown)
        return pool_readiness::absent;
    return pool_readiness::building;
}

} // namespace pool_loader
