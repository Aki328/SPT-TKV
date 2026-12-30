#include "common.h"
#include <cstring>
#include <iterator>
#include "GameBackgroundModule.h"
#include "../../il2cpp/il2utils.h"
#include "../../util/tracy_bridge.h"
#include "../../util/logger.h"
#include "../game_state.h"

namespace game_background_detail {
    // The labels are the option names of EFT.EEnvironmentUIType, in the order
    // the enum declares them. The numeric constants are NOT hard-coded: they
    // are read from the live metadata below, because an enum's ordinals are a
    // property of the build and a build can add a background in the middle.
    //
    // Index 0 is the sentinel meaning "leave the background alone", so it
    // carries no enum name.
    constexpr const char* labels[] = {
        "Game default (restore previous)",
        "Factory", "Woods", "Laboratory", "The Unheard Edition",
        "Cyber", "Miami",
        "Ending: And Survived", "Ending: In the Darkness",
        "Ending: Didn't Escape from Yourself", "Ending: For Humanity",
        "Seasonal birthday"
    };
    // The static const fields of EFT.EEnvironmentUIType, one per entry above
    // from index 1 on. These are the names the C# compiler emits for the enum
    // members, and they are stable across builds; the VALUES are not.
    constexpr const char* enum_names[] = {
        nullptr,
        "FactoryEnvironmentUiType", "WoodEnvironmentUiType",
        "LaboratoryEnvironmentUiType", "TheUnheardEditionEnvironmentUiType",
        "CyberEnvironmentUiType", "MiamiEnvironmentUiType",
        "EndingAndSurvivedEnvironmentUiType", "EndingInTheDarknessEnvironmentUiType",
        "EndingDidntEscapeFromYourselfEnvironmentUiType", "EndingForHumanityEnvironmentUiType",
        "SeasonalBDEnvironmentUiType"
    };
    static_assert(std::size(labels) == std::size(enum_names));

    class BackgroundSelectValue final : public SelectValue {
      public:
        explicit BackgroundSelectValue(std::atomic<int>& published)
            : SelectValue(0, labels, std::size(labels), "game_background_select_cb", false), published_(published) {}
        void draw() override {
            SelectValue::draw();
            published_.store(get_value(), std::memory_order_relaxed);
        }
        // set_value() is the "reset to default" path (the gutter affordance
        // writes get_default() through set(), but a hotkey or a program that
        // writes the value directly goes through here) and NOT publishing it
        // would leave the published selection disagreeing with the widget.
        void set_value(int v) override {
            SelectValue::set_value(v);
            published_.store(get_value(), std::memory_order_relaxed);
        }
        void set(const std::string& value) override {
            SelectValue::set(value);
            published_.store(get_value(), std::memory_order_relaxed);
        }
      private:
        std::atomic<int>& published_;
    };

    template<class T>
    T field_value(Il2CppObject* object, const FieldInfo* field) {
        T value{};
        if (object && field && field->offset >= static_cast<int>(sizeof(Il2CppObject)))
            memcpy(&value, reinterpret_cast<const char*>(object) + field->offset, sizeof(T));
        return value;
    }

    bool callable(const MethodInfo* method) {
        return method && method->methodPointer;
    }

    // A generic singleton's accessor must receive ITS OWN inflated MethodInfo.
    // The game's own call site passes a null there (GameSettingsTab's
    // disassembly, line 52-55, sets r8 to 0), which works for the inflated
    // method because the generic context is already baked into it -- but a null
    // loses the context for the GENERIC DEFINITION, where it can return
    // another singleton or fault. Passing the MethodInfo we resolved is
    // correct in both cases.
    Il2CppObject* existing_instance(const MethodInfo* instantiated, const MethodInfo* instance) {
        if (!il2utils::bind_method<bool (*)(const MethodInfo*)>(instantiated)(instantiated))
            return nullptr;
        return il2utils::bind_method<Il2CppObject* (*)(const MethodInfo*)>(instance)(instance);
    }
}

GameBackgroundModule::GameBackgroundModule()
    : Module("Game Background", Visuals, "game_background_mod"),
      background_(conf(new game_background_detail::BackgroundSelectValue(selection_))),
      apply_(conf(new ActionRowValue([this] { retry_.store(true, std::memory_order_relaxed); }, "game_background_apply_btn"))) {}

