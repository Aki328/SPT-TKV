#pragma once
//
// asset_pool_state -- what "the raid's asset pool is ready for this resource
// key" MEANS, as a comparison the harness can hold.
//
// PURE: <cstdint> only, for bundle_state.h's reason. The comparison is the part
// that was wrong, and a comparison is exactly what a test can pin and a log
// line cannot.
//
// THE POOL IS NOT THE DICTIONARY ENTRY.
//
// pool_loader asks the game to build a pool for a template the raid's curated
// list does not contain (Pools.AddToken + InitAndFillPools, both asynchronous)
// and then polls. What it polls is PoolsDictionary -- a
// Dictionary<ResourceKey, AssetPoolData> -- and an AssetPoolData is only a
// bookkeeping record:
//
//   AssetPoolData.Source: TaskCompletionSource<IAssetPool>   (offset 0x10)
//   AssetPoolData.RequestCount / CancellationSource /
//   BundleToken / DontDestroy / LastRaidUseNumber
//       (ObjectsFactory.cs:385-398)
//
// AddToken CREATES the entry and its TaskCompletionSource; the pool build
// completes that task (Pools.InitializeAssetsPool / ExpandPoolSafe, whose
// completion is what InitAndFillPools' ReportOnComplete awaits). A
// TaskCompletionSource's task sits at WaitingForActivation until SetResult, so
// "the entry exists" and "the pool exists" are different facts, and the first
// version of pool_ready() conflated them.
//
// WHY THAT MATTERS TO A DROPPED ITEM -- the reported symptom.
//
// Pools.PopOrCreate has two shapes (ObjectsFactory_NestedType_Pools.txt:4635):
//
//   entry present -> Source.Task.Result -> pool.Pop()      (the pool route)
//   entry absent  -> PoolLogger.Log("No pool found for {0}. Creating object
//                    without pool.") -> InstantiateWithoutPool
//
// and InstantiateWithoutPool does NOT run the step that makes a loot entity
// solid: EasyAssetsExtensions.InstantiateAsset + SetupGameObjectWithoutPool
// add the AssetPoolObject component, but AssetPoolObject.CollectObjectComponents
// (which fills its `Colliders` list with GetComponentsInChildren) is called
// only from the pool's own creation path, and LootItem._boundCollider is
// assigned only in OnCreatePoolRoleModel (LootItem.txt ISIL 79), which is the
// same path. LootItem.CreateLootWithRigidbody then asks
// AssetPoolObject.GetColliders(true) for the entity's colliders (LootItem.txt
// ISIL 724); the answer is empty for that object, it logs "No colliders found
// on item: <name>" (ISIL 776-794) and then SKIPS SetupBoundingCollider
// (ISIL 744-768: only a non-empty list reaches the call), so no bounding
// collider is built at all. The entity has a Rigidbody with gravity and nothing
// to collide with, so it falls through the floor -- which is the report,
// exactly.
//
// So the only state worth calling ready is TaskStatus.RanToCompletion. A
// faulted or cancelled build is NOT ready and must not be mistaken for one; it
// is reported separately so the caller can say which happened.

#include <cstdint>

#include "game_enums.h"

namespace asset_pool_state {

// task_status (System.Threading.Tasks.TaskStatus) lives in module/game_enums.h
// with its dump.cs provenance; this header keeps only the decision logic.

// No dictionary entry, no Source, or a resolver miss -- not a TaskStatus.
inline constexpr int32_t kUnknown = -1;

inline constexpr bool is_ready(const int32_t status)
{
    return status == static_cast<int32_t>(task_status::ran_to_completion);
}

// The build ended without a pool. A caller that waits for readiness will wait
// forever on this, so it is worth telling apart from "still working".
inline constexpr bool is_failed(const int32_t status)
{
    return status == static_cast<int32_t>(task_status::canceled)
        || status == static_cast<int32_t>(task_status::faulted);
}

inline constexpr const char* name(const int32_t status)
{
    switch (static_cast<task_status>(status))
    {
    case task_status::created:
        return "Created";
    case task_status::waiting_for_activation:
        return "WaitingForActivation";
    case task_status::waiting_to_run:
        return "WaitingToRun";
    case task_status::running:
        return "Running";
    case task_status::waiting_for_children_to_complete:
        return "WaitingForChildrenToComplete";
    case task_status::ran_to_completion:
        return "RanToCompletion";
    case task_status::canceled:
        return "Canceled";
    case task_status::faulted:
        return "Faulted";
    }
    return status == kUnknown ? "Unknown" : "NotATaskStatus";
}

} // namespace asset_pool_state
