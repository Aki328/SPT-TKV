// Pins the il2cpp call-ABI signature transform that Il2CppObjectInstance's checked
// wrappers (call_or / call_or_void) are built on.
//
// WHY THIS CASE EXISTS. Every managed method's native signature ends in a hidden
// trailing MethodInfo*. Game code always supplies it; the mod used to call bare
// methodPointers without it, and on 2026-10-08 that crashed inside
// Dictionary<object,object>::Add's shared-generic wrapper (reached through BSG's
// tracked-store barrier from BotGroupEnemyInfo::.ctor): the wrapper read the
// leftover r9 as its MethodInfo*, got [r9+0x20]=0x1C, and AV'd reading 0xDC.
// The wrappers now resolve the MethodInfo* alongside the pointer and append it as
// the last argument, building the call type through il2utils::with_methodinfo.
//
// What can silently break here is the transform itself: someone "simplifies" the
// trait, puts the MethodInfo* somewhere else, or drops the const, and every call
// site still compiles -- it just resumes calling with a garbage trailing slot,
// because the call sites declare only the declared args (the trait appends the
// hidden one). The static_asserts below compile the REAL header and pin the exact
// expanded signatures for the shapes the call sites actually use. The runtime
// half checks miss handling, appending versus forwarding MethodInfo*, and the
// register, primitive-return, struct-return, and void ABIs.
//
// Windows-only (the header chain pulls Windows.h); needs only MSVC, like
// export_lookup. Nothing here needs the project, the game, or a deployed DLL.
//
// Windows.h must precede Il2CppObjectInstance.h: the latter opens with the
// vendored libil2cpp/il2cpp-class-internals.h, which uses PVOID and relies on
// the project's pch.h having pulled in Windows.h first. That is true of every
// project TU and untrue of this standalone case.

#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <utility>

#include <Windows.h>

#include "../../TarkovAddons/il2cpp/Il2CppObjectInstance.h"

// Instantiating the wrappers' miss path pulls logger::warn (the resolve-failure
// branch of il2utils::get_method). The harness has no logger.cpp; the function's
// behaviour is irrelevant to what is being tested.
namespace logger {
    void warn(std::string) {}
    void warn(const char*) {}
    void debug(std::string) {}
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

// The declared shapes below are the ones the real call sites use:
//   PlayerModule.cpp / ChamsModule.cpp .ctor and material setters (2 object args),
//   QuestModule.cpp quest setters (int, bool, bool),
//   QuestModule.cpp / WeaponModule.cpp getters returning float / object / string.
static_assert(std::is_same_v<
    il2utils::with_methodinfo_t<void(*)(Il2CppObject*, Il2CppObject*, Il2CppObject*)>,
    void(*)(Il2CppObject*, Il2CppObject*, Il2CppObject*, const MethodInfo*)>,
    "hidden MethodInfo* must be the LAST argument");

static_assert(std::is_same_v<
    il2utils::with_methodinfo_t<void(*)(Il2CppObject*, int, bool, bool)>,
    void(*)(Il2CppObject*, int, bool, bool, const MethodInfo*)>,
    "MethodInfo* lands on the stack when the declared args fill the registers");

static_assert(std::is_same_v<
    il2utils::with_methodinfo_t<float(*)(Il2CppObject*)>,
    float(*)(Il2CppObject*, const MethodInfo*)>,
    "non-void return must be preserved");

static_assert(std::is_same_v<
    il2utils::with_methodinfo_t<Il2CppObject*(*)(Il2CppObject*, Il2CppString*)>,
    Il2CppObject*(*)(Il2CppObject*, Il2CppString*, const MethodInfo*)>,
    "Il2CppString* argument must be preserved");

using four_arg_sig = int (*)(int, int, int, int);
using four_arg_managed_sig = int (*)(int, int, int, int, const MethodInfo*);
using value_sig = int (*)(int);
struct six_ints { int v[6]; };
using pair_sig = six_ints (*)(six_ints);

static_assert(std::is_same_v<
    decltype(il2utils::get_method<four_arg_sig>(
        std::declval<const Il2CppClass*>(), "Four", 4)),
    il2utils::resolved_method<four_arg_sig>>,
    "get_method must retain the resolved MethodInfo* for automatic calls");
static_assert(std::is_same_v<
    decltype(std::declval<Il2CppObjectInstance&>().get_method<value_sig>("Value", 0)),
    il2utils::resolved_method<value_sig>>,
    "instance get_method must return the same callable adapter");
static_assert(!il2utils::has_method_info<four_arg_sig>::value,
    "a declared signature without MethodInfo* must gain one");
static_assert(il2utils::has_method_info<four_arg_managed_sig>::value,
    "an already-expanded signature must be recognized");
static_assert(std::is_convertible_v<il2utils::resolved_method<four_arg_sig>, four_arg_sig>,
    "explicit raw-pointer storage remains available for hook/callback boundaries");

const MethodInfo* g_seen_method_info = nullptr;
int g_seen_four[4]{};

int managed_four(int a, int b, int c, int d, const MethodInfo* method_info)
{
    g_seen_method_info = method_info;
    g_seen_four[0] = a;
    g_seen_four[1] = b;
    g_seen_four[2] = c;
    g_seen_four[3] = d;
    return a + b * 10 + c * 100 + d * 1000;
}

int managed_value(int value, const MethodInfo* method_info)
{
    g_seen_method_info = method_info;
    return value + 1;
}

six_ints managed_pair(six_ints value, const MethodInfo* method_info)
{
    g_seen_method_info = method_info;
    for (int& item : value.v)
        item += 3;
    return value;
}

void managed_void(int value, const MethodInfo* method_info)
{
    g_seen_method_info = method_info;
    g_seen_four[0] = value;
}

} // namespace

