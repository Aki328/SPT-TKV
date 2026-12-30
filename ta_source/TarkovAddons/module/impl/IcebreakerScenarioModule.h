#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>

#include <imgui.h>

#include "../../config/ActionRowValue.h"
#include "../../config/CheckboxValue.h"
#include "../../gui/menu/menu.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/unity.h"
#include "../../util/i18n.h"
#include "../../util/logger.h"
#include "../Module.h"
#include "../ModuleCategory.h"
#include "../cutscene_api.h"
#include "../game_state.h"
#include "../spt_cutscene_skip_patches.h"
#include <format>

class IcebreakerScenarioModule : public Module
{
  public:
    IcebreakerScenarioModule();

    CheckboxValue *scenario_enabled;
    ActionRowValue *skip_cutscene;

    void skip_cutscene_impl();

    void prepare_menu_draw() override;

    // The card stays reachable through apply_all; this gates the hook paths so
    // nothing is started while the box is off. A cutscene already playing keeps
    // the skip handling alive until poll_cutscene_phase reports it ended.
    [[nodiscard]] bool is_active() const override {
        return scenario_enabled->get_value() || cutscene_active_;
    }

    int skip_hold_key = 'F';

    // When the SPT CutsceneSkipPatches port is installed the game's own prompt is
    // live in solo raids, so this custom overlay is only drawn as a fallback.
    void draw_overlay(ImDrawList *draw_list) override;

    void gameworld_update(const Il2CppClass *, Il2CppObjectInstance game_world, Il2CppObjectInstance main_player) override;

    void init() override;

    void resolve_runtime_api();

  private:
    // The bank's managed layout and the controller signatures live in
    // cutscene_api so the theater module cannot drift from this one.
    using timeline_data = cutscene_api::timeline_data;
    using timeline_list = cutscene_api::timeline_list;
    using start_cutscene_call = cutscene_api::start_cutscene_call;
    using register_director_sig = cutscene_api::register_director_sig;
    using get_trigger_emitter_sig = cutscene_api::get_trigger_emitter_sig;
    using emit_rally_trigger_sig = cutscene_api::emit_rally_trigger_sig;

    struct collider_bounds
    {
        unity::vector3 center;
        unity::vector3 extents;
    };

    static_assert(sizeof(collider_bounds) == 0x18);

    inline static Il2CppImage *assembly_csharp_ = nullptr;
    inline static cutscene_api::methods skip_methods_;
    inline static start_cutscene_call o_start_cutscene_ = nullptr;
    inline static const MethodInfo *o_start_cutscene_mi_ = nullptr;
    inline static register_director_sig o_register_playable_director_ = nullptr;
    inline static register_director_sig o_register_cutscene_director_ = nullptr;
    inline static get_trigger_emitter_sig get_trigger_emitter_ = nullptr;
    inline static emit_rally_trigger_sig emit_rally_trigger_ = nullptr;
    inline static bool trigger_pending_ = false;
    inline static std::string scenario_trigger_id_;
    // The four dereferenced directors/colliders are weak_object_handle: the cutscene
    // and rally drives read/write through them, so the GC's "collected?" answer
    // replaces the null checks a recycled address passes. The two *_client_ refs are
    // only identity-compared (register_idempotent), so they stay raw.
    inline static Il2CppObject *playable_director_client_ = nullptr;
    inline static il2cpp::weak_object_handle playable_director_;
    inline static Il2CppObject *cutscene_director_client_ = nullptr;
    inline static il2cpp::weak_object_handle cutscene_root_;
    inline static il2cpp::weak_object_handle scenario_rally_zone_;
    inline static il2cpp::weak_object_handle scenario_rally_collider_;

    bool controllers_logged_ = false;
    bool online_world_logged_ = false;
    // last_server_ is dereferenced by run_queued_skip (end_cutscene_now); the GC's
    // "collected?" answer replaces the null check. last_client_ / logged_bank_ are
    // only identity-compared for log-once gating and stay raw.
    il2cpp::weak_object_handle last_server_;
    Il2CppObject *last_client_ = nullptr;
    // Stable world identity (game_state::game_world_identity()), not the raw
    // GameWorld pointer: the pointer is unstable between frames, so comparing it
    // re-runs reset_raid() once a frame around a hideout->raid load.
    unsigned long long raid_world_epoch_ = 0;
    Il2CppObject *logged_bank_ = nullptr;
    bool scenario_ready_logged_ = false;
    bool start_attempted_ = false;
    // The rally zone's `_wasTriggered` the first time it was resolved this raid.
    // The natural-activation path fires only on the false->true transition (the
    // zone ACTIVATING during this raid), so a zone that already reads triggered
    // at map boot -- a stale/pre-triggered state, not an activation -- cannot
    // start the cutscene at boot. Static like trigger_pending_ because
    // discover_scenario_trigger (static) captures it.
    inline static bool rally_triggered_baseline_ = false;
    bool trigger_emitter_logged_ = false;
    bool rally_zones_logged_ = false;
    bool runtime_api_ready_ = false;
    static constexpr float skip_hold_seconds = 1.5f;

