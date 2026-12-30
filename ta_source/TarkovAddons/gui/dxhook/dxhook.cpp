#include "common.h"
#include "dxhook.h"

#include <cstdint>
#include <cstring>
#include <ios>
#include <iostream>
#include <vector>
#include <string>

#include "../menu/menu.h"
#include <Windows.h>
#include <imm.h>

#include "../../../external/safetyhook/safetyhook.hpp"
#include "../../external/imgui/imgui_impl_dx12.h"
#include "../../external/imgui/imgui_impl_dx11.h"
#include "../../external/imgui/imgui_impl_win32.h"

#include "../../util/logger.h"
#include "../../module/hotkey_input.h"
#include "../../module/minimap.h"

// method based on kiero hook

namespace {
    inline bool initDone = false;

    // =========================================================================
    // The overlay draw boundary, and why it exists.
    //
    // dxPresent11/dxPresent12 are NATIVE frames: they are entered from the game's
    // own IDXGISwapChain::Present call, through safetyhook's inline patch, with no
    // managed frame anywhere above them. Every managed call we make on this thread
    // -- menu::draw() is the whole of it: ModuleManager::apply, draw_overlay, bone
    // reads, chams, resolve_esp_camera -- therefore runs with NO managed caller, and
    // so IL2CPP's exception handling cannot see it. il2cpp only swallows exceptions
    // that were raised in a managed context; raised here, they are just C++ throws
    // that propagate out through the native present chain and hit
    // std::terminate -> 0xE06D7363.
    //
    // That is why QuestModule had to add its own try/catch for the same underlying
    // fact, and why its comment claiming "nothing crashes, because il2cpp's own frame
    // handler swallows the exception on the way back up" is true ONLY for calls made
    // from a managed context -- which the Present hook is not.
    //
    // The evidence that this is the right place rather than a guess: five crashes
    // (2026-10-03 19:55 and 22:57, 2026-10-04 07:00, 07:54, 08:49, and 10:04) all
    // reported byte-identical frame 0..8 chains that are entirely UnityPlayer,
    // amdxx64, d3d11 and dxgi with none of ours in the 4 KB window -- and disabling
    // the module makes the crash vanish (A/B'd by hand, 2026-10-04). Ours, on this
    // thread, in this call, without our frames showing. Every other stack we have is
    // the game's, and it never crashes on its own.
    //
    // WHAT THIS BUYS, precisely: it does NOT name which call throws. `menu::draw` is a
    // stage, not a call site -- it covers every card's ConfigValue draws, every
    // prepare_menu_draw, every draw_menu_extra, and the m->draw_overlay() dispatch. The
    // card name comes from menu::set_draw_stage, which is why that exists.
    //
    // It converts a process-killing throw into a named, counted log line, so the next run
    // says which card instead of costing us the session. That is the whole contract.
    //
    // Proven on 2026-10-04: 138 throws caught, zero crashes, and the stage narrowed to
    // menu::draw. The narrowing past that was done by hand, by elimination, and it took
    // the better part of a session -- which is the argument for the per-card stage.
    // =========================================================================

    // PER BOUNDARY, NOT PER FUNCTION. This started as one pair of counters, which cannot
    // be a latch for four independent call sites:
    //
    //   - a minimap throw would inflate the single lifetime total, so `total throws=138`
    //     read as 138 menu-draw failures when it was 138 across all four stages. It was
    //     right by luck, not by construction.
    //   - worse, the minimap and init_imgui catches incremented only the lifetime counter
    //     and never the consecutive one, so they sat OUTSIDE the backoff entirely. A
    //     permanently-throwing minimap would have spun every frame forever, emitting one
    //     line per 600 occurrences, and the latch could never engage.
    //
    // So each boundary owns its counters and its own latch. A poisoned minimap disables
    // minimap; it does not disable the menu, and a menu throw cannot hide a minimap throw
    // by saturating a shared number.
    struct overlay_stage_stats {
        const char* name;
        // Whether reaching kOverlayPoisonedAfter stops us CALLING this stage. False for
        // init_imgui: it runs once at startup, a throw leaves initDone false so the next
        // frame simply retries, and latching there would disable the overlay forever
        // with no path back. Retry is free and correct there; skipping is not.
        bool latches;
        std::atomic<unsigned> consecutive{ 0 };  // since this stage last completed cleanly
        std::atomic<unsigned> total{ 0 };        // lifetime, this stage only
        std::atomic<bool> silence_logged{ false };
    };

    inline overlay_stage_stats g_stage_menu{ "menu::draw", true };
    inline overlay_stage_stats g_stage_minimap{ "minimap::process_pending_map_load", true };
    inline overlay_stage_stats g_stage_init{ "init_imgui", false };

    // How many throws in a row before a latching stage stops being called. 120 is about
    // two seconds at 60 fps. Below it we keep trying, because the usual cause is a
    // transient teardown race that succeeds on the next frame; above it we present the
    // frame without it instead of burning a core re-running a fault that has already
    // proven it is not transient. It re-enables the moment that stage completes cleanly,
    // so this cannot become a permanent silent disable.
    //
    // MEASURED, and it cuts against the reasoning above: the first run threw 120 times
    // CONSECUTIVE across ~72 s, not transiently, so the "succeeds next frame" premise did
    // not hold. 18 earlier throws had been recovered from, which means the condition was
    // intermittent first and became sustained. The threshold did its job -- the session
    // survived and kept presenting -- but it engaged later than it would have if the
    // window had been shorter, so expect the UI to go dark for a while when one does.
    inline constexpr unsigned kOverlayPoisonedAfter = 120;

    bool overlay_stage_live(const overlay_stage_stats& s) {
        return !s.latches || s.consecutive.load(std::memory_order_relaxed) < kOverlayPoisonedAfter;
    }

    void overlay_stage_clean(overlay_stage_stats& s) {
        s.consecutive.store(0, std::memory_order_relaxed);
        s.silence_logged.store(false, std::memory_order_relaxed);
    }

    // Every boundary's throws go through here, which is what makes the latch universal.
    // `call_site` is the finer label -- the card, for menu::draw -- and is null for the
    // boundaries that have no finer label.
    // Backtrace capture for the catch(...) handlers below. With /EHsc a
    // catch(...) only sees C++ throws, so a non-std exception is a managed/IL2CPP
    // throw whose type we cannot name; the raw return addresses are the only
    // portable clue, and tools/symbolize.py turns them into symbols offline.
    // Guarded the same way as report_overlay_throw: it runs inside a handler.
    static std::string capture_backtrace_string() noexcept {
        try {
            void* frames[32] = {};
            const USHORT n = RtlCaptureStackBackTrace(2, 32, frames, nullptr);
            std::string out = " backtrace:";
            for (USHORT i = 0; i < n; ++i) {
                out += " 0x";
                char buf[32];
                snprintf(buf, sizeof(buf), "%p", frames[i]);
                out += buf;
            }
            out += " (GetLastError=" + std::to_string(GetLastError()) + ")";
            return out;
        } catch (...) {
            return " backtrace: <capture failed>";
        }
    }