int main()
{
    // Miss path: null instance -> null class -> resolve never runs, no call
    // happens, call_or returns its on_miss value untouched.
    Il2CppObjectInstance inst(nullptr);

    inst.call_or_void<void(*)(Il2CppObject*, Il2CppObject*, Il2CppObject*)>(
        ".ctor", 2, nullptr, nullptr);

    const float zoom = inst.call_or<float>("get_CurrentZoom", 0, 1.0f);
    check(zoom == 1.0f, "call_or miss returns on_miss (fail-closed float)");

    Il2CppObject* const obj = inst.call_or<Il2CppObject*>("get_Item", 0, nullptr);
    check(obj == nullptr, "call_or miss returns on_miss (nullptr object)");

    const MethodInfo* const method_info = reinterpret_cast<const MethodInfo*>(
        static_cast<uintptr_t>(0x1234));

    il2utils::resolved_method<four_arg_sig> four{managed_four, method_info};
    check(four(1, 2, 3, 4) == 4321
        && g_seen_method_info == method_info
        && g_seen_four[0] == 1 && g_seen_four[1] == 2
        && g_seen_four[2] == 3 && g_seen_four[3] == 4,
        "adapter appends MethodInfo* after four register-filled arguments");

    il2utils::resolved_method<four_arg_managed_sig> already_managed{
        static_cast<four_arg_managed_sig>(managed_four), method_info};
    check(already_managed(5, 6, 7, 8, method_info) == 8765 && g_seen_method_info == method_info,
        "adapter does not duplicate an explicitly declared MethodInfo*");

    il2utils::resolved_method<value_sig> value{managed_value, method_info};
    check(value(41) == 42 && g_seen_method_info == method_info,
        "adapter preserves a primitive return value");

    il2utils::resolved_method<pair_sig> pair{
        static_cast<six_ints (*)(six_ints, const MethodInfo*)>(managed_pair), method_info};
    const six_ints pair_result = pair(six_ints{{1, 2, 3, 4, 5, 6}});
    check(g_seen_method_info == method_info
        && pair_result.v[0] == 4 && pair_result.v[1] == 5
        && pair_result.v[2] == 6 && pair_result.v[3] == 7
        && pair_result.v[4] == 8 && pair_result.v[5] == 9,
        "adapter preserves the compiler's struct-return ABI");

    il2utils::resolved_method<void (*)(int)> void_call{
        static_cast<void (*)(int, const MethodInfo*)>(managed_void), method_info};
    void_call(17);
    check(g_seen_method_info == method_info && g_seen_four[0] == 17,
        "adapter supports void calls");

    il2utils::resolved_method<value_sig> missing;
    check(!missing && static_cast<value_sig>(missing) == nullptr,
        "unresolved adapter remains null-checkable");

    MethodInfo cached_mi{};
    cached_mi.methodPointer = reinterpret_cast<Il2CppMethodPointer>(&managed_four);
    const auto bound = il2utils::bind_method<four_arg_sig>(&cached_mi);
    check(bound(2, 3, 4, 5) == 5432 && g_seen_method_info == &cached_mi,
        "bind_method wraps a cached MethodInfo* and forwards it as the hidden trailing arg");
    MethodInfo null_ptr_mi{};
    check(!il2utils::bind_method<four_arg_sig>(nullptr)
        && !il2utils::bind_method<four_arg_sig>(&null_ptr_mi),
        "bind_method on null MethodInfo or null methodPointer yields an empty adapter");

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
