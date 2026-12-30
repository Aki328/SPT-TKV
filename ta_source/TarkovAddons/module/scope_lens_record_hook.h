#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <windows.h>
#include "../il2cpp/il2cpp_offsets.h"
#include "../util/logger.h"
#include "../../external/safetyhook/safetyhook.hpp"
// optics::lens::range_readable / read_pod / read_ptr / read_u8 / native_of — the
// fault-safe in-process reads (VirtualQuery region memo) the optics pipeline uses.
#include "optics_lens_pipeline.h"
#include "game_state.h"

// scope_lens_record_hook.h -- observe-only capture of the RenderStack scope lens
// camera's projection matrix, the modern replacement for the retired mesh route.
//
// The fitted lens-mask pipeline (optics::lens::acquire_packet) was retired
// (2026-12-01) because it read the lens MESH from GPU memory; with it gone the ESP
// section-7 cull has no mask and scope-corner ESP is drawn unclipped. The modern
// RenderStack path still pushes the one CPU-side number that describes the lens
// frustum: RenderStackStructure.ScopeMaskRenderingStructure.ScopeOverlayRenderer
// (TypeDefIndex 19380) RecordLens (dump.cs RVA 0x4AF7F90) reads
// `this._featureContext.<Camera>k__BackingField` and calls
// Camera.get_nonJitteredProjectionMatrix, then CommandBuffer.SetGlobalMatrix(
// Shader.PropertyToID("_ScopeLensNonJitteredProj"), ...).
//
// This hook InlineHooks RecordLens's ENTRY and, before the original runs, walks the
// SAME managed chain (`this._featureContext` @+0x18 -> `<Camera>k__BackingField` @+0x38)
// to the native camera and reads its non-jittered projection matrix (+0x780, the
// active projection +0xE8 when the +0x57C flag is clear) straight out of the camera
// object. That is the same matrix get_nonJitteredProjectionMatrix returns, so the ESP
// gets the lens frustum without re-decoding the mesh and without touching a shader
// global. It publishes the 16 floats + a sequence counter into game_state; eft_api's
// optic_lens_circle() uses the sequence counter as the "scope is actually rendering"
// gate and derives the glass radius from the projection's own radial scale (see
// eft_camera.h optic_lens_circle).
//
// Observe-only and fault-safe: every read goes through optics::lens::range_readable,
// a failed read aborts the capture, and the handler always calls the original. The
// only write is into our own game_state slot. The hook body is code in GameAssembly's
// `il2cpp` section and is decrypt-gated via unity6_body::addr, so it installs after
// il2cpp_offsets::init() (module_base set, code decrypted), the same placement as
// json_traffic_dump.
namespace scope_lens_record_hook {

    // Live InlineHook object (its destructor resets the patch) and the trampoline.
    // Namespace-level so the hook object stays alive for the process. RecordLens runs on
    // the render thread; the ESP frame reads the slot on the same thread, so the capture
    // path itself never contends. The once-only install flag lives in
    // game_state::esp_lens_record_hook_installed (readable by eft_camera.h without dragging
    // this header's safetyhook dependency into every eft_camera.h consumer).
    inline SafetyHookInline g_hook_record_lens;
    inline void (*o_record_lens)(void*) = nullptr;

    // Offsets measured from ISIL-references/135148982 (ScopeOverlayRenderer.txt RecordLens
    // disassembly) and cross-checked against dump.cs:
    //   this._featureContext                         @ this+0x18 (dump.cs field 0x18)
    //   FeatureContext.<Camera>k__BackingField       @ featureContext+0x38
    //   native Camera non-jittered projection matrix @ cam+0x780 (active @ +0xE8)
    //   projection-source flag                       @ cam+0x57C (0 = active, !=0 = non-jittered)
    // The camera projection offsets +0xE8/+0x780/+0x57C are the same ones
    // optics::lens::read_camera_matrices already reads on the retired path.
    inline constexpr uintptr_t kFeatureContextOffset = 0x18;
    inline constexpr uintptr_t kCameraFieldOffset     = 0x38;
    inline constexpr uintptr_t kProjActiveOffset      = 0xE8;
    inline constexpr uintptr_t kProjNonJitteredOffset = 0x780;
    inline constexpr uintptr_t kProjSourceFlagOffset  = 0x57C;

