#pragma once
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "fs_remove.hpp"
#include "control_cache.hpp"

namespace switchu::titles {

// Everywhere on the SD card a title id can live, outside the registered content
// that ns owns.
//
// nsDeleteApplicationCompletely() removes only what ns installed: the NCAs under
// Nintendo/Contents for an NSP or XCI. A port or a mod copied to the card by
// hand is invisible to it. Deleting a port installed as a forwarder NSP reported
// success, took its icon off the grid, and left all GBs of game data sitting in
// atmosphere/contents or sdmc:/switch/<port-name>/ -- the free space on the card
// never moved.
//
// Both Atmosphere layouts are covered, plus the SX OS one, and the community
// port directories under sdmc:/switch/.
inline bool isProtectedTitleId(std::uint64_t titleId) {
    // SwitchU's own daemon stands in for qlaunch. Removing its content would
    // take the running menu with it.
    constexpr std::uint64_t kSwitchUDaemon = 0x0100000000001000ULL;
    return titleId == 0 || titleId == kSwitchUDaemon;
}

inline bool isProtectedSwitchDir(const std::string& name) {
    static const char* const kProtected[] = {
        "OmniLaunch", "OmniLaunch-Manager", "OmniLaunch-Loader",
        "SwitchU", "SwitchU-Manager", "atmosphere", "bootloader",
        "DBI", "tinfoil", "Tinfoil", "JKSV", "EdiZon", "Fizeau", "sys-clk-manager",
        "HekateToolbox", "Linkalho", "NX-Activity-Log", "NX-Region-Manager",
        "Switch_themes_Installer", "SwitchPoff", "SysDVR-conf", "Ultrahand-Reload",
        "Reboot", "battery_desync_fix", "daybreak", "haze", "BrowseNX",
        ".overlays", ".packages"
    };
    for (const char* p : kProtected) {
        if (strcasecmp(name.c_str(), p) == 0)
            return true;
    }
    return false;
}

inline std::string normalizeName(const std::string& s) {
    std::string out;
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            out.push_back(c);
        else if (c >= 'A' && c <= 'Z')
            out.push_back(static_cast<char>(c + ('a' - 'A')));
    }
    return out;
}

inline std::string readNroNacpTitle(const std::string& nroPath) {
    FILE* f = std::fopen(nroPath.c_str(), "rb");
    if (!f) return {};
    uint32_t magic = 0;
    if (std::fseek(f, 0x10, SEEK_SET) != 0 || std::fread(&magic, sizeof(magic), 1, f) != 1 || magic != 0x304F524E) {
        std::fclose(f);
        return {};
    }
    uint32_t nroSize = 0;
    if (std::fseek(f, 0x18, SEEK_SET) != 0 || std::fread(&nroSize, sizeof(nroSize), 1, f) != 1 || nroSize == 0) {
        std::fclose(f);
        return {};
    }
    if (std::fseek(f, nroSize, SEEK_SET) != 0) {
        std::fclose(f);
        return {};
    }
    uint32_t asetMagic = 0;
    if (std::fread(&asetMagic, sizeof(asetMagic), 1, f) != 1 || asetMagic != 0x54455341) {
        std::fclose(f);
        return {};
    }
    uint64_t iconOff = 0, iconSz = 0, nacpOff = 0, nacpSz = 0;
    if (std::fseek(f, nroSize + 8, SEEK_SET) != 0 ||
        std::fread(&iconOff, sizeof(iconOff), 1, f) != 1 ||
        std::fread(&iconSz, sizeof(iconSz), 1, f) != 1 ||
        std::fread(&nacpOff, sizeof(nacpOff), 1, f) != 1 ||
        std::fread(&nacpSz, sizeof(nacpSz), 1, f) != 1 ||
        nacpSz == 0) {
        std::fclose(f);
        return {};
    }
    if (std::fseek(f, nroSize + nacpOff, SEEK_SET) != 0) {
        std::fclose(f);
        return {};
    }
    char buf[512] = {};
    const size_t readBytes = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    if (readBytes > 0) {
        buf[readBytes] = '\0';
        return std::string(buf);
    }
    return {};
}