    void report_overlay_throw(overlay_stage_stats& s, const char* what,
        const char* call_site) noexcept {
        // noexcept AND guarded, deliberately, and the reason is the whole point of this
        // function: the callers are already inside a catch handler, so anything that
        // throws from here escapes a handler and lands in std::terminate -- producing
        // exactly the 0xE06D7363 this file exists to prevent. The body allocates
        // (std::string concatenation, std::to_string), so it can throw bad_alloc. Rare,
        // but the failure mode of the safety net must not be the crash it nets.
        try {
            const unsigned consec = s.consecutive.fetch_add(1, std::memory_order_relaxed) + 1;
            const unsigned total = s.total.fetch_add(1, std::memory_order_relaxed) + 1;
            // Rate limited, and the limit matters: a throw on every frame is 60 lines a
            // second, which would bury every other message in the log including the next
            // one that matters. First 8 in full, then every 600th. `total` is printed on
            // every line precisely so a reader knows exactly how many went unlogged -- the
            // count is the signal, the line is just the announcement.
            if (consec > 8 && (consec % 600) != 0) return;

            std::string msg = "overlay: threw at stage '";
            msg += s.name;
            msg += "' (";
            msg += what;
            msg += ") consecutive=";
            msg += std::to_string(consec);
            msg += " stage_total=";
            msg += std::to_string(total);
            if (call_site && *call_site && std::string(call_site) != s.name) {
                msg += " in ";
                msg += call_site;
            }
            if (consec > 8) msg += " [earlier ones not logged]";
            logger::error(msg);
        }
        catch (...) {
            // Nothing sensible to do. Deliberately silent rather than rethrowing, because
            // the only callers of this function are catch handlers.
        }
    }

    // One line naming every boundary's totals, so a single number can never again be read
    // as belonging to whichever stage happens to be failing. Format is total/consecutive.
    std::string overlay_stage_summary() {
        auto pair_of = [](const overlay_stage_stats& s) {
            return std::to_string(s.total.load(std::memory_order_relaxed)) + "/"
                 + std::to_string(s.consecutive.load(std::memory_order_relaxed));
        };
        return std::string("stages total/consecutive -- ") + g_stage_menu.name + " "
             + pair_of(g_stage_menu) + " | " + g_stage_minimap.name + " "
             + pair_of(g_stage_minimap) + " | " + g_stage_init.name + " "
             + pair_of(g_stage_init);
    }

    // Guarded for the same reason as report_overlay_throw: this one is NOT inside a catch
    // handler, which makes it worse, because a throw from here propagates out of draw_imgui,
    // out of Present, into the game's own frame and terminates. The invariant this whole
    // block establishes is that nothing on the overlay path throws.
    void report_overlay_silence(overlay_stage_stats& s) noexcept {
        try {
            logger::error(std::string("overlay: '") + s.name
                + "' no longer called after " + std::to_string(s.consecutive.load(std::memory_order_relaxed))
                + " consecutive throws; presenting without it until one completes. "
                + overlay_stage_summary());
        }
        catch (...) {
            // Deliberately silent. A failure to log must not become the crash.
        }
    }

    inline LRESULT (*oWndProc)(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
    inline void (*oExecuteCommandLists)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
    inline HRESULT (*oPresent11)(void* pSwapChain, UINT SyncInterval, UINT Flags);
    inline HRESULT (*oPresent12)(void* pSwapChain, UINT SyncInterval, UINT Flags);

    int PRESENT_INDEX_11 = 8;
    int PRESENT_INDEX_12 = 140;
    int LIST_INDEX = 54;

    ID3D11Device* p_device11 = nullptr;
    ID3D11DeviceContext* p_context11 = nullptr;
    ID3D11RenderTargetView* main_render_target_view11 = nullptr;

    ID3D12Device* p_device12 = nullptr;
    ID3D12DescriptorHeap* p_descriptor_heap = nullptr;
    ID3D12DescriptorHeap* g_pd3d_rtv_desc_heap = nullptr;
    ID3D12GraphicsCommandList* p_command_list = nullptr;
    ID3D12Resource** back_buffers = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE* descriptor_handles = nullptr;
    ID3D12CommandAllocator* p_allocator = nullptr;
    ID3D12CommandQueue* p_command_queue = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle;
    UINT bufferCount = 0;

    bool using_dx12 = false;
    UINT64* g_methods_table = nullptr;
    HWND imgui_window = nullptr;

    constexpr UINT srv_heap_capacity = 64;
    UINT srv_descriptor_size = 0;
    UINT srv_descriptor_next = 1;
    ID3D12CommandAllocator* upload_allocator = nullptr;
    ID3D12GraphicsCommandList* upload_command_list = nullptr;
    ID3D12CommandQueue* upload_command_queue = nullptr;
    ID3D12Fence* upload_fence = nullptr;
    HANDLE upload_fence_event = nullptr;
    UINT64 upload_fence_value = 0;

    struct user_texture_entry
    {
        ID3D12Resource* resource12 = nullptr;
        ID3D11ShaderResourceView* srv11 = nullptr;
        UINT descriptor_index = 0;
        bool dx12 = false;
    };

    std::vector<user_texture_entry> user_textures;

    // safetyhook InlineHook objects. They own the patched code, so they must stay alive until
    // shutdown() calls reset() on each of them.
    SafetyHookInline hook_present11;
    SafetyHookInline hook_present12;
    SafetyHookInline hook_execute12;
} // namespace

bool dxhook::is_ready() {
    return initDone;
}

bool dxhook::is_dx12() {
    return using_dx12;
}

ID3D11Device* dxhook::get_device11() {
    return p_device11;
}

ID3D11DeviceContext* dxhook::get_context11() {
    return p_context11;
}

ID3D12Device* dxhook::get_device12() {
    return p_device12;
}

static bool wait_for_fence(ID3D12Fence* fence, const UINT64 value, HANDLE event_handle) {
    if (fence->GetCompletedValue() >= value)
        return true;
    if (FAILED(fence->SetEventOnCompletion(value, event_handle)))
        return false;
    WaitForSingleObject(event_handle, INFINITE);
    return true;
}

static bool allocate_srv_descriptors(D3D12_CPU_DESCRIPTOR_HANDLE& out_cpu, D3D12_GPU_DESCRIPTOR_HANDLE& out_gpu) {
    if (!p_descriptor_heap || srv_descriptor_next >= srv_heap_capacity)
        return false;

    const UINT index = srv_descriptor_next++;
    out_cpu = p_descriptor_heap->GetCPUDescriptorHandleForHeapStart();
    out_cpu.ptr += static_cast<SIZE_T>(index) * srv_descriptor_size;
    out_gpu = p_descriptor_heap->GetGPUDescriptorHandleForHeapStart();
    out_gpu.ptr += static_cast<UINT64>(index) * srv_descriptor_size;
    return true;
}

static bool ensure_upload_context() {
    // Upload through the game's live graphics queue, the same queue that
    // subsequently renders the ImGui image. A private queue is not reliably
    // synchronized with the game's frame work.
    if (!p_device12 || !p_command_queue)
        return false;

    if (!upload_allocator)
    {
        if (FAILED(p_device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                IID_PPV_ARGS(&upload_allocator))))
            return false;
    }

