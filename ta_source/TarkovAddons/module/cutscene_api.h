#pragma once

// Shared plumbing for the game's own cutscene path.
//
// Two modules reach INTO the same objects -- IcebreakerScenarioModule, which
// starts the raid's scripted cutscene, and CutsceneTheaterModule, which starts
// one the player picks -- and both need the same four things: the managed
// layout of `MapTimelineData`, a bank walk, the closed `List<int>` the server's
// StartCutscene takes, and the controllers' method pointers. Keeping one copy
// here is what stops the two from disagreeing about a field offset, and the
// static_asserts below are what make a layout change fail at compile time
// rather than at the first playback.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

#include "../il2cpp/il2utils.h"
#include "../il2cpp/unity.h"
#include "../util/logger.h"
#include "scene_search.h"

namespace cutscene_api {

    // Whether the mod's cutscene features are switched on out of the box. The
    // TA_SPT variant is loaded by BepInEx beside the SPT server, so it is
    // opt-in there; every other build runs only inside a local raid and is on
    // by default. Both cutscene modules read this for their checkbox's initial
    // value, so the two cannot disagree about which build they are in.
    inline constexpr bool enabled_by_default =
#ifdef TA_SPT
        false;
#else
        true;
#endif


    // MapTimelineData is a managed STRUCT embedded in List<MapTimelineData>'s
    // backing array, so the first member sits at offset 0 -- there is no object
    // header. Offsets measured from the serialized bank in the game install
    // (see the Icebreaker work): the two bools are 4-byte padded in the
    // SERIALIZED form, which is what made the first hand parse fail.
    struct timeline_data
    {
        Il2CppString *cutscene_id;           // 0x00
        Il2CppString *scene_name;            // 0x08
        float duration;                      // 0x10
        std::uint32_t padding_14;            // 0x14
        Il2CppArray *start_actions;          // 0x18
        Il2CppArray *end_actions;            // 0x20
        bool can_skip;                       // 0x28
        bool has_subtitles;                  // 0x29
        std::uint8_t padding_2a[6];          // 0x2A
        Il2CppString *subtitle_id;           // 0x30
        Il2CppObject *timeline;              // 0x38 (PPtr<TimelineAsset>)
        Il2CppObject *timeline_object_names; // 0x40 List<string>
        Il2CppObject *timeline_objects;      // 0x48 List<GameObject>
        Il2CppObject *audio_data;            // 0x50 (PPtr)
    };

    struct timeline_list : Il2CppObject
    {
        Il2CppArray *items;
        std::int32_t size;
        std::int32_t version;
        Il2CppObject *sync_root;
    };

    static_assert(offsetof(timeline_data, start_actions) == 0x18);
    static_assert(offsetof(timeline_data, audio_data) == 0x50);
    static_assert(sizeof(timeline_data) == 0x58);
    static_assert(offsetof(timeline_list, items) == 0x10);
    static_assert(offsetof(timeline_list, size) == 0x18);

    using start_cutscene_sig = Il2CppObject *(*)(Il2CppObject *, Il2CppString *, Il2CppObject *, bool, bool, float);
    // StartCutscene reaches InitAction -> Dictionary<string, CutsceneBaseAction>, a
    // shared-generic body, so it must receive the hidden trailing MethodInfo* like
    // every other game call. The typedef keeps that impossible to forget.
    using start_cutscene_call = il2utils::with_methodinfo_t<start_cutscene_sig>;
    using register_director_sig = void (*)(Il2CppObject *, Il2CppString *, Il2CppObject *);
    using get_trigger_emitter_sig = Il2CppObject *(*)();
    using emit_rally_trigger_sig = void (*)(Il2CppObject *, int);
    // EndCutscenes reaches the same InitActions -> Dictionary<string,
    // CutsceneBaseAction> shared-generic body as StartCutscene does, so it owes
    // the hidden trailing MethodInfo* for the same reason (il2utils.h's
    // with_methodinfo note; crash of 2026-10-08).
    using end_cutscenes_sig = il2utils::with_methodinfo_t<void (*)(Il2CppObject *, Il2CppObject *)>;
    using show_skip_ui_sig = void (*)(Il2CppObject *);
    // StopCutscene(PlayableDirector director, bool skip). Called with a null
    // director -- the game's own skip callback does exactly that. It runs the
    // entry's END actions on the client, stops the directors, re-enables the
    // views DisableNoCutsceneObjectsViews hid, and clears _cutsceneId and
    // _cutsceneProcessId. InitAction reaches the shared Dictionary body, so it
    // owes the hidden MethodInfo* like StartCutscene does.
    using stop_cutscene_sig = il2utils::with_methodinfo_t<void (*)(Il2CppObject *, Il2CppObject *, bool)>;
    using set_ui_state_sig = il2utils::with_methodinfo_t<void (*)(Il2CppObject *, bool)>;
    // TimelineShowed(string timelineId, bool skip). Private, and reached from
    // StopCutscene only inside its per-director loop -- so a StopCutscene called
    // with a null director, which is what the skip path and a screen-close both
    // do, never runs it. Its tail is the half of an end that matters here:
    // ClientPlayerEffectsPauseController.UnpauseEffects and
    // TrySetGameUICanvasState(this, true) (ISIL 539/549). The front half reports
    // the process to the server, and StopCutscene has already overwritten
    // _cutsceneProcessId with 0/1 by then, so that lookup misses and only the
    // restore runs (ISIL 1486).
    using timeline_showed_sig = il2utils::with_methodinfo_t<void (*)(Il2CppObject *, Il2CppString *, bool)>;

