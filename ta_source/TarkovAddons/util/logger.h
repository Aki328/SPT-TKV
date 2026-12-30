#pragma once
#include <format>
#include <string>
#include <utility>

// Log levels:
//   DEBUG - diagnostic spam (per-resume state dumps, shape logs, per-call traces).
//           Suppressed unless enabled via set_debug_enabled() - the Debug Log module
//           toggle flips it at runtime.
//   INFO  - normal-operation milestones (raid started, transit patched, raid ended).
//   WARN  - anomalies worth grepping for (diagnostic stage reports, swallowed faults).
//   ERROR - failures.
// Every line is mirrored to <dll dir>\tarkovaddons_log.txt and flushed per line so the
// tail survives a game crash. The console copy is written straight to the mod's CONOUT$
// handle (see set_console_handle) -- the file is the durable record, the console is the
// live view. The game's stdout is never redirected, so its WebSocket trace never enters
// this window. See write_line() in logger.cpp.
namespace logger {
    // Forward declaration so the guarded variadic template below can call it.
    bool debug_enabled();

    void debug(std::string msg);

    // const char* overload: callable from leaf headers that forward-declare it
    // (see module/action_ring.h) without including this header's <format>/<string>
    // payload into every TU. The debug_enabled() check happens before the
    // std::string is built, so the caller's literal/stack buffer costs nothing
    // when DEBUG is off.
    void debug(const char* msg);

    // Guarded variadic form: its format string and arguments are not evaluated
    // unless DEBUG is enabled. Use this for any site that builds an expensive
    // argument (std::format, std::to_string, concatenation) so the cost
    // disappears when the Debug Log toggle is off.
    //
    // TWO TRAPS, both measured on this tree rather than reasoned about:
    //
    //   * `debug(std::format("x={}", x))` does NOT use this overload. The
    //     formatting happens at the call site, before either overload is
    //     entered, and a non-template beats a template when both need a
    //     user-defined conversion -- so it binds to debug(std::string) and the
    //     guard is defeated. Same for `debug("x=" + std::to_string(x))`.
    //     skeleton_visibility.h records the bill for this shape: 140,875 eager
    //     std::format calls and 64.87 s, with the guard reading as if it
    //     worked. Pass the format string and the arguments themselves.
    //   * A bare literal (`debug("ready")`) also binds to debug(std::string),
    //     because a non-template beats a template on an equal conversion. That
    //     costs one small string per call and is fine; the check in
    //     audit_debug_format.py classifies those as `literal` and leaves them
    //     alone. Only a literal that carries arguments reaches this overload.
    //
    // `tools/audit_debug_format.py` is the checker for the first trap (exit 0
    // clean / 1 findings / 2 checked nothing). It exists because this shape
    // reads as correct and the compiler cannot complain about it.
    template <typename... Args>
    void debug(std::format_string<Args...> fmt, Args &&...args)
    {
        if (!debug_enabled())
            return;
        debug(std::format(fmt, std::forward<Args>(args)...));
    }
    void info(std::string msg);
    // One INFO line that NEVER blocks on the log mutex. For DLL_PROCESS_DETACH only.
    //
    // WHY IT NEEDS TO EXIST, which is the whole reason it is not just `info`.
    //
    // write_line() takes g_log_mutex BLOCKING, and DLL_PROCESS_DETACH runs under the loader
    // lock, where every other thread has already been terminated -- including, on a normal
    // quit, the render thread, which spends its life inside Present and is a plausible
    // holder of that mutex. A blocking lock there is a deadlock, and a deadlock inside
    // DllMain is an unrecoverable hang during teardown: the game would refuse to close. So
    // this try_locks, and if the lock is unavailable it writes unserialised rather than not
    // at all.
    //
    // WHAT IT DOES NOT DO, and this is the part the first version of this comment got
    // wrong: it does NOT produce a session end marker, and its absence means nothing. The
    // image is manual-mapped (AGENTS.md), so the OS keeps no loader record of it and
    // DLL_PROCESS_DETACH does not run on process exit -- only on a FreeLibrary, which this
    // deployment never performs. Measured 2026-10-05: eight launches, zero such lines.
    // Read the SESSION BEGIN comment in dllmain.cpp before expecting one.
    void info_at_exit(std::string msg);
    void warn(std::string msg);
    // const char* overload: the std::string construction happens in the
    // callee, which is what makes this callable from __try/__except guard
    // functions -- C2712 forbids __try in any function that needs object
    // destruction anywhere in it, a caller-side std::string temporary
    // included (the rule crash_probe.h line 979 records).
    void warn(const char* msg);
    void error(std::string msg);

    // Reserved for the crash reporter (util/crash_probe.h) and nothing else.
    //
    // It exists so a fatal fault is identifiable by the LEVEL rather than by
    // words at the front of the message. The probe used to log at error with
    // "CRASH probe: " prefixed on every line, which rendered as
    // "[... ERROR] CRASH probe: ..." -- the severity stated twice, once in the
    // tag and once in the text, and neither one greppable on its own. A
    // dedicated level gives "CRASH]" as the tag, so
    // `Select-String '\] CRASH\]'` finds every one of them, and a reviewer
    // reading the log can tell a real fault from an error message at a glance.
    //
    // Deliberately NOT gated by the DEBUG toggle, like error(): a crash report
    // that a setting can hide is not a crash report. Console colours are
    // red-on-white so it is the one line that cannot be missed in a wall of
    // INFO, and the file copy is plain text like every other level -- the
    // escape codes go to the console only.
    void crash(std::string msg);

    // Runtime switch for DEBUG lines (Debug Log module toggle). Thread-safe, cheap.
    void set_debug_enabled(bool enabled);
    bool debug_enabled();

    // The mod-only console: dllmain allocates a console and opens CONOUT$ by name, then
    // hands that handle here. write_line() writes every log line straight to it via
    // WriteFile, and SetConsoleTextAttribute targets it for colours. The game's stdout is
    // never redirected, so its WebSocket trace keeps flowing to its own sink (launcher
    // redirect / player.log) and never enters the mod's console window. Call once from
    // console setup; when never set (console disabled) the console copy is skipped and the
    // file mirror is the only output.
    void set_console_handle(void* handle);

    // A bare newline on the console window only (no timestamp, no file mirror). dllmain
    // uses it for the blank lines that space out the boot messages.
    void console_blank_line();
}; // namespace logger