    bool state_seen_ = false;
    bool queue_skip_cutscene_ = false;
    bool cutscene_active_ = false;
    bool skip_prompt_missing_logged_ = false;
    bool skip_issued_ = false;
    float skip_hold_ = 0.0f;
    std::string last_cutscene_id_;

    static bool equals_ignore_case(std::string value, std::string expected);

    static bool is_class_or_parent(Il2CppObject *object, const char *name);

    static Il2CppObject *object_field(Il2CppObject *object, const char *name);

    template <typename T>
    static T value_field(Il2CppObject *object, const char *name) {
        return cutscene_api::value_field<T>(object, name);
    }

    template <typename T>
    static bool set_value_field(Il2CppObject *object, const char *name, T value) {
        if (!il2utils::is_plausible_managed_pointer(object))
            return false;
        const Il2CppClass *klass = object->klass;
        if (!il2utils::is_plausible_managed_pointer(klass))
            return false;
        const FieldInfo *field = il2utils::resolve_field(klass, name);
        if (!field)
            return false;
        // Routed through the shared hardened store: klass-compare liveness +
        // instance_size bounds + __try, so a stale offset or a raced GC-recycle
        // leaves the field untouched instead of landing a store in a
        // neighbouring region.
        return il2utils::try_write_field(object, field, value);
    }

    static std::string string_field(Il2CppObject *object, const char *name);

    static std::string string_array(Il2CppArray *array);

    static const timeline_data *find_timeline(Il2CppObject *bank, const char *cutscene_id);

    static bool has_timeline(Il2CppObject *bank, const char *cutscene_id, const char *scene_id);

    void poll_cutscene_phase(Il2CppObject *client);

    // The game's own hold-to-skip prompt, plus the F-hold the module draws. Both
    // end the cutscene through the SERVER's end path so its END actions, the
    // DamageCoeff restore and the client's fade-in still run in order. Skipped
    // when the SPT CutsceneSkipPatches port owns the vanilla prompt instead.
    void poll_native_skip(Il2CppObject *client, Il2CppObject *server);
    static void emit_remaining_signals();

    // Any early stop of Icebreaker_1 (the SPT skip path, the card's skip button,
    // or a client-only stop) must emit reset_environment before the director stops.
    static void (*o_client_stop_cutscene_)(Il2CppObject *, Il2CppObject *, bool);
    static void hk_client_stop_cutscene(Il2CppObject *client, Il2CppObject *director, bool skip);
    inline static bool signals_completed_ = false;

    // _cutsceneSkipUI stays null offline because CanShowCutsceneSkipUI() refuses while _offlineMode
    // is set, so the live prompt is unreachable without clearing that flag.
    static void log_skip_ui(Il2CppObject *client);

    void draw_skip_prompt(ImDrawList *draw_list, const float progress) const;

    static const MethodInfo *find_method(const Il2CppClass *klass, const char *name);

    static std::string param_types(const MethodInfo *method);
    // StopCutscene takes a PlayableDirector, not the server's CutsceneProcess. With skip=false,
    // its TimelineShowed call reports local completion before clearing the process ID, restores
    // input, and unsubscribes/stops the director itself. Do not stop the director a second time.
    void run_queued_skip(Il2CppObject *client);

    static bool ensure_directors_registered(Il2CppObject *client, const char *scene_id);

    static Il2CppObject *resolve_root_game_object(Il2CppObject *game_object);

    static void log_cinematic_hierarchy(Il2CppObject *root_transform);

    static void log_branch(Il2CppObject *transform, const std::string &path);

    static void deactivate_cinematic_objects();

    static int get_player_id(Il2CppObject *player);

    static int get_player_raid_id(Il2CppObject *player);

    void try_activate_rally_zone(Il2CppObject *game_world, Il2CppObject *main_player);

    static Il2CppObject *make_player_id_list(Il2CppObject *client_controller, int player_id);

    static void log_timelines(Il2CppObject *bank);

    static void log_cutscene_objects();

    static void discover_scenario_trigger();

    void log_trigger_emitter();

    void log_rally_zones();

    void reset_raid();
};
