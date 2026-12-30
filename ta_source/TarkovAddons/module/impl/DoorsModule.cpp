#include "common.h"
#include "DoorsModule.h"
#include "../cutscene_api.h"
#include "../eft_api.h"
#include "../scene_search.h"

DoorsModule::DoorsModule() : Module("Door Unlocker", Exploit, "door_unlocker_mod"),
                             section_doors_(conf(new MenuSectionValue("doors_sec"))),
                             unlock_doors(conf(new ActionRowValue([this] { unlock_doors_impl(); }, "unlock_doors_btn"))),
                             always_breach_door(conf(new CheckboxValue(false, "always_breach_door_cb"))),
                             bypass_interaction_check(conf(new CheckboxValue(false, "bypass_interaction_check_cb"))),
                             unlock_ray_range(conf(new FloatSliderEditableValue(20.f, 3.f, 50.f, "interaction_probe_range_itm"))) {}

void DoorsModule::application_update() {
    TA_ZONE_N("doors::application_update");
    combat_feel::always_breach_ui = always_breach_door->get_value();
    // World edge: g_main_player_ names a raid-scoped player that is destroyed when
    // the raid ends, with the next world reusing the address. Drop it here so the
    // L2b card-reader path can never read RaidId through a freed player.
    if (!game_state::is_in_raid)
        g_main_player_.reset();
    apply_interaction_unlock();
}

void DoorsModule::gameworld_update(const Il2CppClass* game_world_class, Il2CppObjectInstance,
    Il2CppObjectInstance main_player) {
    TA_ZONE_N("doors::gameworld_update");
    g_main_player_.attach(main_player.get_instance());
    if (!unlock_doors_action_.take(game_state::is_in_raid)) return;

    Il2CppObject* door_type = il2utils::get_system_type(game_world_class->image, "EFT.Interactive", "Door");
    // Shared walk (module/scene_search.h), forced. This is the user's "unlock all doors" press:
    // it is rare, it is visible, and a cached list would silently leave out a door that
    // streamed in after the last walk. Forcing costs the scene walk, as it always did, and
    // refreshes the entry every verifier reads.
    const scene_search::view door_view =
        scene_search::find_objects(door_type, false, GetTickCount64(), 0);
    for (size_t i = 0; i < door_view.objects.size(); ++i)
    {
        Il2CppObjectInstance door(door_view.objects[i]);
        const auto set_state = door.get_method<void (*)(Il2CppObject*, int)>("set_DoorState", 1);
        if (set_state) set_state(door.get_instance(), static_cast<int>(eft_api::door_state::shut));
    }
    logger::debug("Unlocked Doors");
}



void DoorsModule::unlock_doors_impl() {
    unlock_doors_action_.request(game_state::is_in_raid);
}

namespace {
// The look-to-unlock raycast must hit the INTERACTIVE layer, not the ESP's AI
// vision mask alone: CardReaders (and other interactables) keep their interaction
// collider on LayersMaskController.InteractiveLayer, which HighPolyWithTerrainMaskAI
// does not include, so a CardReader is never hit and silently falls through.
// Returns the Interactive bitmask, or 0 when the static has not resolved.
int interactive_layer_mask() {
    static int cached = 0;
    static bool tried = false;
    if (tried) return cached;
    const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!img) return 0;
    const Il2CppClass* cls = il2utils::resolve_class(img, "", "LayersMaskController");
    if (!cls) return 0;
    bool ok = false;
    // Observe-only: read_static_layer_mask waits for the game's
    // LayersMaskController..cctor (il2cpp_class_cctor_done), so a not-ready read
    // reports ok=false and this retries next pass instead of pinning 0. Only cache
    // a resolved, non-zero mask.
    const int mask = skeleton_vis::read_static_layer_mask(cls, "InteractiveMask", &ok);
    if (ok && mask != 0)
    {
        tried = true;
        cached = mask;
        logger::debug("Door Unlocker L2b: InteractiveMask = 0x{:08x}", static_cast<unsigned>(mask));
    }
    return cached;
}

// QueryTriggerInteraction.Collide -- interactables expose trigger colliders, which
// the ESP's Ignore (1) setting skips.
constexpr int query_collide_triggers = 2;
} // namespace

