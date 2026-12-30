#pragma once

// Read-only view of the in-memory payload created by the single-EXE launcher.
// Nothing here touches the filesystem: the launcher owns a named section that
// already contains the decompressed runtime files, and every injected stage
// opens that section instead of loading files from disk.

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>

namespace king_payload {
    inline constexpr wchar_t kSectionName[] = L"Local\\KingEftPayloadV1";
    inline constexpr uint32_t kVersion = 1;
    inline constexpr char kMagic[8] = { 'K', 'I', 'N', 'G', 'E', 'F', 'T', 'P' };
    inline constexpr size_t kMaxPath = 260;
    inline constexpr size_t kDeployRootChars = 260;

#pragma pack(push, 1)
    struct HeaderRecord {
        char magic[8];
        uint32_t version;
        uint32_t count;
        uint32_t table_offset;
        uint32_t data_offset;
        wchar_t deploy_root[kDeployRootChars];
    };

    struct EntryRecord {
        char name[kMaxPath];
        uint32_t offset;
        uint32_t size;
        uint32_t reserved;
    };
#pragma pack(pop)

    static_assert(sizeof(HeaderRecord) == 544, "payload header layout is shared with the launcher");
    static_assert(sizeof(EntryRecord) == 272, "payload entry layout is shared with the launcher");

    class View {
    public:
        View() {
            HANDLE section = OpenFileMappingW(FILE_MAP_READ, FALSE, kSectionName);
            if (!section) return;
            void* view = MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0);
            if (!view) {
                CloseHandle(section);
                return;
            }

            MEMORY_BASIC_INFORMATION region{};
            if (VirtualQuery(view, &region, sizeof(region)) == 0
                || region.RegionSize < sizeof(HeaderRecord)) {
                UnmapViewOfFile(view);
                CloseHandle(section);
                return;
            }

            const auto* header = static_cast<const HeaderRecord*>(view);
            if (std::memcmp(header->magic, kMagic, sizeof(kMagic)) != 0
                || header->version != kVersion
                || header->table_offset < sizeof(HeaderRecord)
                || header->table_offset > region.RegionSize
                || header->count > 4096
                || header->count > (region.RegionSize - header->table_offset) / sizeof(EntryRecord)
                || header->data_offset > region.RegionSize) {
                UnmapViewOfFile(view);
                CloseHandle(section);
                return;
            }

            const auto* entries = reinterpret_cast<const EntryRecord*>(
                static_cast<const uint8_t*>(view) + header->table_offset);
            for (uint32_t i = 0; i < header->count; ++i) {
                const uint64_t end = static_cast<uint64_t>(entries[i].offset) + entries[i].size;
                if (entries[i].offset < header->data_offset || end > region.RegionSize) {
                    UnmapViewOfFile(view);
                    CloseHandle(section);
                    return;
                }
            }

            section_ = section;
            view_ = view;
            size_ = region.RegionSize;
        }

        View(const View&) = delete;
        View& operator=(const View&) = delete;

        ~View() {
            if (view_) UnmapViewOfFile(view_);
            if (section_) CloseHandle(section_);
        }

        bool valid() const { return view_ != nullptr; }
        const uint8_t* data() const { return static_cast<const uint8_t*>(view_); }
        size_t size() const { return size_; }
        const HeaderRecord* header() const { return static_cast<const HeaderRecord*>(view_); }
        const EntryRecord* entries() const {
            if (!view_) return nullptr;
            return reinterpret_cast<const EntryRecord*>(data() + header()->table_offset);
        }
        uint32_t count() const { return header() ? header()->count : 0; }

        std::wstring deploy_root() const {
            if (!header()) return {};
            return std::wstring(header()->deploy_root, header()->deploy_root + kDeployRootChars);
        }

        const void* find(const std::string& relative, size_t& size_out) const {
            size_out = 0;
            if (!entries()) return nullptr;
            const std::string wanted = normalize(relative);
            if (wanted.empty()) return nullptr;

            for (uint32_t i = 0; i < header()->count; ++i) {
                const EntryRecord& entry = entries()[i];
                char stored[kMaxPath + 1]{};
                std::memcpy(stored, entry.name, kMaxPath);
                if (normalize(stored) != wanted) continue;
                size_out = entry.size;
                return data() + entry.offset;
            }
            return nullptr;
        }

        bool contains(const std::string& relative) const {
            size_t size = 0;
            return find(relative, size) != nullptr;
        }

        std::string read_text(const std::string& relative) const {
            size_t size = 0;
            const void* bytes = find(relative, size);
            if (!bytes || size == 0) return {};
            return std::string(static_cast<const char*>(bytes), size);
        }

    private:
        static std::string normalize(const std::string& input) {
            std::string out;
            out.reserve(input.size());
            bool previous_slash = true;
            for (char ch : input) {
                if (ch == '\\') ch = '/';
                if (ch == '/') {
                    if (previous_slash) continue;
                    previous_slash = true;
                    out.push_back('/');
                    continue;
                }
                previous_slash = false;
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                out.push_back(ch);
            }
            while (!out.empty() && out.front() == '/') out.erase(out.begin());
            while (!out.empty() && out.back() == '/') out.pop_back();
            return out;
        }

        HANDLE section_ = nullptr;
        void* view_ = nullptr;
        size_t size_ = 0;
    };

    inline const View& view() {
        static const View instance;
        return instance;
    }

    inline bool enabled() {
        return view().valid();
    }

    // Development switch. The shipped launcher does not set it, so the release
    // build creates no log files. Setting KING_MEMORY_DEBUG_LOG=1 on the host
    // process makes the already-supported diagnostics land in the game folder.
    inline bool debug_log_enabled() {
        wchar_t value[8]{};
        const DWORD length = GetEnvironmentVariableW(L"KING_MEMORY_DEBUG_LOG", value, 8);
        return length > 0 && value[0] == L'1';
    }
}
