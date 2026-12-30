#include "compat_profile.h"

#include <atomic>
#include <algorithm>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <utility>
#include <vector>

#include "../../external/nlohmann/json.hpp"
#include "../../shared/module_paths.h"
#include "../../shared/king_payload.h"
#include "logger.h"

namespace compat_profile {
    namespace {
        using json = nlohmann::json;

        struct ManifestSymbol {
            UINT64 rva = 0;
            std::string pattern; // first declared pattern, "" when none
        };

        std::atomic<bool> g_loaded{false};
        std::string g_profile_id;
        std::string g_game_version;
        std::map<std::string, ModuleIdentity> g_modules;
        std::vector<std::pair<std::string, ManifestSymbol>> g_symbols;

        int status_priority(const std::string& status) {
            if (status == "verified") return 3;
            if (status == "validated") return 2;
            if (status == "staged") return 1;
            return 0;
        }

        UINT64 parse_number(const json& value) {
            if (value.is_number_unsigned()) return static_cast<UINT64>(value.get<uint64_t>());
            if (!value.is_string()) return 0;
            const std::string text = value.get<std::string>();
            if (text.empty()) return 0;
            try {
                size_t consumed = 0;
                const auto parsed = std::stoull(text, &consumed, 0);
                if (consumed != text.size()) return 0;
                return static_cast<UINT64>(parsed);
            } catch (...) {
                return 0;
            }
        }

        std::vector<std::filesystem::path> find_manifests(const std::filesystem::path& root) {
            std::vector<std::filesystem::path> result;
            if (king_payload::enabled()) {
                static constexpr char prefix[] = "ta/compatibility/profiles/";
                static constexpr char suffix[] = "/manifest.json";
                const uint32_t count = king_payload::view().count();
                const auto* entries = king_payload::view().entries();
                for (uint32_t i = 0; i < count; ++i) {
                    char name[king_payload::kMaxPath + 1]{};
                    std::memcpy(name, entries[i].name, king_payload::kMaxPath);
                    const std::string relative(name);
                    const size_t prefix_length = sizeof(prefix) - 1;
                    const size_t suffix_length = sizeof(suffix) - 1;
                    if (relative.size() <= prefix_length + suffix_length
                        || relative.compare(0, prefix_length, prefix) != 0
                        || relative.compare(relative.size() - suffix_length, suffix_length, suffix) != 0)
                        continue;
                    const std::string id = relative.substr(prefix_length,
                        relative.size() - prefix_length - suffix_length);
                    if (id.find('/') != std::string::npos) continue;
                    result.push_back(root / module_paths::path_from_utf8(id) / L"manifest.json");
                }
                std::sort(result.begin(), result.end());
                return result;
            }
            std::error_code error;
            if (!std::filesystem::exists(root, error)) return result;

            std::filesystem::recursive_directory_iterator iterator(
                root,
                std::filesystem::directory_options::skip_permission_denied,
                error);
            const std::filesystem::recursive_directory_iterator end;
            while (!error && iterator != end) {
                const auto& path = iterator->path();
                std::error_code type_error;
                if (std::filesystem::is_regular_file(path, type_error)
                    && path.filename() == L"manifest.json") {
                    result.push_back(path);
                }
                iterator.increment(error);
            }
            return result;
        }