    if (!upload_command_list)
    {
        if (FAILED(p_device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, upload_allocator, nullptr,
                IID_PPV_ARGS(&upload_command_list))))
            return false;
        upload_command_list->Close();
    }

    if (!upload_fence)
    {
        if (FAILED(p_device12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&upload_fence))))
            return false;
        upload_fence_event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        if (!upload_fence_event)
            return false;
    }

    return true;
}

bool dxhook::create_texture_rgba(const void* pixels, const uint32_t width, const uint32_t height,
    ImTextureID& out_tex_id, ID3D12Resource** out_resource) {
    out_tex_id = ImTextureID_Invalid;
    if (out_resource) *out_resource = nullptr;
    if (!pixels || width == 0 || height == 0)
        return false;

    if (!using_dx12 && p_device11)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA sub{};
        sub.pSysMem = pixels;
        sub.SysMemPitch = width * 4u;

        ID3D11Texture2D* texture = nullptr;
        if (FAILED(p_device11->CreateTexture2D(&desc, &sub, &texture)))
            return false;

        ID3D11ShaderResourceView* srv = nullptr;
        const HRESULT hr = p_device11->CreateShaderResourceView(texture, nullptr, &srv);
        texture->Release();
        if (FAILED(hr) || !srv)
            return false;

        user_texture_entry entry;
        entry.srv11 = srv;
        entry.dx12 = false;
        user_textures.push_back(entry);
        out_tex_id = reinterpret_cast<ImTextureID>(srv);
        return true;
    }

    if (!p_device12)
        return false;

    D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_handle{};
    if (!allocate_srv_descriptors(cpu_handle, gpu_handle))
        return false;

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC texture_desc{};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = width;
    texture_desc.Height = height;
    texture_desc.DepthOrArraySize = 1;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    texture_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    ID3D12Resource* texture = nullptr;
    if (FAILED(p_device12->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture))))
        return false;

    const UINT row_pitch = (width * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u)
        & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
    const UINT64 upload_size = static_cast<UINT64>(row_pitch) * height;

    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;

    D3D12_RESOURCE_DESC upload_desc{};
    upload_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upload_desc.Width = upload_size;
    upload_desc.Height = 1;
    upload_desc.DepthOrArraySize = 1;
    upload_desc.MipLevels = 1;
    upload_desc.Format = DXGI_FORMAT_UNKNOWN;
    upload_desc.SampleDesc.Count = 1;
    upload_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ID3D12Resource* upload_buffer = nullptr;
    if (FAILED(p_device12->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &upload_desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload_buffer))))
    {
        texture->Release();
        return false;
    }

    void* mapped = nullptr;
    if (FAILED(upload_buffer->Map(0, nullptr, &mapped)))
    {
        upload_buffer->Release();
        texture->Release();
        return false;
    }

    const auto* src = static_cast<const uint8_t*>(pixels);
    auto* dst = static_cast<uint8_t*>(mapped);
    for (uint32_t y = 0; y < height; ++y)
        memcpy(dst + static_cast<size_t>(y) * row_pitch, src + static_cast<size_t>(y) * width * 4u, width * 4u);
    upload_buffer->Unmap(0, nullptr);

    if (!ensure_upload_context())
    {
        upload_buffer->Release();
        texture->Release();
        return false;
    }

    if (FAILED(upload_allocator->Reset()) || FAILED(upload_command_list->Reset(upload_allocator, nullptr)))
    {
        upload_buffer->Release();
        texture->Release();
        return false;
    }

    D3D12_TEXTURE_COPY_LOCATION dst_location{};
    dst_location.pResource = texture;
    dst_location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst_location.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION src_location{};
    src_location.pResource = upload_buffer;
    src_location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src_location.PlacedFootprint.Offset = 0;
    src_location.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    src_location.PlacedFootprint.Footprint.Width = width;
    src_location.PlacedFootprint.Footprint.Height = height;
    src_location.PlacedFootprint.Footprint.Depth = 1;
    src_location.PlacedFootprint.Footprint.RowPitch = row_pitch;

    upload_command_list->CopyTextureRegion(&dst_location, 0, 0, 0, &src_location, nullptr);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = texture;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    upload_command_list->ResourceBarrier(1, &barrier);
    upload_command_list->Close();

    ID3D12CommandList* lists[] = {upload_command_list};
    p_command_queue->ExecuteCommandLists(1, lists);
    ++upload_fence_value;
    p_command_queue->Signal(upload_fence, upload_fence_value);
    if (!wait_for_fence(upload_fence, upload_fence_value, upload_fence_event))
    {
        upload_buffer->Release();
        texture->Release();
        return false;
    }

    upload_buffer->Release();

    D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv_desc.Texture2D.MipLevels = 1;
    p_device12->CreateShaderResourceView(texture, &srv_desc, cpu_handle);

    user_texture_entry entry;
    entry.resource12 = texture;
    entry.descriptor_index = srv_descriptor_next - 1;
    entry.dx12 = true;
    user_textures.push_back(entry);

    out_tex_id = gpu_handle.ptr;
    if (out_resource)
        *out_resource = texture;
    return true;
}

void dxhook::release_texture_id(const ImTextureID tex_id) {
    if (tex_id == ImTextureID_Invalid)
        return;

    for (auto it = user_textures.begin(); it != user_textures.end(); ++it)
    {
        if (it->dx12)
        {
            if (!p_descriptor_heap)
                continue;

            D3D12_GPU_DESCRIPTOR_HANDLE gpu = p_descriptor_heap->GetGPUDescriptorHandleForHeapStart();
            gpu.ptr += static_cast<UINT64>(it->descriptor_index) * srv_descriptor_size;
            if (gpu.ptr != tex_id)
                continue;

            if (it->resource12)
                it->resource12->Release();
        }
        else
        {
            if (reinterpret_cast<ImTextureID>(it->srv11) != tex_id)
                continue;

            if (it->srv11)
                it->srv11->Release();
        }

        user_textures.erase(it);
        return;
    }
}

