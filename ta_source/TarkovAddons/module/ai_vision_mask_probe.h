#pragma once
// Observe-only probe for the AI's player-detect mask.
//
// WHY. The bots' per-body-part line-of-sight is EnemyPartVision.CheckLineOfSight,
// and the LayerMask it raycasts with is BotOwner.LookSensor.Mask (the
// <Mask>k__BackingField at offset 0xB8). LookSensor.SetLookThroughGrass(bool) is
// the game's own writer for that field: it stores
// LayersMaskController.HighPolyWithTerrainMaskAI when val==false (the normal
// case) and HighPolyWithTerrainMask (grass/foliage EXCLUDED) when val==true.
//
// Both statics are .cctor-built from LayerMask.NameToLayer. If either cctor ran
// before the game registered its layers, the static is the degenerate
// 0x80000000 (layer -1), and the AI's own collision then sees through every
// wall -- exactly the symptom under investigation. The mod's penetration walk
// is NOT the culprit: the player's shot raycasts against
// BallisticsCalculatorConstants.HitMask, a different path from the AI's
// LookSensor.Mask. This probe observes the AI path instead.
//
// Everything here is observe-only and never forces Class::Init or a cctor: the
// trampoline is forwarded unconditionally, the LookSensor.Mask read is a raw
// int read at a confirmed field offset, and the LayersMaskController statics are
// read only after il2cpp_class_cctor_done.

#include "../il2cpp/il2utils.h"
#include "../il2cpp/il2cpp_offsets.h"
#include "../util/logger.h"
#include "game_structs.h"

namespace ai_vision_probe {

// LookSensor.<Mask>k__BackingField offset is consolidated in
// module/game_structs.h (game_structs::LookSensor::mask).

// LayersMaskController is a global-namespace static class in Assembly-CSharp
// (GameDump/135148982/dump.cs: "// Namespace: " then the type).
inline const Il2CppClass* g_layers_class = nullptr;

// The hook signature: an instance method, so (self, val, trailing MethodInfo*).
using set_look_through_grass_sig = void (*)(Il2CppObject*, bool, const MethodInfo*);
inline set_look_through_grass_sig o_set_look_through_grass = nullptr;

// Observe-only read of one LayersMaskController static, gated on the game having
// run the .cctor (il2cpp_class_cctor_done). Returns 0 and sets *ok=false while
// the static is not ready, so a not-yet-run cctor is never reported as a zeroed
// mask (and is never forced).
inline int read_layers_static(const char* field_name, bool* ok) {
    if (ok) *ok = false;
    if (!g_layers_class)
        return 0;
    if (il2cpp_offsets::unity6000_runtime() && !il2cpp::il2cpp_class_cctor_done(g_layers_class))
        return 0;
    FieldInfo* field = il2utils::resolve_field(g_layers_class, field_name);
    if (!field)
        return 0;
    int value = 0;
    il2cpp::il2cpp_field_static_get_value(field, &value);
    if (ok) *ok = true;
    return value;
}

inline void hk_set_look_through_grass(Il2CppObject* self, bool val, const MethodInfo* method) {
    // Observe-only. The forward is unconditional -- this hook must not change
    // game behaviour -- so the read + throttled DEBUG line below is the only
    // added work. `self` is the live LookSensor the game is calling on.
    if (self && self->klass) {
        static ULONGLONG s_last_log_ms = 0;
        const ULONGLONG now_ms = GetTickCount64();
        if (now_ms - s_last_log_ms >= 2000) {
            s_last_log_ms = now_ms;
            const int mask = *reinterpret_cast<const int*>(
                reinterpret_cast<uintptr_t>(self) + game_structs::LookSensor::mask);
            bool ai_ok = false;
            bool no_grass_ok = false;
            const int ai = read_layers_static("HighPolyWithTerrainMaskAI", &ai_ok);
            const int no_grass = read_layers_static("HighPolyWithTerrainMask", &no_grass_ok);
            logger::debug("ai-vision-mask: SetLookThroughGrass(val={}) LookSensor.Mask=0x{:08x} "
                          "| HighPolyWithTerrainMaskAI=0x{:08x}(resolved={}) "
                          "HighPolyWithTerrainMask=0x{:08x}(resolved={}) "
                          "(degenerate sentinel is 0x80000000)",
                val, static_cast<unsigned>(mask),
                static_cast<unsigned>(ai), ai_ok ? 1 : 0,
                static_cast<unsigned>(no_grass), no_grass_ok ? 1 : 0);
        }
    }
    if (o_set_look_through_grass)
        o_set_look_through_grass(self, val, method);
}

// Resolve LayersMaskController once and install the SetLookThroughGrass hook.
// Retries (on its own 2 s clock) until LookSensor's method table is built --
// raid-time for a bot class -- so a not-yet-initialized class does not re-log a
// hook_method failure every frame.
inline void ensure_installed() {
    if (o_set_look_through_grass)
        return; // already installed

    static ULONGLONG s_last_attempt_ms = 0;
    const ULONGLONG now_ms = GetTickCount64();
    if (now_ms - s_last_attempt_ms < 2000)
        return;
    s_last_attempt_ms = now_ms;

    const Il2CppImage* img = il2utils::resolve_image("Assembly-CSharp.dll");
    if (!img)
        return;
    if (!g_layers_class)
        g_layers_class = il2utils::resolve_class(img, "", "LayersMaskController");

    const Il2CppClass* look_sensor = il2utils::resolve_class(img, "", "LookSensor");
    if (!look_sensor)
        return;
    // Observe-only gate: LookSensor's method table is populated by Class::Init
    // when the first bot is created. Until then resolve_method would return null
    // and hook_method would log a failure; wait instead of forcing Class::Init.
    if (il2cpp_offsets::unity6000_runtime() && !il2cpp::il2cpp_class_initialized_observe(look_sensor))
        return;

    // hook_method writes through the ADDRESS of the trampoline slot and leaves
    // it null on any failure, which the backstop line below reads back.
    il2utils::hook_method(look_sensor, "SetLookThroughGrass", 1,
        hk_set_look_through_grass, &o_set_look_through_grass);
}

// One DEBUG line per 30 s with the two AI-mask statics and the hook status. This
// is the backstop read: it does not depend on SetLookThroughGrass firing, so the
// definitive "is the AI's mask degenerate" answer is visible even if the bot
// never toggles grass-looking during the session.
inline void maybe_log_ai_mask_statics() {
    static ULONGLONG s_last_ms = 0;
    const ULONGLONG now_ms = GetTickCount64();
    if (now_ms - s_last_ms < 30000)
        return;
    s_last_ms = now_ms;

    ensure_installed();

    bool ai_ok = false;
    bool no_grass_ok = false;
    const int ai = read_layers_static("HighPolyWithTerrainMaskAI", &ai_ok);
    const int no_grass = read_layers_static("HighPolyWithTerrainMask", &no_grass_ok);

    logger::debug("ai-vision-mask-statics: HighPolyWithTerrainMaskAI=0x{:08x}(resolved={}) "
                  "HighPolyWithTerrainMask=0x{:08x}(resolved={}) hook_installed={} "
                  "(degenerate sentinel is 0x80000000)",
        static_cast<unsigned>(ai), ai_ok ? 1 : 0,
        static_cast<unsigned>(no_grass), no_grass_ok ? 1 : 0,
        o_set_look_through_grass != nullptr);
}

} // namespace ai_vision_probe
