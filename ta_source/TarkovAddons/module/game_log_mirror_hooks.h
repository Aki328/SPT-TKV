#pragma once
//
// game_log_mirror_hooks -- mirror UnityEngine.Debug.LogError / LogException into
// game_log_mirror's ring. Read game_log_mirror.h first: it says why this exists
// and why `Debug.Log` is deliberately not hooked.
//
// This half needs IL2CPP and is therefore NOT compiled by the harness. It holds
// no logic beyond "turn a managed argument into a std::string and push it"; the
// ring, the truncation and the reporting all live in the pure header.
//
// TWO STRINGIFIERS, NOT ONE, and the split is the safety property.
//
// `Debug.LogError(object)` takes an `object`, so the argument can be anything.
// `Debug.LogException(System.Exception)` takes a `System.Exception`. Calling
// `Exception.ToString`'s methodPointer on an arbitrary object invokes an
// override against a `this` that is not that class -- exactly the
// wrong-type-through-a-right-pointer fault this tree has already paid for
// (see Il2CppObjectInstance.h on the call-through-null crash). So:
//
//   describe_argument()  -- object.  A System.String is read as a string; ANY
//                          other type is reported as "<TypeName>" and nothing is
//                          called on it. System.String is final, so the class
//                          pointer comparison is exact, not a heuristic.
//   describe_exception() -- Exception. `ToString()` IS declared on Exception, so
//                          resolve_method on Exception's own class finds it
//                          (il2cpp_class_get_method_from_name searches ONE
//                          class's own method array -- exports.h:26).
//
// The install line reports EVERY one of those resolutions separately, because
// "no warning appeared" is not evidence that a hook took, and a mirror that
// captured nothing must say so rather than look healthy.

#include "game_log_mirror.h"

#include <atomic>
#include <string>

#include "../il2cpp/Il2CppObjectInstance.h"
#include "../il2cpp/il2utils.h"
#include "../util/logger.h"

// Static methods, so the signature is (args..., MethodInfo*). LogError has a
// 1-arg and a 2-arg overload (the second takes a context Object) and
// LogErrorFormat takes (string, params object[]) -- hook_method resolves by
// name AND argc, and the argc-1 LogError is the one we want, so an exact-argc
// resolve is the whole reason this compiles rather than silently binding the
// format overload.
using debug_log_one_arg_sig = void (*)(Il2CppObject*, const MethodInfo*);

inline debug_log_one_arg_sig o_debug_log_error = nullptr;
inline debug_log_one_arg_sig o_debug_log_exception = nullptr;

inline const Il2CppClass* g_mirror_string_class = nullptr;
inline Il2CppString* (*g_mirror_exception_to_string)(Il2CppObject*, const MethodInfo*) = nullptr;

namespace game_log_mirror_hooks {

inline std::string describe_argument(Il2CppObject* message)
{
    if (!message)
        return "<null>";
    // Exact: System.String is sealed, so `klass == System.String` is the whole
    // test. A duck-type check ("does length look sane?") would be a guess that
    // can read a non-string's fields, which is the failure mode this file is
    // shaped to avoid.
    if (g_mirror_string_class && message->klass == g_mirror_string_class)
        return il2utils::conv_string(reinterpret_cast<const Il2CppString*>(message));
    return std::string("<") + (message->klass && message->klass->name ? message->klass->name : "?") +
        " object>";
}

inline std::string describe_exception(Il2CppObject* exception)
{
    if (!exception)
        return "<null exception>";
    if (g_mirror_exception_to_string)
    {
        if (Il2CppString* text = g_mirror_exception_to_string(exception, nullptr))
            return il2utils::conv_string(text);
        return "<Exception.ToString() returned null>";
    }
    return "<Exception.ToString unresolved -- type only: " +
        std::string(exception->klass && exception->klass->name ? exception->klass->name : "?") + ">";
}

inline void hk_debug_log_error(Il2CppObject* message, const MethodInfo* method)
{
    // Record BEFORE forwarding. Nothing in this hook may log: logger:: takes a
    // mutex and writes a file, and `Debug.LogError` is a game call we do not
    // control the frequency of.
    game_log_mirror::push(game_log_mirror::kind::error, describe_argument(message));
    if (o_debug_log_error)
        o_debug_log_error(message, method);
}

inline void hk_debug_log_exception(Il2CppObject* exception, const MethodInfo* method)
{
    game_log_mirror::push(game_log_mirror::kind::exception_, describe_exception(exception));
    if (o_debug_log_exception)
        o_debug_log_exception(exception, method);
}

inline const char* yes_no(const bool v)
{
    return v ? "ok" : "MISSING";
}

inline void install()
{
    // One-shot, and the guard is set before any resolution so a half-installed
    // mirror cannot be re-entered from two module inits in the same frame.
    static std::atomic<bool> g_install_attempted{false};
    if (g_install_attempted.exchange(true))
        return;

    const Il2CppImage* unity_core = il2utils::resolve_image("UnityEngine.CoreModule.dll");
    const Il2CppClass* debug_class =
        unity_core ? il2utils::resolve_class(unity_core, "UnityEngine", "Debug") : nullptr;

    // mscorlib is the IL2CPP name for the System assembly. If it is spelled
    // differently on a future build, resolve_image warns and returns null, and
    // the install line below says string_class=MISSING rather than leaving the
    // mirror quietly reporting "<String object>" for every message.
    const Il2CppImage* mscorlib = il2utils::resolve_image("mscorlib.dll");
    g_mirror_string_class = mscorlib ? il2utils::resolve_class(mscorlib, "System", "String") : nullptr;
    const Il2CppClass* exception_class =
        mscorlib ? il2utils::resolve_class(mscorlib, "System", "Exception") : nullptr;
    if (exception_class)
    {
        g_mirror_exception_to_string = il2utils::get_method<Il2CppString* (*)(Il2CppObject*, const MethodInfo*)>(
            exception_class, "ToString", 0, /*log_fail=*/false, /*allow_any_argc=*/false);
    }

    if (debug_class)
    {
        // hook_method writes through the ADDRESS of the trampoline slot, and
        // leaves it untouched (null, here) on any failure -- which is what the
        // install line reads back.
        il2utils::hook_method_deferred(debug_class, "LogError", 1, hk_debug_log_error, &o_debug_log_error);
        il2utils::hook_method_deferred(debug_class, "LogException", 1, hk_debug_log_exception, &o_debug_log_exception);
    }

        logger::debug("game-mirror: Debug.LogError={} Debug.LogException={} "
            "System.String={} Exception.ToString={} ring={} max_chars={}"
            " | Debug.Log is NOT hooked (chatter; every entry costs a transcode + alloc on a frame path)."
            " Player.log is not read -- this is the game's own Debug output mirrored into ours.",
            yes_no(o_debug_log_error != nullptr), yes_no(o_debug_log_exception != nullptr),
            yes_no(g_mirror_string_class != nullptr),
            yes_no(g_mirror_exception_to_string != nullptr),
            game_log_mirror::kRingCapacity, game_log_mirror::kMaxEntryChars);
}

} // namespace game_log_mirror_hooks