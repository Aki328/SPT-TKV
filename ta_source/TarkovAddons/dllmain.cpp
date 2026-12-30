#include "common.h"
#include <windows.h>
#include <string>
#include <atomic>

#include "gui/dxhook/dxhook.h"
#include "il2cpp/unity.h"
#include "il2cpp/cctor_observe.h"
#include "il2cpp/class_init_observe.h"
#include "il2cpp/types_region_guard.h"
#include "il2cpp/types_slot_watch.h"
#include "il2cpp/gc_stats.h"
#include "module/always_on.h"
#include "module/be_stage.h"
#include "module/json_traffic_dump.h"
#include "module/http_wire_probe.h"
#include "module/string_copy_probe.h"
#include "module/scope_lens_record_hook.h"
#include "module/common_hooks.h"
#include "module/ModuleManager.h"
#include "module/footprint.h"
#include "module/impl/ConfigModule.h"
#include "util/globals.h"
#include "util/crash_probe.h"
#include "util/klass_clobber.h"
#include "util/i18n.h"
#include "util/logger.h"
#include "../shared/module_paths.h"
#include "util/pe_resource.h"

static void stage2_trace(const char* text) {
    wchar_t path[1024] = {};
    const DWORD n = GetEnvironmentVariableW(L"KING_STAGE2_TRACE", path, 1024);
    if (n == 0 || n >= 1024) return;
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
    CloseHandle(file);
}

namespace {

    // Written by init() on its worker thread, read by DllMain on the loader-lock thread at
    // DLL_PROCESS_DETACH. Atomics because those are genuinely different threads and the
    // detach read may happen before init() has even reached its first line -- in which case
    // start is zero and the END line says so rather than printing a nonsense uptime.
    std::atomic<long long> g_session_start_ms{ 0 };
    std::atomic<unsigned long> g_session_pid{ 0 };

    void show_console() {
        AllocConsole();

        // The console renders BYTES using the output code page, and the log carries
        // UTF-8 (item names are localized; the em-dash in route messages is U+2014).
        // On a non-UTF-8 console page (CP437/CP866 are the usual defaults) those bytes
        // get re-interpreted, which is what produced "тАФ" for an em-dash and
        // box-drawing noise like "12g ╨Ь╨░╨│╨╜╤Г╨╝ buckshot" for a Russian item name.
        // Set the console code page to UTF-8 so those bytes decode correctly.
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleCP(CP_UTF8);

        // AllocConsole() succeeding is NOT a guarantee that CONOUT$ opens. Open the
        // real console screen-buffer handle by name: GetStdHandle() can still return a
        // launcher-redirected file/pipe even after AllocConsole (it only re-points
        // standard handles that are NULL), and the mod's log must land on the console
        // window, not into the game's stdout sink. If the open fails there is no window
        // to write to, and the log line below is the only record that it happened.
        const HANDLE console_out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);

        SetConsoleTitleA(std::string(globals::get_display_title() + " | " + globals::credits).c_str());

        // The mod-only console. Every logger line is written straight to this CONOUT$
        // handle (WriteFile, see logger.cpp), so the game's stdout is never redirected
        // and its WebSocket trace keeps flowing to its own sink (launcher redirect /
        // player.log). Nothing about the game's stdout/stderr handles is touched.
        if (console_out != INVALID_HANDLE_VALUE)
            logger::set_console_handle(console_out);
        else
            logger::error("console: CreateFileW(CONOUT$) failed (error " + std::to_string(GetLastError())
                + ") -- no console window; the log file is the only record. This line is the "
                  "only record that it happened.");

