#include "common.h"
#include "TestingModule.h"
#include "../../config/CheckboxValue.h"
#include "../../il2cpp/exports.h"
#include "../../il2cpp/gc_pause.h"
#include "../../il2cpp/il2cpp_offsets.h"
#include "../../il2cpp/il2utils.h"
#include "../../il2cpp/Il2CppObjectInstance.h"
#include "../../util/logger.h"
#include "../../util/tracy_bridge.h"
#include "../always_on.h"
#include "../../gui/menu/imgui_addons.h"
#include "../../gui/menu/menu.h"

namespace testing_detail {

    // ---- "ignore walls" toggle state --------------------------------------
    //
    // Reproduces the masks-read-0 bug-feature deliberately, without the ABI
    // bugs that originally caused it. When the toggle is on, the game's bullet
    // hit mask (EFT.Ballistics.BallisticsCalculatorConstants.HitMask) and the AI
    // vision mask (LayersMaskController.HighPolyWithTerrainMaskAI) are written
    // to 0 through il2cpp_field_static_set_value. Shot.CheckCollision then
    // raycasts with mask 0 (bullets ignore walls) and LookSensor hands
    // EnemyPartVision mask 0 (bots see/aim through walls). Both are .cctor-built
    // statics, so the write is gated on il2cpp_class_cctor_done and the original
    // values are restored when the toggle goes off.

    inline bool walls_zeroed = false;
    inline int saved_bullet_mask = 0;
    inline int saved_ai_mask = 0;
    inline FieldInfo* bullet_field = nullptr;
    inline FieldInfo* ai_field = nullptr;
    inline bool fields_resolved = false;

    // Resolve one static LayerMask field, observe-only. Never forces a cctor:
    // gate on il2cpp_class_cctor_done first, the same rule
    // skeleton_visibility.h::try_get_bullet_layer_mask applies.
    inline FieldInfo* resolve_static_mask(const char* image, const char* ns,
        const char* klass_name, const char* field_name) {
        const Il2CppImage* img = il2utils::resolve_image(image);
        if (!img) return nullptr;
        const Il2CppClass* cls = il2utils::resolve_class(img, ns, klass_name);
        if (!cls) return nullptr;
        if (il2cpp_offsets::unity6000_runtime()
            && !il2cpp::il2cpp_class_cctor_done(cls))
            return nullptr;
        return il2utils::resolve_field(cls, field_name);
    }

    inline void ensure_mask_fields() {
        if (fields_resolved) return;
        bullet_field = resolve_static_mask("Assembly-CSharp.dll", "EFT.Ballistics",
            "BallisticsCalculatorConstants", "HitMask");
        ai_field = resolve_static_mask("Assembly-CSharp.dll", "",
            "LayersMaskController", "HighPolyWithTerrainMaskAI");
        if (bullet_field && ai_field)
            fields_resolved = true;
    }

    inline void apply_ignore_walls(const bool want) {
        if (want == walls_zeroed) return;
        ensure_mask_fields();
        if (!fields_resolved) return;  // not ready; retry next frame

        if (want) {
            int bullet = 0;
            int ai = 0;
            il2cpp::il2cpp_field_static_get_value(bullet_field, &bullet);
            il2cpp::il2cpp_field_static_get_value(ai_field, &ai);
            saved_bullet_mask = bullet;
            saved_ai_mask = ai;
            int zero = 0;
            il2cpp::il2cpp_field_static_set_value(bullet_field, &zero);
            il2cpp::il2cpp_field_static_set_value(ai_field, &zero);
            walls_zeroed = true;
            logger::info("testing: ignore-walls ON -- bullet HitMask and AI vision mask zeroed");
        } else {
            il2cpp::il2cpp_field_static_set_value(bullet_field, &saved_bullet_mask);
            il2cpp::il2cpp_field_static_set_value(ai_field, &saved_ai_mask);
            walls_zeroed = false;
            logger::info("testing: ignore-walls OFF -- bullet HitMask and AI vision mask restored");
        }
    }

    // ---- "disable telemetry" diagnostic -----------------------------------
    //
    // Scoped to the telemetry entry points, NOT the general HTTPS backend.
    // ClientBackendSession.SendMetrics (virtual, slot 91, RVA 0xAA43C0) and
    // ClientBackendSession.SendMetricsJson (slot 178, RVA 0xAB2FD0) are the two
    // telemetry senders: each builds the metrics URL from _backendUrls and calls
    // Backend.Send(SendRequest). They are independent (neither calls the other)
    // and are the only telemetry senders, so hooking both -- and nothing else --
    // suppresses telemetry without touching UnityWebSender / HTTPTransportManager
    // / Backend.Send general request handling. The real HTTP work
    // (UnityWebRequest.SendWebRequest + DownloadHandler.GetData, which is where
    // the vtable slot 7 null-methodPtr crash lives) is therefore never reached.
    //
    // While the switch is on, each entry point also dumps its payload to the
    // DEBUG log (prefix "telemetry:") -- SendMetricsJson logs the two already-
    // serialized JSON strings (output/error), and SendMetrics logs its readable
    // scalar fields (sid, Location, mode). See the hook bodies below.
    //
    // Returning null (a null Task) is the same fire-and-forget failure path the
    // previous UnityWebSender stub used: the game's telemetry send discards the
    // task, so the game keeps executing. No UnityWebRequest, no
    // DownloadHandler.GetData, no crash.