    struct methods
    {
        start_cutscene_call start_cutscene = nullptr;
        const MethodInfo *start_cutscene_mi = nullptr;
        register_director_sig register_playable_director = nullptr;
        register_director_sig register_cutscene_director = nullptr;
        get_trigger_emitter_sig get_trigger_emitter = nullptr;
        emit_rally_trigger_sig emit_rally_trigger = nullptr;
        // The game's own skip pair: the server's EndCutscenes(processIds) -- which
        // hard-codes skip=true -- and the client's hold-to-skip prompt.
        end_cutscenes_sig end_cutscenes = nullptr;
        const MethodInfo *end_cutscenes_mi = nullptr;
        show_skip_ui_sig show_skip_ui = nullptr;
        stop_cutscene_sig stop_cutscene = nullptr;
        const MethodInfo *stop_cutscene_mi = nullptr;
        set_ui_state_sig set_ui_canvas = nullptr;
        const MethodInfo *set_ui_canvas_mi = nullptr;
        timeline_showed_sig timeline_showed = nullptr;
        const MethodInfo *timeline_showed_mi = nullptr;

        [[nodiscard]] bool start_ready() const { return start_cutscene && start_cutscene_mi; }
        [[nodiscard]] bool director_ready() const { return register_playable_director && register_cutscene_director; }
    };

    // EndCutscenes(List<int>) is one by-value reference parameter, so `this` stays
    // in RCX. The 2026-11-07 crash was a same-named member with a struct-by-value
    // parameter, which takes `this` in RDX -- this gate is the ABI half of identity.
    inline bool takes_one_list(const MethodInfo *method) {
        if (!method || method->parameters_count != 1 || !method->parameters || !method->parameters[0])
            return false;
        const Il2CppType *param = method->parameters[0];
        return !param->byref && (param->type == IL2CPP_TYPE_CLASS || param->type == IL2CPP_TYPE_GENERICINST);
    }

    // TimelineShowed is called by name into a private method: pin the shape so a
    // same-named overload cannot be handed a (string, bool) call.
    inline bool takes_string_bool(const MethodInfo *method) {
        if (!method || method->parameters_count != 2 || !method->parameters
            || !method->parameters[0] || !method->parameters[1])
            return false;
        return method->parameters[0]->type == IL2CPP_TYPE_STRING
            && method->parameters[1]->type == IL2CPP_TYPE_BOOLEAN;
    }

    // Resolved fresh each call; il2utils memoises the image/class/method lookups,
    // and the caller decides whether a partial answer is enough.
    inline methods resolve_methods() {
        methods m{};
        Il2CppImage *image = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!image)
            return m;

        constexpr const char *ns = "CommonAssets.Scripts.Cutscenes";

        const Il2CppClass *server_controller =
            il2utils::resolve_class(image, ns, "CutscenesServerController");
        m.start_cutscene = il2utils::get_method<start_cutscene_call>(
            server_controller, "StartCutscene", 5, true, false, &m.start_cutscene_mi);
        const MethodInfo *end_cutscenes_mi = nullptr;
        m.end_cutscenes = il2utils::get_method<end_cutscenes_sig>(
            server_controller, "EndCutscenes", 1, true, false, &end_cutscenes_mi);
        if (!takes_one_list(end_cutscenes_mi))
            m.end_cutscenes = nullptr;
        else
            m.end_cutscenes_mi = end_cutscenes_mi;

