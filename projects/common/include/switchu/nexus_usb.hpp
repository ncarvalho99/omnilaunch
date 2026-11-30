#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <istream>
#include <string>
#include <unordered_set>

namespace switchu::nexus_usb {

inline constexpr const char* kTitleMapPath = "sdmc:/atmosphere/usb_content/title_map.bin";
inline constexpr const char* kUsbBadgesDir = "sdmc:/atmosphere/usb_badges";
inline constexpr uint32_t kTitleMapMagic = 0x54425355; // "USBT"
inline constexpr uint32_t kMaxTitleMapEntries = 4096;

#pragma pack(push, 1)
struct TitleMapHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t count;
    uint32_t reserved;
};

struct TitleMapEntry {
    uint64_t program_id;
    uint64_t alias_program_id;
};
#pragma pack(pop)

// Parse title map from an input stream. Returns set of discovered program IDs.
// Handles versions 1 and 2, bounds entry count, filters zero IDs, and supports alias IDs.
inline std::unordered_set<uint64_t> parseTitleMap(std::istream& is) {
    std::unordered_set<uint64_t> usbTitles;
    TitleMapHeader hdr{};
    if (!is.read(reinterpret_cast<char*>(&hdr), sizeof(hdr))) {
        return usbTitles;
    }

    if (hdr.magic != kTitleMapMagic) {
        return usbTitles;
    }

    if (hdr.version < 1 || hdr.version > 2) {
        return usbTitles;
    }

    const uint32_t entryCount = std::min(hdr.count, kMaxTitleMapEntries);
    for (uint32_t i = 0; i < entryCount; ++i) {
        TitleMapEntry entry{};
        if (!is.read(reinterpret_cast<char*>(&entry), sizeof(entry))) {
            break;
        }
        if (entry.program_id != 0) {
            usbTitles.insert(entry.program_id);
        }
        if (entry.alias_program_id != 0) {
            usbTitles.insert(entry.alias_program_id);
        }
    }
    return usbTitles;
}

// Parse title map from a file path. Returns empty set if file is missing or unreadable.
inline std::unordered_set<uint64_t> parseTitleMapFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        return {};
    }
    return parseTitleMap(file);
}

// Scan USB badge directory for <titleid>-0.ubg or <titleid>.ubg files.
// Strictly enforces documented filename format: exactly 16 hex chars followed by "-0.ubg" (22 chars)
// or ".ubg" (20 chars). Traversal is safely bounded and filesystem exceptions are suppressed.
inline std::unordered_set<uint64_t> scanUsbBadges(const std::filesystem::path& dir) {
    std::unordered_set<uint64_t> badgeTitles;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec) || ec) {
        return badgeTitles;
    }

    uint32_t scannedCount = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        if (++scannedCount > kMaxTitleMapEntries) break; // Bounded traversal

        bool isFile = entry.is_regular_file(ec);
        if (ec || !isFile) continue;

        const std::string name = entry.path().filename().string();
        // Documented formats: exactly 22 chars (<id>-<index>.ubg where index is a digit) or 20 chars (<id>.ubg)
        bool formatValid = false;
        if (name.size() == 22 && name[16] == '-' && std::isdigit(static_cast<unsigned char>(name[17])) && name.compare(18, 4, ".ubg") == 0) {
            formatValid = true;
        } else if (name.size() == 20 && name.compare(16, 4, ".ubg") == 0) {
            formatValid = true;
        }
        if (!formatValid) continue;

        const std::string idStr = name.substr(0, 16);
        bool allHex = true;
        for (char c : idStr) {
            if (!std::isxdigit(static_cast<unsigned char>(c))) {
                allHex = false;
                break;
            }
        }
        if (!allHex) continue;

        char* end = nullptr;
        const uint64_t id = std::strtoull(idStr.c_str(), &end, 16);
        if (id != 0 && end == idStr.c_str() + 16) {
            badgeTitles.insert(id);
        }
    }
    return badgeTitles;
}

// Loads all mapped USB title IDs from title_map.bin and scans usb_badges.
// Combines title map entries and badge discoveries.
inline std::unordered_set<uint64_t> loadUsbTitleIds(
    const std::filesystem::path& titleMapPath = kTitleMapPath,
    const std::filesystem::path& usbBadgesDir = kUsbBadgesDir) {
    auto titles = parseTitleMapFile(titleMapPath);
    auto badges = scanUsbBadges(usbBadgesDir);
    titles.insert(badges.begin(), badges.end());
    return titles;
}

inline bool isUsbTitle(uint64_t titleId, const std::unordered_set<uint64_t>& usbTitles) {
    if (titleId == 0) return false;
    return usbTitles.find(titleId) != usbTitles.end();
}

} // namespace switchu::nexus_usb