inline std::vector<std::string> findPortPaths(std::uint64_t titleId, const std::string& titleName) {
    std::vector<std::string> portDirs;
    std::string effTitle = titleName;
    if (effTitle.empty()) {
        control_cache::Meta meta{};
        if (control_cache::readMeta(titleId, meta)) {
            if (meta.name[0] != '\0')
                effTitle = meta.name;
            else if (meta.english_name[0] != '\0')
                effTitle = meta.english_name;
        }
    }
    if (effTitle.empty())
        return portDirs;

    const std::string normTitle = normalizeName(effTitle);
    if (normTitle.size() < 3)
        return portDirs;

    DIR* dir = opendir("sdmc:/switch");
    if (!dir)
        return portDirs;

    while (const dirent* entry = readdir(dir)) {
        const char* name = entry->d_name;
        if (name[0] == '.' || isProtectedSwitchDir(name))
            continue;

        const std::string fullPath = std::string("sdmc:/switch/") + name;
        struct stat st {};
        if (stat(fullPath.c_str(), &st) != 0)
            continue;

        if (S_ISDIR(st.st_mode)) {
            bool matched = false;
            const std::string normDir = normalizeName(name);
            // 1. Check folder name against normalized title
            if (normDir == normTitle ||
                (normDir.size() >= normTitle.size() && normDir.find(normTitle) != std::string::npos) ||
                (normTitle.size() >= normDir.size() && normTitle.find(normDir) != std::string::npos && normDir.size() >= 4)) {
                matched = true;
            }

            // 2. Scan for .nro inside the directory and inspect its embedded NACP title
            if (!matched) {
                DIR* sub = opendir(fullPath.c_str());
                if (sub) {
                    while (const dirent* subEntry = readdir(sub)) {
                        const std::string subName = subEntry->d_name;
                        if (subName.size() > 4 && strcasecmp(subName.c_str() + subName.size() - 4, ".nro") == 0) {
                            const std::string nroPath = fullPath + "/" + subName;
                            const std::string nroTitle = readNroNacpTitle(nroPath);
                            if (!nroTitle.empty() && strcasecmp(nroTitle.c_str(), effTitle.c_str()) == 0) {
                                matched = true;
                                break;
                            }
                            const std::string normNro = normalizeName(subName.substr(0, subName.size() - 4));
                            if (normNro == normTitle || normNro.find(normTitle) != std::string::npos) {
                                matched = true;
                                break;
                            }
                        }
                    }
                    closedir(sub);
                }
            }

            if (matched) {
                portDirs.push_back(fullPath);
            }
        } else if (S_ISREG(st.st_mode)) {
            const std::string regName = name;
            if (regName.size() > 4 && strcasecmp(regName.c_str() + regName.size() - 4, ".nro") == 0) {
                const std::string nroTitle = readNroNacpTitle(fullPath);
                if (!nroTitle.empty() && strcasecmp(nroTitle.c_str(), effTitle.c_str()) == 0) {
                    portDirs.push_back(fullPath);
                } else {
                    const std::string stemNorm = normalizeName(regName.substr(0, regName.size() - 4));
                    if (stemNorm == normTitle) {
                        portDirs.push_back(fullPath);
                    }
                }
            }
        }
    }
    closedir(dir);
    return portDirs;
}