        const Il2CppClass *client_controller =
            il2utils::resolve_class(image, ns, "CutscenesClientController");
        m.register_playable_director = il2utils::get_method<register_director_sig>(
            client_controller, "RegisterPlayableDirector", 2, true, false);
        m.register_cutscene_director = il2utils::get_method<register_director_sig>(
            client_controller, "RegisterCutscenePlayableDirector", 2, true, false);
        m.show_skip_ui = il2utils::get_method<show_skip_ui_sig>(
            client_controller, "ShowCutsceneSkipUI", 0, true, false);
        m.stop_cutscene = il2utils::get_method<stop_cutscene_sig>(
            client_controller, "StopCutscene", 2, true, false, &m.stop_cutscene_mi);
        m.set_ui_canvas = il2utils::get_method<set_ui_state_sig>(
            client_controller, "TrySetGameUICanvasState", 1, true, false, &m.set_ui_canvas_mi);
        const MethodInfo *timeline_showed_mi = nullptr;
        m.timeline_showed = il2utils::get_method<timeline_showed_sig>(
            client_controller, "TimelineShowed", 2, true, false, &timeline_showed_mi);
        if (!takes_string_bool(timeline_showed_mi))
        {
            logger::warn("Cutscene: TimelineShowed is not (string, bool); the end-of-entry restore will not be run.");
            m.timeline_showed = nullptr;
        }
        else
            m.timeline_showed_mi = timeline_showed_mi;

        const Il2CppClass *triggers_emitter =
            il2utils::resolve_class(image, "EFT.GameTriggers", "TriggersEmitter");
        m.get_trigger_emitter = il2utils::get_method<get_trigger_emitter_sig>(
            triggers_emitter, "get_Instance", 0, true, false);

        const Il2CppClass *rally_zone =
            il2utils::resolve_class(image, "EFT.GameTriggers", "TriggerRallyZone");
        m.emit_rally_trigger = il2utils::get_method<emit_rally_trigger_sig>(
            rally_zone, "EmitTrigger", 1, true, false);