        // Extract what offsets-only patching needs: symbol RVAs plus one
        // validation pattern each, and the profile's own identity — the game
        // build it targets and the SizeOfImage/PE timestamp it declares for
        // each module it patches. The identity is what the live gate compares
        // before a byte is written; the text sha256 is not read, because it
        // covers on-disk bytes the mapped image does not have.
        bool parse_manifest(
            const std::filesystem::path& path,
            std::string& id_out,
            int& priority_out,
            std::vector<std::pair<std::string, ManifestSymbol>>& symbols_out,
            std::string& game_version_out,
            std::map<std::string, ModuleIdentity>& modules_out) {
            std::string manifest_text;
            if (king_payload::enabled()) {
                const std::string id = module_paths::wide_to_utf8(path.parent_path().filename().wstring());
                manifest_text = king_payload::view().read_text(
                    "ta/compatibility/profiles/" + id + "/manifest.json");
                if (manifest_text.empty()) return false;
            } else {
                std::ifstream stream(path, std::ios::binary);
                if (!stream) return false;
                std::ostringstream contents;
                contents << stream.rdbuf();
                manifest_text = contents.str();
            }

            try {
                const json root = json::parse(manifest_text);
                if (!root.is_object() || root.value("schema_version", 0) != 1) return false;
                if (!root.contains("profile") || !root["profile"].is_object()) return false;
                const auto& profile = root["profile"];
                if (profile.value("architecture", std::string("x64")) != "x64") return false;
                const std::string status = profile.value("status", std::string());
                const int priority = status_priority(status);
                if (priority == 0) return false;
                if (!root.contains("symbols") || !root["symbols"].is_array()) return false;

                std::vector<std::pair<std::string, ManifestSymbol>> symbols;
                for (const auto& item : root["symbols"]) {
                    if (!item.is_object() || !item.contains("name") || !item["name"].is_string())
                        continue;
                    ManifestSymbol symbol;
                    if (item.contains("rva") && !item["rva"].is_null())
                        symbol.rva = parse_number(item["rva"]);
                    if (item.contains("patterns") && item["patterns"].is_array()
                        && !item["patterns"].empty() && item["patterns"].front().is_string())
                        symbol.pattern = item["patterns"].front().get<std::string>();
                    symbols.emplace_back(item["name"].get<std::string>(), std::move(symbol));
                }

                std::map<std::string, ModuleIdentity> modules;
                if (root.contains("modules") && root["modules"].is_object()) {
                    for (const auto& [module_name, entry] : root["modules"].items()) {
                        if (!entry.is_object()) continue;
                        ModuleIdentity identity;
                        identity.size = static_cast<unsigned long>(
                            entry.contains("size") ? parse_number(entry["size"]) : 0);
                        identity.pe_timestamp = static_cast<unsigned long>(
                            entry.contains("pe_timestamp") ? parse_number(entry["pe_timestamp"]) : 0);
                        if (identity.size == 0 || identity.pe_timestamp == 0) continue;
                        modules.emplace(module_name, identity);
                    }
                }

                std::string game_version = profile.value("game_version", std::string());
                if (game_version.empty()) game_version = "unknown";

                id_out = profile.value("id", path.parent_path().filename().string());
                priority_out = priority;
                symbols_out = std::move(symbols);
                game_version_out = std::move(game_version);
                modules_out = std::move(modules);
                return true;
            } catch (const std::exception&) {
                return false;
            }
        }
    } // namespace

    void init(HMODULE module) {
        module_paths::init(module);
    }

    std::string log_path() {
        const auto dir = module_paths::dll_directory_wide();
        if (dir.empty()) return "tarkovaddons_launcher_log.txt";
        return (dir / L"tarkovaddons_launcher_log.txt").string();
    }

    bool load_manifest(std::string& detail) {
        detail.clear();

        const auto dll_directory = module_paths::dll_directory_wide();
        if (dll_directory.empty()) {
            detail = "could not determine the launcher DLL directory";
            return false;
        }

        const auto manifests =
            find_manifests(module_paths::data_directory_wide() / L"compatibility" / L"profiles");
        if (manifests.empty()) {
            detail = "no compatibility manifest found under <deploy>/ta/compatibility/profiles";
            return false;
        }

        std::string best_id;
        int best_priority = 0;
        std::vector<std::pair<std::string, ManifestSymbol>> best_symbols;
        std::string best_version;
        std::map<std::string, ModuleIdentity> best_modules;
        for (const auto& path : manifests) {
            std::string id;
            int priority = 0;
            std::vector<std::pair<std::string, ManifestSymbol>> symbols;
            std::string version;
            std::map<std::string, ModuleIdentity> modules;
            if (parse_manifest(path, id, priority, symbols, version, modules)
                && priority > best_priority) {
                best_priority = priority;
                best_id = std::move(id);
                best_symbols = std::move(symbols);
                best_version = std::move(version);
                best_modules = std::move(modules);
            }
        }

        if (best_symbols.empty()) {
            detail = "compatibility manifests were found, but none parsed with usable symbols";
            return false;
        }

        g_profile_id = std::move(best_id);
        g_game_version = std::move(best_version);
        g_modules = std::move(best_modules);
        g_symbols = std::move(best_symbols);
        g_loaded.store(true);

        // A patchable symbol is one that carries both halves of a safe write:
        // an RVA and the pattern that has to match the live target there.
        size_t patchable = 0;
        for (const auto& [symbol_name, symbol] : g_symbols)
        {
            if (symbol.rva != 0 && !symbol.pattern.empty())
                ++patchable;
        }
        detail = g_profile_id + " (" + g_game_version + ", " + std::to_string(g_symbols.size())
            + " symbols, " + std::to_string(patchable) + " patchable)";
        return true;
    }