void GameBackgroundModule::draw_menu_extra() {
    ImGui::TextWrapped("%s", i18n::tr(status_.load(std::memory_order_relaxed)).c_str());
    ImGui::TextWrapped("%s", i18n::tr("game_background_help_inf").c_str());
}

void GameBackgroundModule::resolve_api() {
    using namespace game_background_detail;
    if (resolved_) return;
    resolved_ = true;
    auto* image = il2utils::resolve_image("Assembly-CSharp.dll");
    environment_class_ = il2utils::resolve_class(image, "EFT.UI", "EnvironmentUI");
    type_class_ = il2utils::resolve_class(image, "EFT", "EEnvironmentUIType");
    if (!environment_class_ || !type_class_ || !environment_class_->parent) return;
    // MonoBehaviourSingleton<EnvironmentUI>. In IL2CPP an inflated generic
    // class is a class of its own, and it is this one -- not MonoBehaviour --
    // that carries get_Instance and get_Instantiated.
    instantiated_ = il2utils::resolve_method(environment_class_->parent, "get_Instantiated", 0);
    instance_ = il2utils::resolve_method(environment_class_->parent, "get_Instance", 0);
    set_environment_ = il2utils::resolve_method(environment_class_, "SetEnvironmentAsync", 1);
    current_ = il2utils::resolve_field(environment_class_, "_currentEnvironmentUiType");
    loading_ = il2utils::resolve_field(environment_class_, "_loadingEnvironmentUiType");
    main_screen_ = il2utils::resolve_field(environment_class_, "_isMainScreen");
    visible_ = il2utils::resolve_field(environment_class_, "_lastVisibleStateEnvironment");
    environments_ = il2utils::resolve_field(environment_class_, "_environments");
    native_ptr_ = il2utils::resolve_field(environment_class_, "m_CachedPtr");
    available_ = callable(instantiated_) && callable(instance_) && callable(set_environment_)
        && current_ && loading_ && main_screen_ && visible_ && environments_ && native_ptr_;
    if (!available_) logger::warn("game background: this build's EnvironmentUI API is unavailable");
}

bool GameBackgroundModule::scene_available(Il2CppObject* environment, int type) const {
    using namespace game_background_detail;
    auto* scenes = field_value<Il2CppArray*>(environment, environments_);
    if (!scenes || scenes->max_length == 0 || scenes->max_length > 128) return false;
    auto** entries = reinterpret_cast<Il2CppObject**>(&scenes->data);
    for (uintptr_t i = 0; i < scenes->max_length; ++i) {
        auto* entry = entries[i];
        if (!entry || !entry->klass) continue;
        const auto* type_field = il2utils::resolve_field(entry->klass, "Type");
        const auto* scene_field = il2utils::resolve_field(entry->klass, "SceneName");
        if (!type_field || !scene_field || field_value<int>(entry, type_field) != type) continue;
        auto* scene = field_value<Il2CppString*>(entry, scene_field);
        return scene && scene->length > 0;
    }
    return false;
}