        return m;
    }

    inline Il2CppObject *object_field(Il2CppObject *object, const char *name) {
        if (!object || !object->klass)
            return nullptr;
        const FieldInfo *field = il2utils::resolve_field(object->klass, name);
        if (!field || field->offset <= 0)
            return nullptr;
        Il2CppObject *out = nullptr;
        return il2utils::try_read_field<Il2CppObject *>(object, field, out) ? out : nullptr;
    }

    inline std::string string_field(Il2CppObject *object, const char *name) {
        return il2utils::conv_string(reinterpret_cast<Il2CppString *>(object_field(object, name)));
    }

    template <typename T>
    inline T value_field(Il2CppObject *object, const char *name) {
        if (!object || !object->klass)
            return {};
        const FieldInfo *field = il2utils::resolve_field(object->klass, name);
        if (!field || field->offset <= 0)
            return {};
        T out{};
        return il2utils::try_read_field<T>(object, field, out) ? out : T{};
    }

    // The field's storage, for the few writes this file makes. A struct field
    // (`_currentTimelineData`) is pointed at whole; its members are offset from here.
    template <typename T>
    inline T *field_address(Il2CppObject *object, const char *name) {
        if (!object || !object->klass)
            return nullptr;
        const FieldInfo *field = il2utils::resolve_field(object->klass, name);
        if (!field || field->offset <= 0)
            return nullptr;
        return reinterpret_cast<T *>(reinterpret_cast<std::uintptr_t>(object) + field->offset);
    }

    inline std::string string_array(Il2CppArray *array) {
        if (!array || array->max_length == 0)
            return "[]";
        std::ostringstream out;
        out << '[';
        auto **strings = reinterpret_cast<Il2CppString **>(&array->data);
        for (il2cpp_array_size_t i = 0; i < array->max_length; ++i)
        {
            if (i)
                out << ", ";
            out << il2utils::conv_string(strings[i]);
        }
        out << ']';
        return out.str();
    }

    inline timeline_list *timelines(Il2CppObject *bank) {
        return reinterpret_cast<timeline_list *>(object_field(bank, "timelines"));
    }

    // The live count, clamped into the backing array. `size` is _size; the
    // array's max_length can be larger (capacity), and the tail is null.
    inline std::int32_t timeline_count(Il2CppObject *bank) {
        auto *list = timelines(bank);
        if (!list || !list->items || list->size <= 0)
            return 0;
        return std::min<std::int32_t>(list->size, static_cast<std::int32_t>(list->items->max_length));
    }

    // `&items->data` is the ADDRESS of the array's first element slot -- never
    // `items->data`, whose VALUE is a pointer to that slot (see
    // docs/ARRAY_ACCESS.md). The result is the element base the index walks.
    inline const timeline_data *timeline_at(Il2CppObject *bank, const std::int32_t index) {
        auto *list = timelines(bank);
        if (!list || !list->items || index < 0 || index >= timeline_count(bank))
            return nullptr;
        const auto *entries = reinterpret_cast<const timeline_data *>(&list->items->data);
        return &entries[index];
    }

    inline const timeline_data *find_timeline(Il2CppObject *bank, const char *cutscene_id) {
        const std::int32_t count = timeline_count(bank);
        for (std::int32_t i = 0; i < count; ++i)
        {
            const timeline_data *entry = timeline_at(bank, i);
            if (entry && il2utils::conv_string(entry->cutscene_id) == cutscene_id)
                return entry;
        }
        return nullptr;
    }

    // The same entry, for the two fields the rig search writes. The element
    // lives inside the List<MapTimelineData>'s backing array, so the pointer is
    // valid exactly as long as that list is.
    inline timeline_data *timeline_at_mut(Il2CppObject *bank, const std::int32_t index) {
        return const_cast<timeline_data *>(timeline_at(bank, index));
    }

    // The FIRST name a bank entry says it owns: timelineObjectsName[0], or the
    // first GameObject in timelineObjects when the name list is empty. Either
    // one names the root the entry's director lives under, which is what lets a
    // map with several cutscene roots pick the right director.
    inline std::string first_object_name(const timeline_data &entry) {
        auto *names = reinterpret_cast<unity::list *>(entry.timeline_object_names);
        if (names && names->m_p_list_array && names->m_i_size > 0)
        {
            auto **strings = reinterpret_cast<Il2CppString **>(&names->m_p_list_array->data);
            const std::string name = il2utils::conv_string(strings[0]);
            if (!name.empty())
                return name;
        }

        auto *objects = reinterpret_cast<unity::list *>(entry.timeline_objects);
        if (objects && objects->m_p_list_array && objects->m_i_size > 0)
        {
            auto **items = reinterpret_cast<Il2CppObject **>(&objects->m_p_list_array->data);
            if (items[0])
                return unity::get_name(items[0]);
        }
        return {};
    }

    // The top-most GameObject above a component's own. Cutscene roots are the
    // scene objects the bank names, and a director may sit anywhere below one.
    inline Il2CppObject *root_game_object(Il2CppObject *game_object) {
        Il2CppObject *transform = unity::gameobject_get_transform(game_object);
        if (!transform)
            return nullptr;
        while (Il2CppObject *parent = unity::transform_get_parent(transform))
            transform = parent;
        return unity::transform_get_game_object(transform);
    }

    // True when `name` belongs to `game_object` or ANY ancestor, not only the
    // top-most one. The bank names the object it hides per entry, and on a map
    // where those roots sit under a scene wrapper the apex carries the scene's
    // name -- which is why an equality test against root_game_object() refused
    // every Terminal entry.
    inline bool has_named_ancestor(Il2CppObject *game_object, const char *name) {
        if (!game_object || !name || !*name)
            return false;
        Il2CppObject *transform = unity::gameobject_get_transform(game_object);
        for (Il2CppObject *t = transform; t; t = unity::transform_get_parent(t)) {
            Il2CppObject *current = unity::transform_get_game_object(t);
            if (current && unity::name_equals(current, name))
                return true;
        }
        return false;
    }

    // Unity scene name of a GameObject -- the key CutscenePlayableDirector's own
    // RegisterCoroutine uses for the client controller's director dictionaries,
    // and the same string MapTimelineData carries as `sceneName`. Empty when the
    // bindings did not resolve; callers treat that as "this strategy is
    // unavailable", never as "the object is in no scene".
    struct scene_handle { int value; };

    namespace detail {
        struct scene_name_methods {
            using get_scene_sig = il2utils::with_methodinfo_t<scene_handle (*)(Il2CppObject *)>;
            using get_name_sig = il2utils::with_methodinfo_t<Il2CppString *(*)(int)>;
            get_scene_sig get_scene = nullptr;
            get_name_sig get_name = nullptr;
            const MethodInfo *get_scene_mi = nullptr;
            const MethodInfo *get_name_mi = nullptr;
        };

        inline const scene_name_methods &scene_name_api() {
            static const scene_name_methods api = [] {
                scene_name_methods found{};
                Il2CppImage *core = il2utils::resolve_image("UnityEngine.CoreModule.dll");
                if (!core)
                    return found;
                const Il2CppClass *game_object =
                    il2utils::resolve_class(core, "UnityEngine", "GameObject");
                found.get_scene = il2utils::get_method<scene_name_methods::get_scene_sig>(
                    game_object, "get_scene", 0, false, false, &found.get_scene_mi);
                const Il2CppClass *scene = il2utils::resolve_class(
                    core, "UnityEngine.SceneManagement", "Scene");
                // GetNameInternal(int) is the body Scene.get_name() tail-calls, so
                // this takes the 4-byte handle the struct carries and no by-ref
                // `this` -- the ABI is one int in, one string out.
                found.get_name = il2utils::get_method<scene_name_methods::get_name_sig>(
                    scene, "GetNameInternal", 1, false, false, &found.get_name_mi);
                return found;
            }();
            return api;
        }
    } // namespace detail

    inline std::string gameobject_scene_name(Il2CppObject *game_object) {
        if (!game_object)
            return {};
        const detail::scene_name_methods &api = detail::scene_name_api();
        if (!api.get_scene || !api.get_scene_mi || !api.get_name || !api.get_name_mi)
            return {};
        const scene_handle scene = api.get_scene(game_object, api.get_scene_mi);
        if (scene.value == 0)
            return {};
        return il2utils::conv_string(api.get_name(scene.value, api.get_name_mi));
    }

    // A director the client controller already holds for this scene name.
    // `_directorsByScene` and `_cutscenePlayableDirectorByScene` are both
    // Dictionary<string, T> filled by CutscenePlayableDirector.RegisterCoroutine,
    // keyed by the director's own Unity scene name -- the same string the bank
    // entry carries. The game's second registry insert is add-only, so a lookup
    // has to happen before registering or a duplicate key throws in managed code.
    inline Il2CppObject *registered_director(Il2CppObject *client, const char *field_name,
        const std::string &scene) {
        if (!client || scene.empty())
            return nullptr;
        auto *dict = reinterpret_cast<unity::dict<Il2CppString *, Il2CppObject *> *>(
            object_field(client, field_name));
        if (!dict || !dict->m_p_entries)
            return nullptr;
        for (int i = 0; i < dict->m_i_count; ++i) {
            Il2CppString *key = dict->get_key_by_index(i);
            if (key && il2utils::conv_string(key) == scene) {
                Il2CppObject *value = dict->get_value_by_index(i);
                return unity::is_unity_object_alive(value) ? value : nullptr;
            }
        }
        return nullptr;
    }

    // PlayableDirector.playableAsset. CutscenesClientController.StartShowTimeline
    // walks the registered directors and picks the one whose asset IS the bank
    // entry's `timeline`, so this identity is the selection the game itself makes
    // -- stronger than any name, and available for a director the bank never
    // named.
    namespace detail {
        struct playable_asset_methods {
            using sig = il2utils::with_methodinfo_t<Il2CppObject *(*)(Il2CppObject *)>;
            sig get = nullptr;
            const MethodInfo *mi = nullptr;
        };

        inline const playable_asset_methods &playable_asset_api() {
            static const playable_asset_methods api = [] {
                playable_asset_methods found{};
                Il2CppImage *image = il2utils::resolve_image("UnityEngine.DirectorModule.dll");
                const Il2CppClass *klass = image
                    ? il2utils::resolve_class(image, "UnityEngine.Playables", "PlayableDirector")
                    : nullptr;
                found.get = il2utils::get_method<playable_asset_methods::sig>(
                    klass, "get_playableAsset", 0, false, false, &found.mi);
                return found;
            }();
            return api;
        }
    } // namespace detail

    inline Il2CppObject *playable_asset(Il2CppObject *playable_director) {
        if (!playable_director)
            return nullptr;
        const detail::playable_asset_methods &api = detail::playable_asset_api();
        return (api.get && api.mi) ? api.get(playable_director, api.mi) : nullptr;
    }

    inline bool is_class_or_parent(Il2CppObject *object, const char *name) {
        for (const Il2CppClass *klass = object ? object->klass : nullptr; klass; klass = klass->parent)
        {
            if (klass->name && std::string(klass->name) == name)
                return true;
        }
        return false;
    }

    // Offline/local raids are the ONLY world this DLL may start a cutscene in.
    // A live raid's cutscene is the server's to start: its process bookkeeping,
    // its participants and its world-mutating start/end actions all belong to
    // the authority we are not.
    inline bool is_local_world(Il2CppObject *object) {
        return is_class_or_parent(object, "ClientLocalGameWorld");
    }

    // The closed List<int> StartCutscene takes, built from a LIVE instance of the
    // same type: CutscenesClientController constructs _playersIDs in its own
    // .ctor, so its klass is available before the first cutscene and is the
    // dependable source. Only the KLASS is taken -- the backing array belongs to
    // that list and is not this list's to touch.
    //
    // il2cpp_object_new zeroes the object but runs no constructor, and
    // List<T>.Add reads _items.Length before it grows -- so the empty backing
    // array the default ctor installs has to exist first. Both calls pass the
    // hidden trailing MethodInfo*, as every game method does.
    // A new, empty managed list of the SAME closed generic type as a live one.
    // il2cpp_object_new zeroes the object but runs no constructor, and
    // List<T>.Add reads _items.Length before it grows -- so the default ctor has
    // to install the empty backing array first, and both halves take the hidden
    // trailing MethodInfo* like every game method does.
    inline Il2CppObject *make_list_like(Il2CppObject *template_list) {
        if (!template_list || !template_list->klass)
            return nullptr;
        const Il2CppClass *list_class = template_list->klass;
        // Observe-only: Object::New runs Class::Init when the class is not initialised
        // (recursive parent walk). The template list is a live object so its class is
        // already initialised, but gate anyway rather than allocate through a stale class.
        if (!il2cpp::il2cpp_class_initialized(list_class))
            return nullptr;
        Il2CppObject *list = il2cpp::il2cpp_object_new(list_class);
        if (!list)
            return nullptr;
        const MethodInfo *ctor_mi = nullptr;
        const auto ctor = il2utils::get_method<il2utils::with_methodinfo_t<void (*)(Il2CppObject *)>>(
            list_class, ".ctor", 0, true, false, &ctor_mi);
        if (!ctor || !ctor_mi)
            return nullptr;
        ctor(list, ctor_mi);
        return list;
    }

    inline bool list_add_object(Il2CppObject *list, Il2CppObject *value) {
        if (!list || !list->klass || !value)
            return false;
        const MethodInfo *add_mi = nullptr;
        const auto add = il2utils::get_method<
            il2utils::with_methodinfo_t<void (*)(Il2CppObject *, Il2CppObject *)>>(
            list->klass, "Add", 1, true, false, &add_mi);
        if (!add || !add_mi)
            return false;
        add(list, value, add_mi);
        return true;
    }

    // GameObject.SetActive(bool). Not shared-generic, but the MethodInfo* is
    // passed anyway: every IL2CPP body takes it and none of them requires it.
    inline bool gameobject_set_active(Il2CppObject *game_object, bool active) {
        if (!game_object || !game_object->klass)
            return false;
        const MethodInfo *mi = nullptr;
        const auto fn = il2utils::get_method<
            il2utils::with_methodinfo_t<void (*)(Il2CppObject *, bool)>>(
            game_object->klass, "SetActive", 1, false, false, &mi);
        if (!fn || !mi)
            return false;
        fn(game_object, active, mi);
        return true;
    }

    // The closed List<GameObject> class, taken from a LIVE instance of it. The
    // scene's own CutsceneBaseActions each hold one (`objects`), and a bank
    // entry another pass already filled holds the same type -- either is enough.
    inline Il2CppObject *object_list_template(Il2CppObject *client) {
        auto *actions = reinterpret_cast<unity::dict<Il2CppString *, Il2CppObject *> *>(
            object_field(client, "_actions"));
        if (actions && actions->m_p_entries) {
            const int capacity = static_cast<int>(actions->m_p_entries->max_length);
            for (int i = 0; i < capacity; ++i)
            {
                Il2CppObject *action = actions->get_value_by_index(i);
                if (!action)
                    continue;
                if (Il2CppObject *objects = object_field(action, "objects"))
                    return objects;
            }
        }
        return nullptr;
    }

    inline Il2CppObject *make_int_list(Il2CppObject *client_controller, int value, const char *log_tag,
        const char *value_label) {
        if (value <= 0)
        {
            logger::warn(std::string(log_tag) + ": " + value_label + " is " + std::to_string(value)
                + "; nothing to add.");
            return nullptr;
        }

        Il2CppObject *template_list = object_field(client_controller, "_playersIDs");
        if (!template_list || !template_list->klass)
        {
            logger::warn(std::string(log_tag)
                + ": client controller has no live List<int> (_playersIDs) to take the type from.");
            return nullptr;
        }
        Il2CppObject *list = make_list_like(template_list);
        if (!list)
        {
            logger::warn(std::string(log_tag) + ": the List<int> could not be constructed.");
            return nullptr;
        }

        const MethodInfo *add_mi = nullptr;
        const auto add = il2utils::get_method<il2utils::with_methodinfo_t<void (*)(Il2CppObject *, int)>>(
            list->klass, "Add", 1, true, false, &add_mi);
        if (!add || !add_mi)
            return nullptr;
        add(list, value, add_mi);
        return list;
    }

    inline Il2CppObject *make_player_id_list(Il2CppObject *client_controller, int player_id,
        const char *log_tag) {
        return make_int_list(client_controller, player_id, log_tag, "player Id");
    }

    // The prompt is vanilla CutsceneSkipUI: it shows the hold ring, records the
    // completion itself, and its local path then asks the SERVER for a skip --
    // which this DLL is, so the prompt is the doorway and end_cutscene_now below
    // is the action. CanShowCutsceneSkipUI refuses offline and on the bank entry's
    // canSkip; both are ours to relax for the length of this one call, and both go
    // back before it returns (_offlineMode also gates the client's own
    // SendSkipIntention and EndCutscene report). The process id and GameUI's
    // prompt are read, never forced: with either missing there is nothing to
    // attach a prompt to. Logs each time it has to attach one; the already-up
    // path is a single silent field read.
    inline bool ensure_skip_prompt(Il2CppObject *client, const methods &m, const char *log_tag) {
        if (!client || !m.show_skip_ui)
            return false;
        if (object_field(client, "_cutsceneSkipUI"))
            return true;
        if (value_field<std::uint8_t>(client, "_skipUiActive"))
            return false;
        if (value_field<int>(client, "_cutsceneProcessId") <= 0)
            return false;

        auto *offline = field_address<std::uint8_t>(client, "_offlineMode");
        auto *timeline = field_address<std::uint8_t>(client, "_currentTimelineData");
        if (!offline || !timeline)
            return false;
        std::uint8_t *can_skip = timeline + offsetof(timeline_data, can_skip);
        const std::uint8_t bank_can_skip = *can_skip;
        const std::uint8_t was_offline = *offline;
        *offline = 0;
        *can_skip = 1;
        m.show_skip_ui(client);
        *offline = was_offline;
        *can_skip = bank_can_skip;

        if (!object_field(client, "_cutsceneSkipUI"))
            return false;
        logger::info(std::string(log_tag) + ": the game's hold-to-skip prompt is up (bank canSkip="
            + std::to_string(bank_can_skip) + "; offline gate relaxed for the call).");
        return true;
    }

    // True once the player has completed the prompt's hold. Close()/SetDefaultState()
    // clear the flag, so it belongs to one playback only.
    inline bool skip_prompt_completed(Il2CppObject *client) {
        Il2CppObject *ui = object_field(client, "_cutsceneSkipUI");
        if (!ui || !ui->klass)
            return false;
        const FieldInfo *field = il2utils::resolve_field(ui->klass, "_skipCompleted");
        if (!field || field->offset <= 0)
            return false;
        return *reinterpret_cast<const std::uint8_t *>(reinterpret_cast<std::uintptr_t>(ui) + field->offset) != 0;
    }

    // The server's own skip: EndCutscenes -> EndCutscene(skip=true). That is what
    // runs the entry's END actions, restores DamageCoeff on every participant
    // and posts CutSceneEndEvent / CutsceneSkipEventFromServer. On its own it
    // does NOT stop the client's timeline: in a live raid the skip event's
    // client handler (OnSkipEvent) is what stops it, and that handler first
    // paints the black overlay to 1 and only then calls StopCutscene -- so with
    // the overlay already at 0 (measured 2026-11-22: alpha 0.000000 when the
    // hold completed) it never reached the stop, the timeline played on, the
    // entry's END actions' fade-in never ran (screen stayed black) and the
    // players DisableNoCutsceneObjectsViews had paused stayed frozen in T-pose.
    // finish_playback below supplies that missing half. EndCutscene only acts on
    // processes still in _cutsceneProcesses, so a same-frame natural end makes
    // this a no-op.
    inline bool end_cutscene_now(Il2CppObject *client, Il2CppObject *server, const methods &m,
        const char *log_tag) {
        if (!client || !server || !m.end_cutscenes)
        {
            logger::warn(std::string(log_tag) + ": the server's EndCutscenes did not resolve; playback retained.");
            return false;
        }
        const std::string id = string_field(client, "_cutsceneId");
        const int process_id = value_field<int>(client, "_cutsceneProcessId");
        if (id.empty() || process_id <= 0)
        {
            logger::warn(std::string(log_tag) + ": no running process (id=" + id + ", processId="
                + std::to_string(process_id) + "); playback retained.");
            return false;
        }
        Il2CppObject *ids = make_int_list(client, process_id, log_tag, "process Id");
        if (!ids)
            return false;
        m.end_cutscenes(server, ids, m.end_cutscenes_mi);
        return true;
    }

    // The client half of an end. StopCutscene is what the game calls when a
    // director stops on its own, and what OnSkipEvent calls after its black-out
    // callback; nothing calls it in this local raid when the end came from
    // end_cutscene_now. A no-op when the server's end already propagated (the
    // client cleared _cutsceneId itself).
    inline bool client_stop_cutscene(Il2CppObject *client, const methods &m, bool skip,
        const char *log_tag) {
        if (!client || !m.stop_cutscene || !m.stop_cutscene_mi)
        {
            logger::warn(std::string(log_tag)
                + ": the client's StopCutscene did not resolve; the timeline is left running.");
            return false;
        }
        const std::string id = string_field(client, "_cutsceneId");
        if (id.empty())
            return true;
        const int process_id = value_field<int>(client, "_cutsceneProcessId");
        m.stop_cutscene(client, nullptr, skip, m.stop_cutscene_mi);
        logger::info(std::string(log_tag) + ": client StopCutscene('" + id + "', process "
            + std::to_string(process_id) + ", skip=" + (skip ? "true" : "false") + ")");
        return true;
    }

    // The half of an end that a null-director StopCutscene skips. Called AFTER
    // the client's own stop, which has already overwritten _cutsceneProcessId
    // with 0/1, so the report to the server cannot fire a second EndCutscene;
    // what runs is the restore: effects unpause and the GameUI canvas back on.
    inline bool client_timeline_showed(Il2CppObject *client, const methods &m,
        const std::string &timeline_id, bool skip, const char *log_tag) {
        if (!client || !m.timeline_showed || !m.timeline_showed_mi)
        {
            logger::warn(std::string(log_tag)
                + ": TimelineShowed did not resolve; the HUD canvas and the effects pause stay as the game left them.");
            return false;
        }
        if (timeline_id.empty())
            return false;
        m.timeline_showed(client, il2cpp::il2cpp_string_new(timeline_id.c_str()), skip,
            m.timeline_showed_mi);
        logger::info(std::string(log_tag) + ": TimelineShowed('" + timeline_id + "', skip="
            + (skip ? "true" : "false") + ") restored the canvas and unpaused the effects.");
        return true;
    }

    // End a playback the module started, both halves, in the game's order: the
    // server first (END actions, DamageCoeff, the events), then the client's own
    // stop for whatever the server's end did not reach, then TimelineShowed for
    // the restore that the null-director stop skipped.
    inline bool finish_playback(Il2CppObject *client, Il2CppObject *server, const methods &m,
        bool skip, const char *log_tag) {
        const std::string id = string_field(client, "_cutsceneId");
        if (!end_cutscene_now(client, server, m, log_tag))
            return false;
        client_stop_cutscene(client, m, skip, log_tag);
        client_timeline_showed(client, m, id, skip, log_tag);
        if (m.set_ui_canvas && m.set_ui_canvas_mi)
            m.set_ui_canvas(client, true, m.set_ui_canvas_mi);
        return true;
    }

} // namespace cutscene_api