// Existing directories only. Each candidate is one stat, so this is cheap enough
// to run while a confirmation dialog is being built; nothing here walks a tree.
inline std::vector<std::string> sdFootprint(std::uint64_t titleId, const std::string& titleName = "") {
    std::vector<std::string> found;
    if (isProtectedTitleId(titleId))
        return found;

    char upper[17]{};
    char lower[17]{};
    std::snprintf(upper, sizeof(upper), "%016llX",
                  static_cast<unsigned long long>(titleId));
    std::snprintf(lower, sizeof(lower), "%016llx",
                  static_cast<unsigned long long>(titleId));

    std::vector<std::string> candidates;
    // FAT is case insensitive, so one spelling normally answers for both. Both
    // are tried anyway: the pair costs two stat calls, and removing one of them
    // makes the other report "already gone", which is the outcome asked for.
    for (const char* id : {upper, lower}) {
        candidates.emplace_back(std::string("sdmc:/atmosphere/contents/") + id);
        candidates.emplace_back(std::string("sdmc:/atmosphere/titles/") + id);
        candidates.emplace_back(std::string("sdmc:/sxos/titles/") + id);
    }
    // The menu's own per-title caches. Artwork is cosmetic and is rebuilt by a
    // later scan, so leaving it behind only orphans it.
    candidates.emplace_back(std::string("sdmc:/config/OmniLaunch/steamgriddb/") + upper);
    candidates.emplace_back(std::string("sdmc:/config/SwitchU/steamgriddb/") + upper);
    candidates.emplace_back(std::string("sdmc:/config/OmniLaunch/game_art/") + upper);
    candidates.emplace_back(std::string("sdmc:/config/SwitchU/game_art/") + upper);
    candidates.emplace_back(std::string("sdmc:/config/OmniLaunch/control_cache/") + upper + ".meta");
    candidates.emplace_back(std::string("sdmc:/config/OmniLaunch/control_cache/") + upper + ".jpg");
    candidates.emplace_back(std::string("sdmc:/config/SwitchU/control_cache/") + upper + ".meta");
    candidates.emplace_back(std::string("sdmc:/config/SwitchU/control_cache/") + upper + ".jpg");

    for (const std::string& path : candidates) {
        struct stat st {};
        if (stat(path.c_str(), &st) != 0)
            continue;
        if (std::find(found.begin(), found.end(), path) == found.end())
            found.push_back(path);
    }

    const auto portPaths = findPortPaths(titleId, titleName);
    for (const auto& p : portPaths) {
        if (std::find(found.begin(), found.end(), p) == found.end())
            found.push_back(p);
    }

    return found;
}

// One walk of the tree before removing it, so the progress bar has a total.
// Counting is far cheaper than deleting -- it reads directory entries and never
// writes -- but a 49 GB port still has enough files to be worth showing.
inline std::uint64_t countEntries(const std::string& path) {
    struct stat st {};
    if (stat(path.c_str(), &st) != 0)
        return 0;
    if (!S_ISDIR(st.st_mode))
        return 1;
    std::uint64_t total = 1; // the directory itself
    DIR* dir = opendir(path.c_str());
    if (!dir)
        return total;
    while (const dirent* entry = readdir(dir)) {
        const char* name = entry->d_name;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0)
            continue;
        std::string child = path;
        if (!child.empty() && child.back() != '/')
            child.push_back('/');
        child += name;
        total += countEntries(child);
    }
    closedir(dir);
    return total;
}

inline std::uint64_t countSdFootprint(std::uint64_t titleId, const std::string& titleName = "") {
    std::uint64_t total = 0;
    for (const std::string& path : sdFootprint(titleId, titleName))
        total += countEntries(path);
    return total;
}

struct RemovalReport {
    int removed = 0;
    std::string firstFailure;
    bool ok() const { return firstFailure.empty(); }
};

inline RemovalReport removeSdFootprint(
    std::uint64_t titleId, std::atomic<std::uint64_t>* progress = nullptr,
    const std::string& titleName = "") {
    RemovalReport report;
    for (const std::string& path : sdFootprint(titleId, titleName)) {
        std::string failed;
        if (removeRecursive(path, &failed, progress))
            ++report.removed;
        else if (report.firstFailure.empty())
            report.firstFailure = failed.empty() ? path : failed;
    }
    return report;
}

inline void removeCacheOnly(std::uint64_t titleId) {
    char upper[17];
    std::snprintf(upper, sizeof(upper), "%016llX", static_cast<unsigned long long>(titleId));
    const std::string paths[] = {
        std::string("sdmc:/config/OmniLaunch/steamgriddb/") + upper,
        std::string("sdmc:/config/SwitchU/steamgriddb/") + upper,
        std::string("sdmc:/config/OmniLaunch/game_art/") + upper,
        std::string("sdmc:/config/SwitchU/game_art/") + upper,
        std::string("sdmc:/config/OmniLaunch/control_cache/") + upper + ".meta",
        std::string("sdmc:/config/OmniLaunch/control_cache/") + upper + ".jpg",
        std::string("sdmc:/config/SwitchU/control_cache/") + upper + ".meta",
        std::string("sdmc:/config/SwitchU/control_cache/") + upper + ".jpg",
    };
    for (const auto& path : paths) {
        std::string failed;
        removeRecursive(path, &failed);
    }
}

} // namespace switchu::titles