// yeah imgui is missing this for some reason
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {
    // ImGui's Win32 backend receives translated characters, but Unity/Tarkov
    // leaves the game window without an active IME context, so Chinese IMEs
    // never get far enough to send composition or result messages. Restore the
    // default context while the overlay owns input: the cost is checked only
    // on input edges, and a game that clears the context is corrected on the
    // next click/key before the user can type.
    void ensure_ime_context(const HWND hwnd) {
        if (hwnd == nullptr) return;
        if (const HIMC imc = ::ImmGetContext(hwnd)) {
            ::ImmReleaseContext(hwnd, imc);
            return;
        }
        ::ImmAssociateContextEx(hwnd, nullptr, IACE_DEFAULT);
    }

    // Commit the GCS_RESULTSTR ourselves. The vendored backend forwards
    // WM_IME_COMPOSITION to DefWindowProcW, which can generate a WM_CHAR for
    // some IMEs and nothing at all for others. Reading the result string is
    // deterministic and feeds ImGui's UTF-16 queue, including surrogate pairs.
    void push_ime_result(const HWND hwnd) {
        const HIMC imc = ::ImmGetContext(hwnd);
        if (imc == nullptr) return;
        const LONG bytes = ::ImmGetCompositionStringW(imc, GCS_RESULTSTR, nullptr, 0);
        if (bytes > 0) {
            std::wstring text(static_cast<std::size_t>(bytes / sizeof(wchar_t)), L'\0');
            const LONG copied = ::ImmGetCompositionStringW(
                imc, GCS_RESULTSTR, &text[0], static_cast<DWORD>(bytes));
            if (copied > 0) {
                ImGuiIO& io = ImGui::GetIO();
                const int count = copied / static_cast<int>(sizeof(wchar_t));
                for (int i = 0; i < count; ++i)
                    io.AddInputCharacterUTF16(static_cast<ImWchar16>(text[static_cast<std::size_t>(i)]));
            }
        }
        ::ImmReleaseContext(hwnd, imc);
    }
}

LRESULT WINAPI dxhook::WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // The overlay owns input while the menu is on screen (close fade included)
    // or the Big Map is open. Skipping oWndProc there keeps a click on a menu
    // control or the map from also reaching the game; ImGui still sees it below.
    const bool overlay_owns_input = menu::is_visible() || menu::big_map_is_open();
    if (!overlay_owns_input)
    {
        oWndProc(hWnd, msg, wParam, lParam);
    }
    if (overlay_owns_input)
    {
        switch (msg)
        {
        case WM_SETFOCUS:
        case WM_LBUTTONDOWN:
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            ensure_ime_context(hWnd);
            break;
        case WM_IME_SETCONTEXT:
        case WM_IME_SELECT:
        case WM_IME_CONTROL:
        case WM_IME_STARTCOMPOSITION:
        case WM_IME_ENDCOMPOSITION:
        case WM_IME_NOTIFY:
            // Candidate window and composition UI are owned by the IME; let
            // the default window procedure keep that machinery alive. The
            // original game WndProc is intentionally not called while the
            // overlay owns input.
            return ::DefWindowProcW(hWnd, msg, wParam, lParam);
        case WM_IME_COMPOSITION:
            if (lParam & GCS_RESULTSTR)
            {
                push_ime_result(hWnd);
                return 1;
            }
            break;
        case WM_IME_CHAR:
            if (::IsWindowUnicode(hWnd))
            {
                if (wParam > 0 && wParam < 0x10000)
                    ImGui::GetIO().AddInputCharacterUTF16(static_cast<ImWchar16>(wParam));
                return 1;
            }
            break;
        default:
            break;
        }
    }
    ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);
    return true;
}

HWND dxhook::create_window(const HMODULE this_module) {
    WNDCLASSEX window_class;
    window_class.cbSize = sizeof(WNDCLASSEX);
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.lpfnWndProc = DefWindowProc;
    window_class.cbClsExtra = 0;
    window_class.cbWndExtra = 0;
    window_class.hInstance = this_module;
    window_class.hIcon = nullptr;
    window_class.hCursor = nullptr;
    window_class.hbrBackground = nullptr;
    window_class.lpszMenuName = nullptr;
    window_class.lpszClassName = L"DXWindow";
    window_class.hIconSm = nullptr;
    RegisterClassEx(&window_class);
    const HWND window = CreateWindowA("DXWindow",
        "DXWindow",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        0, 0,
        100, 100,
        nullptr,
        nullptr,
        this_module,
        nullptr);

    UnregisterClass(L"DXWindow", this_module);
    return window;
}

bool dxhook::init(const HMODULE this_module) {
    return dx12_setup(this_module) || dx11_setup(this_module);
}