void GameBackgroundModule::application_update() {
    TA_ZONE_N("GameBackgroundModule::application_update");
    using namespace game_background_detail;
    const auto now = GetTickCount64();
    if (now < next_poll_) return;
    next_poll_ = now + 250;
    const int selection = selection_.load(std::memory_order_relaxed);
    if (selection < 0 || selection >= static_cast<int>(std::size(enum_names))) return;
    const bool retry = retry_.exchange(false, std::memory_order_relaxed);
    if (selection != last_selection_ || retry) {
        last_selection_ = selection;
        dirty_ = true;
    }
    if (selection == 0 && original_ < 0 && !awaiting_) {
        dirty_ = false;
        status_.store("game_background_default_inf", std::memory_order_relaxed);
        return;
    }
    if (game_state::is_in_raid) {
        was_visible_ = false;
        status_.store("game_background_waiting_inf", std::memory_order_relaxed);
        return;
    }
    if (retry && !available_) resolved_ = false;
    resolve_api();
    if (!available_) {
        status_.store("game_background_unavailable_inf", std::memory_order_relaxed);
        return;
    }
    auto* environment = existing_instance(instantiated_, instance_);
    if (!environment || !field_value<void*>(environment, native_ptr_)) {
        was_visible_ = false;
        status_.store("game_background_waiting_inf", std::memory_order_relaxed);
        return;
    }
    if (owner_ != environment) {
        owner_ = environment;
        original_ = -1;
        awaiting_ = false;
        dirty_ = selection != 0;
        was_visible_ = false;
    }
    const bool visible = field_value<bool>(environment, main_screen_)
        && field_value<bool>(environment, visible_);
    if (!visible) {
        was_visible_ = false;
        status_.store("game_background_waiting_inf", std::memory_order_relaxed);
        return;
    }
    if (!was_visible_ && selection != 0) dirty_ = true;
    was_visible_ = true;

    // Nullable<EEnvironmentUIType> begins with Nullable<T>.hasValue. Read only
    // that flag, never the generic value offset from an uninstantiated dump.
    const bool loading = field_value<bool>(environment, loading_);
    const int current = field_value<int>(environment, current_);
    if (awaiting_) {
        if (!loading && current == requested_type_) {
            awaiting_ = false;
            if (selection == 0 && requested_type_ == original_) original_ = -1;
            status_.store("game_background_ready_inf", std::memory_order_relaxed);
        } else if (now - requested_at_ >= 30000) {
            awaiting_ = false;
            // Keep any newer selection queued while this request was loading.
            // Without a new choice dirty_ is already false, so a failed scene
            // never turns into an automatic retry loop.
            status_.store("game_background_failed_inf", std::memory_order_relaxed);
            logger::warn("game background: scene load did not complete within 30 seconds");
        } else {
            status_.store("game_background_loading_inf", std::memory_order_relaxed);
            return;
        }
    }
    if (!dirty_) return;
    if (loading) {
        status_.store("game_background_loading_inf", std::memory_order_relaxed);
        return;
    }
    dirty_ = false;
    int target = original_;
    if (selection != 0) {
        auto* enum_field = il2utils::resolve_field(type_class_, enum_names[selection]);
        if (!enum_field) {
            status_.store("game_background_missing_inf", std::memory_order_relaxed);
            logger::warn(std::string("game background: EFT.EEnvironmentUIType has no member named ")
                + enum_names[selection]);
            return;
        }
        target = -1;
        // An enum member is a literal field, and Unity's Field::StaticGetValue
        // routes a literal to GetDefaultFieldValue -- the constant out of the
        // metadata blob -- rather than to the static field storage. So this
        // reads the real number instead of assuming the enum's ordinal. This is
        // already observe-only: the literal branch reads metadata and never runs
        // Class::SetupFields, so there is no force-init to race the game's lazy
        // class init (unlike a non-literal static field read, which must go
        // through il2cpp_class_static_fields + memcpy instead).
        il2cpp::il2cpp_field_static_get_value(enum_field, &target);
    }
    if (target < 0) {
        status_.store("game_background_default_inf", std::memory_order_relaxed);
        return;
    }
    if (!scene_available(environment, target)) {
        status_.store("game_background_missing_inf", std::memory_order_relaxed);
        logger::warn("game background: no scene in the menu catalogue for environment type "
            + std::to_string(target));
        return;
    }
    if (selection != 0 && original_ < 0) original_ = current;
    if (current == target) {
        if (selection == 0) original_ = -1;
        status_.store("game_background_ready_inf", std::memory_order_relaxed);
        return;
    }
    const auto set = il2utils::bind_method<Il2CppObject* (*)(Il2CppObject*, int, const MethodInfo*)>(set_environment_);
    // The Task the call returns is not kept. The game's own settings screen
    // awaits it; we cannot, and we do not need to: the state machine is rooted
    // by the scheduler from inside SetEnvironmentAsync, and the two fields
    // above are how the completion is observed.
    Il2CppObject* task = set(environment, target, set_environment_);
    if (!task) {
        status_.store("game_background_failed_inf", std::memory_order_relaxed);
        logger::warn("game background: the game returned no task for the environment request");
        return;
    }
    requested_type_ = target;
    requested_at_ = now;
    awaiting_ = true;
    status_.store("game_background_loading_inf", std::memory_order_relaxed);
    logger::info("Game background: requested environment type " + std::to_string(target));
}
