#include "common.h"
#include "CutsceneTheaterModule.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <vector>

#include "../../gui/menu/imgui_addons.h"
#include "../../util/i18n.h"
#include "../../util/logger.h"
#include "../eft_api.h"
#include "../final_ending_map.h"
#include "../game_state.h"
#include "../scene_search.h"

namespace {
    constexpr const char *kWaitingKey = "cutscene_theater_waiting_inf";
    constexpr const char *kReadyKey = "cutscene_theater_ready_inf";
    constexpr const char *kBusyKey = "cutscene_theater_busy_inf";
    constexpr const char *kDisabledKey = "cutscene_theater_disabled_inf";

    // StartCutscene itself returns synchronously, but the controller publishes
    // the id to `_cutsceneId` on its own timeline tick; 5 s is far beyond any
    // gap observed in the log.
    constexpr std::uint64_t kStartGraceMs = 5000;
    // Entry N's END actions run as coroutines (OutBlackScreen schedules its
    // fade through PreloaderUI), so entry N+1 waits a beat before taking the
    // map over -- long enough for the fade to exist, short enough that the
    // black it paints stays on screen only briefly.
    constexpr std::uint64_t kAdvanceDelayMs = 1000;
    // OutBlackScreen fades alpha 1 -> 0 at step -0.3, i.e. ~3.3 s. Waiting past
    // it means a working fade has already cleared the overlay and only a stuck
    // one is left for the recovery to reset.
    constexpr std::uint64_t kUnblackDelayMs = 4500;
    // SetBlackBlackScreen leaves the image at 0, so anything above this is a
    // fade that did not finish (measured stuck state: 0.170559).
    constexpr float kOverlayClearAlpha = 0.02f;
    constexpr std::uint64_t kUnblackRetryMs = 1200;
    constexpr int kUnblackMaxAttempts = 3;
    // Long enough that the entry's own opening fade is over, short enough that
    // it fires before a short entry ends. Cleared by finish_entry so a missed
    // sample never describes the next entry.
    constexpr std::uint64_t kMidSampleMs = 6000;
    // The automatic intro is one attempt on the first ready tick and a handful
    // of retries after it, because the first ready tick can land while a
    // director is still being registered in its Start(). Bounded so a map whose
    // registration always fails says so three times, not once per frame.
    constexpr std::uint64_t kIntroRetryMs = 5000;
    constexpr int kIntroMaxAttempts = 3;
    // The bank's rig search (which never runs offline -- see
    // cutscene_api::fill_timeline_objects) is retried a few times because the
    // List<GameObject> element type comes from a live scene action, and those
    // register during scene start.
    constexpr std::uint64_t kRigRetryMs = 3000;
    constexpr int kRigMaxAttempts = 4;