bool dxhook::dx12_setup(const HMODULE this_module) {
    // dx 12 setup
    // get all needed instances and api
    HMODULE lib_dxgi;
    HMODULE lib_d_3d12;
    if ((lib_dxgi = ::GetModuleHandle(L"dxgi.dll")) == nullptr || (lib_d_3d12 = ::GetModuleHandle(L"d3d12.dll")) == nullptr)
    {
        return false;
    }

    void* create_dxgi_factory;
    if ((create_dxgi_factory = GetProcAddress(lib_dxgi, "CreateDXGIFactory")) == nullptr) // NOLINT(clang-diagnostic-microsoft-cast)
    {
        return false;
    }

    IDXGIFactory* factory;
    if (reinterpret_cast<long(__stdcall*)(const IID&, void**)>(create_dxgi_factory)(
            __uuidof(IDXGIFactory), reinterpret_cast<void**>(&factory))
        < 0) // NOLINT(clang-diagnostic-language-extension-token)
    {
        logger::error("FACTORY FAIL");
        return false;
    }

    IDXGIAdapter* adapter;
    if (factory->EnumAdapters(0, &adapter) == DXGI_ERROR_NOT_FOUND)
    {
        logger::error("ADAPTER FAIL");
        return false;
    }

    void* d_3d12_create_device;
    if ((d_3d12_create_device = GetProcAddress(lib_d_3d12, "D3D12CreateDevice")) == nullptr) // NOLINT(clang-diagnostic-microsoft-cast)
    {
        return false;
    }

    ID3D12Device* device;
    if (reinterpret_cast<long(__stdcall*)(IUnknown*, D3D_FEATURE_LEVEL, const IID&, void**)>(d_3d12_create_device)(
            adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&device))
        < 0) // NOLINT(clang-diagnostic-language-extension-token)
    {
        logger::error("DEVICE FAIL");
        return false;
    }

    D3D12_COMMAND_QUEUE_DESC queue_desc;
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queue_desc.Priority = 0;
    queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queue_desc.NodeMask = 0;

    ID3D12CommandQueue* command_queue;
    if (device->CreateCommandQueue(&queue_desc, __uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&command_queue)) < // NOLINT(clang-diagnostic-language-extension-token)
        0)
    {
        logger::error("COMMAND QUEUE FAIL");
        return false;
    }

    ID3D12CommandAllocator* command_allocator;
    if (device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), // NOLINT(clang-diagnostic-language-extension-token)
            reinterpret_cast<void**>(&command_allocator))
        < 0)
    {
        logger::error("COMMAND ALLOCATOR FAIL");
        return false;
    }

    ID3D12GraphicsCommandList* command_list;
    if (device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, command_allocator, nullptr,
            __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void**>(&command_list))
        < 0) // NOLINT(clang-diagnostic-language-extension-token)
    {
        logger::error("COMMAND LIST FAIL");
        return false;
    }

    const HWND window = create_window(this_module);
    if (!window)
    {
        logger::error("WINDOW FAIL");
        std::cout << std::hex << GetLastError() << "\n";
        return false;
    }

    // set up our swapchain
    DXGI_RATIONAL refresh_rate;
    refresh_rate.Numerator = 60;
    refresh_rate.Denominator = 1;

    DXGI_MODE_DESC buffer_desc;
    buffer_desc.Width = 100;
    buffer_desc.Height = 100;
    buffer_desc.RefreshRate = refresh_rate;
    buffer_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    buffer_desc.ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED;
    buffer_desc.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;

    DXGI_SAMPLE_DESC sample_desc;
    sample_desc.Count = 1;
    sample_desc.Quality = 0;

    DXGI_SWAP_CHAIN_DESC swap_chain_desc;
    swap_chain_desc.BufferDesc = buffer_desc;
    swap_chain_desc.SampleDesc = sample_desc;
    swap_chain_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swap_chain_desc.BufferCount = 2;
    swap_chain_desc.OutputWindow = window;
    swap_chain_desc.Windowed = 1;
    swap_chain_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    swap_chain_desc.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;

    IDXGISwapChain* swap_chain;
    if (factory->CreateSwapChain(command_queue, &swap_chain_desc, &swap_chain) < 0)
    {
        logger::error("SWAPCHAIN FAIL");
        DestroyWindow(window);
        return false;
    }

    // yoink the method table
    g_methods_table = static_cast<UINT64*>(calloc(150, sizeof(UINT64)));
    memcpy(g_methods_table, *reinterpret_cast<UINT64**>(device), 44 * sizeof(UINT64));
    memcpy(g_methods_table + 44, *reinterpret_cast<UINT64**>(command_queue), 19 * sizeof(UINT64));
    memcpy(g_methods_table + 44 + 19, *reinterpret_cast<UINT64**>(command_allocator), 9 * sizeof(UINT64));
    memcpy(g_methods_table + 44 + 19 + 9, *reinterpret_cast<UINT64**>(command_list), 60 * sizeof(UINT64));
    memcpy(g_methods_table + 44 + 19 + 9 + 60, *reinterpret_cast<UINT64**>(swap_chain), 18 * sizeof(UINT64));

    // we dont need this stuff now
    device->Release();
    device = nullptr;

    command_queue->Release();
    command_queue = nullptr;

    command_allocator->Release();
    command_allocator = nullptr;

    command_list->Release();
    command_list = nullptr;

    swap_chain->Release();
    swap_chain = nullptr;

    DestroyWindow(window);

    auto target_present = reinterpret_cast<PVOID*>(g_methods_table[PRESENT_INDEX_12]);         // NOLINT(performance-no-int-to-ptr)
    auto target_execute_command_lists = reinterpret_cast<PVOID*>(g_methods_table[LIST_INDEX]); // NOLINT(performance-no-int-to-ptr)

    oPresent12 = reinterpret_cast<HRESULT (*)(void*, UINT, UINT)>(target_present);
    oExecuteCommandLists = reinterpret_cast<void (*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*)>(
        target_execute_command_lists);

    auto created_present12 = safetyhook::InlineHook::create(oPresent12, dxPresent12);
    if (!created_present12)
    {
        logger::error("PRESENT12 HOOK FAIL");
        return false;
    }
    hook_present12 = std::move(created_present12.value());
    oPresent12 = hook_present12.original<HRESULT (*)(void*, UINT, UINT)>();

    auto created_execute12 = safetyhook::InlineHook::create(oExecuteCommandLists, executeCommandLists12);
    if (!created_execute12)
    {
        logger::error("EXECUTE COMMAND LISTS HOOK FAIL");
        hook_present12.reset();
        return false;
    }
    hook_execute12 = std::move(created_execute12.value());
    oExecuteCommandLists = hook_execute12.original<void (*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*)>();

    // init done
    return true;
}

