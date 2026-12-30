#pragma once

// Per-thread storage that does not depend on the Windows loader allocating a
// TLS slot for this module. TarkovAddons is manually mapped, so the OS never
// adds it to the loader TLS table and thread_local variables fault on threads
// that existed before injection. Fiber-local storage is owned by kernel32 and
// works for both existing and newly created threads.

#include <windows.h>
#include <cstddef>
#include <utility>

template <typename T>
class ThreadLocalBox {
public:
    ThreadLocalBox() : slot_(FlsAlloc(&ThreadLocalBox::destroy)) {}
    ThreadLocalBox(const ThreadLocalBox&) = delete;

    ThreadLocalBox& operator=(const ThreadLocalBox& other) {
        if (this != &other) get() = other.get();
        return *this;
    }

    template <typename U>
    ThreadLocalBox& operator=(U&& value) {
        get() = std::forward<U>(value);
        return *this;
    }

    ~ThreadLocalBox() {
        if (slot_ != FLS_OUT_OF_INDEXES) FlsFree(slot_);
    }

    T& get() {
        if (slot_ == FLS_OUT_OF_INDEXES) {
            static T fallback{};
            return fallback;
        }
        void* value = FlsGetValue(slot_);
        if (!value) {
            value = new T{};
            FlsSetValue(slot_, value);
        }
        return *static_cast<T*>(value);
    }

    operator T&() { return get(); }
    T* operator->() { return &get(); }

    auto& operator[](std::size_t index) {
        return get()[index];
    }

    auto begin() {
        return get().begin();
    }

    auto end() {
        return get().end();
    }

private:
    static VOID WINAPI destroy(PVOID value) {
        delete static_cast<T*>(value);
    }

    DWORD slot_;
};