    // Read the lens camera's projection matrix out of `thiz` (a ScopeOverlayRenderer
    // managed object) and publish it into game_state::esp_lens_proj. Every read is
    // fault-safe; any failure aborts without publishing, so the slot keeps its last
    // good value (or stays empty). Returns true when a new matrix was published.
    inline bool capture_lens_projection(uintptr_t thiz) {
        uintptr_t feature_ctx = 0;
        if (!optics::lens::read_ptr(thiz + kFeatureContextOffset, feature_ctx) || !feature_ctx)
            return false;
        uintptr_t camera = 0;
        if (!optics::lens::read_ptr(feature_ctx + kCameraFieldOffset, camera) || !camera)
            return false;
        // Managed Camera wrapper -> native camera via m_CachedPtr (name-resolved once,
        // falls back to the historical +0x10). native_of is fault-safe.
        const uintptr_t native_cam = optics::lens::native_of(reinterpret_cast<Il2CppObject*>(camera));
        if (!native_cam)
            return false;
        uint8_t flag = 0;
        optics::lens::read_u8(native_cam + kProjSourceFlagOffset, flag);
        const uintptr_t proj_addr = native_cam + (flag ? kProjNonJitteredOffset : kProjActiveOffset);
        float proj[16];
        if (!optics::lens::range_readable(proj_addr, sizeof(proj)))
            return false;
        std::memcpy(proj, reinterpret_cast<const void*>(proj_addr), sizeof(proj));
        for (int i = 0; i < 16; ++i)
            if (!std::isfinite(proj[i]))
                return false;
        // P[1][1] is 1/tan(fovY/2); an all-zero / torn read is 0 there and must not be
        // published (the consumer's degenerate gate is the backstop, this is the cheap form).
        if (std::fabs(proj[5]) < 1e-6f)
            return false;
        std::memcpy(game_state::esp_lens_proj, proj, sizeof(proj));
        game_state::esp_lens_proj_seq.fetch_add(1, std::memory_order_release);
        return true;
    }

    // The InlineHook destination at RecordLens entry. `thiz` (rcx) is the
    // ScopeOverlayRenderer managed object. Capture first, then run the original.
    inline void hk_record_lens(void* thiz) {
        capture_lens_projection(reinterpret_cast<uintptr_t>(thiz));
        if (o_record_lens)
            o_record_lens(thiz);
    }

    // Install once, idempotently, at boot (after il2cpp_offsets::init). StartDisabled so
    // the trampoline is captured before any caller can reach the handler. Fails closed:
    // a 0 body or a failed hook leaves the ESP on its existing radial-fit path (no cull),
    // which is exactly today's behaviour rather than a regression.
    inline void install() {
        if (game_state::esp_lens_record_hook_installed)
            return;

        const uintptr_t body = il2cpp_offsets::unity6_body::addr(
            "unity6_body_scope_overlay_renderer_record_lens",
            il2cpp_offsets::unity6_body::scope_overlay_renderer_record_lens);
        if (!body) {
            logger::warn("scope-lens record hook FAILED (no ScopeOverlayRenderer.RecordLens body)");
            return;
        }

        auto created = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(body),
            reinterpret_cast<void*>(&hk_record_lens),
            safetyhook::InlineHook::StartDisabled);
        if (!created) {
            logger::warn("scope-lens record hook FAILED (inline hook)");
            return;
        }

        o_record_lens = created->original<void (*)(void*)>();
        g_hook_record_lens = std::move(*created);
        if (!g_hook_record_lens.enable()) {
            logger::warn("scope-lens record hook FAILED (enable)");
            return;
        }

        game_state::esp_lens_record_hook_installed = true;
        logger::info(std::format(
            "scope-lens record hook installed on ScopeOverlayRenderer.RecordLens (RVA 0x{:X})",
            il2cpp_offsets::unity6_body::scope_overlay_renderer_record_lens));
    }

} // namespace scope_lens_record_hook
