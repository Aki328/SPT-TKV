#include "common.h"
#include "HideoutGymModule.h"
#include "../../config/PublishedCheckboxValue.h"
#include "../../il2cpp/il2utils.h"
#include "../../util/logger.h"
#include <atomic>

namespace hideout_gym_detail
{
    // The published state of the toggle. The CheckboxValue's own value_ is a
    // plain bool on the render thread's side, and the hook below runs on the
    // game thread, so the two are not allowed to share it. PublishedCheckboxValue
    // writes this on every path that can change the toggle.
    std::atomic<bool> enabled{false};

    // Set once the detour has been reached with the toggle ON, and cleared
    // again when the toggle goes off. One line per enable, not one per QTE:
    // the line is the answer to "is the hook reached at all", and a QTE that
    // fires ten times must not bury the log.
    std::atomic<bool> announced{false};

    // System.Threading.CancellationToken contains one CancellationTokenSource
    // reference, so it is an 8-byte struct passed in a register. The layout
    // below is the ABI, not a description of the managed type.
    struct CancellationToken {
        Il2CppObject* source;
    };

    // The native shape of ShrinkingCircleQTE.Finish:
    //   Task Finish(bool success, CancellationToken cancellationToken)
    // rcx = this, dl = success, r8 = the token, r9 = the hidden MethodInfo.
    // The MethodInfo is not optional -- a managed method's native signature
    // always ends in it, and a call that omits it leaves a leftover in the
    // register a shared-generic callee then dereferences as its own.
    using Finish = Il2CppObject* (*)(Il2CppObject*, bool, CancellationToken, const MethodInfo*);
    Finish original_finish = nullptr;

    Il2CppObject* finish(Il2CppObject* self, bool success, CancellationToken token, const MethodInfo* method)
    {
        const bool on = enabled.load(std::memory_order_relaxed);
        if (self && on)
        {
            if (!announced.exchange(true, std::memory_order_relaxed))
            {
                logger::info("hideout gym: ShrinkingCircleQTE.Finish reached with the toggle on -- "
                    "forcing success.");
            }
            success = true;
        }
        else if (!on)
        {
            // Re-arm the one-shot log, so the NEXT enable announces again.
            // The detour is reached on every QTE whatever the toggle says, so
            // this is where the "the player turned it off" observation comes
            // from -- which is the only way a once-per-enable line is possible
            // without the toggle having a change notification of its own.
            announced.store(false, std::memory_order_relaxed);
        }
        // Finish sets _isSuccess and paints the green images from this
        // argument, and it also owns the game's animation, delay, callbacks,
        // Task and cancellation token. All of that is preserved by forwarding
        // the call rather than reimplementing it.
        return original_finish(self, success, token, method);
    }

    // Type equality, as Unity itself defines it: Il2CppTypeCompare.cpp:21-35
    // compares the type tag, then byref, then -- for a class or a value type --
    // the metadata type handle. Anything looser would accept a build whose
    // signature has changed, and the detour above has a hard-coded ABI.
    bool same_type(const Il2CppType* actual, const Il2CppType* expected)
    {
        return actual && expected && !actual->byref && actual->type == expected->type
            && actual->data.typeHandle == expected->data.typeHandle;
    }
}

HideoutGymModule::HideoutGymModule() : Module("Hideout Gym", ProfileEditor, "hideout_gym_mod")
{
    conf(new PublishedCheckboxValue(false, "hideout_gym_always_green_cb", hideout_gym_detail::enabled));
}

void HideoutGymModule::init()
{
    using namespace hideout_gym_detail;

    const auto* image = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!image) {
        logger::warn("hideout gym: Assembly-CSharp.dll not resolved; the toggle will do nothing this session");
        return;
    }
    const auto* klass = il2utils::resolve_class(image, "EFT.Hideout", "ShrinkingCircleQTE");
    if (!klass) {
        logger::warn("hideout gym: EFT.Hideout.ShrinkingCircleQTE not found; "
            "the toggle will do nothing this session");
        return;
    }

    // DEFERRED: ShrinkingCircleQTE is not initialized at boot, so the
    // synchronous resolve+validate+install FAILed ("incompatible API") and
    // disabled the toggle for the session. Re-run the whole install the moment
    // the class initializes, then re-enable the card.
    il2utils::resolve_when_initialized(klass, [this, klass]() {
        const auto* method = il2utils::resolve_method(klass, "Finish", 2);
        const auto* core = il2utils::resolve_image("mscorlib.dll");
        const auto* token_class = il2utils::resolve_class(core, "System.Threading", "CancellationToken");
        const auto* task_class = il2utils::resolve_class(core, "System.Threading.Tasks", "Task");

        // Reject a changed signature instead of calling an incompatible build's
        // method: the detour's ABI is hard-coded, so a build that moved the
        // CancellationToken or changed the return type has to be refused rather
        // than called.
        //
        // 0x10 is MethodAttributes::Static. Finish is an instance method, and a
        // static one would put the arguments in different registers.
        if (!method || !method->methodPointer || (method->flags & 0x10) || method->parameters_count != 2
            || !method->parameters || !method->parameters[0] || method->parameters[0]->byref
            || method->parameters[0]->type != IL2CPP_TYPE_BOOLEAN
            || !token_class || !task_class
            || !same_type(method->parameters[1], &token_class->byval_arg)
            || !same_type(method->return_type, &task_class->byval_arg))
        {
            logger::warn("hideout gym: incompatible ShrinkingCircleQTE.Finish API; the toggle will do nothing");
            return;
        }

        il2utils::hook_method(klass, "Finish", 2, &finish, &original_finish);
        available_ = original_finish != nullptr;
        if (!available_) {
            logger::warn("hideout gym: failed to install the Finish hook; the toggle will do nothing");
            return;
        }
        logger::info(std::string("hideout gym: hooked ") + (klass->name ? klass->name : "(unnamed)")
            + "::Finish; forcing its success argument turns the minigame green on every edge, "
            "the timeout included");
    });
}

void HideoutGymModule::draw_menu_extra()
{
    if (!available_)
        ImGui::TextWrapped("%s", i18n::tr("hideout_gym_unavailable_inf").c_str());
    else
        ImGui::TextWrapped("%s", i18n::tr("hideout_gym_help_inf").c_str());
}