bool dxhook::dx11_setup(const HMODULE this_module) {
    // dx 11 setup
    // get all needed instances and api
    HMODULE lib_d_3d11;
    if ((lib_d_3d11 = ::GetModuleHandle(L"d3d11.dll")) == nullptr)
    {
        return false;
    }

    void* d_3d11_create_device;
    if ((d_3d11_create_device = reinterpret_cast<void*>(GetProcAddress(
             lib_d_3d11, "D3D11CreateDevice")))
        == nullptr)
    {
        return false;
    }

    // create our device
    constexpr D3D_FEATURE_LEVEL feature_levels[] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
    };

    ID3D11Device* device11 = nullptr;
    ID3D11DeviceContext* context11 = nullptr;

    D3D_FEATURE_LEVEL feature_level;
    const HRESULT device_res = reinterpret_cast<HRESULT (*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
        CONST D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**,
        D3D_FEATURE_LEVEL*,
        ID3D11DeviceContext**)>(d_3d11_create_device)(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        feature_levels,
        2,
        D3D11_SDK_VERSION,
        &device11,
        &feature_level,
        &context11);

    if (device_res < 0)
    {
        logger::error("DEVICE FAIL");
        std::cout << std::hex << device_res << "\n";
        return false;
    }

    IDXGIDevice* dxgi_device;
    const HRESULT res_dxgi_device = device11->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<PVOID*>(&dxgi_device)); // NOLINT(clang-diagnostic-language-extension-token)
    if (res_dxgi_device < 0)
    {
        logger::error("DXGI DEVICE FAIL");
        std::cout << std::hex << res_dxgi_device << "\n";
        return false;
    }

    IDXGIAdapter* dxgi_adapter;
    const HRESULT res_adapter = dxgi_device->GetParent(__uuidof(IDXGIAdapter), reinterpret_cast<PVOID*>(&dxgi_adapter)); // NOLINT(clang-diagnostic-language-extension-token)
    if (res_adapter < 0)
    {
        logger::error("ADAPTER FAIL");
        std::cout << std::hex << res_adapter << "\n";
        return false;
    }

    IDXGIFactory2* factory;
    const HRESULT res_factory = dxgi_adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<PVOID*>(&factory)); // NOLINT(clang-diagnostic-language-extension-token)
    if (res_factory < 0)
    {
        logger::error("FACTORY FAIL");
        std::cout << std::hex << res_factory << "\n";
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 swap_chain_desc1 = {};
    swap_chain_desc1.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    swap_chain_desc1.BufferCount = 2;
    swap_chain_desc1.Width = 100;
    swap_chain_desc1.Height = 100;
    swap_chain_desc1.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    swap_chain_desc1.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swap_chain_desc1.SampleDesc.Count = 1;
    swap_chain_desc1.SampleDesc.Quality = 0;

    const HWND window = create_window(this_module);
    if (!window)
    {
        logger::error("WINDOW FAIL");
        std::cout << std::hex << GetLastError() << "\n";
        return false;
    }

    IDXGISwapChain1* swap_chain11;
    const HRESULT res_swapchain = factory->CreateSwapChainForHwnd(device11, window, &swap_chain_desc1, nullptr, nullptr,
        &swap_chain11);
    if (res_swapchain < 0)
    {
        logger::error("SWAPCHAIN FAIL");
        std::cout << std::hex << res_swapchain << "\n";
        DestroyWindow(window);
        return false;
    }

    // yoink the method table
    g_methods_table = static_cast<UINT64*>(calloc(205, sizeof(UINT64)));
    memcpy(g_methods_table, *reinterpret_cast<UINT64**>(swap_chain11), 18 * sizeof(UINT64));
    memcpy(g_methods_table + 18, *reinterpret_cast<UINT64**>(device11), 43 * sizeof(UINT64));
    memcpy(g_methods_table + 18 + 43, *reinterpret_cast<UINT64**>(context11), 144 * sizeof(UINT64));

    // we dont need this stuff now
    swap_chain11->Release();
    swap_chain11 = nullptr;

    device11->Release();
    device11 = nullptr;

    context11->Release();
    context11 = nullptr;

    DestroyWindow(window);

    // hook present func
    const auto target = reinterpret_cast<PVOID*>(g_methods_table[PRESENT_INDEX_11]); // NOLINT(performance-no-int-to-ptr)
    oPresent11 = reinterpret_cast<HRESULT (*)(void*, UINT, UINT)>(target);

    auto created_present11 = safetyhook::InlineHook::create(oPresent11, dxPresent11);
    if (!created_present11)
    {
        logger::error("PRESENT11 HOOK FAIL");
        return false;
    }
    hook_present11 = std::move(created_present11.value());
    oPresent11 = hook_present11.original<HRESULT (*)(void*, UINT, UINT)>();

    // init done
    return true;
}

void dxhook::shutdown() {
    hook_present11.reset();
    hook_present12.reset();
    hook_execute12.reset();
    free(g_methods_table);
    g_methods_table = nullptr;
}

void __fastcall dxhook::executeCommandLists12(ID3D12CommandQueue* p_command_queue1, UINT num_command_lists,
    ID3D12CommandList* const* pp_command_lists) {
    if (!p_command_queue)
    {
        p_command_queue = p_command_queue1;
    }
    oExecuteCommandLists(p_command_queue1, num_command_lists, pp_command_lists);
}

HRESULT __fastcall dxhook::dxPresent11(IDXGISwapChain* p_swap_chain, UINT sync_interval, UINT flags) {
    // init imgui first time
    if (!initDone)
    {
        if (SUCCEEDED(p_swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&p_device11)))) // NOLINT(clang-diagnostic-language-extension-token)
        {
            using_dx12 = false;
            p_device11->GetImmediateContext(&p_context11);
            DXGI_SWAP_CHAIN_DESC sd;
            p_swap_chain->GetDesc(&sd);
            imgui_window = sd.OutputWindow;
            ID3D11Texture2D* pBackBuffer;
            p_swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<LPVOID*>(&pBackBuffer)); // NOLINT(clang-diagnostic-language-extension-token)
            p_device11->CreateRenderTargetView(pBackBuffer, nullptr, &main_render_target_view11);
            pBackBuffer->Release();
            oWndProc = reinterpret_cast<LRESULT (*)(HWND, UINT, WPARAM, LPARAM)>(SetWindowLongPtr( // NOLINT(performance-no-int-to-ptr)
                imgui_window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(WndProc)));

            // Init Imgui
            // Wrapped for the same reason as the draw: this is native code entered
            // from Present, so a throw here terminates the process just as surely.
            //
            // NOT latching, unlike the other two stages. A throw leaves initDone false,
            // so the next frame retries, and retrying is both free and correct at
            // startup. Latching here would disable the overlay permanently with no path
            // back -- the stage would never be called again, so nothing could ever clear
            // it. `latches = false` on g_stage_init says exactly that, and the counter
            // still runs so a persistent failure shows up as init_imgui N/N in the
            // summary instead of one line and then silence.
            bool inited = false;
            try {
                init_imgui();
                inited = true;
            }
            catch (const std::exception& e) {
                report_overlay_throw(g_stage_init, e.what(), nullptr);
            }
            catch (...) {
                report_overlay_throw(g_stage_init, ("non-std exception" + capture_backtrace_string()).c_str(), nullptr);
            }

            // ONLY ON SUCCESS, and this is a fix to the version that added the catch
            // above. That version set initDone unconditionally after the catch block, so
            // a throwing init_imgui() was reported and then marked done anyway -- the
            // overlay would present frames with ImGui never initialised, permanently, with
            // one log line as the only clue. Before the catch existed the throw propagated
            // past this assignment, which is why the bug arrived with the safety net.
            if (inited)
                initDone = true;
        }
        else
        {
            using_dx12 = true;
        }
    }

    // draw imgui ui
    if (!using_dx12) draw_imgui(nullptr);

    return oPresent11(p_swap_chain, sync_interval, flags);
}