    // The raid's own update cadence gaps for many seconds around a cutscene, so
    // every delay is a deadline on the wall clock, not a frame count.
    std::uint64_t steady_ms() {
        using namespace std::chrono;
        return static_cast<std::uint64_t>(
            duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    }

    std::string class_name(Il2CppObject *object) {
        return object && object->klass && object->klass->name ? std::string(object->klass->name)
                                                              : std::string("(null)");
    }

    bool method_bool(Il2CppObject *object, const Il2CppClass *klass, const char *name) {
        if (!object || !klass)
            return false;
        const MethodInfo *mi = nullptr;
        const auto fn = il2utils::get_method<il2utils::with_methodinfo_t<bool (*)(Il2CppObject *)>>(
            klass, name, 0, false, false, &mi);
        return fn && mi ? fn(object, mi) : false;
    }

    bool active_in_hierarchy(Il2CppObject *game_object) {
        Il2CppImage *core = il2utils::resolve_image("UnityEngine.CoreModule.dll");
        return method_bool(game_object,
            core ? il2utils::resolve_class(core, "UnityEngine", "GameObject") : nullptr,
            "get_activeInHierarchy");
    }

    bool has_action(Il2CppArray *actions, const char *wanted) {
        if (!actions || !wanted)
            return false;
        for (Il2CppString *id : eft_api::il2cpp_array_range<Il2CppString *>(actions))
        {
            if (il2utils::conv_string(id) == wanted)
                return true;
        }
        return false;
    }

    // The id -> component map the client fills as each action's Start() runs.
    // An action's id is serialized in the scene, so the class behind an id and
    // the GameObjects it acts on exist nowhere else in the game's code: this is
    // the line that turns `deactivate_objs_1_1` from a name into a list.
    void log_actions(Il2CppObject *client) {
        auto *actions = reinterpret_cast<unity::dict<Il2CppString *, Il2CppObject *> *>(
            cutscene_api::object_field(client, "_actions"));
        if (!actions || !actions->m_p_entries)
        {
            logger::warn("Cutscene theater actions: the client's _actions map is not readable.");
            return;
        }
        const int capacity = static_cast<int>(actions->m_p_entries->max_length);
        int live = 0;
        int with_objects = 0;
        for (int i = 0; i < capacity; ++i)
        {
            Il2CppString *id = actions->get_key_by_index(i);
            Il2CppObject *action = actions->get_value_by_index(i);
            if (!id || !action)
                continue;
            ++live;
            auto *objects = reinterpret_cast<cutscene_api::timeline_list *>(
                cutscene_api::object_field(action, "objects"));
            std::string line = "Cutscene theater action " + il2utils::conv_string(id) + " = "
                + class_name(action);
            if (objects && objects->items && objects->size > 0)
            {
                ++with_objects;
                const int count = std::min<std::int32_t>(
                    objects->size, static_cast<std::int32_t>(objects->items->max_length));
                const auto list = eft_api::il2cpp_array_range<Il2CppObject *>(objects->items, count);
                line += " objects(" + std::to_string(count) + "):";
                for (int j = 0; j < count && j < 6; ++j)
                {
                    Il2CppObject *game_object = list[j];
                    line += " " + (game_object ? unity::get_name(game_object) : std::string("null"))
                        + (active_in_hierarchy(game_object) ? "(active)" : "(inactive)");
                }
                if (count > 6)
                    line += " ...";
            }
            logger::info(line);
        }
        logger::info("Cutscene theater actions: " + std::to_string(live) + " registered, "
            + std::to_string(with_objects) + " carry an object list.");
    }

    // The two markers every Terminal evac ending carries in its END actions and
    // neither raid-intro entry carries. An ending is never chained into: its
    // cutscene is the raid's last, and its own actions are the ones that end
    // the session.
    bool ends_raid(const cutscene_api::timeline_data &entry) {
        return has_action(entry.end_actions, "exit_survived")
            || has_action(entry.end_actions, "start_ending_subtitles");
    }

    // Alpha of PreloaderUI._overlapBlackImage -- the overlay
    // CutsceneActionOutBlackScreen paints opaque. -1 means "unmeasurable"
    // (no image, or Graphic.m_Color did not resolve), never "transparent".
    float overlay_alpha(Il2CppObject *preloader) {
        Il2CppObject *overlay = cutscene_api::object_field(preloader, "_overlapBlackImage");
        if (!overlay || !overlay->klass)
            return -1.0f;
        const FieldInfo *color = il2utils::resolve_field(overlay->klass, "m_Color");
        if (!color || color->offset <= 0)
            return -1.0f;
        const auto *value = reinterpret_cast<const unity::color *>(
            reinterpret_cast<std::uintptr_t>(overlay) + color->offset);
        return value->a;
    }

    // Instance lives on the generic base, and method lookup does not walk
    // parents -- PreloaderUI's own klass->parent IS the inflated
    // MonoBehaviourSingleton<PreloaderUI>, which is where get_Instance was
    // declared (get_Instance returns null when nothing was instantiated; it
    // does not throw).
    Il2CppObject *preloader_instance() {
        Il2CppImage *image = il2utils::resolve_image("Assembly-CSharp.dll");
        const Il2CppClass *preloader = image
            ? il2utils::resolve_class(image, "EFT.UI", "PreloaderUI")
            : nullptr;
        if (!preloader)
            return nullptr;
        for (const Il2CppClass *klass = preloader->parent; klass; klass = klass->parent)
        {
            // Observe-only: never re-init a class the game has not already initialised.
            // il2cpp_runtime_class_init runs Class::Init, which recursively initialises
            // klass->parent and faults when a parent has been GC-freed to -1 mid-raid.
            // The get_Instance call below is a static call and needs the class
            // initialised, so skip this class and try the next when it is not ready.
            if (!il2cpp::il2cpp_class_initialized(klass))
                continue;
            const MethodInfo *mi = nullptr;
            const auto get_instance = il2utils::get_method<
                il2utils::with_methodinfo_t<Il2CppObject *(*)()>>(
                klass, "get_Instance", 0, false, false, &mi);
            if (!get_instance || !mi)
                continue;
            Il2CppObject *instance = get_instance(mi);
            if (instance && unity::is_unity_object_alive(instance))
                return instance;
        }
        return nullptr;
    }

    float overlay_alpha_now() {
        return overlay_alpha(preloader_instance());
    }


    // A camera that renders last (highest depth) *is* the frame, clear colour
    // included, so the depth is what says whether a cutscene camera outlived the
    // timeline that owned it.
    float method_float(Il2CppObject *object, const Il2CppClass *klass, const char *name) {
        if (!object || !klass)
            return 0.0f;
        const MethodInfo *mi = nullptr;
        const auto fn = il2utils::get_method<il2utils::with_methodinfo_t<float (*)(Il2CppObject *)>>(
            klass, name, 0, false, false, &mi);
        return fn && mi ? fn(object, mi) : 0.0f;
    }

    // Which cameras the game currently holds, and whether each can render. A
    // black screen with no HUD is either "no enabled camera" or "the HUD is
    // still hidden", and this line is what tells them apart -- the overlay's own
    // alpha cannot, because a fade that never ran leaves it at 0 while the
    // screen is black (measured 2026-11-22). Forced shared walk: this runs on an
    // end-of-entry edge, and Camera.allCameras would hide exactly the camera
    // this line exists to catch, since it lists enabled cameras only.
    std::string describe_cameras() {
        Il2CppImage *core = il2utils::resolve_image("UnityEngine.CoreModule.dll");
        Il2CppObject *camera_type = core
            ? il2utils::get_system_type(core, "UnityEngine", "Camera")
            : nullptr;
        const Il2CppClass *behaviour = core
            ? il2utils::resolve_class(core, "UnityEngine", "Behaviour")
            : nullptr;
        const Il2CppClass *camera_class = core
            ? il2utils::resolve_class(core, "UnityEngine", "Camera")
            : nullptr;
        if (!camera_type || !behaviour)
            return "cameras=none-resolved";
        const scene_search::view found = scene_search::find_objects(camera_type, true, steady_ms(), 0);
        if (found.objects.empty())
            return "cameras=0";
        std::string out = "cameras(" + std::to_string(found.objects.size()) + "):";
        size_t shown = 0;
        for (Il2CppObject *camera : found.objects)
        {
            if (shown++ == 6)
                break;
            Il2CppObject *game_object = camera ? unity::component_get_game_object(camera) : nullptr;
            out += " " + (game_object ? unity::get_name(game_object) : std::string("?"))
                + (method_bool(camera, behaviour, "get_enabled") ? "(enabled)" : "(disabled)")
                + (active_in_hierarchy(game_object) ? "(active)" : "(inactive)")
                + "(depth=" + std::to_string(static_cast<int>(method_float(camera, camera_class, "get_depth")))
                + ")";
        }
        return out;
    }

    // ---- the rig list MapTimelinesBank's own search would have filled --------
    //
    // MapTimelinesBank.SearchObjectsCoroutine takes each entry's timelineObjectsName
    // and looks it up inside that entry's OWN scene, storing what it finds in
    // timelineObjects and switching it off on the way. Offline the coroutine never
    // gets its chance: it polls for GameStatus.Runned, which the local game
    // reports for less than a frame. SPT reaches the same conclusion and patches
    // the coroutine for exactly this reason (SPTushonka TimelineBankPatches).
    //
    // The list is not cosmetic. EVERY consumer of a bank entry's rig is this
    // list: StartShowTimeline activates the entry's objects from it, and the
    // StopCutscene that runs at the entry's natural end deactivates them again
    // (its SetActive(false) loop reads only this list). With it empty the rig is
    // never hidden -- it is whatever the scene was saved with, active -- so a
    // finished cutscene leaves its actors standing in bind pose over the raid
    // (PlayableDirector.Stop + playableAsset=null put every animated property
    // back), which is the T-pose seen on Terminal after Final_trkv_1.
    //
    // One pass over the scene's Transforms, kept to the entry's own scene (the
    // names repeat between the intro/attack scenes and the nested ending scenes),
    // reproduces the coroutine. It is idempotent: an entry whose list already has
    // an element is left alone, so a bank the game did fill costs nothing.
    struct rig_fill
    {
        int named = 0;   // entries that name at least one rig
        int filled = 0;  // entries this pass gave a list to
        int objects = 0; // objects newly added, across those entries
        int hidden = 0;  // objects newly switched off
        std::string problem; // empty when the pass ran to the end
    };

    std::vector<std::string> rig_names(const cutscene_api::timeline_data &entry) {
        std::vector<std::string> names;
        auto *list = reinterpret_cast<unity::list *>(entry.timeline_object_names);
        if (!list || !list->m_p_list_array)
            return names;
        const size_t count = list->live_count();
        const auto strings = eft_api::il2cpp_array_range<Il2CppString *>(list->m_p_list_array, count);
        for (size_t i = 0; i < count; ++i)
            names.push_back(il2utils::conv_string(strings[i]));
        return names;
    }

    // The rig objects the game itself would show and hide for this entry.
    std::vector<Il2CppObject *> rig_objects(const cutscene_api::timeline_data &entry) {
        std::vector<Il2CppObject *> objects;
        auto *list = reinterpret_cast<unity::list *>(entry.timeline_objects);
        if (!list || !list->m_p_list_array)
            return objects;
        const size_t count = list->live_count();
        const auto items = eft_api::il2cpp_array_range<Il2CppObject *>(list->m_p_list_array, count);
        for (size_t i = 0; i < count; ++i)
            objects.push_back(items[i]);
        return objects;
    }

    // "rigs=<objects>/<names> name,name" -- what an entry's hide/show list holds
    // and what it says it should hold. One log field, so a run with no search
    // (0/~6) cannot be mistaken for one that found everything (6/6).
    std::string describe_rigs(const cutscene_api::timeline_data &entry) {
        const std::vector<std::string> names = rig_names(entry);
        auto *objects = reinterpret_cast<unity::list *>(entry.timeline_objects);
        std::string out = "rigs=" + std::to_string(objects ? objects->live_count() : 0) + "/"
            + std::to_string(names.size());
        for (size_t i = 0; i < names.size() && i < 6; ++i)
        {
            out += (i == 0 ? " " : ",");
            out += names[i];
        }
        return out;
    }

    rig_fill fill_timeline_objects(Il2CppObject *bank, Il2CppObject *client,
    const std::uint64_t now_ms, const char *log_tag) {
        rig_fill fill;
        const std::int32_t count = cutscene_api::timeline_count(bank);
        if (!bank || count <= 0)
            return fill;

        struct wanted_entry
        {
            std::int32_t index = 0;
            Il2CppObject *list = nullptr;
            std::vector<std::string> names;
            std::string scene;
        };
        std::vector<wanted_entry> pending;
        for (std::int32_t i = 0; i < count; ++i)
        {
            cutscene_api::timeline_data *entry = cutscene_api::timeline_at_mut(bank, i);
            if (!entry)
                continue;
            wanted_entry want;
            want.index = i;
            want.names = rig_names(*entry);
            if (want.names.empty())
                continue;
            ++fill.named;
            want.list = entry->timeline_objects;
            if (want.list && reinterpret_cast<unity::list *>(want.list)->live_count() > 0)
                continue;
            want.scene = il2utils::conv_string(entry->scene_name);
            pending.push_back(std::move(want));
        }
        if (pending.empty())
            return fill;

        Il2CppObject *template_list = nullptr;
        for (const wanted_entry &want : pending)
        {
            if (want.list)
            {
                template_list = want.list;
                break;
            }
        }
        if (!template_list)
            template_list = cutscene_api::object_list_template(client);
        if (!template_list)
        {
            fill.problem = "no live List<GameObject> to take the element type from";
            return fill;
        }

        for (wanted_entry &want : pending)
        {
            if (!want.list)
            {
                want.list = cutscene_api::make_list_like(template_list);
                cutscene_api::timeline_data *entry = want.list
                    ? cutscene_api::timeline_at_mut(bank, want.index)
                    : nullptr;
                if (!entry)
                {
                    fill.problem = "a List<GameObject> could not be constructed";
                    return fill;
                }
                entry->timeline_objects = want.list;
            }
            ++fill.filled;
        }

        if (!unity::transform_type)
        {
            fill.problem = "UnityEngine.Transform did not resolve";
            return fill;
        }
        // Forced shared walk: this runs once per bank, on the game thread, before
        // the first entry starts -- a fresh list is the whole point, so a cached
        // one from another pass would leave the rigs unbound.
        const scene_search::view view = scene_search::find_objects(
            unity::transform_type, true, now_ms, 0);
        for (Il2CppObject *transform : view.objects)
        {
            Il2CppObject *game_object = unity::transform_get_game_object(transform);
            if (!game_object)
                continue;
            const std::string name = unity::get_name(game_object);
            if (name.empty())
                continue;

            std::string scene;
            bool scene_read = false;
            for (wanted_entry &want : pending)
            {
                bool named = false;
                for (const std::string &wanted : want.names)
                {
                    if (wanted == name)
                    {
                        named = true;
                        break;
                    }
                }
                if (!named)
                    continue;
                if (!want.scene.empty())
                {
                    if (!scene_read)
                    {
                        scene = cutscene_api::gameobject_scene_name(game_object);
                        scene_read = true;
                    }
                    if (scene != want.scene)
                        continue;
                }
                if (!cutscene_api::list_add_object(want.list, game_object))
                    continue;
                ++fill.objects;
                if (cutscene_api::gameobject_set_active(game_object, false))
                    ++fill.hidden;
            }
        }

        logger::info(std::string(log_tag) + ": rig list filled for " + std::to_string(fill.filled)
            + " bank entry(ies), " + std::to_string(fill.objects) + " object(s) from "
            + std::to_string(pending.size()) + " named entry(ies), "
            + std::to_string(fill.hidden) + " switched off.");
        return fill;
    }

    Il2CppObject *timelines_bank(Il2CppObject *client, Il2CppObject *server) {
        Il2CppObject *bank = cutscene_api::object_field(client, "_timelinesMapBank");
        return bank ? bank : cutscene_api::object_field(server, "_timelinesMapBank");
    }

    // One line that answers "why is it black" after an entry ends. Logged on
    // the finish edge rather than every frame: the state is a property of the
    // playback, not of the tick. The rig half names the entry's hide/show list
    // and the live active state of each object in it, because a rig left on
    // (bind pose over the raid) and a rig that was never looked up (an empty
    // list the game's own search would have filled) look the same from here.
    std::string describe_cutscene_state(Il2CppObject *client, Il2CppObject *server,
        const std::string &ended_id) {
        Il2CppObject *screen = cutscene_api::object_field(client, "_cutsceneScreenController");
        auto *hidden = reinterpret_cast<unity::dict<Il2CppObject *, bool> *>(
            cutscene_api::object_field(client, "_gameUIChildrenActiveStates"));
        std::string id = cutscene_api::string_field(client, "_cutsceneId");
        if (id.empty())
            id = ended_id;
        std::string rigs;
        if (Il2CppObject *bank = timelines_bank(client, server))
        {
            if (const cutscene_api::timeline_data *entry = cutscene_api::find_timeline(bank, id.c_str()))
            {
                rigs = " " + describe_rigs(*entry);
                const std::vector<Il2CppObject *> objects = rig_objects(*entry);
                for (size_t i = 0; i < objects.size() && i < 6; ++i)
                {
                    rigs += (i == 0 ? " [" : ",");
                    rigs += objects[i] ? (active_in_hierarchy(objects[i]) ? "on" : "off")
                                       : std::string("null");
                }
                if (!objects.empty())
                    rigs += "]";
            }
        }
        return "state: id='" + id
            + "' process=" + std::to_string(cutscene_api::value_field<int>(client, "_cutsceneProcessId"))
            + " needStart="
            + (cutscene_api::value_field<bool>(client, "_needStartTimeline") ? "1" : "0")
            + " screen=" + (screen ? class_name(screen) : std::string("null"))
            + " alpha=" + std::to_string(overlay_alpha_now())
            + " hudHidden=" + (hidden ? std::to_string(hidden->m_i_count) : std::string("?"))
            + rigs
            + " " + describe_cameras();
    }
}

CutsceneTheaterModule::CutsceneTheaterModule()
    : Module("Cutscene Theater", MapStuff, "cutscene_theater_mod"),
      enabled_(conf(new CheckboxValue(cutscene_api::enabled_by_default, "cutscene_theater_enabled_cb"))),
      cutscene_select_(conf(new SelectValue(0, std::vector<const char *>{}, "cutscene_theater_select", false, true))),
      play_button_(conf(new CountedActionRowValue([this] { play_requested_ = true; },
          "cutscene_theater_play", [this] {
              return ready_ ? std::optional<int>(available_) : std::nullopt;
          }))),
      play_sequence_button_(
          conf(new CountedActionRowValue([this] { play_sequence_requested_ = true; },
              "cutscene_theater_play_sequence", [this] {
                  return ready_ ? std::optional<int>(sequence_length_) : std::nullopt;
              }))),
      status_info_(conf(new InfoDrawValue([this] { draw_status(); }, "cutscene_theater_info"))) {
}

void CutsceneTheaterModule::init() {
    logger::info("Cutscene theater inactive until an offline/local raid with a cutscene bank.");
}



void CutsceneTheaterModule::prepare_menu_draw() {
    const bool on = enabled_->get_value();
    play_button_->set_disabled(!on || !ready_);
    play_sequence_button_->set_disabled(!on || !ready_);
}

bool CutsceneTheaterModule::is_active() const {
    // Off, but a playback is still draining: the unblack deadline and the
    // end-of-entry handover live in gameworld_update, so stopping here would
    // leave the screen black with nobody to reset it.
    return enabled_->get_value() || playback_ != playback::idle;
}

void CutsceneTheaterModule::draw_status() const {
    if (!enabled_->get_value())
        imgui_addons::status_line(i18n::tr(kDisabledKey));
    else if (ready_)
        imgui_addons::status_line(i18n::tr(kReadyKey), true);
    else if (busy_)
        imgui_addons::status_line(i18n::tr(kBusyKey));
    else
        imgui_addons::status_line(i18n::tr(kWaitingKey));

    // Which ending each quest chain earns, read live from this raid's
    // FinallExitZone. The probe publishes rows only on Terminal, so a non-empty
    // snapshot IS the map gate -- and it holds in a LIVE Terminal raid, where
    // the rows above say playback is refused, because the mapping is the
    // server's data and reading it is all this side does.
    for (const final_ending_map::ending &row : final_ending_map::snapshot())
    {
        const std::string quest = row.quest_name.empty() ? row.quest_id : row.quest_name;
        const std::string ending = !row.cutscene_scene.empty()
            ? row.cutscene_scene
            : (row.cutscene_id.empty() ? std::string("(none)") : row.cutscene_id);
        imgui_addons::status_line(quest + " -> " + ending);
    }
}

void CutsceneTheaterModule::gameworld_update(const Il2CppClass *, Il2CppObjectInstance game_world,
    Il2CppObjectInstance main_player) {
    TA_ZONE_N("cutscene_theater::gameworld_update");

    if (!enabled_->get_value())
    {
        // Nothing new starts while the box is off, and a click queued before
        // the box was cleared does not survive. A playback that was already
        // running is left to drain through the normal path below (is_active
        // keeps this function running for it); its queue is dropped so the
        // intro sequence does not continue entry by entry after being switched
        // off.
        play_requested_ = false;
        play_sequence_requested_ = false;
        if (!game_state::is_in_raid)
        {
            reset_raid();
            return;
        }
        if (playback_ == playback::idle)
        {
            ready_ = false;
            busy_ = false;
            last_reason_ = "disabled in settings";
            return;
        }
        queue_.clear();
    }

    const bool requested = play_requested_;
    const bool sequence_requested = play_sequence_requested_;
    play_requested_ = false;
    play_sequence_requested_ = false;

    if (!game_state::is_in_raid)
    {
        reset_raid();
        return;
    }

    Il2CppObject *world = game_world.get_instance();
    if (!world)
    {
        reset_raid();
        return;
    }

    auto *client = game_world.get_field<Il2CppObject *>("<CutscenesClientController>k__BackingField");
    auto *server = game_world.get_field<Il2CppObject *>("<CutscenesServerController>k__BackingField");

    const unsigned long long world_epoch = game_state::game_world_identity();
    if (world_epoch != world_epoch_)
    {
        // A new world: whatever the previous bank held is not this one's list.
        // The boundary is keyed on the epoch ALONE, not on any raw pointer. The
        // raw GameWorld pointer is measured unstable between frames (the game
        // ticks two local worlds alternately around a hideout->raid load), and
        // the CutscenesClientController pointer read off it flaps for the same
        // reason -- so the old `world_ != world || client_ != client` test fired
        // this block every frame, re-running clear_options() and re-clearing
        // last_reason_, which defeated refuse()'s change-gate and re-logged the
        // "no bank yet" line once per tick. The controller is a field on the
        // GameWorld and lives exactly as long as its world, so a new controller
        // is already a new epoch; nothing about the client identity needs its
        // own test.
        world_epoch_ = world_epoch;
        world_ = world;
        client_ = client;
        clear_options();
        reset_playback();
        last_reason_.clear();
        // A new world gets its own intro, and its own bank to fill.
        intro_auto_done_ = false;
        intro_auto_attempts_ = 0;
        intro_auto_due_ms_ = 0;
        rig_attempts_ = 0;
        rig_due_ms_ = 0;
    }
    server_ = server;

    if (!cutscene_api::is_local_world(world))
    {
        refuse("non-local GameWorld type=" + class_name(world)
            + "; a live raid's cutscene belongs to the server, so none is started");
        return;
    }
    if (!client || !server)
    {
        refuse("the raid's cutscene controllers are not available yet (client="
            + std::string(client ? "yes" : "no") + ", server=" + std::string(server ? "yes" : "no") + ")");
        return;
    }

    // The local-world authority gate is the GameWorld type checked above
    // (is_local_world -> ClientLocalGameWorld), not CutscenesClientController's
    // _offlineMode: that field is the client's own skip-UI flag (CanShowCutsceneSkipUI
    // refuses while it is set), and it no longer tracks the raid's authority here.

    // Scheduled by finish_entry(). It fires on its own clock, so a missed fade
    // cannot outlive the playback that asked for it even if the next entry is
    // already running.
    if (unblack_due_ms_ != 0 && steady_ms() >= unblack_due_ms_)
    {
        unblack_due_ms_ = 0;
        const float after = clear_black_screen();
        // A single reset is not proof: the overlay's own fade coroutine can
        // still be alive and re-paint what was just cleared, so re-measure and
        // retry a bounded number of times. -1 means there is nothing to
        // measure, and no retry can fix that.
        if (after < 0.0f)
            unblack_attempts_ = 0;
        else if (after > kOverlayClearAlpha)
        {
            if (unblack_attempts_ + 1 < kUnblackMaxAttempts)
            {
                ++unblack_attempts_;
                unblack_due_ms_ = steady_ms() + kUnblackRetryMs;
            }
            else
            {
                unblack_attempts_ = 0;
                logger::warn("Cutscene theater: the black overlay reads " + std::to_string(after)
                    + " after " + std::to_string(kUnblackMaxAttempts)
                    + " resets; something other than PreloaderUI is holding the screen black.");
            }
        }
        else
            unblack_attempts_ = 0;
        // The queue's next entry waits for this clear, then a short settle.
        if (playback_ == playback::advancing)
            advance_due_ms_ = steady_ms() + kAdvanceDelayMs;
    }

    const std::string running = cutscene_api::string_field(client, "_cutsceneId");
    if (!running.empty() || cutscene_api::value_field<bool>(client, "_needStartTimeline"))
    {
        if (playback_ == playback::starting)
        {
            playback_ = playback::playing;
            if (sample_due_ms_ == 0)
                sample_due_ms_ = steady_ms() + kMidSampleMs;
            logger::info("Cutscene theater: '" + (running.empty() ? current_id_ : running)
                + "' is running (black overlay alpha=" + std::to_string(overlay_alpha_now())
                + ", -1 = unmeasurable)");
        }
        // The scene's own action table, read once per entry while it is
        // running: Start() has filled it and Deinit has not emptied it yet.
        if (sample_due_ms_ != 0 && steady_ms() >= sample_due_ms_)
        {
            sample_due_ms_ = 0;
            log_actions(client);
            logger::info("Cutscene theater mid-playback " + describe_cutscene_state(client, server, current_id_));
        }
        // _needStartTimeline is set before StartShowTimeline hands the client
        // its cutscene id, and there is no process to attach a prompt to yet.
        if (playback_ == playback::playing && !running.empty())
        {
            poll_skip(client, server);
            // A completed hold ends the entry inside poll_skip -- StopCutscene
            // clears _cutsceneId synchronously -- so there is nothing left to
            // report as running: the idle edge below takes the next tick and
            // runs the finish/unblack/advance bookkeeping.
            if (cutscene_api::string_field(client, "_cutsceneId").empty())
                return;
        }
        busy_ = true;
        ready_ = false;
        last_reason_ = "a cutscene is already running: " + running;
        return;
    }

    if (!api_ready_)
    {
        methods_ = cutscene_api::resolve_methods();
        api_ready_ = methods_.start_ready() && methods_.director_ready();
        if (!api_ready_)
        {
            refuse("StartCutscene or the director registration APIs did not resolve on this build");
            return;
        }
    }

    Il2CppObject *bank = timelines_bank(client, server);
    if (!bank)
    {
        refuse("neither controller has a MapTimelinesBank yet");
        return;
    }

    const std::int32_t count = cutscene_api::timeline_count(bank);
    if (count <= 0)
    {
        refuse("the map's timeline bank is empty");
        return;
    }
    if (bank != bank_filled_)
        fill_options(bank, count);
    if (ids_.empty())
    {
        refuse("the map's bank entries carry no cutscene id");
        return;
    }

    // The bank's own rig search never runs offline, so every entry's rig list
    // starts empty and the game's show/hide of those objects is a no-op -- see
    // cutscene_api::fill_timeline_objects. Filling it here is what makes an
    // entry's rig appear when it starts and disappear when it ends.
    if (rig_attempts_ < kRigMaxAttempts && steady_ms() >= rig_due_ms_)
    {
        const rig_fill rigs =
            fill_timeline_objects(bank, client, steady_ms(), "Cutscene theater");
        // A pass that created the lists but matched nothing is a failure too:
        // the entry's scene had not been loaded yet, and the next attempt a few
        // seconds later is what finds it.
        const bool matched = rigs.objects > 0;
        if (!rigs.problem.empty() || (rigs.filled > 0 && !matched))
        {
            ++rig_attempts_;
            rig_due_ms_ = steady_ms() + kRigRetryMs;
            logger::warn("Cutscene theater: the bank's rig lists are not filled yet ("
                + (rigs.problem.empty() ? std::string("no object matched the entry's name in its scene")
                                        : rigs.problem)
                + "); attempt " + std::to_string(rig_attempts_) + " of "
                + std::to_string(kRigMaxAttempts) + ".");
        }
        else
        {
            rig_attempts_ = kRigMaxAttempts;
            if (rigs.named > 0 && rigs.filled == 0)
                logger::info("Cutscene theater: every named bank entry already carried its rig list ("
                    + std::to_string(rigs.named) + " entries).");
        }
    }

    // The queue only moves while the controller reports nothing running, so a
    // "finished" verdict here is the idle edge after a real playback.
    if (playback_ != playback::idle)
    {
        advance_playback(client, server, bank, main_player.get_instance());
        if (playback_ != playback::idle)
        {
            ready_ = false;
            busy_ = true;
            return;
        }
    }

    if (!ready_)
        logger::info("Cutscene theater ready: world=" + class_name(world) + ", bank entries="
            + std::to_string(ids_.size()) + "; playback stays local to this offline raid.");
    ready_ = true;
    busy_ = false;
    last_reason_.clear();

    if (sequence_requested)
    {
        begin_playback(client, server, bank, main_player.get_instance(), build_queue(bank, 0),
            "intro sequence");
        if (playback_ != playback::idle)
        {
            ready_ = false;
            busy_ = true;
            return;
        }
    }

    // The raid's intro is the bank's leading run -- on Terminal
    // Terminal_area_PortCutscene_00_Intro, then _01_Attack -- and in a local
    // raid nothing else starts it: on a live map the server's CutSceneStartEvent
    // carries the sequence, and the zone's own list is not filled until the
    // ending phase. build_queue stops before the first raid-ending entry, so the
    // run ends on the last non-ending scene and never chains into an evac. A
    // refused start is retried a bounded number of times, because the bank can be
    // in the scene a beat before the directors finish registering themselves.
    if (!sequence_requested && !requested && !intro_auto_done_ && steady_ms() >= intro_auto_due_ms_)
    {
        discover_trigger_cutscenes();
        std::vector<std::string> intro = build_queue(bank, 0, /*auto_intro=*/true);
        if (intro.empty())
        {
            intro_auto_done_ = true;
            if (!trigger_cutscene_ids_.empty())
                logger::info("Cutscene theater: automatic raid-start intro skipped -- "
                    "the bank's leading entries are started by their scene zone triggers");
        }
        else
        {
            begin_playback(client, server, bank, main_player.get_instance(), intro,
                "intro (automatic, at raid start)");
            if (playback_ != playback::idle)
            {
                intro_auto_done_ = true;
                ready_ = false;
                busy_ = true;
                return;
            }
            if (++intro_auto_attempts_ >= kIntroMaxAttempts)
                intro_auto_done_ = true;
            else
                intro_auto_due_ms_ = steady_ms() + kIntroRetryMs;
        }
    }

    if (!requested)
        return;
    if (!main_player.get_instance())
    {
        logger::warn("Cutscene theater play refused: there is no local player to list as a participant.");
        return;
    }
    if (cutscene_select_->option_count() == 0)
        return;
    begin_playback(client, server, bank, main_player.get_instance(),
        {cutscene_select_->get_selected()}, "single");
    if (playback_ != playback::idle)
    {
        ready_ = false;
        busy_ = true;
    }
}

void CutsceneTheaterModule::reset_playback() {
    playback_ = playback::idle;
    queue_.clear();
    current_id_.clear();
    current_ends_raid_ = false;
    start_grace_due_ms_ = 0;
    advance_due_ms_ = 0;
    sample_due_ms_ = 0;
    unblack_attempts_ = 0;
}

void CutsceneTheaterModule::poll_skip(Il2CppObject *client, Il2CppObject *server) {
    if (skip_issued_)
        return;

    // Re-checked every frame: before the start event there is no process id to
    // attach a prompt to, and the game nulls _cutsceneSkipUI when it hides the
    // prompt. Once it is up this is a single field read.
    if (!cutscene_api::ensure_skip_prompt(client, methods_, "Cutscene theater"))
    {
        if (!skip_prompt_missing_logged_)
        {
            skip_prompt_missing_logged_ = true;
            logger::info("Cutscene theater: the game's skip prompt is not attachable yet for '"
                + current_id_ + "'; retrying while it plays.");
        }
        return;
    }

    if (!cutscene_api::skip_prompt_completed(client))
        return;
    skip_issued_ = true;
    // Both halves of an end, the server's first: its END actions restore
    // DamageCoeff and post the events, and the client's StopCutscene is what
    // actually stops the director and re-enables what the entry hid (player and
    // bot renderers, the HUD canvas). Neither alone ends the playback here --
    // the game's own skip event never reaches its StopCutscene on this map
    // because its black-out callback only fires from an overlay already at 1.
    if (cutscene_api::finish_playback(client, server, methods_, true, "Cutscene theater skip"))
        logger::info("Cutscene theater: skip completed for '" + current_id_
            + "'; the server and the client both ended the entry. "
            + describe_cutscene_state(client, server, current_id_));
}

void CutsceneTheaterModule::discover_trigger_cutscenes() {
    trigger_cutscene_ids_.clear();
    Il2CppImage *img = il2utils::resolve_image("Assembly-CSharp.dll");
    Il2CppObject *trigger_type = img
        ? il2utils::get_system_type(img, "EFT.GameTriggers", "HandlerStartCutscene")
        : nullptr;
    const scene_search::view triggers =
        scene_search::find_objects(trigger_type, true, steady_ms(), 0);
    for (Il2CppObject *trigger : triggers.objects)
    {
        if (!trigger)
            continue;
        const std::string id = cutscene_api::string_field(trigger, "_cutsceneId");
        if (!id.empty())
            trigger_cutscene_ids_.push_back(id);
    }
}

bool CutsceneTheaterModule::has_scene_trigger_cutscene(const std::string &id) const {
    return std::find(trigger_cutscene_ids_.begin(), trigger_cutscene_ids_.end(), id)
        != trigger_cutscene_ids_.end();
}

std::vector<std::string> CutsceneTheaterModule::build_queue(Il2CppObject *bank, int first_index,
    bool auto_intro) {
    std::vector<std::string> queue;
    const std::int32_t count = cutscene_api::timeline_count(bank);
    for (std::int32_t i = (std::max)(0, first_index); i < count; ++i)
    {
        const cutscene_api::timeline_data *entry = cutscene_api::timeline_at(bank, i);
        if (!entry)
            continue;
        const std::string id = il2utils::conv_string(entry->cutscene_id);
        if (id.empty())
            continue;
        // Never chain INTO an ending. Its END actions are the raid's exit
        // (exit_survived / start_ending_subtitles), and which of the mutually
        // exclusive evac endings is correct is the player's quests' call, not
        // this counter's.
        const bool ending = ends_raid(*entry);
        const bool trigger_bound = has_scene_trigger_cutscene(id);
        if (!cutscene_theater::should_auto_play_intro_entry(ending,
                auto_intro && trigger_bound))
        {
            if (auto_intro && trigger_bound && !ending)
                logger::info("Cutscene theater: '" + id + "' is bound to a scene "
                    "HandlerStartCutscene trigger; leaving it to its zone");
            break;
        }
        queue.push_back(id);
    }
    return queue;
}

void CutsceneTheaterModule::begin_playback(Il2CppObject *client, Il2CppObject *server, Il2CppObject *bank,
    Il2CppObject *main_player, std::vector<std::string> queue, const char *why) {
    if (queue.empty())
    {
        logger::warn(std::string("Cutscene theater ") + why + ": the bank yielded no playable entry.");
        return;
    }
    if (!main_player)
    {
        logger::warn(std::string("Cutscene theater ") + why
            + " refused: there is no local player to list as a participant.");
        return;
    }

    queue_ = std::move(queue);
    current_id_ = queue_.front();
    queue_.erase(queue_.begin());

    std::string plan;
    for (const std::string &id : queue_)
        plan += (plan.empty() ? "" : " -> ") + id;
    logger::info(std::string("Cutscene theater ") + why + ": " + current_id_
        + (plan.empty() ? std::string() : ", then " + plan));

    if (start_entry(client, server, bank, main_player, current_id_))
    {
        playback_ = playback::starting;
        start_grace_due_ms_ = steady_ms() + kStartGraceMs;
    }
    else
    {
        reset_playback();
    }
}

bool CutsceneTheaterModule::start_entry(Il2CppObject *client, Il2CppObject *server,
    Il2CppObject *bank, Il2CppObject *main_player, const std::string &id) {
    // The skip latches live exactly one entry long: start_entry is the only way
    // into playback, and the game clears the prompt's own state between entries.
    skip_prompt_missing_logged_ = false;
    skip_issued_ = false;

    const cutscene_api::timeline_data *entry = cutscene_api::find_timeline(bank, id.c_str());
    if (!entry)
    {
        logger::warn("Cutscene theater play refused: id=" + id + " is not in this map's bank any more.");
        return false;
    }

    if (!register_for_entry(client, *entry))
        return false;

    const int player_id = Il2CppObjectInstance(main_player).call_or<int>("get_Id", 0, 0);
    Il2CppObject *players = cutscene_api::make_player_id_list(client, player_id,
        "Cutscene theater player-id list");
    if (!players)
    {
        logger::warn("Cutscene theater start blocked: no player-id list (cause logged above).");
        return false;
    }

    current_ends_raid_ = ends_raid(*entry);
    logger::info("Cutscene theater start: id=" + id + ", scene="
        + il2utils::conv_string(entry->scene_name)
        + ", playerId=" + std::to_string(player_id)
        + (current_ends_raid_ ? ", raid-ending entry" : "")
        + ", start actions=" + cutscene_api::string_array(entry->start_actions)
        + ", end actions=" + cutscene_api::string_array(entry->end_actions)
        + ", " + describe_rigs(*entry));
    Il2CppObject *process = methods_.start_cutscene(server, il2cpp::il2cpp_string_new(id.c_str()),
        players, false, false, 0.0f, methods_.start_cutscene_mi);
    if (!process)
    {
        logger::warn("Cutscene theater StartCutscene result=null");
        return false;
    }
    logger::info("Cutscene theater StartCutscene result=started, process=" + class_name(process));
    return true;
}

void CutsceneTheaterModule::finish_entry() {
    sample_due_ms_ = 0;
    if (!current_ends_raid_)
        unblack_due_ms_ = steady_ms() + kUnblackDelayMs;
    logger::info("Cutscene theater: '" + current_id_ + "' finished"
        + (current_ends_raid_ ? "; raid-ending entry, the screen is the game's to set"
                              : "; the black overlay is checked again in "
                                  + std::to_string(kUnblackDelayMs / 1000) + " s"));
    current_id_.clear();
}

void CutsceneTheaterModule::advance_playback(Il2CppObject *client, Il2CppObject *server,
    Il2CppObject *bank, Il2CppObject *main_player) {
    switch (playback_)
    {
    case playback::starting:
        if (steady_ms() < start_grace_due_ms_)
            return;
        // StartCutscene returned a process but the controller never reported
        // the entry. Its start actions may already have painted the overlay,
        // so the black screen is still recovered; the queue is not retried.
        logger::warn("Cutscene theater: '" + current_id_
            + "' never reported as running; dropping the queue.");
        if (!current_ends_raid_)
            unblack_due_ms_ = steady_ms() + kUnblackDelayMs;
        reset_playback();
        return;
    case playback::playing:
    {
        // The game ran its own null-director StopCutscene when the screen
        // closed, and that path reaches neither TimelineShowed nor the restore
        // at its tail -- which is why the HUD stayed hidden after a natural end
        // (measured on Terminal 2026-11-22). The server's end is not ours to
        // call here: that would be a skip, and this entry ended on its own.
        const std::string ended = current_id_;
        cutscene_api::client_timeline_showed(client, methods_, ended, false, "Cutscene theater end");
        finish_entry();
        logger::info("Cutscene theater " + describe_cutscene_state(client, server, ended));
        playback_ = playback::advancing;
        advance_due_ms_ = steady_ms() + kAdvanceDelayMs;
        return;
    }
    case playback::advancing:
        if (steady_ms() < advance_due_ms_)
            return;
        // Entry N's fade back in is a coroutine on its own clock. Starting the
        // next timeline while it is still running cancels it and leaves the
        // overlay opaque for the rest of the sequence (measured on Terminal:
        // alpha 0.170559 four seconds after Final_trkv_2 ended, while the next
        // entry was already playing). The scheduled check at the top of
        // gameworld_update clears the overlay first and re-arms the deadline.
        if (unblack_due_ms_ != 0)
            return;
        if (queue_.empty())
        {
            reset_playback();
            return;
        }
        if (!main_player)
        {
            logger::warn("Cutscene theater: local player vanished mid-sequence; queue dropped.");
            reset_playback();
            return;
        }
        {
            const std::string next = queue_.front();
            queue_.erase(queue_.begin());
            if (!start_entry(client, server, bank, main_player, next))
            {
                reset_playback();
                return;
            }
            current_id_ = next;
            playback_ = playback::starting;
            start_grace_due_ms_ = steady_ms() + kStartGraceMs;
        }
        return;
    case playback::idle:
        return;
    }
}

bool CutsceneTheaterModule::register_for_entry(Il2CppObject *client,
    const cutscene_api::timeline_data &entry) {
    const std::string scene = il2utils::conv_string(entry.scene_name);
    if (scene.empty())
    {
        logger::warn("Cutscene theater play refused: the bank entry names no scene.");
        return false;
    }

    // The controller is the authority on which director serves a scene: each
    // CutscenePlayableDirector registers itself in Start() under its Unity scene
    // name, which is the same string the bank entry carries. If both halves are
    // already there this entry needs nothing, and registering it again would be
    // wrong -- the cutscene-director insert is add-only in the game.
    Il2CppObject *playable_director =
        cutscene_api::registered_director(client, "_directorsByScene", scene);
    Il2CppObject *cutscene_director =
        cutscene_api::registered_director(client, "_cutscenePlayableDirectorByScene", scene);
    if (playable_director && cutscene_director)
    {
        logger::info("Cutscene theater directors already registered: scene=" + scene
            + ", directorObject=" + unity::get_name(unity::component_get_game_object(cutscene_director)));
        return true;
    }

    Il2CppImage *image = il2utils::resolve_image("Assembly-CSharp.dll");
    Il2CppObject *cutscene_type = image
        ? il2utils::get_system_type(image, "CommonAssets.Scripts.Cutscenes", "CutscenePlayableDirector")
        : nullptr;
    Il2CppImage *director_image = il2utils::resolve_image("UnityEngine.DirectorModule.dll");
    Il2CppObject *playable_type = director_image
        ? il2utils::get_system_type(director_image, "UnityEngine.Playables", "PlayableDirector")
        : nullptr;

    // Half a registration is still usable: the missing half is the same scene's
    // other component on the same GameObject.
    if (!playable_director && cutscene_director && playable_type)
        playable_director = unity::gameobject_get_component(
            unity::component_get_game_object(cutscene_director), playable_type);
    if (!cutscene_director && playable_director && cutscene_type)
        cutscene_director = unity::gameobject_get_component(
            unity::component_get_game_object(playable_director), cutscene_type);

    const std::string root_name = cutscene_api::first_object_name(entry);
    std::string matched_by = "registry";

    if (!playable_director || !cutscene_director)
    {
        size_t count = 0;
        Il2CppObject **objects = unity::find_objects_of_type(cutscene_type, &count, true);
        if (!objects || count == 0)
        {
            logger::warn("Cutscene theater play refused: no CutscenePlayableDirector was found for scene="
                + scene + " (bank root=" + root_name + ").");
            return false;
        }

        // Which director belongs to THIS entry, in order of authority:
        //  1. the entry's own TimelineAsset -- StartShowTimeline picks the
        //     director whose PlayableDirector.playableAsset IS that asset;
        //  2. its Unity scene name -- the key the game registers by;
        //  3. any ancestor carrying the bank's root name (the root is not
        //     necessarily the top-most object on this map);
        //  4. a map with a single director needs no match at all.
        Il2CppObject *chosen = nullptr;
        if (entry.timeline && playable_type)
        {
            for (size_t i = 0; i < count && !chosen; ++i)
            {
                Il2CppObject *game_object = unity::component_get_game_object(objects[i]);
                Il2CppObject *candidate = game_object
                    ? unity::gameobject_get_component(game_object, playable_type)
                    : nullptr;
                if (candidate && cutscene_api::playable_asset(candidate) == entry.timeline)
                {
                    chosen = objects[i];
                    matched_by = "timeline asset";
                }
            }
        }
        for (size_t i = 0; i < count && !chosen; ++i)
        {
            Il2CppObject *game_object = unity::component_get_game_object(objects[i]);
            if (game_object && cutscene_api::gameobject_scene_name(game_object) == scene)
            {
                chosen = objects[i];
                matched_by = "scene";
            }
        }
        for (size_t i = 0; i < count && !chosen; ++i)
        {
            Il2CppObject *game_object = unity::component_get_game_object(objects[i]);
            if (game_object && cutscene_api::has_named_ancestor(game_object, root_name.c_str()))
            {
                chosen = objects[i];
                matched_by = "root " + root_name;
            }
        }
        if (!chosen && count == 1)
        {
            chosen = objects[0];
            matched_by = "single director";
        }
        if (!chosen)
        {
            logger::warn("Cutscene theater play refused: none of " + std::to_string(count)
                + " CutscenePlayableDirector(s) matches scene=" + scene + " (bank root="
                + root_name + "); neither the scene name nor any ancestor matched.");
            return false;
        }

        cutscene_director = chosen;
        if (!playable_director && playable_type)
            playable_director = unity::gameobject_get_component(
                unity::component_get_game_object(chosen), playable_type);
    }

    if (!cutscene_director || !playable_director)
    {
        logger::warn("Cutscene theater play refused: director pair incomplete for scene=" + scene
            + " (cutscene=" + std::string(cutscene_director ? "yes" : "no")
            + ", playable=" + std::string(playable_director ? "yes" : "no") + ").");
        return false;
    }

    Il2CppString *scene_string = il2cpp::il2cpp_string_new(scene.c_str());
    if (!cutscene_api::registered_director(client, "_directorsByScene", scene))
        methods_.register_playable_director(client, scene_string, playable_director);
    if (!cutscene_api::registered_director(client, "_cutscenePlayableDirectorByScene", scene))
        methods_.register_cutscene_director(client, scene_string, cutscene_director);
    logger::info("Cutscene theater directors registered locally: scene=" + scene + ", matched by "
        + matched_by + ", directorObject="
        + unity::get_name(unity::component_get_game_object(cutscene_director)));
    return true;
}

float CutsceneTheaterModule::clear_black_screen() {
    Il2CppImage *image = il2utils::resolve_image("Assembly-CSharp.dll");
    const Il2CppClass *preloader = image
        ? il2utils::resolve_class(image, "EFT.UI", "PreloaderUI")
        : nullptr;
    if (!preloader)
        return -1.0f;

    Il2CppObject *instance = preloader_instance();
    if (!instance)
    {
        logger::warn("Cutscene theater: no live PreloaderUI instance; the black overlay was not reset.");
        return -1.0f;
    }

    const float before = overlay_alpha(instance);
    const MethodInfo *mi = nullptr;
    const auto set_black = il2utils::get_method<
        il2utils::with_methodinfo_t<void (*)(Il2CppObject *, bool, float, bool)>>(
        preloader, "SetBlackBlackScreen", 3, true, false, &mi);
    if (!set_black || !mi)
    {
        logger::warn("Cutscene theater: PreloaderUI.SetBlackBlackScreen did not resolve; overlay left as is.");
        return -1.0f;
    }

    // (on, alpha, raycast): deactivates the image's GameObject and zeroes it,
    // which is the same end state Co_ShowBlackImage's completion callback
    // leaves behind when its fade runs to the end.
    set_black(instance, false, 0.0f, false, mi);
    const float after = overlay_alpha(instance);
    logger::info("Cutscene theater: black overlay reset after playback (alpha "
        + std::to_string(before) + " -> " + std::to_string(after) + ").");
    return after;
}

void CutsceneTheaterModule::fill_options(Il2CppObject *bank, int count) {
    const std::string previous =
        cutscene_select_->option_count() ? cutscene_select_->get_selected() : std::string();
    ids_.clear();
    option_ptrs_.clear();
    std::string listed;
    for (int i = 0; i < count; ++i)
    {
        const cutscene_api::timeline_data *entry = cutscene_api::timeline_at(bank, i);
        if (!entry)
            continue;
        const std::string id = il2utils::conv_string(entry->cutscene_id);
        if (id.empty())
            continue;
        ids_.push_back(id);
        listed += (listed.empty() ? "" : ", ") + id;
    }

    for (const std::string &id : ids_)
        option_ptrs_.push_back(id.c_str());
    cutscene_select_->set_options(option_ptrs_);
    for (std::size_t i = 0; i < ids_.size(); ++i)
    {
        if (ids_[i] == previous)
        {
            cutscene_select_->set_value(static_cast<int>(i));
            break;
        }
    }
    bank_filled_ = bank;
    available_ = static_cast<int>(ids_.size());
    sequence_length_ = static_cast<int>(build_queue(bank, 0).size());
    const std::string stop_before =
        sequence_length_ < available_ ? ids_[sequence_length_] : std::string();
    logger::info("Cutscene theater bank: " + std::to_string(available_) + " playable entr"
        + (available_ == 1 ? std::string("y: ") : std::string("ies: ")) + listed
        + "; the intro sequence plays " + std::to_string(sequence_length_)
        + " of them in bank order"
        + (stop_before.empty()
            ? std::string(" (the bank carries no raid-ending entry; zone-triggered entries still play at their zone)")
            : ", stopping before the raid-ending '" + stop_before + "'"));
}

void CutsceneTheaterModule::clear_options() {
    ids_.clear();
    trigger_cutscene_ids_.clear();
    option_ptrs_.clear();
    cutscene_select_->set_options({});
    bank_filled_ = nullptr;
    available_ = 0;
    sequence_length_ = 0;
    ready_ = false;
}

void CutsceneTheaterModule::refuse(const std::string &reason) {
    ready_ = false;
    busy_ = false;
    if (reason != last_reason_)
    {
        last_reason_ = reason;
        logger::info("Cutscene theater unavailable: " + reason);
    }
}

void CutsceneTheaterModule::reset_raid() {
    const bool had_state = world_ || client_ || server_ || bank_filled_ || !ids_.empty();
    world_ = nullptr;
    world_epoch_ = 0;
    client_ = nullptr;
    server_ = nullptr;
    ready_ = false;
    busy_ = false;
    play_requested_ = false;
    play_sequence_requested_ = false;
    api_ready_ = false;
    methods_ = {};
    reset_playback();
    unblack_due_ms_ = 0;
    intro_auto_done_ = false;
    intro_auto_attempts_ = 0;
    intro_auto_due_ms_ = 0;
    rig_attempts_ = 0;
    rig_due_ms_ = 0;
    if (had_state)
    {
        clear_options();
        logger::info("Cutscene theater reset: left the raid.");
    }
    last_reason_ = "not in a raid";
}
