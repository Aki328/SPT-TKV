#include "common.h"
#include "ProfileModifiersModule.h"
#include "../../config/PublishedCheckboxValue.h"
#include "../../util/logger.h"
#include "../../gui/menu/imgui_addons.h"
#include "../auto_pve_policy.h"

#include <atomic>

namespace auto_pve_detail {
    std::atomic<bool> enabled{auto_pve::kDefaultEnabled};
    std::atomic<bool> hooks_ready{false};
    std::atomic<bool> selection_started{false};
    std::atomic<bool> unavailable_announced{false};
    std::atomic<bool> redirection_announced{false};

    using Show = void (*)(Il2CppObject*, Il2CppObject*, const MethodInfo*);
    using Submit = void (*)(Il2CppObject*, int, Il2CppObject*, const MethodInfo*);
    using RecreateBackend = Il2CppObject* (*)(Il2CppObject*, int, bool, bool, const MethodInfo*);

    Show original_show = nullptr;
    Submit original_submit = nullptr;
    RecreateBackend original_recreate_backend = nullptr;
    const MethodInfo* submit_method = nullptr;
    FieldInfo* startup_flow_field = nullptr;
    FieldInfo* data_field = nullptr;
    FieldInfo* status_field = nullptr;

    bool same_type(const Il2CppType* actual, const Il2CppClass* expected) {
        return actual && expected && !actual->byref && actual->type == expected->byval_arg.type
            && actual->data.typeHandle == expected->byval_arg.data.typeHandle;
    }

    bool instance_void(const MethodInfo* method, const Il2CppClass* owner, const int args) {
        return method && method->klass == owner && method->methodPointer
            && !(method->flags & 0x10) && method->parameters_count == args
            && (args == 0 || method->parameters)
            && method->return_type && !method->return_type->byref
            && method->return_type->type == IL2CPP_TYPE_VOID;
    }

    bool instance_returning(const MethodInfo* method, const Il2CppClass* owner,
        const int args, const Il2CppClass* return_class) {
        return method && method->klass == owner && method->methodPointer
            && !(method->flags & 0x10) && method->parameters_count == args
            && (args == 0 || method->parameters)
            && same_type(method->return_type, return_class);
    }

    template <typename T>
    T read_field(Il2CppObject* object, const FieldInfo* field) {
        if (!object || !field || field->offset <= 0) return T{};
        return *reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(object) + field->offset);
    }

    void announce_unavailable(const char* reason) {
        if (!unavailable_announced.exchange(true, std::memory_order_relaxed))
            logger::warn(std::string("pve-only: ") + reason + "; leaving character selection open");
    }

    bool lock_active() {
        return enabled.load(std::memory_order_relaxed)
            && hooks_ready.load(std::memory_order_acquire);
    }

    Il2CppObject* pve_profile(Il2CppObject* controller, auto_pve::ProfileStatus& status) {
        status = auto_pve::ProfileStatus::Unknown;
        auto* data_object = read_field<Il2CppObject*>(controller, data_field);
        auto* profiles = reinterpret_cast<unity::dict<int, Il2CppObject*>*>(data_object);
        if (!profiles || !profiles->m_p_entries) return nullptr;

        auto* profile = profiles->get_value_by_key(static_cast<int>(auto_pve::GameMode::Pve));
        if (!profile) return nullptr;
        status = static_cast<auto_pve::ProfileStatus>(read_field<int>(profile, status_field));
        return profile;
    }

    void submit_locked(Il2CppObject* controller, int requested_mode,
        Il2CppObject* requested_profile, const MethodInfo* method) {
        if (!lock_active()) {
            original_submit(controller, requested_mode, requested_profile, method);
            return;
        }

        auto_pve::ProfileStatus status{};
        Il2CppObject* profile = pve_profile(controller, status);
        if (!profile || !auto_pve::allow_submission(true, status)) {
            announce_unavailable("the PvE profile is locked or unavailable");
            return;
        }

        constexpr int pve_mode = static_cast<int>(auto_pve::GameMode::Pve);
        if ((requested_mode != pve_mode || requested_profile != profile)
            && !redirection_announced.exchange(true, std::memory_order_relaxed))
            logger::info("pve-only: redirected character selection to the PvE profile");
        original_submit(controller, pve_mode, profile, method);
    }

    Il2CppObject* recreate_backend_locked(Il2CppObject* application, int requested_mode,
        bool force, bool show_loading_screen, const MethodInfo* method) {
        const auto requested = static_cast<auto_pve::GameMode>(requested_mode);
        const int mode = static_cast<int>(auto_pve::locked_mode(lock_active(), requested));
        if (mode != requested_mode
            && !redirection_announced.exchange(true, std::memory_order_relaxed))
            logger::info("pve-only: redirected backend recreation to PvE");
        return original_recreate_backend(application, mode, force, show_loading_screen, method);
    }

    void show(Il2CppObject* screen, Il2CppObject* controller, const MethodInfo* method) {
        original_show(screen, controller, method);

        const bool on = lock_active();
        const bool startup_flow = read_field<bool>(controller, startup_flow_field);
        if (!on || !startup_flow || selection_started.load(std::memory_order_relaxed)) return;

        auto_pve::ProfileStatus status{};
        Il2CppObject* profile = pve_profile(controller, status);
        if (!profile) {
            announce_unavailable("no PvE profile slot was returned by the game");
            return;
        }

        if (!auto_pve::should_select(on, startup_flow, status)) {
            announce_unavailable("the PvE profile slot is locked or unavailable");
            return;
        }

        bool expected = false;
        if (!selection_started.compare_exchange_strong(expected, true, std::memory_order_relaxed)) return;

        logger::info("pve-only: selecting the PvE profile at startup");
        submit_locked(controller, static_cast<int>(auto_pve::GameMode::Pve), profile, submit_method);
    }
}