HRESULT __fastcall dxhook::dxPresent12(IDXGISwapChain3* p_swap_chain, UINT sync_interval, UINT flags) {
    // init imgui first time
    if (!initDone)
    {
        if (SUCCEEDED(p_swap_chain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&p_device12)))) // NOLINT(clang-diagnostic-language-extension-token)
        {
            using_dx12 = true;
            DXGI_SWAP_CHAIN_DESC sd;
            p_swap_chain->GetDesc(&sd);
            imgui_window = sd.OutputWindow;

            DXGI_SWAP_CHAIN_DESC swapChainDesc;
            bufferCount = p_swap_chain->GetDesc(&swapChainDesc);
            bufferCount = swapChainDesc.BufferCount;

            p_device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&p_allocator));
            p_device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, p_allocator, nullptr,
                IID_PPV_ARGS(&p_command_list));
            p_command_list->Close();

            p_device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            D3D12_DESCRIPTOR_HEAP_DESC desc;
            desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            desc.NumDescriptors = bufferCount;
            desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
            desc.NodeMask = 1;
            p_device12->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&g_pd3d_rtv_desc_heap));
            SIZE_T rtvDescriptorSize = p_device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            rtv_handle = g_pd3d_rtv_desc_heap->GetCPUDescriptorHandleForHeapStart();
            back_buffers = new ID3D12Resource*[bufferCount];
            descriptor_handles = new D3D12_CPU_DESCRIPTOR_HANDLE[bufferCount];
            for (UINT i = 0; i < bufferCount; i++)
            {
                ID3D12Resource* pBackBuffer = nullptr;
                p_swap_chain->GetBuffer(i, IID_PPV_ARGS(&pBackBuffer));
                p_device12->CreateRenderTargetView(pBackBuffer, nullptr, rtv_handle);
                back_buffers[i] = pBackBuffer;
                descriptor_handles[i] = rtv_handle;
                rtv_handle.ptr += rtvDescriptorSize;
            }

            oWndProc = reinterpret_cast<LRESULT (*)(HWND, UINT, WPARAM, LPARAM)>(SetWindowLongPtr( // NOLINT(performance-no-int-to-ptr)
                imgui_window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(WndProc)));

            // Init Imgui
            // Wrapped for the same reason as the draw: this is native code entered
            // from Present, so a throw here terminates the process just as surely.
            //
            // NOT latching, unlike the other two stages. A throw leaves initDone false,
            // so the next frame retries, and retrying is both free and correct at
            // startup. Latching here would disable the overlay permanently with no path
            // back -- the stage would never be called again, so nothing could ever clear
            // it. `latches = false` on g_stage_init says exactly that, and the counter
            // still runs so a persistent failure shows up as init_imgui N/N in the
            // summary instead of one line and then silence.
            bool inited = false;
            try {
                init_imgui();
                inited = true;
            }
            catch (const std::exception& e) {
                report_overlay_throw(g_stage_init, e.what(), nullptr);
            }
            catch (...) {
                report_overlay_throw(g_stage_init, ("non-std exception" + capture_backtrace_string()).c_str(), nullptr);
            }

            // ONLY ON SUCCESS, and this is a fix to the version that added the catch
            // above. That version set initDone unconditionally after the catch block, so
            // a throwing init_imgui() was reported and then marked done anyway -- the
            // overlay would present frames with ImGui never initialised, permanently, with
            // one log line as the only clue. Before the catch existed the throw propagated
            // past this assignment, which is why the bug arrived with the safety net.
            if (inited)
                initDone = true;
        }
        else
        {
            using_dx12 = false;
        }
    }

    // draw imgui ui
    if (using_dx12) draw_imgui(p_swap_chain);

    return oPresent12(p_swap_chain, sync_interval, flags);
}

void dxhook::init_imgui() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGui_ImplWin32_Init(imgui_window);
    // Ensure clipboard handlers work regardless of backend defaults.
    ImGuiIO& io = ImGui::GetIO();
    io.SetClipboardTextFn = [](void* /*user*/, const char* text) {
        if (!::OpenClipboard(::GetActiveWindow()))
            return;
        ::EmptyClipboard();
        const int wchar_len = ::MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
        if (HGLOBAL mem = ::GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(wchar_len) * sizeof(WCHAR)))
        {
            if (WCHAR* ptr = static_cast<WCHAR*>(::GlobalLock(mem)))
            {
                ::MultiByteToWideChar(CP_UTF8, 0, text, -1, ptr, wchar_len);
                ::GlobalUnlock(mem);
            }
            ::SetClipboardData(CF_UNICODETEXT, mem);
        }
        ::CloseClipboard();
    };
    io.GetClipboardTextFn = [](void* /*user*/) -> const char* {
        static std::string buf;
        buf.clear();
        if (!::OpenClipboard(::GetActiveWindow()))
            return buf.c_str();
        if (HANDLE mem = ::GetClipboardData(CF_UNICODETEXT))
        {
            if (const WCHAR* ptr = static_cast<const WCHAR*>(::GlobalLock(mem)))
            {
                const int utf8_len = ::WideCharToMultiByte(CP_UTF8, 0, ptr, -1, nullptr, 0, nullptr, nullptr);
                buf.resize(utf8_len);
                ::WideCharToMultiByte(CP_UTF8, 0, ptr, -1, buf.data(), utf8_len, nullptr, nullptr);
                ::GlobalUnlock(mem);
            }
        }
        ::CloseClipboard();
        return buf.c_str();
    };
    if (using_dx12)
    {
        D3D12_DESCRIPTOR_HEAP_DESC descriptor = {};
        descriptor.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        descriptor.NumDescriptors = srv_heap_capacity;
        descriptor.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;

        p_device12->CreateDescriptorHeap(&descriptor, IID_PPV_ARGS(&p_descriptor_heap));
        srv_descriptor_size = p_device12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        srv_descriptor_next = 1;

        static ID3D12CommandQueue* imgui_command_queue = nullptr;
        if (!imgui_command_queue)
        {
            D3D12_COMMAND_QUEUE_DESC queue_desc{};
            queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
            p_device12->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&imgui_command_queue));
        }

        ImGui_ImplDX12_InitInfo init_info{};
        init_info.Device = p_device12;
        init_info.CommandQueue = p_command_queue ? p_command_queue : imgui_command_queue;
        init_info.NumFramesInFlight = 2;
        init_info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        init_info.SrvDescriptorHeap = p_descriptor_heap;
        init_info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* info,
                                             D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu_handle, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu_handle) {
            const UINT index = 0;
            *out_cpu_handle = info->SrvDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
            out_cpu_handle->ptr += static_cast<SIZE_T>(index) * srv_descriptor_size;
            *out_gpu_handle = info->SrvDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
            out_gpu_handle->ptr += static_cast<UINT64>(index) * srv_descriptor_size;
        };
        init_info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE,
                                            D3D12_GPU_DESCRIPTOR_HANDLE) {};
        ImGui_ImplDX12_Init(&init_info);
    }
    else
    {
        ImGui_ImplDX11_Init(p_device11, p_context11);
    }

    menu::setup();

    initDone = true;
}

