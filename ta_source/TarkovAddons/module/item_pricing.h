#pragma once

#include <Windows.h>
#include <winhttp.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "price_table.h"
#include "price_json.h"
#include "eft_api.h"
#include "../util/Config.h"
#include "../util/logger.h"
#include "../../shared/module_paths.h"

#pragma comment(lib, "winhttp.lib")

namespace item_pricing {
    using json = nlohmann::json;

    inline std::mutex& prices_mutex() {
        static std::mutex m;
        return m;
    }

    inline std::atomic<bool>& prices_loaded() {
        static std::atomic<bool> loaded{false};
        return loaded;
    }

    inline std::atomic<bool>& prices_loading() {
        static std::atomic<bool> loading{false};
        return loading;
    }

    inline std::atomic<bool>& prices_updating() {
        static std::atomic<bool> updating{false};
        return updating;
    }

    inline std::atomic<uint64_t>& prices_version() {
        static std::atomic<uint64_t> version{0};
        return version;
    }

    inline std::mutex& status_mutex() {
        static std::mutex m;
        return m;
    }

    inline std::string& status_message() {
        static std::string message;
        return message;
    }

    inline std::mutex& path_mutex() {
        static std::mutex m;
        return m;
    }

    inline std::string& active_file_path() {
        static std::string path;
        return path;
    }

    // The published table. Three numbers per item, because the publisher
    // publishes three: the cheapest flea listing, the 24 hour flea average,
    // and what a trader pays. Which one the loot ESP shows is the user's
    // choice (price_table::source), not a decision made once at parse time
    // and forgotten -- the old code collapsed them here and the labels
    // showed a flea asking price for items the player was about to sell to a
    // trader.
    inline price_table::table& market_prices() {
        static price_table::table prices;
        return prices;
    }

    inline std::string trim_config_value(std::string value) {
        if (value.empty()) return value;
        value.erase(0, value.find_first_not_of(" \t\r\n\""));
        value.erase(value.find_last_not_of(" \t\r\n\"") + 1);
        return value;
    }

    inline std::string get_module_directory(const char* module_name) {
        const std::string from_init = module_paths::dll_directory_utf8();
        if (!from_init.empty())
            return from_init;

        HMODULE module = GetModuleHandleA(module_name);
        if (!module) return {};

        wchar_t path[MAX_PATH]{};
        if (GetModuleFileNameW(module, path, MAX_PATH) == 0) return {};

        const std::filesystem::path module_path(path);
        if (!module_path.has_parent_path() || module_paths::is_system_directory(module_path.parent_path()))
            return {};

        return module_paths::wide_to_utf8(module_path.parent_path().wstring());
    }

    inline std::string get_process_directory() {
        wchar_t path[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, path, MAX_PATH) == 0) return {};

        std::wstring wpath(path);
        const size_t slash = wpath.find_last_of(L"\\/");
        if (slash == std::wstring::npos) return {};

