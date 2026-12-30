#include "common.h"
#include "AntiAfkModule.h"
#include "../../config/PublishedCheckboxValue.h"
#include "../../il2cpp/il2utils.h"
#include "../../util/logger.h"
#include <atomic>

namespace anti_afk_detail
{
    // The published state of the toggle. The CheckboxValue's own value_ is a
    // plain bool written on the render thread, and the detours below run on the
    // game's own thread, so the two are not allowed to share it.
    // PublishedCheckboxValue writes this on every path that can change it.
    std::atomic<bool> enabled{false};

    // True once both hooks are installed. Until then the detours forward, so a
    // half-installed pair can never swallow a quit the feature did not
    // actually disable.
    std::atomic<bool> ready{false};

    // Set once a detour has been reached with the toggle on, and cleared again
    // when the toggle goes off. One line per enable, not one per attempt.
    std::atomic<bool> announced{false};

    using Quit = void (*)(Il2CppObject*, const MethodInfo*);
    Quit original_try_quit = nullptr;
    Quit original_quit = nullptr;

    // The single decision, in one place, so the two detours cannot drift
    // apart: they differ only in which original they fall through to.
    //
    // The re-arm is here rather than in the toggle because the toggle has no
    // change notification of its own: the detours are reached on every AFK
    // attempt whatever the toggle says, so "the player turned it off" is
    // observed here.
    bool should_suppress(const bool on, const bool hooks_ready)
    {
        if (!hooks_ready || !on)
        {
            announced.store(false, std::memory_order_relaxed);
            return false;
        }
        if (!announced.exchange(true, std::memory_order_relaxed))
        {
            logger::info("anti-afk: AFKMonitor reached with the toggle on -- the warning and the "
                "shutdown are suppressed");
        }
        return true;
    }

    void try_quit(Il2CppObject* self, const MethodInfo* method)
    {
        // The whole of the AFK shutdown lives behind these two calls, and
        // TryQuitApplication is the only one the monitor itself reaches.
        // Returning without calling the original is the whole feature: the
        // error window never opens, so the ACCEPT button that quits is never
        // created either.
        if (self && should_suppress(enabled.load(std::memory_order_relaxed),
                ready.load(std::memory_order_relaxed)))
            return;
        original_try_quit(self, method);
    }

    void quit(Il2CppObject* self, const MethodInfo* method)
    {
        // No caller for this one in this build -- see the header -- but it is
        // the obvious second quit path, so it is covered too.
        if (self && should_suppress(enabled.load(std::memory_order_relaxed),
                ready.load(std::memory_order_relaxed)))
            return;
        original_quit(self, method);
    }

    // The method has to be exactly this: an instance method on this class,
    // taking no arguments, returning void. Anything else means the build has
    // changed shape, and calling it anyway would be calling an incompatible
    // method.
    bool valid(const MethodInfo* method, const Il2CppClass* klass)
    {
        return method && method->klass == klass && method->methodPointer
            && !(method->flags & 0x10) && method->parameters_count == 0
            && method->return_type && !method->return_type->byref
            && method->return_type->type == IL2CPP_TYPE_VOID;
    }
}

AntiAfkModule::AntiAfkModule() : Module("Anti-AFK", RaidDashboard, "anti_afk_mod")
{
    conf(new PublishedCheckboxValue(false, "anti_afk_prevent_shutdown_cb", anti_afk_detail::enabled));
}

void AntiAfkModule::init()
{
    using namespace anti_afk_detail;

    const auto* image = il2utils::resolve_image("Assembly-CSharp.dll");
    const auto* klass = il2utils::resolve_class(image, "EFT", "AFKMonitor");
    if (!klass) {
        logger::warn("anti-afk: EFT.AFKMonitor not found; the toggle will do nothing this session");
        return;
    }
    // DEFERRED: AFKMonitor is not initialized at boot, so the synchronous
    // resolve+validate+install below FAILed ("incompatible AFKMonitor API") and
    // disabled the toggle for the session. Re-run the whole install the moment
    // the class initializes, then re-enable the card.
    il2utils::resolve_when_initialized(klass, [this, klass]() {
        const auto* attempt = il2utils::resolve_method(klass, "TryQuitApplication", 0);
        const auto* shutdown = il2utils::resolve_method(klass, "QuitApplication", 0);
        // The historical dump supplies names and signatures only. Resolve this
        // build's methods at runtime and reject aliases or changed signatures;
        // never use RVAs.
        if (!valid(attempt, klass) || !valid(shutdown, klass)
            || attempt->methodPointer == shutdown->methodPointer) {
            logger::warn("anti-afk: incompatible AFKMonitor API; the toggle will do nothing");
            return;
        }
        // Only the AFK monitor's warning and shutdown paths are intercepted.
        // Start/Stop, cancellation, normal exits and network handling stay intact.
        il2utils::hook_method(klass, "TryQuitApplication", 0, &try_quit, &original_try_quit);
        il2utils::hook_method(klass, "QuitApplication", 0, &quit, &original_quit);
        available_ = original_try_quit && original_quit;
        ready.store(available_, std::memory_order_relaxed);
        if (!available_) {
            logger::warn("anti-afk: hook installation incomplete; the feature is disabled");
            return;
        }
        logger::info(std::string("anti-afk: hooked ") + (klass->name ? klass->name : "(unnamed)")
            + "::TryQuitApplication and ::QuitApplication; the toggle is off by default");
    });
}

void AntiAfkModule::draw_menu_extra()
{
    if (!available_)
        ImGui::TextWrapped("%s", i18n::tr("anti_afk_unavailable_inf").c_str());
    else
        ImGui::TextWrapped("%s", i18n::tr("anti_afk_help_inf").c_str());
}