void dxhook::shutdown_imgui() {
    initDone = false;

    if (using_dx12)
    {
        ImGui_ImplDX12_Shutdown();
    }
    else
    {
        ImGui_ImplDX11_Shutdown();
    }
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    if (oWndProc != nullptr)
    {
        SetWindowLongPtr(imgui_window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(oWndProc));
    }
    for (auto& entry : user_textures)
    {
        if (entry.dx12)
        {
            if (entry.resource12)
                entry.resource12->Release();
        }
        else if (entry.srv11)
        {
            entry.srv11->Release();
        }
    }
    user_textures.clear();

    if (upload_fence_event)
    {
        CloseHandle(upload_fence_event);
        upload_fence_event = nullptr;
    }
    if (upload_fence)
    {
        upload_fence->Release();
        upload_fence = nullptr;
    }
    if (upload_command_list)
    {
        upload_command_list->Release();
        upload_command_list = nullptr;
    }
    if (upload_allocator)
    {
        upload_allocator->Release();
        upload_allocator = nullptr;
    }
    if (upload_command_queue)
    {
        upload_command_queue->Release();
        upload_command_queue = nullptr;
    }

    if (using_dx12)
    {
        p_descriptor_heap->Release();
        p_allocator->Release();
        p_command_list->Release();
        for (size_t i = 0; i < bufferCount; ++i)
        {
            back_buffers[i]->Release();
        }
        delete[] back_buffers;
        delete[] descriptor_handles;
    }
    else
    {
        main_render_target_view11->Release();
    }
}

void dxhook::draw_imgui(IDXGISwapChain3* p_swap_chain) {
    // Also managed, also on this thread, also outside ImGui's frame so catching here
    // is free of any ImGui invariant concern. Kept as its own stage so that if this
    // is the one that throws, the log says "minimap" instead of implicating the whole
    // of menu::draw().
    //
    // VERIFIED NOT TO BE A THROW SOURCE as of 2026-10-04, and checked because the quest
    // completer's premise file (tools/premises_quest_completer_about_others.md §3) raised
    // it: the whole map-load path -- process_pending_map_load, load_active_map_now,
    // request_active_map, ensure_active_map -- makes ZERO managed calls and contains no
    // is_in_raid check anywhere in minimap.h:2191-2400. It is config, SVG and texture work
    // that happens to be raid-agnostic BY DESIGN. It runs after the raid ends every frame
    // and returns on `if (!pending_map_load())`, so "it runs after raid end" is true and
    // harmless. The catch stays because it is the boundary, not because the path throws.
    if (initDone) {
        if (overlay_stage_live(g_stage_minimap)) {
            try {
                minimap::process_pending_map_load();
                overlay_stage_clean(g_stage_minimap);
            }
            catch (const std::exception& e) {
                report_overlay_throw(g_stage_minimap, e.what(), nullptr);
            }
            catch (...) {
                report_overlay_throw(g_stage_minimap, ("non-std exception" + capture_backtrace_string()).c_str(), nullptr);
            }
        }
        else if (!g_stage_minimap.silence_logged.exchange(true, std::memory_order_relaxed)) {
            report_overlay_silence(g_stage_minimap);
        }
    }

    if (using_dx12)
    {
        ImGui_ImplDX12_NewFrame();
    }
    else
    {
        ImGui_ImplDX11_NewFrame();
    }
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    // Publish "an ImGui text field has the keyboard" for hotkeys::tick, which
    // runs on the GAME thread and reads GetAsyncKeyState -- process-global, so a
    // ',' typed into the item search box opened the big map.
    //
    // Here, immediately after NewFrame and OUTSIDE the try below, so a menu stage
    // the boundary has silenced cannot leave the flag stale: NewFrame recomputes
    // io.WantTextInput every frame whether or not menu::draw runs.
    //
    // One frame of latency, which is ImGui's own shape rather than a choice:
    // io.WantTextInput is computed in NewFrame from the value EndFrame stored at
    // the end of the previous frame. The latch in hotkey_input::take_press is
    // what keeps that honest -- a key pressed in the frame a field gains focus
    // is consumed, not replayed later.
    hotkey_input::text_input_active.store(ImGui::GetIO().WantTextInput,
        std::memory_order_relaxed);
    // The boundary. Only menu::draw() is inside it, deliberately, because that is
    // the only part that calls into the game's object model on this thread -- and
    // because it is the only part that can throw.
    //
    // WHY IT DOES NOT WRAP THE WHOLE FUNCTION: an exception here after ImGui::NewFrame()
    // would leave a frame begun and never ended, and the NEXT NewFrame() would then be
    // operating on inconsistent state -- in release IM_ASSERT is compiled out, so it
    // would corrupt quietly instead of announcing itself. Keeping NewFrame, EndFrame
    // and Render outside means a throw drops this frame's UI and nothing else: the
    // frame still gets presented, and ImGui's invariants still hold next frame.
    //
    // menu::draw_stage() is the card currently being drawn, which is the difference
    // between this log naming the fault and this log naming a function. It is the whole
    // reason that accessor exists; see menu.h.
    if (overlay_stage_live(g_stage_menu)) {
        try {
            menu::draw();
            // Only reached on a clean frame, so this is a real reset rather than an
            // unconditional clear -- which is what makes the backoff recover.
            overlay_stage_clean(g_stage_menu);
        }
        catch (const std::exception& e) {
            // e.what() on MSVC carries a bare HRESULT and nothing about origin, which
            // is why the stage and card are the useful half of this line and the message
            // is only here so a std::bad_alloc is distinguishable from a managed throw.
            report_overlay_throw(g_stage_menu, e.what(), menu::draw_stage());
        }
        catch (...) {
            report_overlay_throw(g_stage_menu, ("non-std exception" + capture_backtrace_string()).c_str(), menu::draw_stage());
        }
    }
    else if (!g_stage_menu.silence_logged.exchange(true, std::memory_order_relaxed)) {
        report_overlay_silence(g_stage_menu);
    }
    ImGui::EndFrame();
    ImGui::Render();

    if (using_dx12)
    {
        size_t index = p_swap_chain->GetCurrentBackBufferIndex();
        ID3D12Resource* p_back_buffer = back_buffers[index];
        p_allocator->Reset();
        D3D12_RESOURCE_BARRIER barrier;
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barrier.Transition.pResource = p_back_buffer;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        p_command_list->Reset(p_allocator, nullptr);
        p_command_list->ResourceBarrier(1, &barrier);
        p_command_list->OMSetRenderTargets(1, &descriptor_handles[index], FALSE, nullptr);
        p_command_list->SetDescriptorHeaps(1, &p_descriptor_heap);
        ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), p_command_list);
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        p_command_list->ResourceBarrier(1, &barrier);
        p_command_list->Close();

        // skip if we cont have the queue right now
        if (p_command_queue == nullptr) return;
        p_command_queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&p_command_list));
    }
    else
    {
        p_context11->OMSetRenderTargets(1, &main_render_target_view11, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    }
}