void DoorsModule::apply_interaction_unlock() {
    if (!bypass_interaction_check->get_value() || !game_state::is_in_raid)
        return;

    ULONGLONG now = GetTickCount64();
    if (now - g_last_unlock_ray_ms < 150) return;
    g_last_unlock_ray_ms = now;

    // Force-init skeleton_vis on demand so this works without ESP.
    if (!skeleton_vis::is_ready())
        return;

    Il2CppObject* cam = unity::get_current_camera();
    if (!cam) return;
    Il2CppObject* cam_go = unity::component_get_game_object(cam);
    if (!cam_go) return;
    Il2CppObject* cam_tr = unity::gameobject_get_transform(cam_go);
    if (!cam_tr) return;

    unity::vector3 cam_pos = unity::transform_get_pos(cam_tr);
    unity::vector3 fwd{};
    {
        Il2CppObjectInstance tr(cam_tr);
        const auto get_fwd = tr.get_method<unity::vector3* (*)(unity::vector3*, Il2CppObject*)>("get_forward", 0, false);
        if (!get_fwd) return;
        get_fwd(&fwd, cam_tr);
    }

    const float range = unlock_ray_range->get_value();
    const unity::vector3 end{
        cam_pos.x + fwd.x * range,
        cam_pos.y + fwd.y * range,
        cam_pos.z + fwd.z * range};

    skeleton_vis::raycast_hit hit{};
    const int ray_mask = skeleton_vis::try_get_occlusion_layer_mask() | interactive_layer_mask();
    if (!skeleton_vis::linecast(cam_pos, end, ray_mask, query_collide_triggers, &hit))
        return;
    if (hit.m_distance < 0.1f || unity::length(hit.m_normal) < 0.1f)
        return;

    Il2CppObject* hit_tr = skeleton_vis::hit_get_transform(&hit);
    if (!hit_tr) return;
    Il2CppObject* go = unity::component_get_game_object(hit_tr);
    if (!go) return;
    std::string go_name = unity::get_name(go);

    static Il2CppObject* s_wio_type = nullptr;
    if (!s_wio_type)
    {
        const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!img) return;
        s_wio_type = il2utils::get_system_type(img, "EFT.Interactive", "WorldInteractiveObject");
    }
    if (!s_wio_type) return;

    // Hit GO + up to two ancestors (interactables are often parented under
    // their interactive root).
    Il2CppObject* wio = nullptr;
    Il2CppObject* cur_go = go;
    for (int depth = 0; depth < 3 && cur_go; ++depth)
    {
        wio = unity::gameobject_get_component(cur_go, s_wio_type);
        if (wio) break;
        Il2CppObject* tr = unity::gameobject_get_transform(cur_go);
        if (!tr) break;
        cur_go = unity::transform_get_parent(tr);
        cur_go = cur_go ? unity::component_get_game_object(cur_go) : nullptr;
    }
    if (!wio) return;
    // `wio` came from a raycast hit, not a validated cache: gate it before any
    // dereference below (is_class_or_parent walks the klass chain, and
    // unlock_card_reader's trusted _keyMap read drives Class::Init).
    if (!eft_api::is_il2cpp_object_likely_valid(wio)) return;

    // A CardReader's unlock is a trigger emission, not a DoorState write; the
    // object it reveals is subscribed to the trigger, not to the reader's state.
    if (cutscene_api::is_class_or_parent(wio, "CardReader"))
    {
        unlock_card_reader(wio, go_name);
        return;
    }

    int state = -1;
    {
        Il2CppObjectInstance wio_inst(wio);
        if (const auto get_state = wio_inst.get_method<int (*)(Il2CppObject*)>("get_DoorState", 0))
            state = get_state(wio);
    }
    if (state != static_cast<int>(eft_api::door_state::locked)) return; // only Locked(1) — leave Shut/Open/busy alone

    // Subclasses (Door, LootableContainer, ...) override set_DoorState —
    // resolving via the instance class covers it.
    Il2CppObjectInstance wio_inst(wio);
    if (const auto set_state = wio_inst.get_method<void (*)(Il2CppObject*, int)>("set_DoorState", 1))
    {
        set_state(wio, static_cast<int>(eft_api::door_state::shut));
        logger::debug(
            "Door Unlocker L2b: unlocked '{}' ({}: Locked -> Shut)", go_name,
            wio->klass && wio->klass->name ? wio->klass->name : "?");
    }
}

