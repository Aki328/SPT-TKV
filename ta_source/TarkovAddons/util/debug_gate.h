#pragma once

// debug_gate.h -- TA_* value loader (config file + env fallback).
//
// Every TA_* switch used to be read ONLY from the process environment. The
// launcher does not inherit its environment into the game process, so a value
// set in the launcher's environment never reaches the DLL. This header adds a
// file-backed source so any TA_* value can be set reliably without env
// inheritance.
//
// CONFIG FILE
//
//   <dll dir>\tarkovaddons_debug.cfg
//
// Plain NAME=VALUE lines, `#` comments. Example:
//
//   # opt-in diagnostics (default OFF; "1"/"true" enables)
//   TA_DUMP_HTTP_WIRE=1
//   TA_DUMP_JSON_TRAFFIC=1
//   TA_ENABLE_KLASS_CLOBBER=1      (legacy TA_CATCH_KLASS_CLOBBER=1 also enables)
//   TA_ENABLE_META_OBSERVE=1       (legacy TA_DISABLE_META_OBSERVE=0 also enables)
//   TA_DEBUG_VISION=true
//   TA_DEBUG_EXFIL=1
//   TA_DUMP_STRING_COPY=1
//   TA_DUMP_ACTIONS=1
//   TA_GC_PAUSE=1
//   TA_GC_STRESS=1
//   TA_CATCH_TYPES_SLOT=1
//   TA_DUMP=1
//
//   # opt-out safety guards (default ON; "=0" disables -- no cfg needed)
//   TA_CATCH_FREED_TYPE=0
//   TA_CATCH_TYPE_CLOBBER=0
//   TA_CATCH_TYPES_INFLATION=0
//   TA_DISABLE_MAIN_THREAD_WALKS=1
//
//   # opt-out feature toggles
//   TA_DISABLE_OPTICS=1
//   TA_DISABLE_ALWAYS_ON=1
//   TA_DISABLE_MODULES=Esp,Chams
//   TA_OPTIC_ROOT_CORRECTOR_OFF=1
//
//   # state marker (any non-empty value = set)
//   TA_SPT_LOADED=1
//
// READ ORDER
//
//   1. the config file (parsed once, cached thread-safe)
//   2. the process environment variable NAME
//
// `config_get` returns the RAW value string, so a gate whose meaning is not
// truthy-only (opt-out "=0" disables, list values, state markers) keeps its
// exact semantics by interpreting the string itself. `config_get_bool` /
// `debug_gate` apply the truthy test ("1"/"true", case-insensitive). The config
// file is optional: a missing or unreadable file leaves the value unset, so
// this stays observe-only and fault-safe. The environment variable remains as
// a fallback.
//
// debug_gate is a free inline function so call sites read exactly as the job
// names them: debug_gate("TA_DUMP_HTTP_WIRE").

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <windows.h>
#include "../../shared/module_paths.h"

namespace debug_gate_detail {

    inline std::string trim(std::string s) {
        const auto is_ws = [](char c) {
            return c == ' ' || c == '\t' || c == '\r' || c == '\n';
        };
        std::size_t b = 0;
        while (b < s.size() && is_ws(s[b])) ++b;
        std::size_t e = s.size();
        while (e > b && is_ws(s[e - 1])) --e;
        return s.substr(b, e - b);
    }

    // True for the two enabling spellings: "1" or "true" (case-insensitive).
    inline bool truthy(const std::string& v) {
        if (v == "1") return true;
        if (v.size() == 4) {
            const char c0 = v[0], c1 = v[1], c2 = v[2], c3 = v[3];
            if ((c0 == 't' || c0 == 'T') && (c1 == 'r' || c1 == 'R') &&
                (c2 == 'u' || c2 == 'U') && (c3 == 'e' || c3 == 'E'))
                return true;
        }
        return false;
    }

    // Pure decision for a diagnostic that is OFF on a fresh install (no cfg)
    // while honouring an existing cfg's explicit legacy setting:
    //   - enable_truthy: the new opt-in flag ("1"/"true") is set -> ON.
    //   - both unset    -> OFF (so most users need no debug.cfg setup).
    //   - legacy set    -> truthy enables when legacy_enables_on_truthy, else an
    //                      explicit "0" enables (e.g. TA_DISABLE_META_OBSERVE=0).
    inline bool diagnostic_enabled(bool enable_truthy, const std::string& legacy_raw,
                                   bool legacy_enables_on_truthy) {
        if (enable_truthy) return true;
        if (legacy_raw.empty()) return false;
        return legacy_enables_on_truthy ? truthy(legacy_raw) : (legacy_raw[0] != '1');
    }

    // Parse <dll dir>\tarkovaddons_debug.cfg once. A missing/unreadable file or
    // an unresolved DLL directory yields an empty map (gates unset).
    inline std::unordered_map<std::string, std::string> load_config() {
        std::unordered_map<std::string, std::string> map;

        const std::string dir = module_paths::dll_directory_utf8();
        if (dir.empty())
            return map;
        const std::filesystem::path cfg_path =
            module_paths::path_from_utf8(dir + "\\tarkovaddons_debug.cfg");
        if (cfg_path.empty())
            return map;

        std::ifstream ifs(cfg_path);
        if (!ifs.is_open())
            return map;

        std::string line;
        while (std::getline(ifs, line)) {
            line = trim(line);
            if (line.empty() || line[0] == '#')
                continue;
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string key = trim(line.substr(0, eq));
            const std::string val = trim(line.substr(eq + 1));
            if (key.empty())
                continue;
            map[key] = val;
        }
        return map;
    }

    // Thread-safe one-time load (magic static).
    inline const std::unordered_map<std::string, std::string>& config() {
        static const std::unordered_map<std::string, std::string> cfg = load_config();
        return cfg;
    }

} // namespace debug_gate_detail

// Raw value for `name`: the config file (parsed once), then the process
// environment variable, then `default_value` (or empty). Never throws; an
// environment value longer than the (large) read buffer falls through to the
// default, matching the pre-existing oversized-value behaviour.
inline std::string config_get(const char* name, const char* default_value = nullptr) {
    if (name) {
        const auto& cfg = debug_gate_detail::config();
        const auto it = cfg.find(name);
        if (it != cfg.end())
            return it->second;

        char buf[4096]{};
        const DWORD n = GetEnvironmentVariableA(name, buf, static_cast<DWORD>(sizeof(buf)));
        if (n > 0 && n < static_cast<DWORD>(sizeof(buf)))
            return std::string(buf);
    }
    return default_value ? std::string(default_value) : std::string();
}

// Truthy value for `name` ("1"/"true", case-insensitive): the config file
// first, then the process environment, else `default_value`. The config file
// ADDS a truthy value but does not block the env fallback (an explicit "0" in
// the config file still consults the environment), preserving the original
// debug_gate "on when either source is truthy" semantics.
inline bool config_get_bool(const char* name, bool default_value = false) {
    if (!name)
        return default_value;

    const auto& cfg = debug_gate_detail::config();
    const auto it = cfg.find(name);
    if (it != cfg.end() && debug_gate_detail::truthy(it->second))
        return true;

    char buf[16]{};
    const DWORD n = GetEnvironmentVariableA(name, buf, static_cast<DWORD>(sizeof(buf)));
    if (n > 0 && n < static_cast<DWORD>(sizeof(buf)) && debug_gate_detail::truthy(buf))
        return true;

    return default_value;
}

inline bool debug_gate(const char* name) {
    return config_get_bool(name, false);
}