    bool available() {
        return g_loaded.load();
    }

    std::string profile_id() {
        return g_loaded.load() ? g_profile_id : std::string{};
    }

    std::string game_version() {
        return g_loaded.load() ? g_game_version : std::string{};
    }

    bool expected_identity(const char* module, ModuleIdentity& identity_out) {
        identity_out = {};
        if (!g_loaded.load() || module == nullptr) return false;
        const auto found = g_modules.find(module);
        if (found == g_modules.end()) return false;
        identity_out = found->second;
        return true;
    }

    // Both halves of the identity come from the mapped image's own headers, so
    // they are readable as soon as the module is mapped and never change after.
    // SizeOfImage is deliberately read here rather than from
    // GetModuleInformation: one header read yields both halves, and the same
    // read that fails is the one that says why.
    bool read_live_identity(
        const HANDLE process,
        const uintptr_t base,
        ModuleIdentity& identity_out,
        std::string& detail) {
        identity_out = {};
        detail.clear();
        if (process == nullptr || base == 0)
        {
            detail = "there is no module base to measure";
            return false;
        }

        auto* const module_base = reinterpret_cast<LPCVOID>(base); // NOLINT(performance-no-int-to-ptr)
        IMAGE_DOS_HEADER dos = {};
        if (!ReadProcessMemory(process, module_base, &dos, sizeof(dos), nullptr))
        {
            detail = "its DOS header could not be read (ReadProcessMemory error "
                + std::to_string(GetLastError()) + ")";
            return false;
        }
        if (dos.e_magic != IMAGE_DOS_SIGNATURE)
        {
            detail = "its DOS header carries no MZ signature";
            return false;
        }

        IMAGE_NT_HEADERS64 nt = {};
        auto* const nt_address = reinterpret_cast<LPCVOID>( // NOLINT(performance-no-int-to-ptr)
            base + static_cast<uintptr_t>(dos.e_lfanew));
        if (!ReadProcessMemory(process, nt_address, &nt, sizeof(nt), nullptr))
        {
            detail = "its NT headers could not be read (ReadProcessMemory error "
                + std::to_string(GetLastError()) + ")";
            return false;
        }
        if (nt.Signature != IMAGE_NT_SIGNATURE)
        {
            detail = "its NT headers carry no PE signature";
            return false;
        }

        identity_out.size = nt.OptionalHeader.SizeOfImage;
        identity_out.pe_timestamp = nt.FileHeader.TimeDateStamp;
        if (identity_out.size == 0 || identity_out.pe_timestamp == 0)
        {
            detail = "its PE headers report an empty image size or timestamp";
            return false;
        }
        return true;
    }

    GateResult gate_live_module(
        const HANDLE process,
        const uintptr_t base,
        const char* module,
        const char* consequence,
        std::string& detail) {
        detail.clear();
        const std::string name = module != nullptr ? module : "(unnamed module)";
        const std::string consequence_text =
            consequence != nullptr ? consequence : "every patch into it";

        ModuleIdentity expected;
        if (!expected_identity(module, expected))
        {
            const std::string loaded = profile_id();
            detail = loaded.empty()
                ? "no compatibility profile is loaded, so the running " + name
                    + " cannot be verified - proceeding on the per-symbol byte checks"
                : "compatibility profile " + loaded + " declares no identity for " + name
                    + " - the running build is unverified; proceeding on the per-symbol "
                      "byte checks";
            return GateResult::Unreadable;
        }

        ModuleIdentity live;
        std::string why;
        if (!read_live_identity(process, base, live, why))
        {
            detail = "could not verify the running " + name + " against compatibility profile "
                + profile_id() + ": " + why + " - proceeding on the per-symbol byte checks";
            return GateResult::Unreadable;
        }

        const IdentityVerdict verdict =
            compare_identity(profile_id(), game_version(), name.c_str(), expected, live, consequence_text.c_str());
        if (!verdict.mismatch) return GateResult::Match;

        detail = verdict.detail;
        return GateResult::Mismatch;
    }

    bool symbol(const char* name, UINT64& rva_out, std::string& pattern_out) {
        rva_out = 0;
        pattern_out.clear();
        if (!g_loaded.load() || name == nullptr) return false;
        for (const auto& [symbol_name, symbol] : g_symbols) {
            if (symbol_name == name) {
                rva_out = symbol.rva;
                pattern_out = symbol.pattern;
                return true;
            }
        }
        return false;
    }
} // namespace compat_profile
