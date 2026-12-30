// target_registry.h
//
// A persistent, eviction-aware view of AllAlivePlayersList for the aimbot.
//
// Before this existed, `target_objects` was a std::map<float, Il2CppObject*>
// that was cleared and rebuilt FROM SCRATCH every frame: one map node
// allocated and freed per surviving player per frame, and the map's ordering
// was the only thing carrying the "nearest first" invariant.
//
// That had two problems the user-visible log pointed at:
//
//   1. Cost. The per-frame malloc/free pair per player never showed up in any
//      profiler total (it is spread over 14,630 frames as "a few tens of
//      nanoseconds" each), but it is the shape of cost this module was
//      measured on 2026-10-04 as still having 19.58 s of unowned SELF time
//      in `frame::AimbotModule::gameworld_update`.
//
//   2. Semantics. A target that died or disconnected between frames simply
//      stopped appearing in AllAlivePlayersList, so it was silently dropped
//      on the next rebuild. There was no place where "should this target be
//      evicted" was even asked, so a stale pointer could not be distinguished
//      from a live one by anything except presence in the list.
//
// This registry keeps entries across frames and makes eviction an explicit,
// observable step:
//
//   begin_frame()  - marks the start of a scan; no allocations.
//   upsert(obj, d)  - find-or-add by object pointer; updates distance + stamp.
//                     Returns true when the entry is new this frame.
//   end_frame()    - evicts every entry not touched this frame (absence from
//                    AllAlivePlayersList == death or disconnect), then sorts
//                    by distance so nearest-first order is preserved.
//
// After the high-water mark is reached, no frame allocates: the vector keeps
// its capacity and entries are reused by pointer identity. A stale pointer
// can only survive if it was present in THIS frame's list, which is exactly
// what the previous per-frame rebuild trusted -- so this changes no safety
// property, only makes the trust explicit and the cost measurable.
//
// Object identity is a raw void*: Il2CppObject* at the call site. Stored as
// void* so this header stays free of il2cpp/ and compiles in the native
// harness. The caller casts back.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace aimbot {

class target_registry
{
public:
    struct entry
    {
        void *object = nullptr;
        float distance = 0.f;
        std::uint32_t stamp = 0;
    };

    target_registry() = default;

    // Mark the start of a scan. Cheap, no allocation, no mutation of entries.
    void begin_frame()
    {
        // Guard the wrap: a counter that hits 0 again would make every stale
        // entry look "seen" on the next frame. Reset stamps instead.
        if (frame_ == 0xFFFFFFFFu)
        {
            for (auto &e : entries_)
                e.stamp = 0;
            frame_ = 0;
        }
        ++frame_;
        added_this_frame_ = 0;
        evicted_this_frame_ = 0;
    }

    // Find-or-add by object pointer. Returns true when newly inserted.
    bool upsert(void *object, float distance)
    {
        for (auto &e : entries_)
        {
            if (e.object == object)
            {
                e.distance = distance;
                e.stamp = frame_;
                return false;
            }
        }
        entries_.push_back({object, distance, frame_});
        ++added_this_frame_;
        return true;
    }

    // Evict anything not touched this frame, then sort by distance (nearest
    // first). Returns the number evicted.
    std::size_t end_frame()
    {
        const auto keep = std::remove_if(entries_.begin(), entries_.end(),
                                        [this](const entry &e) { return e.stamp != frame_; });
        evicted_this_frame_ = static_cast<std::size_t>(entries_.end() - keep);
        entries_.erase(keep, entries_.end());
        std::sort(entries_.begin(), entries_.end(),
                  [](const entry &a, const entry &b) { return a.distance < b.distance; });
        return evicted_this_frame_;
    }

    void clear()
    {
        entries_.clear();
        added_this_frame_ = 0;
        evicted_this_frame_ = 0;
    }

    bool empty() const { return entries_.empty(); }
    std::size_t size() const { return entries_.size(); }
    const std::vector<entry> &targets() const { return entries_; }

    // Nearest by the sorted order. nullptr when empty.
    const entry *nearest() const
    {
        if (entries_.empty())
            return nullptr;
        return &entries_.front();
    }

    std::size_t capacity() const { return entries_.capacity(); }
    std::size_t added_last_frame() const { return added_this_frame_; }
    std::size_t evicted_last_frame() const { return evicted_this_frame_; }
    std::uint32_t frame_stamp() const { return frame_; }

private:
    std::vector<entry> entries_;
    std::uint32_t frame_ = 0;
    std::size_t added_this_frame_ = 0;
    std::size_t evicted_this_frame_ = 0;
};

} // namespace aimbot