        return module_paths::wide_to_utf8(wpath.substr(0, slash));
    }

    inline std::string join_path(const std::string& dir, const std::string& file) {
        if (dir.empty()) return file;
        if (dir.back() == '\\' || dir.back() == '/')
            return dir + file;
        return dir + "\\" + file;
    }

    inline std::string to_absolute_path(const std::string& path) {
        if (path.empty()) return path;

        char full_path[MAX_PATH]{};
        const DWORD length = GetFullPathNameA(path.c_str(), MAX_PATH, full_path, nullptr);
        if (length == 0 || length >= MAX_PATH)
            return path;

        return full_path;
    }

    inline bool file_exists(const std::string& path) {
        if (path.empty()) return false;

        const DWORD attributes = GetFileAttributesA(path.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES
            && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    }

    // LEGACY location. Only read from now, never written to: the cache lives in
    // the deployment's ta/ folder (see module_paths::data_directory_wide), and
    // `deploy.py install` offers to copy anything found here into it.
    inline std::string get_legacy_appdata_directory() {
        char* appdata = nullptr;
        size_t length = 0;
        if (_dupenv_s(&appdata, &length, "APPDATA") != 0 || !appdata)
            return {};

        const std::string directory = std::string(appdata) + "\\TarkovAddons";
        free(appdata);
        return directory;
    }

    inline std::string get_default_save_path() {
        const std::string directory = module_paths::ensure_data_directory_utf8();
        if (directory.empty())
            return to_absolute_path("tarkov_prices.json");

        return to_absolute_path(join_path(directory, "tarkov_prices.json"));
    }

    inline void set_active_file_path(const std::string& path) {
        std::lock_guard<std::mutex> lock(path_mutex());
        active_file_path() = to_absolute_path(path);
    }

    inline std::string get_active_file_path() {
        std::lock_guard<std::mutex> lock(path_mutex());
        return active_file_path();
    }

    inline std::string get_save_path() {
        const std::string active = get_active_file_path();
        if (!active.empty())
            return active;

        return get_default_save_path();
    }

    inline std::string resolve_configured_path(const std::string& configured) {
        if (configured.empty()) return configured;
        if (configured.find(':') != std::string::npos || configured[0] == '\\')
            return configured;

        const std::string dll_dir = get_module_directory("TarkovAddons.dll");
        if (!dll_dir.empty())
            return join_path(dll_dir, configured);

        return configured;
    }

    inline void set_status_message(const std::string& message) {
        std::lock_guard<std::mutex> lock(status_mutex());
        status_message() = message;
    }

    inline std::string get_status_message() {
        std::lock_guard<std::mutex> lock(status_mutex());
        return status_message();
    }

    inline std::string get_active_file_mtime_string() {
        const std::string path = get_active_file_path();
        if (path.empty())
            return {};

        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data))
            return {};

        FILETIME local_ft{};
        if (!FileTimeToLocalFileTime(&data.ftLastWriteTime, &local_ft))
            return {};

        SYSTEMTIME st{};
        if (!FileTimeToSystemTime(&local_ft, &st))
            return {};

        char buf[64];
        snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        return buf;
    }

    // The price table, as the file the mod writes it: data.items as an
    // array, one entry per item, with the three numbers.
    //
    // The four shapes this reads are described in price_json.h. The short
    // version: the publisher's raw 17 MB file (an object keyed by id), the
    // batch script's file (an array), and this mod's own file (an array
    // with only the numbers) are all the same table.
    inline bool parse_price_root(const json& root) {
        price_table::table parsed;
        if (!price_json::extract(root, parsed)) return false;

        std::lock_guard<std::mutex> lock(prices_mutex());
        market_prices() = std::move(parsed);
        prices_version().fetch_add(1);
        return true;
    }

    inline bool parse_price_file(std::ifstream& file) {
        try
        {
            json root;
            file >> root;
            return parse_price_root(root);
        } catch (...)
        {
            return false;
        }
    }

    inline bool parse_price_string(const std::string& body) {
        try
        {
            return parse_price_root(json::parse(body));
        } catch (...)
        {
            return false;
        }
    }

    inline bool ensure_parent_directory(const std::string& file_path) {
        const size_t slash = file_path.find_last_of("\\/");
        if (slash == std::string::npos)
            return true;

        const std::string directory = file_path.substr(0, slash);
        if (directory.empty())
            return true;

        CreateDirectoryW(
            std::wstring(directory.begin(), directory.end()).c_str(),
            nullptr);
        return true;
    }

    inline bool write_text_file(const std::string& path, const std::string& body) {
        if (king_payload::enabled()) return false;
        ensure_parent_directory(path);

        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        out.write(body.data(), static_cast<std::streamsize>(body.size()));
        return out.good();
    }

    // ---- the download -----------------------------------------------------
    //
    // WHERE THIS FETCHES FROM, AND WHY NOT THE GRAPHQL API
    // ------------------------------------------------------
    // It used to POST to https://api.tarkov.dev/graphql. That endpoint has
    // been dead for a long time: measured 2026-10-20, EVERY query -- down to
    // the trivial "{ items { id } }" -- comes back 422 with the body
    // {"errors":["GraphQL server unavailable. Try again later."]}, and a
    // browser-shaped POST gets a Cloudflare challenge page instead. The
    // button could not refresh anything, and it did not say so: it fell
    // through to "tarkov.dev offline -- using loaded prices".
    //
    // The static JSON mirror serves the same data and answers:
    //
    //   GET https://json.tarkov.dev/pve/items      17,235,410 bytes
    //
    // MEASURED 2026-10-20, same machine:
    //
    //   cold cache (the publisher regenerating the file): the transfer
    //   STALLS at about 24.5 KB and stays there -- three attempts, curl's own
    //   estimate 31 hours. A RANGED request for the same file is served from
    //   Cloudflare's cache and returns 206 at megabytes per second, and once
    //   the publisher's file is cached the plain GET comes back in 1.5 s at
    //   11 MB/s.
    //
    // So the fetch can be slow, and it is 17 MB either way. The file is read
    // with the SAX reader, which costs 92 ms and 88 KB where the DOM would
    // cost 275 ms and 93 MB (both measured on the real file) -- see
    // price_json.h for why that matters inside a game process.
    inline bool download_price_file(std::string& out_body) {
        HINTERNET session = WinHttpOpen(
            L"TarkovAddons/1.0",
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
        if (!session) return false;

        HINTERNET connection = WinHttpConnect(
            session,
            L"json.tarkov.dev",
            INTERNET_DEFAULT_HTTPS_PORT,
            0);
        if (!connection)
        {
            WinHttpCloseHandle(session);
            return false;
        }

        HINTERNET request = WinHttpOpenRequest(
            connection,
            L"GET",
            L"/pve/items",
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            WINHTTP_FLAG_SECURE);
        if (!request)
        {
            WinHttpCloseHandle(connection);
            WinHttpCloseHandle(session);
            return false;
        }

        // "Accept-Encoding: identity" because the file is JSON and the
        // publisher gzips it when it is allowed to: the compressed transfer
        // is 17 MB of text that has to be inflated before it can be parsed
        // anyway, and asking for it un-compressed moves the work from the
        // network to the CPU where the numbers can be checked.
        const std::wstring headers = L"Accept-Encoding: identity\r\n";
        const bool sent = WinHttpSendRequest(
                              request,
                              headers.c_str(),
                              static_cast<DWORD>(headers.size()),
                              nullptr,
                              0,
                              0,
                              0)
            != FALSE;
        if (!sent || WinHttpReceiveResponse(request, nullptr) == FALSE)
        {
            WinHttpCloseHandle(request);
            WinHttpCloseHandle(connection);
            WinHttpCloseHandle(session);
            return false;
        }

        out_body.clear();
        for (;;)
        {
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(request, &available) || available == 0)
                break;

            std::vector<char> chunk(available);
            DWORD downloaded = 0;
            if (!WinHttpReadData(request, chunk.data(), available, &downloaded))
                break;

            out_body.append(chunk.data(), downloaded);
        }

        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);

        // A truncated transfer is a failure, not a small file. The publisher's
        // file always starts with this, and a body that does not is either a
        // stalled transfer or an error page -- neither is a price table.
        return out_body.size() > 1024 && out_body.find("\"items\"") != std::string::npos;
    }

    inline bool try_load_from_path(const std::string& path) {
        if (path.empty()) return false;

        const std::string absolute_path = to_absolute_path(path);
        if (!file_exists(absolute_path))
            return false;

        std::ifstream file(absolute_path, std::ios::binary);
        if (!file.is_open()) return false;

        if (!parse_price_file(file)) return false;

        set_active_file_path(absolute_path);
        logger::info("Loaded market prices from: " + absolute_path);
        return true;
    }

    inline std::vector<std::string> build_price_paths() {
        // Three sources, in order, instead of the previous eight. The CWD-relative
        // probes ("tarkov_prices.json", "../BsgLauncher/...", "../launcher/...")
        // depended on where the process happened to be launched and are gone.
        std::vector<std::string> paths;
        const std::string data_dir = module_paths::data_directory_utf8();
        const std::string legacy_dir = get_legacy_appdata_directory();

        Configuration cfg;
        if (cfg.load(module_paths::launcher_config_path().string()))
        {
            const std::string configured = trim_config_value(cfg.get("marketJson"));
            if (!configured.empty())
                paths.push_back(to_absolute_path(resolve_configured_path(configured)));
        }

        if (!data_dir.empty())
            paths.push_back(to_absolute_path(join_path(data_dir, "tarkov_prices.json")));

        if (!legacy_dir.empty())
            paths.push_back(to_absolute_path(join_path(legacy_dir, "tarkov_prices.json")));

        std::vector<std::string> unique_paths;
        for (const std::string& path : paths)
        {
            if (path.empty()) continue;
            if (std::find(unique_paths.begin(), unique_paths.end(), path) == unique_paths.end())
                unique_paths.push_back(path);
        }

        return unique_paths;
    }

    inline bool load_market_prices(const bool force_reload = false) {
        if (!force_reload && prices_loaded().load())
        {
            std::lock_guard<std::mutex> lock(prices_mutex());
            return !market_prices().empty();
        }

        if (force_reload)
        {
            std::lock_guard<std::mutex> lock(prices_mutex());
            market_prices().clear();
            prices_loaded().store(false);
        }

        std::string searched_paths;
        for (const std::string& path : build_price_paths())
        {
            if (!searched_paths.empty())
                searched_paths += "\n";
            searched_paths += path;

            if (try_load_from_path(path))
            {
                prices_loaded().store(true);
                const std::string source = get_active_file_path();
                logger::info("Market price table size: " + std::to_string(market_prices().size()));
                (void)source;
                set_status_message("");
                return true;
            }
        }

        set_active_file_path(get_default_save_path());
        const std::string fallback_save_path = get_save_path();

        logger::warn("Market prices not loaded. Searched paths:\n" + searched_paths);
        logger::warn("New prices will be saved to: " + fallback_save_path);
        prices_loaded().store(true);
        (void)fallback_save_path;
        set_status_message("Market prices not loaded");
        return false;
    }

    inline bool has_loaded_price_table() {
        std::lock_guard<std::mutex> lock(prices_mutex());
        return !market_prices().empty();
    }

    // Fetch the publisher's file, publish the table, and write the mod's own
    // copy. On any failure, fall back to the file on disk -- a reload of what
    // is already there, which is what the button is FOR once the network is
    // gone.
    //
    // The fallback reloads with force_reload=true. The old code called
    // load_market_prices(false), which returns immediately when the table has
    // already been loaded -- so the "reload" never re-read the file, and a
    // user who dropped a fresh tarkov_prices.json next to the DLL and
    // pressed the button was told "tarkov.dev offline -- using loaded
    // prices" and kept the OLD prices. That is the button that could not do
    // the one thing it was there to do.
    inline bool refresh_market_prices() {
        std::string body;
        if (!download_price_file(body))
        {
            logger::warn("Failed to download prices from json.tarkov.dev -- reloading the local file");

            if (load_market_prices(true) && has_loaded_price_table())
            {
                set_status_message("Download failed -- reloaded the local price file");
                logger::info("Reloaded local market prices from: " + get_active_file_path());
                return true;
            }

            // Nothing on disk either. Keep whatever is already in memory if
            // there is anything, and say so.
            if (has_loaded_price_table())
            {
                size_t n = 0;
                {
                    std::lock_guard<std::mutex> lock(prices_mutex());
                    n = market_prices().size();
                }
                set_status_message("Download failed -- keeping the loaded prices");
                logger::info("Keeping already-loaded market prices ("
                    + std::to_string(n) + " entries)");
                return true;
            }

            set_status_message("Failed to download prices; no local file");
            logger::warn("No local tarkov_prices.json found after download failure");
            return false;
        }

        price_table::table parsed;
        if (!price_json::extract_sax(body, parsed))
        {
            logger::warn("Downloaded prices failed validation -- keeping previous if any");
            if (has_loaded_price_table())
            {
                set_status_message("Download invalid -- keeping previous prices");
                return true;
            }
            if (load_market_prices(true) && has_loaded_price_table())
            {
                set_status_message("Download invalid -- using local file");
                return true;
            }
            set_status_message("Downloaded prices are invalid");
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(prices_mutex());
            market_prices() = std::move(parsed);
            prices_version().fetch_add(1);
        }

        // The mod's own file, not the publisher's 17 MB one: the same table,
        // with only the three numbers per item, in the shape the batch script
        // writes. The publisher's document is 17 MB and is thrown away.
        const std::string save_path = get_save_path();
        std::string owned;
        {
            std::lock_guard<std::mutex> lock(prices_mutex());
            owned = price_json::serialize(market_prices());
        }
        if (!write_text_file(save_path, owned))
        {
            set_status_message("Prices updated in memory, but file save failed");
            logger::warn("Failed to save market prices to: " + save_path);
        }
        else
        {
            set_active_file_path(save_path);
            set_status_message("Prices updated from json.tarkov.dev");
            logger::info("Saved market prices to: " + save_path);
        }

        prices_loaded().store(true);
        return true;
    }

    inline void refresh_async() {
        if (prices_updating().exchange(true))
            return;

        set_status_message("Downloading prices from json.tarkov.dev (17 MB)...");
        std::thread([]() {
            refresh_market_prices();
            prices_updating().store(false);
        }).detach();
    }

    inline bool is_updating() {
        return prices_updating().load();
    }

    inline size_t get_price_count() {
        std::lock_guard<std::mutex> lock(prices_mutex());
        return market_prices().size();
    }

    inline uint64_t get_version() {
        return prices_version().load();
    }


    inline void ensure_loaded() {
        if (!prices_loaded().load())
            load_market_prices();
    }

    inline bool is_loaded() {
        return prices_loaded().load();
    }

    inline bool has_prices() {
        if (!prices_loaded().load())
            return false;
        std::lock_guard<std::mutex> lock(prices_mutex());
        return !market_prices().empty();
    }

    inline size_t get_cache_bytes() {
        if (!prices_loaded().load())
            return 0;
        std::lock_guard<std::mutex> lock(prices_mutex());
        size_t bytes = 0;
        for (const auto& [key, value] : market_prices())
        {
            // Three ints per item now, not one: the table keeps the flea low
            // price, the flea average and the trader price side by side so
            // the user can switch between them without another download.
            bytes += key.size() + sizeof(value) + 32;
        }
        return bytes;
    }

    inline void clear_cache() {
        {
            std::lock_guard<std::mutex> lock(prices_mutex());
            market_prices().clear();
        }
        prices_loaded().store(false);
        prices_version().fetch_add(1);
        set_status_message("");
    }

    // The price of one item under the chosen source. Zero means "this item
    // has no price under that source" -- for 582 of the 5,480 items that is
    // the trader price, because no trader buys them.
    inline int lookup_price(const std::string& template_id, const price_table::source src) {
        if (template_id.empty() || !prices_loaded().load()) return 0;

        std::lock_guard<std::mutex> lock(prices_mutex());
        const auto found = market_prices().find(template_id);
        if (found == market_prices().end()) return 0;
        return price_table::select(found->second, src);
    }

    inline int resolve_item_sell_price(Il2CppObject* item_obj, const std::string& template_id,
                                       const price_table::source src) {
        std::string key = template_id;
        if (key.empty() && item_obj)
            key = eft_api::try_get_item_template_id(item_obj);

        // Cash: no trader buys it and the flea does not list it -- use face
        // value * stack so loot/container ESP can show it.
        if (item_obj && eft_api::try_get_item_is_money(item_obj))
        {
            int stack = eft_api::try_get_item_stack_count(item_obj);
            if (stack < 1) stack = 1;
            return stack * eft_api::money_unit_value_rub(key);
        }

        if (!has_prices()) return 0;
        return lookup_price(key, src);
    }
} // namespace item_pricing