        // Console encoding self-test (2026-09-26). Added because a mangled console was
        // mistaken for a data-corruption bug once already: the "???" in a class-name
        // diagnostic were the console rendering invalid bytes, not the bytes themselves.
        //
        // Now at DEBUG, not INFO: it printed a test string on every launch and the code
        // page fix is verified, so it has nothing left to say in normal use. Enable the
        // Debug Log toggle to bring it back when an encoding question comes up:
        //   correct console -> "Тест — OK"
        //   broken  console -> mojibake, meaning THIS line, not the data, is wrong.
        //
        // Cyrillic + em-dash only. The probe originally ended in U+25A3 (a Geometric
        // Shapes glyph) which the console's raster font does not cover, so it rendered
        // as "?" and looked like a NEW encoding failure. That was FONT COVERAGE, not
        // encoding: the log file held the correct bytes all along, and no real log
        // content uses characters outside Latin/Cyrillic + punctuation.
        logger::debug("console-encoding selftest: \xD0\xA2\xD0\xB5\xD1\x81\xD1\x82 "
                      "\xE2\x80\x94 OK");
    }

    DWORD WINAPI init(LPVOID parameter) {
        const auto this_module = static_cast<HMODULE>(parameter);

        // SESSION BEGIN, before absolutely anything else, so it is the first line this
        // session writes and the previous session's last written line is directly above it.
        //
        // The pid is in the timestamp prefix of every line already, but a human (or a grep)
        // reading a multi-MB append-only file needs one unambiguous delimiter per launch
        // rather than a pid to correlate.
        //
        // IT CARRIES NO "AND HERE IT ENDED" HALF, and that is a correction rather than an
        // omission. The first version of this marker wrote one at DLL_PROCESS_DETACH and
        // claimed its absence meant a crash or a kill. Both halves of that were wrong:
        //
        //   - The image is MANUAL-MAPPED (see AGENTS.md), so the OS keeps no loader record
        //     of it and DLL_PROCESS_DETACH is never invoked on process exit. It only runs
        //     on a FreeLibrary, which this deployment never performs. Measured 2026-10-05:
        //     eight SESSION BEGIN lines and zero end lines, across sessions that provably
        //     exited -- no WER event, log simply stops, next launch writes its own BEGIN.
        //   - And the BEGIN text contained the literal words of the end marker, so
        //     `Select-String 'SESSION END'` matched all eight BEGINs and nothing else. The
        //     wording defeated the parser written to read it, which is the whole class of
        //     bug AGENTS.md calls a count nobody measured.
        //
        // So: one BEGIN per launch is the entire record, and a session's end is the next
        // BEGIN's timestamp. Group by pid=, and that gap is unambiguous without a counter,
        // which is why there is no seq= field here.
        //
        // DEATH IS NOT IN THIS FILE. WER (Application event 1000) is the only signal that
        // distinguishes a crash from a clean exit, and a crash that dumps also leaves a
        // minidump -- but per AGENTS.md neither is a plan, so util/crash_probe.h is the
        // instrument that should be believed first.
        //
        // It carries the module base because that is the one thing a reader cannot recover
        // afterwards, and it does NOT carry a build stamp: crash_probe.h already prints
        // `build stamp=0x... size_of_image=0x...` on its own arming line in every session,
        // and duplicating it here would be a second thing to fall out of sync.
        g_session_start_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        g_session_pid = ::GetCurrentProcessId();
        {
            char base[32] = {};
            snprintf(base, sizeof(base), "0x%llX",
                (unsigned long long)reinterpret_cast<uintptr_t>(this_module));
            logger::info(std::string("==== SESSION BEGIN pid=") + std::to_string(g_session_pid)
                + " image=" + base
                + " -- manual-mapped, so nothing marks where this one stops; the next BEGIN"
                  " is the boundary, and WER Application/1000 is the only death signal ====");
        }

        // alloc console
        if (globals::console) show_console();

        logger::info(globals::get_display_title());
        logger::info(globals::credits);

        // STANDING DIAGNOSTIC, not temporary. Armed before anything else so a
        // fault during the rest of startup is still attributed to this module.
        // WER is disabled machine-wide, so this log line is the only evidence a
        // crash can leave, and there is no standalone executable to debug from.
        // See util/crash_probe.h; do not remove.
        crash_probe::install();

        // klass-clobber: the hardware write-watchpoints on a class's `parent`
        // field (Il2CppClass offset 0x58, util/klass_clobber.h). Victims are fed
        // LIVE by the types-inflation parent-flag hook once a non-canonical parent
        // is observed, and on_frame() arms DR0..DR3 on the Unity main thread.
        // Installed AFTER crash_probe so its sibling VEH is first in the chain and
        // consumes only the SINGLE_STEP it armed; crash_probe's FATAL reports are
        // unchanged. Opt-in (default OFF on a fresh install); set
        // TA_ENABLE_KLASS_CLOBBER=1 (or legacy TA_CATCH_KLASS_CLOBBER=1) to arm
        // (see util/klass_clobber.h's GATE block).
        klass_clobber::install();

        // types-slot-watch: the opt-in DR0 write-watchpoint on the ONE pinned
        // corrupt generic-type slot types[1048674] (il2cpp/types_slot_watch.h) --
        // the guaranteed one-slot catch for the intermittent wild types[parent]
        // store, beside the region guard's broad PAGE_READONLY. DR0 is SHARED
        // with klass_clobber (which arms DR0..DR3), so install() refuses to arm
        // while klass_clobber is enabled; the reproduction runs
        // TA_CATCH_KLASS_CLOBBER=0, leaving DR0..DR3 free. Opt-in (default OFF)
        // via TA_CATCH_TYPES_SLOT=1. The DR0 watchpoint itself is armed later
        // (arm_for_types) once the decrypt-gated types base is first observed --
        // the same materializer signal the region guard publishes on.
        il2cpp::types_slot_watch::install(klass_clobber::enabled());

        // The mod's own memory footprint, on the probe's 15 s tick. Registered
        // HERE, right after install(), because both are one-time and the probe's
        // tick runs on the game thread while this runs on the init thread --
        // the provider pointer is read through an acquire load for that reason.
        //
        // "How much of the game's 31 GB is ours" cannot be answered by
        // multiplying counts by sizeof: an unordered_map also holds a bucket
        // array and a per-node allocation with CRT overhead. The constants in
        // module/footprint.h are measured by tools/harness/test_footprint_cost.cpp,
        // which fills a real unordered_map<MetaKey, void*, MetaKeyHash> and takes
        // the slope of GetProcessMemoryInfo, and whose negative control destroys
        // the map and asserts the memory comes back.
        //
        // The line it emits is labelled a FLOOR: it covers the two caches with no
        // eviction policy and the two fixed region tables, and deliberately does
        // NOT claim to cover the chams registries or the render path. A partial
        // answer presented as a total is the failure that file exists to prevent.
        crash_probe::set_footprint_provider(&report_mod_footprint);

        // The il2utils metadata memos (field_cache / method_cache) are keyed on a raw
        // Il2CppClass*, which for an INFLATED generic class is Boehm-GC memory freed when
        // the generic class is collected at a world teardown / transit. Register the clear
        // on the world-reset registry so fire_world_reset (fired from bump_world_epoch on
        // set_in_raid both edges, begin_world_handover transit, and hk_local_game_create)
        // drops every entry from the previous world before a stale FieldInfo* / MethodInfo*
        // can be returned after teardown (crash case 16, finalize-fields-type-read). See
        // il2utils::clear_metadata_memos.
        game_state::register_world_reset(&il2utils::clear_metadata_memos,
            "il2utils::clear_metadata_memos");

        // The one-time import of a pre-3.2 file layout used to run here, on every
        // process start. It moved to tools/deploy.py -- see the module docstring in
        // tools/migrate_legacy.py for why.
        //
        // The two reasons, briefly, because "it was faster" is not one of them:
        //
        //  1. It was never load-bearing. ConfigModule.cpp:263-267 reads
        //     ta\configs\ -> ta\ -> %APPDATA%\TarkovAddons\, and says the middle
        //     one is "still read so that a failed or skipped migration cannot
        //     present as 'no config found'". So not running it costs untidied
        //     data, not lost settings, and the mod reads the old paths anyway.
        //  2. It read the AMBIENT %APPDATA% and then moved real files. That is
        //     what made it dangerous to test -- docs/WORKFLOW.md records a harness bug
        //     that moved 23 real user files, because _dupenv_s reads the CRT copy
        //     of the environment and SetEnvironmentVariableW does not redirect
        //     it. With the roots as arguments in deploy.py, that class of accident
        //     does not exist.
        //
        // It also deleted a stale chams bundle with no prompt, and renamed rather
        // than copy-verifying, so the common same-volume case performed no
        // verification at all. Both are now visible and both are behind confirm().

        // ---- boot gate 1: the Unity window -----------------------------
        //
        // 2026-10-02: this loop is logged as "Waiting for Unity window to
        // become ready..." and the log then shows `Loading Il2CPP API` one or
        // two milliseconds later, which reads like the wait is not waiting.
        // Two possibilities, and they mean different things: the window is
        // genuinely already up (fine), or the gate is not the gate we think it
        // is. Log the fact instead of leaving it to be inferred from a
        // timestamp delta, because a boot gate that silently does nothing is
        // indistinguishable from a boot gate that is not needed.
        logger::info("Waiting for Unity window to become ready...");
        const ULONGLONG gate1_start = GetTickCount64();
        UINT64 gate1_polls = 0;
        while (!FindWindowW(L"UnityWndClass", nullptr))
        {
            ++gate1_polls;
            Sleep(10);
        }
        logger::info("boot: Unity window present after " +
            std::to_string(GetTickCount64() - gate1_start) + " ms, " +
            std::to_string(gate1_polls) + " poll(s)");

        // Is GameAssembly actually up yet, is the loader still listing it, and
        // is it the one the manifest describes? All three are cheap and all
        // three were assumptions rather than measurements until now.
        //
        // The loader-list question is the one that matters, and it was missing:
        // the first version of this line logged `path="<not loaded>"`, which
        // conflates "the module is absent" with "the loader will not name a
        // module that is present". Those need opposite responses, and the
        // ambiguous string is part of why the first diagnosis of the export
        // failures had to be inferred rather than read. log_module_state()
        // separates them and also reads SizeOfImage straight off the PE
        // headers, which works whether or not the loader cooperates.
        //
        // Called twice -- here and again after init -- so the pair is a
        // timeline rather than one reading. If membership flips between them,
        // the unlink races startup and a retry would have been worth something.
        // If it is already unlisted here, the unlink happened before we were
        // called and the direct read was the only thing that could ever work.
        il2cpp_offsets::log_module_state("at Unity gate");

        // Class::FromTypeDefinition types[] index-read guard: MidHooks on the two RAW
        // types[] loads (types[parentIndex] 0x5FD84E, types[declaringTypeIndex] 0x5FD87D)
        // that validate the index against fullCount and skip the OOB load instead of
        // faulting. Installed HERE -- BEFORE wait_for_domain_assemblies() and
        // il2cpp_offsets::init(), and therefore before the metadata registration
        // s_Il2CppMetadataRegistration->types[] finishes filling -- so it covers the
        // materializer from its very first use (the fill itself), not only after init()
        // returns. It needs only the GameAssembly body address (module base + the
        // type_info_materializer RVA 0x5FD4D0), not the field-offset resolution init()
        // does, so it resolves that address pre-init via a decrypt-gated
        // GetModuleHandleW (il2cpp_offsets::code_body_rva_pre_init) and waits for the
        // decrypt-ready signal before patching. Gate: TA_CATCH_TYPES_INFLATION (default
        // ON). See module/types_inflation_guard.h.
        // Start the pre-init MetadataCalloc / CreateClass birth listeners on their
        // own worker NOW: crash_probe::install() is already done, and this catches
        // the boot/decrypt-burst births that the post-init() installs missed
        // (2026-12-16 pid 18536: victim in none of the 2,261 remembered regions).
        // The worker waits for the decrypt signal AND per-site plaintext, so it
        // never patches ciphertext and never races the be_stage callback.
        il2cpp::start_early_metadata_listener_thread();

        types_inflation_guard::install();

        // Arm the types-slot DR0 write-watchpoint at boot, from the pinned types[]
        // image RVA (0x67A0FF0), on this init thread. types_inflation_guard::install()
        // above has just resolved the materializer body pre-init (so GameAssembly is
        // mapped and .text is plaintext), which makes this the EARLIEST safe site --
        // before wait_for_domain_assemblies() / il2cpp_offsets::init() and before any
        // materializer read. The materializer parent-load arm in class_init_observe.h
        // is the per-thread fallback (DR0 is per-thread; the two arms coexist on the
        // same pinned slot). Opt-in via TA_CATCH_TYPES_SLOT=1 with
        // TA_CATCH_KLASS_CLOBBER=0; both gates are already enforced in install().
        il2cpp::types_slot_watch::arm_for_types_at_boot();

        // ---- boot gate 1b: GameAssembly's IL2CPP init finished ------------
        //
        // The mod is manual-mapped, so this init thread starts at
        // DLL_PROCESS_ATTACH -- before Unity's own IL2CPP init has finished
        // decrypting GameAssembly and building the domain/assembly table. The
        // Unity-window gate above can return on its very first poll ("Unity
        // window present after 0 ms, 0 poll(s)"), and on those launches
        // il2cpp_offsets::init() races the game's still-in-progress init:
        // wait_for_decrypt() spins on ciphertext (up to 120 s) and
        // resolve_image() reads an empty domain/assembly table (its bounded
        // retry then re-runs the names that missed).
        //
        // The blind 500 ms settle that used to stand here (commit 34494e9ef) is
        // replaced with a deterministic wait: poll il2cpp::vm::Assembly::s_Assemblies
        // (the runtime's assembly vector, in plaintext .data) until it is
        // non-empty, then settle a further 500 ms before proceeding. The vector
        // goes non-empty as soon as MetadataCache::Initialize registers the
        // assemblies -- EARLY in il2cpp_init, before the rest of Runtime::Init has
        // finished -- so the non-empty signal removes the decrypt half of the race
        // (it cannot run while the executable sections are still ciphertext) and
        // the post-signal settle covers the still-in-progress init half. The wait
        // is bounded (120 s) and the existing decrypt/domain waits stay as the
        // fail-closed net, so a slow init is still covered -- this only removes
        // the common-case early-boot race, never replaces that net.
        //
        // Placed BEFORE il2cpp_offsets::init() (the export resolution) rather
        // than before install_cctor_observation_hook(), because the export
        // resolution is the first thing that touches GameAssembly's code and the
        // first place wait_for_decrypt() can spin; delaying only the cctor hook
        // would leave that spin in place. Covering init() also covers the cctor
        // hook and unity::init(), which both run after it.
        il2cpp_offsets::wait_for_domain_assemblies();

        // Boot-abort choke point: on a game build with no matching
        // compatibility profile, be_stage has (by now or imminently) saved a
        // decrypted GameAssembly dump for offline investigation and signalled
        // abort. Stop here rather than resolving the il2cpp API against the
        // wrong build's profile. If this thread won the race and be_stage has
        // not signalled yet, il2cpp_offsets::init() below still fails its own
        // profile gate and stops the load -- same outcome, uglier log line.
        if (il2cpp_offsets::boot_abort_signalled())
        {
            logger::error("Mod startup stopped: no compatibility profile matches this game build; "
                          "be_stage saved the decrypted GameAssembly dump next to the game executable "
                          "for offline investigation. Derive a profile (compatibility/REFRESH_RUNBOOK.md) "
                          "and relaunch.");
            return 0;
        }

        // load il2cpp offsets
        const ULONGLONG api_start = GetTickCount64();
        const bool api_ok = il2cpp_offsets::init();
        logger::info("boot: IL2CPP API resolved in " +
            std::to_string(GetTickCount64() - api_start) + " ms");
        il2cpp_offsets::log_module_state("after il2cpp init");
        if (!api_ok)
        {
            logger::error("Mod startup stopped: IL2CPP API is incomplete. Update offsets or patterns before retrying.");
            return 0;
        }

        // GC Phase 0/1: resolve the GC exports (including the write-barrier entry
        // point) before any module field write, and record the startup baseline.
        // One call point covers both: resolve_gc_exports() also installs the
        // collection-count detours once the GC cluster is plaintext.
        il2cpp::resolve_gc_exports();
        il2cpp::gc_stats::log_stats("startup",
            game_state::world_epoch.load(std::memory_order_relaxed),
            game_state::is_in_raid.load(std::memory_order_relaxed));

        // Publish GameAssembly into the crash probe's lock-free module table. Its
        // refresh_module_table() ran at crash_probe::install() above, BEFORE the
        // decrypt finished, and K32EnumProcessModules only lands GameAssembly when
        // the enumeration wins that startup race -- on the runs it loses,
        // game_assembly_base()/module_owner_lockfree() cannot resolve a GameAssembly
        // RVA and the freed-type region gates fail closed. The mod knows the base and
        // SizeOfImage here (il2cpp_offsets::init() set module_base / module_size), so
        // note the entry deterministically; EnumProcessModules stays the source for
        // every OTHER module. See util/crash_probe.h note_game_assembly().
        crash_probe::note_game_assembly(
            reinterpret_cast<uintptr_t>(il2cpp_offsets::module_base),
            static_cast<uintptr_t>(il2cpp_offsets::module_size),
            "GameAssembly.dll");

        // Client<->server JSON traffic dump: observe-only InlineHooks on the
        // serialize entry (JsonConvert.SerializeObject(object, JsonConverter[]),
        // RVA 0x487B200 -- the shared non-generic producer every ToJson<T>
        // tail-jmps into) and the deserialize entry
        // (JsonConvert.DeserializeObject(string, Type, JsonConverter[]),
        // RVA 0x487BAD0). Installed HERE -- after
        // il2cpp_offsets::init() has set module_base and the executable sections
        // are decrypted -- because JSON traffic only starts once the game is
        // running (no boot-time JSON), so it does not need the pre-init
        // decrypt-wait. Each payload logs head+length+origin+endpoint (bounded,
        // deduped, rate-capped) and appends the full body (<= 16K UTF-16 units)
        // to <dll dir>\tarkovaddons_json_traffic.log. Gate: TA_DUMP_JSON_TRAFFIC
        // (default OFF, =1 enables -- an opt-in dump of game data). See
        // module/json_traffic_dump.h.
        json_traffic_dump::install();

        // HTTP wire probe: observe-only InlineHook on the HTTP request-string
        // build -- UnityEngine.Networking.UnityWebRequest.set_url(string) @
        // 0x594DC00 (the choke point every EftClientBackendSession request reaches
        // with the full assembled URL). Installed HERE -- after
        // il2cpp_offsets::init() -- because HTTP traffic only starts once the game
        // is running. Each set_url logs the URL head + declared length + caller and
        // flags a length-vs-allocation OVERRUN when the declared length exceeds the
        // string's committed buffer; the full URL is appended to
        // <dll dir>\tarkovaddons_http_wire.log (<= 8 KiB per URL). Observe-only,
        // __try-guarded, and it does NOT force Class::Init. Gate: TA_DUMP_HTTP_WIRE
        // (default OFF, =1 enables -- an opt-in dump of game wire data). The RVA is
        // name-resolved from the compatibility manifest (`unitywebrequest_set_url`).
        // See module/http_wire_probe.h.
        http_wire_probe::install();

        // String-copy probe: observe-only InlineHook on the IL2CPP string
        // allocation/copy. Primary = String::FastAllocateString / String::NewSize
        // @ 0x65ADE0 (the allocator Concat/StringBuilder/JSON funnel through;
        // dump.cs FastAllocateString 0x4599E50 is a jmp thunk to it); secondary =
        // il2cpp_string_new_utf16 / String::NewUtf16 @ 0x66B9E0 (kept for its
        // UTF-16 SOURCE read). Installed HERE -- after il2cpp_offsets::init() --
        // because string creation only starts once the game is running. Each
        // allocation/copy logs the declared length + a bounded head + caller to
        // <dll dir>\tarkovaddons_string_copy.log, flags a length-vs-allocation
        // OVERRUN when the declared (len+1)*2 extent exceeds the destination's
        // committed buffer (or the length is sanity-garbage), and optionally arms
        // a DR0 tail-watch on chars + len*2 to catch the next writer
        // (observe-then-watch, klass_clobber shape). Observe-only, __try-guarded,
        // and it does NOT force Class::Init. Gate: TA_DUMP_STRING_COPY (default
        // OFF, =1 enables -- an opt-in dump of game string data). See
        // module/string_copy_probe.h.
        string_copy_probe::install();

        // Capture the RenderStack scope lens camera's projection matrix
        // (ScopeOverlayRenderer.RecordLens, dump.cs RVA 0x4AF7F90) so the ESP
        // section-7 cull can reconstruct the scope-glass circle without the retired
        // mesh pipeline. Observe-only InlineHook; installed after il2cpp_offsets::init()
        // (module_base set, code decrypted). Fails closed -- a miss leaves the ESP on
        // its existing radial-fit path. See module/scope_lens_record_hook.h.
        scope_lens_record_hook::install();

        // Observe the game's static constructors before any static state is read.
        // il2cpp::il2cpp_class_cctor_done() then gates the static-field readers
        // (il2cpp_field_static_get_value / il2cpp_field_get_value_object) on "the
        // game actually ran the cctor" instead of the boot-time Class::Init prime.
        il2cpp::install_cctor_observation_hook();

        // Observe the game's Class::Init so boot-time deferred hook installs run
        // the moment their class is initialized, instead of forcing Class::Init
        // on a half-built class. Must be installed before unity::init() /
        // ModuleManager::init() queue any deferred work.
        il2cpp::install_class_init_listener();
        // Record classes at allocation (Class::FromIl2CppType) too, so a class
        // whose Class::Init never runs still lands in the class-init ledger.
        il2cpp::install_class_from_type_listener();
        // Idempotent fallbacks for the early-birth worker started above (a no-op
        // when that worker already installed them once deep .text decrypted).
        il2cpp::install_create_class_listener();
        il2cpp::install_metadata_calloc_listener();
        // Observe the materializer's types[] slot values at the parent-load site so
        // a non-canonical Il2CppType* is reported BEFORE Class::FromIl2CppType faults
        // on it (observe-only; answers write-read proximity for the type-clobber).
        il2cpp::install_type_clobber_probe();
        // (decommissioned) The PAGE_READONLY types[] region guard chased a phantom
        // POST-INIT WRITE into the types[] slots. The write was never observed --
        // the real event is a bogus-index types[] READ (types[0x100062]), which the
        // types_inflation_guard above now covers by validating the index. The region
        // guard is retired; see docs/DECOMMISSIONED.md. The DR0 slot-watchpoint
        // (types_slot_watch) is RE-ENABLED as an opt-in instrument -- it is installed
        // above, right after klass_clobber::install(), and arms only under
        // TA_CATCH_TYPES_SLOT=1 with TA_CATCH_KLASS_CLOBBER=0 (DR0 is shared).
        // Drain the class-init mailbox off the hot path: the two hooks above only
        // push a small tuple, and this thread does the name formatting + ledger
        // record. Started before unity::init()'s class-init burst.
        il2cpp::start_class_init_consumer();

        // init unity interop
        const ULONGLONG unity_start = GetTickCount64();
        logger::info("Loading Unity");
        if (!unity::init())
        {
            logger::error("Mod startup stopped: Unity interop did not initialize safely.");
            return 0;
        }
        logger::info("Unity Loaded");
        logger::info("boot: unity::init took " +
            std::to_string(GetTickCount64() - unity_start) + " ms");

        // init modules
        const ULONGLONG modules_start = GetTickCount64();
        logger::info("Loading Modules");
        ModuleManager::get_instance()->init();
        logger::info("Loaded Modules");
        logger::info("boot: ModuleManager::init took " +
            std::to_string(GetTickCount64() - modules_start) + " ms");

        // load default features and common hooks
        //
        // This is the genuinely-critical always-on set that still needs
        // boot_resolve()'s Class::Init force, and it runs BEFORE the d3d11/dxgi
        // wait on purpose: unity::init() above resolved the UnityEngine core
        // classes and ModuleManager::init() inited every feature module, and this
        // block installs the GameWorld / TarkovApplication / EftClientBackendSession
        // / RaidSettings hooks plus the common_hooks::init() tick hooks. Only once
        // that set is installed is it safe to clear boot_resolve().
        if (ModuleManager::get_instance()->is_always_on_disabled())
        {
            // FULL KILL SWITCH. This layer is exactly what still runs when
            // TA_DISABLE_MODULES=All: local_game_create / transit and the
            // raid_settings._onlinePveRaidStates write (always_on), the
            // DoWorldTick -> refresh_live_game_state find_objects_of_type walk and
            // TarkovApplication.Update (common_hooks), and the camera resolve on
            // PlayerCameraController.FixedUpdate. Skipping init() installs none of
            // those hooks, so none of their per-frame bodies run. The BE neutralize
            // stage (be_stage_thread) and the manual map load are NOT gated.
            logger::warn("full kill switch: always-on and common-hooks disabled");
        }
        else
        {
            logger::info("Loading Default Features");
            always_on::init();
            if (!common_hooks::init())
            {
                logger::error("Mod startup stopped: game update hooks could not be installed safely.");
                return 0;
            }
            logger::info("Loaded Default Features");
        }

        // Boot is over: every IL2CPP class the mod resolves from here on runs on
        // the per-frame path, which must observe only and never force Class::Init
        // on a possibly GC-freed parent. Cleared BEFORE the d3d11/dxgi wait below
        // -- not after it -- because that wait is the largest open window and
        // keeping the force on through it is what force-inits ~6,500 classes.
        // Turning it off any earlier is the "observe-only broke symbol resolution
        // at boot" hazard: the always-on set above had to be installed first.
        il2cpp_offsets::boot_resolve() = false;

        // ---- boot gate 2: the DX modules -------------------------------
        //
        // Same reasoning: this one has a 50 ms poll, so if it ever blocks the
        // cost is obvious, and if it never blocks that is worth recording
        // rather than assuming. boot_resolve() is already false here, so this
        // poll no longer keeps the boot-time Class::Init force alive.
        const ULONGLONG gate2_start = GetTickCount64();
        UINT64 gate2_polls = 0;
        while (!GetModuleHandle(L"d3d11.dll") || !GetModuleHandle(L"dxgi.dll"))
        {
            ++gate2_polls;
            Sleep(50);
        }
        logger::info("boot: d3d11+dxgi present after " +
            std::to_string(GetTickCount64() - gate2_start) + " ms, " +
            std::to_string(gate2_polls) + " poll(s)");

        // dxhook and menu
        logger::info("Hooking Present");
        if (!dxhook::init(this_module))
            logger::error("Present Hook Failed");
        else
            logger::info("Hooked Present");

        logger::console_blank_line();
        logger::warn(
            "This is FREE software! If you paid for this software or completed some task to obtain it, you were scammed!");
        logger::console_blank_line();

        i18n::init_menu_languages();
        if (config_module_self)
            config_module_self->init_menu_language_options();
        logger::console_blank_line();

        logger::info("Menu Key: Insert");
        logger::console_blank_line();

        return 0;
    }

    // Stage 1 of the two-stage bootstrap: neutralize BattlEye in-process before
    // the game's validation runs. Spawned alongside init() from DllMain; it waits
    // for GameAssembly to load and decrypt, so it completes long before init()'s
    // Unity-window gate. See module/be_stage.h.
    DWORD WINAPI be_stage_thread(LPVOID) {
        be_stage::run();
        return 0;
    }
} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    switch (ul_reason_for_call)
    {
    case DLL_PROCESS_ATTACH:
        stage2_trace("stage2 DllMain enter\n");
        // First thing, and before the worker thread exists: hModule IS this
        // image's base, and this is the last moment its headers are guaranteed
        // readable. pe_resource reads RCDATA out of .rsrc by walking from an
        // image base, and on 2026-09-30 every way of *asking* for that base
        // stopped answering three and a half minutes into a session -- the
        // minimap's 22 map payloads were unreadable while i18n's 19 locales had
        // loaded fine minutes earlier, from the same image, through the same
        // reader. Capturing the base here means the reader never asks again.
        // See pe_resource::remember_image_base().
#ifndef TA_SPT
        // The SPT build is LoadLibrary'd by BepInEx, so the module stays
        // LDR-registered and the reader can ask for the base at any time; the
        // capture below exists only because the live build is manual-mapped.
        pe_resource::remember_image_base(hModule);
#endif
        module_paths::init(hModule);
        DisableThreadLibraryCalls(hModule);
        // Wire the decrypt-ready signal: be_stage observes the whole-image decrypt
        // and publishes it through il2cpp_offsets' single flag/event, which the
        // boot-path waiters subscribe to instead of blind-sleeping. Registered
        // before either worker thread starts so it is in place before be_stage can
        // observe the decrypt.
        be_stage::set_decrypt_ready_callback([]() {
            il2cpp_offsets::mark_executable_sections_decrypted();
            // NOTE (2026-12-15): installing the MetadataCalloc/CreateClass
            // listeners HERE was tried and reverted -- the callback fires on
            // the be_stage thread at head-section decrypt, while the deep
            // .text those hooks sit in is still ciphertext (staged decrypt)
            // and the init thread is concurrently in crash_probe::install():
            // the launch hung with neither thread progressing (pid 21964:
            // listeners logged installed at +1.6 s, crash probe never armed).
            // Instead, init() starts start_early_metadata_listener_thread()
            // AFTER crash_probe::install(), which waits for both the decrypt
            // signal and per-site plaintext before installing. The addr()
            // null-base guard from that attempt stays.
        });
        // Boot-abort signal: be_stage publishes it on an identity mismatch
        // after saving the decrypted dump (see module/be_stage.h). init()
        // checks the flag at its choke point below and stops the addon load
        // there instead of resolving offsets against a stale profile.
        be_stage::set_abort_callback([]() {
            il2cpp_offsets::signal_boot_abort();
        });
        // Stage 1 first: the be_stage thread waits for GameAssembly to load and
        // decrypt, then neutralizes BattlEye and (under TA_DUMP=1) dumps the
        // decrypted image + metadata. Stage 2 (init) runs alongside it.
        CreateThread(nullptr, 0, be_stage_thread, hModule, 0, nullptr);
        CreateThread(nullptr, 0, init, hModule, 0, nullptr);
        break;
    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
        break;
    case DLL_PROCESS_DETACH: {
        // Kept, but it is NOT the session end marker and must not be read as one.
        //
        // The image is manual-mapped (AGENTS.md), so the OS has no loader record of it and
        // this case does not run on process exit -- only on a FreeLibrary, which this
        // deployment never performs. Measured 2026-10-05: eight launches, zero of these lines.
        // It stays because it costs nothing and would be correct the moment the deployment
        // changed to a real LoadLibrary; what must not happen is a reader treating its
        // absence as evidence of anything.
        //
        // uptime is here because if it ever DOES fire, how long the session lasted is the
        // first thing wanted, and the alternative is diffing first and last timestamps.
        const long long start = g_session_start_ms.load(std::memory_order_acquire);
        const unsigned long pid = g_session_pid.load(std::memory_order_acquire);
        const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        // try_lock, never the blocking logger path -- see logger.h. A deadlock inside DllMain
        // is an unrecoverable hang during process teardown.
        logger::info_at_exit(std::string("==== SESSION UNLOAD pid=") + std::to_string(pid)
            + " uptime=" + (start > 0 ? std::to_string(now - start) + "ms" : std::string("unknown"))
            + " via=" + (lpReserved ? "FreeLibrary" : "process-exit")
            + " ====");
        break;
    }
    default:;
    }

    return TRUE;
}