ProfileModifiersModule::ProfileModifiersModule(PlayerModule* player) : Module("Trader Editor", ProfileEditor, "trader_editor_mod"),
    player_(player),
    auto_select_pve(conf(new PublishedCheckboxValue(auto_pve::kDefaultEnabled, "auto_pve_startup_cb",
        auto_pve_detail::enabled))) {
    auto_select_pve->set_tooltip("auto_pve_startup_tip");
    // Drawn here next to its status line rather than by the automatic pass, so
    // the "unavailable" message sits directly under the switch it explains.
    auto_select_pve->set_hidden_in_owner_menu(true);
    if (!player_) return;
    profile_values_ = {
        player_->fence_rep_source, player_->fence_rep_amount,
        player_->add_fence_rep, player_->trader_select, player_->trader_rep_amount,
        player_->add_trader_rep};
    for (ConfigValue* value : profile_values_)
        value->set_hidden_in_owner_menu(true);
}

void ProfileModifiersModule::init() {
    using namespace auto_pve_detail;
    // EFT 1.2.5.48146 dump.cs names the three game-owned boundaries used here:
    // CharacterSelectionScreen.Show(controller),
    // CharacterSelectionScreenController.Submit(EGameMode, profileData), and
    // TarkovApplication.RecreateBackend(EGameMode, force, showLoadingScreen).
    // Resolve and validate this build's live metadata below. No RVA is carried
    // into the feature, and a changed signature disables the lock for the session.
    const auto* image = il2utils::resolve_image("Assembly-CSharp.dll");
    const auto* core = il2utils::resolve_image("mscorlib.dll");
    const auto* screen_class = il2utils::resolve_class(image, "EFT.UI", "CharacterSelectionScreen");
    const auto* controller_class = il2utils::resolve_class_nested(
        screen_class, "CharacterSelectionScreenController");
    const auto* application_class = il2utils::resolve_class(image, "EFT", "TarkovApplication");
    const auto* data_class = il2utils::resolve_class(image, "EFT", "CharacterSelectionDataResponse");
    const auto* profile_class = il2utils::resolve_class(image, "EFT", "CharacterSelectionProfileData");
    const auto* game_mode_class = il2utils::resolve_class(image, "", "EGameMode");
    const auto* status_class = il2utils::resolve_class(image, "EFT", "ECharacterSelectionProfileStatus");
    const auto* task_class = il2utils::resolve_class(core, "System.Threading.Tasks", "Task");

    // DEFERRED: the three hook classes (CharacterSelectionScreen, its nested
    // controller, TarkovApplication) and the field-owning ProfileData class are
    // not initialized at boot, so the synchronous resolve+validate+install FAILed
    // ("incompatible game-mode API") and disabled the setting for the session.
    // Re-run the whole install once the classes have initialized, then re-enable.
    // Registered on every class the resolve depends on, idempotently guarded by
    // hooks_ready, so the install completes when the LAST of them initializes
    // regardless of order.
    const auto try_install = [this, screen_class, controller_class, application_class,
                              profile_class, data_class, game_mode_class, status_class,
                              task_class]() {
        if (hooks_ready.load(std::memory_order_acquire)) return;

        const auto* show_method = il2utils::resolve_method(screen_class, "Show", 1);
        submit_method = il2utils::resolve_method(controller_class, "Submit", 2);
        const auto* recreate_backend_method = il2utils::resolve_method(
            application_class, "RecreateBackend", 3);
        startup_flow_field = il2utils::resolve_field(controller_class, "<StartupFlow>k__BackingField");
        data_field = il2utils::resolve_field(controller_class, "<Data>k__BackingField");
        status_field = il2utils::resolve_field(profile_class, "Status");

        const bool fields_valid = startup_flow_field && startup_flow_field->offset > 0
            && startup_flow_field->type && startup_flow_field->type->type == IL2CPP_TYPE_BOOLEAN
            && data_field && data_field->offset > 0 && same_type(data_field->type, data_class)
            && status_field && status_field->offset > 0 && same_type(status_field->type, status_class);
        const bool methods_valid = instance_void(show_method, screen_class, 1)
            && same_type(show_method->parameters[0], controller_class)
            && instance_void(submit_method, controller_class, 2)
            && same_type(submit_method->parameters[0], game_mode_class)
            && same_type(submit_method->parameters[1], profile_class)
            && instance_returning(recreate_backend_method, application_class, 3, task_class)
            && same_type(recreate_backend_method->parameters[0], game_mode_class)
            && recreate_backend_method->parameters[1]
            && !recreate_backend_method->parameters[1]->byref
            && recreate_backend_method->parameters[1]->type == IL2CPP_TYPE_BOOLEAN
            && recreate_backend_method->parameters[2]
            && !recreate_backend_method->parameters[2]->byref
            && recreate_backend_method->parameters[2]->type == IL2CPP_TYPE_BOOLEAN;
        if (!fields_valid || !methods_valid) {
            // Either a dependency class is still uninitialized (its deferred
            // registration will retry), or the build is genuinely incompatible.
            // Only warn and disable once every dependency has initialized and
            // the API still fails -- a not-yet-initialized class must not be
            // mistaken for an incompatible build.
            const bool all_initialized =
                il2cpp::il2cpp_class_initialized_observe(screen_class)
                && il2cpp::il2cpp_class_initialized_observe(controller_class)
                && il2cpp::il2cpp_class_initialized_observe(application_class)
                && il2cpp::il2cpp_class_initialized_observe(profile_class);
            if (all_initialized) {
                logger::warn("pve-only: incompatible game-mode API; the setting is disabled this session");
                auto_select_pve->set_disabled(true);
            }
            return;
        }

        il2utils::hook_method(controller_class, "Submit", 2, &submit_locked, &original_submit);
        il2utils::hook_method(application_class, "RecreateBackend", 3,
            &recreate_backend_locked, &original_recreate_backend);
        il2utils::hook_method(screen_class, "Show", 1, &show, &original_show);
        auto_pve_available_ = original_show && original_submit && original_recreate_backend;
        if (!auto_pve_available_) {
            logger::warn("pve-only: failed to install every game-mode hook; the setting is disabled this session");
            auto_select_pve->set_disabled(true);
            return;
        }
        hooks_ready.store(true, std::memory_order_release);
        logger::info("pve-only: startup, character-selection, and backend-switch hooks installed; "
            "the setting defaults on");
    };

    il2utils::resolve_when_initialized(screen_class, try_install);
    il2utils::resolve_when_initialized(controller_class, try_install);
    il2utils::resolve_when_initialized(application_class, try_install);
    il2utils::resolve_when_initialized(profile_class, try_install);
}

[[nodiscard]] bool ProfileModifiersModule::draw_menu_extra_before_values() const { return true; }

void ProfileModifiersModule::draw_menu_extra() {
    for (ConfigValue* value : profile_values_)
        if (value) value->draw();
    // The PvE-force switch, moved from the Raid Dashboard card, drawn here so the
    // "unavailable" status line sits directly under it.
    if (auto_select_pve)
        auto_select_pve->draw();
    if (!auto_pve_available_)
        imgui_addons::status_line(i18n::tr("auto_pve_unavailable_inf"));
}