    // The toggle value, pushed from application_update() on the main thread and
    // read from the hook on the game's async/HTTP thread. A plain bool matches the
    // always_on::assign_* convention; the read is a single aligned load.
    inline bool telemetry_disabled = false;
    inline bool telemetry_engage_logged = false;

    inline const Il2CppClass* client_backend_session_class = nullptr;
    inline bool telemetry_hook_installed = false;

    using send_metrics_sig = Il2CppObject* (*)(Il2CppObject*, Il2CppObject*);
    using send_metrics_json_sig = Il2CppObject* (*)(Il2CppObject*, Il2CppString*, Il2CppString*);
    inline send_metrics_sig o_send_metrics = nullptr;
    inline send_metrics_json_sig o_send_metrics_json = nullptr;

    void log_telemetry_engage_once() {
        if (telemetry_engage_logged) return;
        telemetry_engage_logged = true;
        logger::warn("testing: disable-telemetry engaged -- ClientBackendSession.SendMetrics/SendMetricsJson short-circuited, telemetry send suppressed");
    }

    // Dump the telemetry payload to the DEBUG log (gated on telemetry_disabled and
    // the Debug Log toggle). Runs per send, not once: a raid can emit several
    // metrics, and the lead wants each payload for investigation. The strings are
    // transcoded with il2utils::conv_string (null-safe: "" for a null string).
    Il2CppObject* hk_send_metrics(Il2CppObject* self, Il2CppObject* metrics) {
        if (!telemetry_disabled) {
            return o_send_metrics(self, metrics);
        }
        log_telemetry_engage_once();
        if (metrics) {
            Il2CppObjectInstance inst(metrics);
            logger::debug("telemetry: SendMetrics sid={} location={} mode={}",
                il2utils::conv_string(inst.get_field<Il2CppString*>("sid")),
                il2utils::conv_string(inst.get_field<Il2CppString*>("Location")),
                inst.get_field<int>("mode"));
        } else {
            logger::debug("telemetry: SendMetrics metrics=<null>");
        }
        return nullptr;
    }

    Il2CppObject* hk_send_metrics_json(Il2CppObject* self, Il2CppString* output, Il2CppString* error) {
        if (!telemetry_disabled) {
            return o_send_metrics_json(self, output, error);
        }
        log_telemetry_engage_once();
        logger::debug("telemetry: SendMetricsJson output={} error={}",
            il2utils::conv_string(output), il2utils::conv_string(error));
        return nullptr;
    }

    // Observe-only, once. Resolves Assembly-CSharp + ClientBackendSession lazily
    // on the main thread (application_update runs after boot, so the image is
    // loaded), then hands the install to hook_method_deferred -- which still waits
    // for the class's own init before touching its method table. Never forces
    // Class::Init.
    inline void ensure_telemetry_hook() {
        if (telemetry_hook_installed) return;
        if (!client_backend_session_class) {
            Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
            if (!img) return;  // image not loaded yet; retry next frame
            client_backend_session_class = il2utils::resolve_class(img, "EFT", "ClientBackendSession");
            if (!client_backend_session_class) {
                logger::error("testing: disable-telemetry could not resolve ClientBackendSession; hooks not installed");
                telemetry_hook_installed = true;  // stop retrying; nothing to hook
                return;
            }
        }
        il2utils::hook_method_deferred(client_backend_session_class, "SendMetrics", 1,
            hk_send_metrics, &o_send_metrics);
        il2utils::hook_method_deferred(client_backend_session_class, "SendMetricsJson", 2,
            hk_send_metrics_json, &o_send_metrics_json);
        telemetry_hook_installed = true;
    }

} // namespace testing_detail

TestingModule::TestingModule() : Module("Testing", RaidDashboard, "testing_mod"),
    debug_log(conf(new CheckboxValue(false, "testing_debug_log_cb"))),
    keep_server_id(conf(new CheckboxValue(true, "testing_keep_server_id_cb"))),
    keep_hash(conf(new CheckboxValue(true, "testing_keep_hash_cb"))),
    write_local_raid_settings(conf(new CheckboxValue(true, "testing_write_settings_cb"))),
    ignore_walls(conf(new CheckboxValue(false, "testing_ignore_walls_cb"))),
    disable_telemetry(conf(new CheckboxValue(false, "testing_disable_telemetry_cb"))) {
    ignore_walls->set_tooltip("testing_ignore_walls_tip");
}