void DoorsModule::unlock_card_reader(Il2CppObject* reader, const std::string& go_name) {
    // Liveness, not just non-null: the _keyMap read below resolves through the object's
    // class, so it must never run on a pointer cached across frames (the 0x5D9121
    // GC-freed-parent fault). resolve_field_trusted observes `initialized` and never
    // forces Class::Init, but it still walks the parent chain, so a stale klass here is
    // as fatal as it is for the gated resolve_field. The call site validates `wio` too;
    // this gate keeps the trusted read safe for any caller.
    if (!eft_api::is_il2cpp_object_likely_valid(reader))
        return;

    // Emit once per reader per raid: the 150 ms ray throttle keeps this live on a
    // held crosshair, and re-firing the trigger is not free. The dedup runs first so
    // a client-authoritative emitter (below) logs once, not once per throttle tick.
    const unsigned long long epoch = game_state::game_world_identity();
    if (g_emitted_readers_epoch_ != epoch)
    {
        g_emitted_readers_.clear();
        g_emitted_readers_epoch_ = epoch;
    }
    if (!g_emitted_readers_.insert(reinterpret_cast<uintptr_t>(reader)).second)
        return;
    logger::debug("Door Unlocker L2b: CardReader hit: name='{}' class='{}'", go_name,
        reader->klass && reader->klass->name ? reader->klass->name : "?");

    // TriggersEmitter.get_Instance, resolved once (il2utils memoises the lookups).
    static Il2CppObject* (*get_emitter)() = nullptr;
    if (!get_emitter)
    {
        const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
        if (!img) return;
        const Il2CppClass* cls = il2utils::resolve_class(img, "EFT.GameTriggers", "TriggersEmitter");
        get_emitter = il2utils::get_method<Il2CppObject* (*)()>(cls, "get_Instance", 0, false, false);
    }
    if (!get_emitter) return;
    Il2CppObject* emitter = get_emitter();
    if (!emitter || !emitter->klass) return;

    // A live client's trigger is the server's to fire; only a local/server emitter
    // opens the compartment here (same gate as IcebreakerScenarioModule).
    if (!cutscene_api::is_class_or_parent(emitter, "LocalTriggersEmitter")
        && !cutscene_api::is_class_or_parent(emitter, "ServerTriggersEmitter"))
    {
        logger::info(std::format(
            "Door Unlocker L2b: CardReader '{}' skipped (client-authoritative emitter)", go_name));
        return;
    }

    // Emit(string, int) on the concrete emitter class; the override resolves here.
    Il2CppObjectInstance emitter_inst(emitter);
    const auto emit = emitter_inst.get_method<void (*)(Il2CppObject*, Il2CppString*, int)>(
        "Emit", 2, false, false);
    if (!emit) return;

    int raid_id = 0;
    Il2CppObject* main_player = g_main_player_.live();
    if (main_player && main_player->klass)
    {
        Il2CppObjectInstance player(main_player);
        if (const auto get_rid = player.get_method<int (*)(Il2CppObject*)>("get_RaidId", 0, false, false))
            raid_id = get_rid(main_player);
    }

    int emitted = 0;
    // resolve_field_trusted, not resolve_field: `reader` is liveness-validated above.
    // The trusted variant still observes `initialized` and never forces Class::Init (so
    // it cannot drive the 0x5D9121 freed-parent fault), but it is NOT memoised -- a
    // not-yet-initialized class fails closed (null) and is retried next pass.
    const FieldInfo* key_map = il2utils::resolve_field_trusted(reader->klass, "_keyMap");
    if (key_map && key_map->offset > 0)
    {
        Il2CppArray* arr = *reinterpret_cast<Il2CppArray**>(
            reinterpret_cast<uintptr_t>(reader) + key_map->offset);
        if (arr && arr->max_length > 0)
        {
            // KeyTriggerPair{ string KeyId@0, string TriggerId@8, bool Success@0x10 }, stride 0x18.
            constexpr size_t k_pair_stride = 0x18;
            auto* base = eft_api::il2cpp_array_elements<uint8_t>(arr, arr->max_length);
            const size_t span = static_cast<size_t>(arr->max_length) * k_pair_stride;
            if (base && eft_api::is_readable_address_cached(base, span))
            {
                for (il2cpp_array_size_t i = 0; i < arr->max_length; ++i)
                {
                    uint8_t* el = base + static_cast<size_t>(i) * k_pair_stride;
                    if (!*reinterpret_cast<const bool*>(el + 0x10)) continue; // deny row
                    Il2CppString* trigger = *reinterpret_cast<Il2CppString**>(el + 0x8);
                    if (!trigger) continue;
                    if (eft_api::try_read_il2cpp_string(trigger).empty()) continue;
                    emit(emitter, trigger, raid_id);
                    ++emitted;
                }
            }
        }
    }
    logger::info(std::format(
        "Door Unlocker L2b: CardReader '{}' emitted {} trigger(s)", go_name, emitted));
}
