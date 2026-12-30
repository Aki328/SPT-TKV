// Pins the GC write-barrier routing for managed reference-field stores.
//
// WHY THIS CASE EXISTS. A raw `*slot = value` store into a Boehm-managed
// reference field skips il2cpp_gc_wbarrier_set_field (WriteBarrier::GenericStore),
// so a minor collection can miss the cross-generational reference and free the
// target while the holder still points at it -- the freed-generic / memory-reuse
// corruption family in docs/UAF_REUSE_STATUS.md. Both first-party reference-store
// paths (`il2utils::try_write_field` and `Il2CppObjectInstance::set_field`) must
// route pointer values through the resolved barrier, refuse the write when the
// barrier is unresolved, and keep value-typed stores on the direct path.
//
// Negative control: removing the `if constexpr (std::is_pointer_v<T>)` barrier
// branch from either header flips the unresolved-barrier arm and the
// barrier-called arm red by name; flipping a case in field_type_is_value flips
// the classification checks red.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <Windows.h>

#include "../../TarkovAddons/il2cpp/Il2CppObjectInstance.h"

namespace logger {
    void warn(std::string) {}
    void warn(const char*) {}
    void error(std::string) {}
    void debug(std::string) {}
    void debug(const char*) {}
    bool debug_enabled() { return false; }
}

namespace compatibility_profile {
    const Symbol* Profile::find(std::string_view) const { return nullptr; }
}

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const char* what)
{
    if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
    else { ++g_fail; std::printf("  FAIL  %s\n", what); }
}

struct BarrierRecord {
    void* obj = nullptr;
    void** slot = nullptr;
    void* value = nullptr;
    int calls = 0;
};

BarrierRecord g_barrier{};

void fake_wbarrier(void* obj, void** slot, void* value)
{
    g_barrier.obj = obj;
    g_barrier.slot = slot;
    g_barrier.value = value;
    ++g_barrier.calls;
    *slot = value;
}

struct FakeObject {
    Il2CppObject header;
    void* slot;
    int count;
};

} // namespace

int main()
{
    Il2CppType ref_type{};
    ref_type.type = IL2CPP_TYPE_CLASS;
    Il2CppType str_type{};
    str_type.type = IL2CPP_TYPE_STRING;
    Il2CppType val_type{};
    val_type.type = IL2CPP_TYPE_I4;

    check(!il2utils::field_type_is_value(&ref_type)
        && !il2utils::field_type_is_value(&str_type)
        && il2utils::field_type_is_value(&val_type),
        "field_type_is_value separates reference types from value types");

    alignas(Il2CppClass) unsigned char klass_storage[0x200]{};
    auto& klass = *reinterpret_cast<Il2CppClass*>(klass_storage);
    klass.name = "FakeHolder";
    klass.instance_size = sizeof(FakeObject);
    klass.initialized = 1;

    FieldInfo ref_field{};
    ref_field.name = "RefField";
    ref_field.type = &ref_type;
    ref_field.offset = static_cast<int32_t>(sizeof(Il2CppObject));

    FieldInfo val_field{};
    val_field.name = "ValField";
    val_field.type = &val_type;
    val_field.offset = static_cast<int32_t>(sizeof(Il2CppObject) + sizeof(void*));

    FakeObject obj{};
    obj.header.klass = &klass;

    il2utils::detail::MetaKey key;
    if (key.assign(&klass, 0, "RefField"))
        il2utils::field_cache().emplace(key, &ref_field);
    il2utils::detail::MetaKey val_key;
    if (val_key.assign(&klass, 0, "ValField"))
        il2utils::field_cache().emplace(val_key, &val_field);

    Il2CppObject* const new_target = reinterpret_cast<Il2CppObject*>(0x12345678);

    il2cpp::g_gc_wbarrier_set_field = nullptr;
    void* raw_slot = reinterpret_cast<uint8_t*>(&obj) + ref_field.offset;
    *static_cast<void**>(raw_slot) = nullptr;
    check(!il2utils::try_write_field(&obj.header, &ref_field, new_target)
        && *static_cast<void**>(raw_slot) == nullptr,
        "try_write_field refuses a reference store when the barrier is unresolved");

    Il2CppObjectInstance inst(&obj.header);
    inst.set_field("RefField", new_target);
    check(*static_cast<void**>(raw_slot) == nullptr,
        "set_field refuses a reference store when the barrier is unresolved");

    il2cpp::gc_wbarrier_fn saved = il2cpp::g_gc_wbarrier_set_field;
    il2cpp::g_gc_wbarrier_set_field = &fake_wbarrier;

    check(il2utils::try_write_field(&obj.header, &ref_field, new_target)
        && g_barrier.calls == 1 && g_barrier.obj == &obj.header
        && g_barrier.slot == static_cast<void**>(raw_slot)
        && g_barrier.value == new_target && *static_cast<void**>(raw_slot) == new_target,
        "try_write_field routes a reference store through the write barrier");

    *static_cast<void**>(raw_slot) = nullptr;
    inst.set_field("RefField", new_target);
    check(g_barrier.calls == 2 && g_barrier.obj == &obj.header
        && g_barrier.slot == static_cast<void**>(raw_slot)
        && *static_cast<void**>(raw_slot) == new_target,
        "set_field routes a reference store through the write barrier");

    il2cpp::g_gc_wbarrier_set_field = nullptr;
    check(il2utils::try_write_field(&obj.header, &val_field, 42)
        && obj.count == 42 && g_barrier.calls == 2,
        "value-typed store writes directly without the write barrier");

    inst.set_field("ValField", 7);
    check(obj.count == 7 && g_barrier.calls == 2,
        "set_field value-typed store writes directly without the write barrier");

    il2cpp::g_gc_wbarrier_set_field = saved;

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