void TestingModule::init() {
    // Same boot-time push RaidDashboardModule::init() used to make: the debug
    // sink and the raid-start bisect flag are read before any GameWorld exists.
    logger::set_debug_enabled(debug_log->get_value());
    always_on::assign_write_local_raid_settings(write_local_raid_settings->get_value());
}

void TestingModule::application_update() {
    TA_ZONE_N("testing::application_update");
    // The debug-log toggle used to round-trip through DebugLogModule's atomic;
    // with the card gone there is nothing else to notify, so the push is direct.
    logger::set_debug_enabled(debug_log->get_value());
    // Read HERE, not in gameworld_update() like the keep-transitionHash box:
    // this one gates a write that happens during raid START, so sampling it
    // only once a GameWorld already exists would apply it a raid too late to be
    // a useful bisect.
    always_on::assign_write_local_raid_settings(write_local_raid_settings->get_value());
    testing_detail::apply_ignore_walls(ignore_walls->get_value());
    // Push the telemetry toggle and install the short-circuit hook (once).
    testing_detail::telemetry_disabled = disable_telemetry->get_value();
    testing_detail::ensure_telemetry_hook();
}

void TestingModule::gameworld_update(const Il2CppClass*, Il2CppObjectInstance,
    Il2CppObjectInstance) {
    // Sampled in-raid, exactly as RaidDashboardModule did, so the toggles only
    // reach always_on once a GameWorld exists -- the same timing as before.
    always_on::assign_keep_server_id(keep_server_id->get_value());
    always_on::assign_keep_transition_hash(keep_hash->get_value());
}

void TestingModule::draw_menu_extra() {
    // MANUAL GC PAUSE/RESUME -- always available, in raid and in menu alike.
    // Moved from RaidDashboardModule::draw_menu_extra(). These call the same
    // il2cpp_gc_disable / il2cpp_gc_enable the scoped gc_pause_guard uses.
    {
        ImGui::Separator();
        ImGui::TextColored(menu::palette::accent2, "%s", i18n::tr("testing_gc_header").c_str());
        const bool resolvable = il2cpp::gc_pause_resolvable();
        const bool paused = il2cpp::gc_manual_is_paused();
        const std::string state = !resolvable ? i18n::tr("testing_gc_unavailable")
            : (paused ? i18n::tr("testing_gc_paused") : i18n::tr("testing_gc_running"));
        ImGui::Text("%s  %s", i18n::tr("testing_gc_state").c_str(), state.c_str());
        if (const ULONGLONG t = il2cpp::gc_manual_toggle_at_ms()) {
            const ULONGLONG now = GetTickCount64();
            ImGui::Text("%s  %llu ms ago", i18n::tr("testing_gc_last_toggle").c_str(),
                static_cast<unsigned long long>(now >= t ? now - t : 0));
        } else {
            ImGui::Text("%s  %s", i18n::tr("testing_gc_last_toggle").c_str(),
                i18n::tr("testing_gc_never").c_str());
        }
        if (ImGui::Button(i18n::tr("testing_gc_pause_btn").c_str()))
            il2cpp::gc_manual_pause();
        ImGui::SameLine();
        if (ImGui::Button(i18n::tr("testing_gc_resume_btn").c_str()))
            il2cpp::gc_manual_resume();
        if (!resolvable)
            imgui_addons::status_line(i18n::tr("testing_gc_unavailable_inf"));
    }

    // Profiler (Tracy) opt-in, moved from DebugLogModule::draw_tracy_controls().
    {
        ImGui::Separator();
#ifdef TRACY_ENABLE
        ImGui::SeparatorText(i18n::tr("testing_tracy_header").c_str());
        ImGui::TextWrapped("%s", i18n::tr("testing_tracy_help_inf").c_str());

        if (tracy::profiler::running())
        {
            const bool attached = tracy::profiler::client_attached();
            if (ImGui::Button(attached ? i18n::tr("testing_tracy_stop_attached_btn").c_str()
                                       : i18n::tr("testing_tracy_stop_btn").c_str(),
                    ImVec2(-1.f, 0.f)))
            {
                tracy::profiler::stop();
                logger::info("tracy: profiler stopped");
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%s", attached ? i18n::tr("testing_tracy_client_connected_inf").c_str()
                                               : i18n::tr("testing_tracy_waiting_inf").c_str());
        }
        else if (ImGui::Button(i18n::tr("testing_tracy_start_btn").c_str(), ImVec2(-1.f, 0.f)))
        {
            tracy::profiler::start();
            logger::info("tracy: profiler started on 127.0.0.1:8086 - connect the Tracy client");
        }
#else
        ImGui::SeparatorText(i18n::tr("testing_tracy_header").c_str());
        ImGui::TextDisabled("%s", i18n::tr("testing_tracy_not_available_inf").c_str());
#endif
    }
}
