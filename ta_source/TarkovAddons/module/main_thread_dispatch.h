#pragma once

// main_thread_dispatch -- run mod walks that touch IL2CPP types/generics on the
// Unity main thread instead of a detached worker thread.
//
// WHY: the freed-class UAF family began with the Unity 6 upgrade and survived
// direct -> lazy type access and TA_DISABLE_META_OBSERVE=1. Unity 6's lazy
// interface/class init + full generic sharing is not safe to drive concurrently
// from a mod worker thread (game_item_db's ~30 s localization pass used to run
// on a detached thread across the first-raid class-init burst).
//
// hk_tarkov_application_update (common_hooks.cpp) runs on the Unity main thread
// every frame in both menu and raid and calls drain(). Long walks must post
// small time-boxed slices (e.g. 64 items/frame) so a pass never stalls a frame.
//
// A/B opt-out: TA_DISABLE_MAIN_THREAD_WALKS=1 restores the legacy detached
// worker path.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <mutex>
#include <utility>
#include <vector>
#include <windows.h>

#include "../util/debug_gate.h"

namespace main_thread {

    inline std::mutex g_mutex;
    inline std::vector<std::function<void()>> g_pending;
    inline std::atomic<uint32_t> g_tid{0};

    inline bool walks_enabled() {
        static const bool enabled = !debug_gate("TA_DISABLE_MAIN_THREAD_WALKS");
        return enabled;
    }

    inline bool is_main_thread() {
        const uint32_t tid = g_tid.load(std::memory_order_acquire);
        return tid != 0 && tid == static_cast<uint32_t>(GetCurrentThreadId());
    }

    inline void post(std::function<void()> task) {
        if (!task) return;
        std::lock_guard<std::mutex> lock(g_mutex);
        g_pending.push_back(std::move(task));
    }

    // Runs up to max_tasks on the calling (Unity main) thread. Swaps the queue
    // under the lock so tasks posted while a slice runs wait for the next frame
    // rather than looping inside one frame.
    inline size_t drain(size_t max_tasks = 2) {
        g_tid.store(static_cast<uint32_t>(GetCurrentThreadId()), std::memory_order_release);
        std::vector<std::function<void()>> batch;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_pending.empty()) return 0;
            const size_t n = (g_pending.size() < max_tasks) ? g_pending.size() : max_tasks;
            batch.assign(std::make_move_iterator(g_pending.begin()),
                         std::make_move_iterator(g_pending.begin() + static_cast<ptrdiff_t>(n)));
            g_pending.erase(g_pending.begin(), g_pending.begin() + static_cast<ptrdiff_t>(n));
        }
        for (auto& task : batch)
            task();
        return batch.size();
    }

} // namespace main_thread
