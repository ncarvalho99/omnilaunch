#include "TabBuilders.hpp"
#include "core/DebugLog.hpp"
#include "core/NsService.hpp"
#include "core/ThemePreset.hpp"
#include <switchu/fs_remove.hpp>
#include <nxui/core/I18n.hpp>
#include <switch.h>
// sd_commit is outside the guard: saveApplicationSizeCache() is compiled in
// both variants even though only the menu one populates it.
#include <switchu/sd_commit.hpp>
#ifdef SWITCHU_MENU
#include <switchu/control_cache.hpp>
#include <switchu/nexus_usb.hpp>
#endif
#include <algorithm>
#include <memory>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <fmt/format.h>

namespace {

std::string formatBytes(uint64_t bytes) {
    if (bytes >= 1024ull * 1024ull * 1024ull) {
        double value = bytes / (1024.0 * 1024.0 * 1024.0);
        return fmt::format("{:.2f} GB", value);
    }
    if (bytes >= 1024ull * 1024ull) {
        double value = bytes / (1024.0 * 1024.0);
        return fmt::format("{:.1f} MB", value);
    }
    if (bytes >= 1024ull) {
        double value = bytes / 1024.0;
        return fmt::format("{:.1f} KB", value);
    }
    return fmt::format("{} B", bytes);
}

bool queryStorageSize(NcmStorageId storageId, uint64_t& total, uint64_t& freeSpace) {
#ifdef SWITCHU_HOMEBREW
    (void)storageId;
    total = 0;
    freeSpace = 0;
    return false;
#else
    s64 totalSize = 0;
    s64 freeSize  = 0;
    if (R_FAILED(nsGetStorageSize(storageId, &totalSize, &freeSize)))
        return false;
    if (totalSize < 0 || freeSize < 0)
        return false;
    total = static_cast<uint64_t>(totalSize);
    freeSpace = static_cast<uint64_t>(freeSize);
    return true;
#endif
}

// nsCalculateApplicationOccupiedSize walks a title's content to add up its
// size, and StorageTab called it once per installed title while building. With
// 28 titles that measured at ~1.5s, and because buildTabs() builds every tab's
// data up front it was the entire cost of opening settings — the other nine
// tabs together came to 0ms and widget construction to 1ms.
//
// Results are cached on disk, not just in memory: the menu is a library applet
// that is torn down and rebuilt on every HOME press, so a process-lifetime
// cache would be empty every time you came back from a game. A title's size
// only changes when it is installed, updated or deleted.
constexpr uint32_t kSizeCacheMagic   = 0x5355415A;  // 'SUAZ'
constexpr uint32_t kSizeCacheVersion = 1;
constexpr const char* kSizeCachePath = "sdmc:/config/OmniLaunch/appsize.bin";

std::unordered_map<uint64_t, uint64_t>& applicationSizeCache() {
    static std::unordered_map<uint64_t, uint64_t> cache;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        std::ifstream f(kSizeCachePath, std::ios::binary);
        uint32_t magic = 0, version = 0, count = 0;
        if (f.is_open() &&
            f.read(reinterpret_cast<char*>(&magic), sizeof(magic)) &&
            f.read(reinterpret_cast<char*>(&version), sizeof(version)) &&
            f.read(reinterpret_cast<char*>(&count), sizeof(count)) &&
            magic == kSizeCacheMagic && version == kSizeCacheVersion) {
            for (uint32_t i = 0; i < count; ++i) {
                uint64_t tid = 0, size = 0;
                if (!f.read(reinterpret_cast<char*>(&tid), sizeof(tid)) ||
                    !f.read(reinterpret_cast<char*>(&size), sizeof(size)))
                    break;
                cache.emplace(tid, size);
            }
        }
    }
    return cache;
}

void saveApplicationSizeCache() {
    const auto& cache = applicationSizeCache();
    std::error_code ec;
    std::filesystem::create_directory("sdmc:/config", ec);
    ec.clear();
    std::filesystem::create_directory("sdmc:/config/OmniLaunch", ec);

    std::ofstream f(kSizeCachePath, std::ios::binary | std::ios::trunc);
    if (!f.is_open())
        return;

    const uint32_t magic = kSizeCacheMagic;
    const uint32_t version = kSizeCacheVersion;
    const uint32_t count = static_cast<uint32_t>(cache.size());
    f.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
    f.write(reinterpret_cast<const char*>(&version), sizeof(version));
    f.write(reinterpret_cast<const char*>(&count), sizeof(count));
    for (const auto& [tid, size] : cache) {
        f.write(reinterpret_cast<const char*>(&tid), sizeof(tid));
        f.write(reinterpret_cast<const char*>(&size), sizeof(size));
    }
    f.close();
    switchu::commitSdCard("appsize");
}

uint64_t queryApplicationSize(uint64_t titleId) {
#ifdef SWITCHU_HOMEBREW
    (void)titleId;
    return 0;
#else
    if (titleId == 0)
        return 0;

    auto& cache = applicationSizeCache();
    if (auto it = cache.find(titleId); it != cache.end())
        return it->second;

    NsApplicationOccupiedSize occ{};
    if (R_FAILED(nsCalculateApplicationOccupiedSize(titleId, &occ))) {
        cache.emplace(titleId, 0);
        return 0;
    }

    uint64_t bestSize = 0;
    for (size_t offset = 0; offset + sizeof(uint64_t) <= sizeof(occ.unk_x0); offset += sizeof(uint64_t)) {
        uint64_t candidate = 0;
        std::memcpy(&candidate, &occ.unk_x0[offset], sizeof(candidate));
        if (candidate > bestSize && candidate < (1ull << 40)) {
            bestSize = candidate;
        }
    }

    cache.emplace(titleId, bestSize);
    return bestSize;
#endif
}

std::string storageLocationLabel(const nxui::I18n& i18n, u8 storageId);
std::string formatAppDetails(const std::string& location,
                             const std::string& sizeText,
                             const std::string& status);

std::string applicationStorageLocation(uint64_t titleId, const nxui::I18n& i18n,
                                       const std::unordered_set<uint64_t>& usbTitles) {
#ifdef SWITCHU_HOMEBREW
    (void)titleId;
    (void)i18n;
    (void)usbTitles;
    return std::string();
#else
    if (titleId == 0)
        return std::string();

    if (switchu::nexus_usb::isUsbTitle(titleId, usbTitles)) {
        return i18n.tr("settings.storage.location_usb", "USB Storage");
    }

    NsApplicationContentMetaStatus statuses[64] = {};
    s32 count = 0;
    if (R_FAILED(nsListApplicationContentMetaStatus(titleId, 0, statuses, 64, &count)) || count <= 0)
        return std::string();

    for (int i = 0; i < count; ++i) {
        switch (static_cast<NcmStorageId>(statuses[i].storageID)) {
            case NcmStorageId_SdCard:
                return storageLocationLabel(i18n, statuses[i].storageID);
            case NcmStorageId_BuiltInUser:
                return storageLocationLabel(i18n, statuses[i].storageID);
            case NcmStorageId_BuiltInSystem:
                return storageLocationLabel(i18n, statuses[i].storageID);
            default:
                break;
        }
    }

    return std::string();
#endif
}

std::string applicationStorageLocation(uint64_t titleId, const nxui::I18n& i18n) {
#ifdef SWITCHU_MENU
    const auto usbTitles = switchu::nexus_usb::loadUsbTitleIds();
    return applicationStorageLocation(titleId, i18n, usbTitles);
#else
    // No Nexus USB sysmodule in the homebrew variant; the callee ignores the set
    // (see SWITCHU_HOMEBREW above) and reports no location.
    return applicationStorageLocation(titleId, i18n, {});
#endif
}

std::string formatAppOption(const std::string& title,
                            const std::string& location,
                            const std::string& sizeText,
                            const std::string& status) {
    std::string result = title;
    std::string detail = formatAppDetails(location, sizeText, status);
    if (!detail.empty())
        result += "  -  " + detail;
    return result;
}

std::string formatMessageWithTitle(const std::string& pattern, const std::string& title) {
    size_t pos = pattern.find("%s");
    if (pos == std::string::npos)
        return pattern;

    std::string fmtPattern = pattern;
    fmtPattern.replace(pos, 2, "{}");
    return fmt::format(fmt::runtime(fmtPattern), title);
}

std::string formatAppPreview(const std::string& title,
                             const std::string& location,
                             const std::string& sizeText) 
{
    std::string result = title;

    if (!location.empty())
        result += " — " + location;

    if (!sizeText.empty())
        result += " — " + sizeText;

    return result;
}


std::string formatAppDetails(const std::string& location,
                             const std::string& sizeText,
                             const std::string& status) {
    std::string result;
    if (!location.empty())
        result += location;
    if (!sizeText.empty()) {
        if (!result.empty()) result += " • ";
        result += sizeText;
    }
    if (!status.empty()) {
        if (!result.empty()) result += " • ";
        result += status;
    }
    return result;
}

enum class AppState {
    Installed,
    Corrupt,
    Unknown,
};

struct AppControlInfo {
    std::string title;
    AppState state;
};

AppControlInfo queryApplicationControlInfo(uint64_t titleId) {
    AppControlInfo info;

    if (titleId == 0) {
        info.title = "0000000000000000";
        info.state = AppState::Unknown;
        return info;
    }

#ifdef SWITCHU_HOMEBREW
    return info;
#endif

#ifdef SWITCHU_MENU
    switchu::control_cache::Meta meta{};
    if (switchu::control_cache::readMeta(titleId, meta)) {
        if (meta.name[0] != '\0')
            info.title = meta.name;
        info.state = AppState::Installed;
        if (!info.title.empty())
            return info;
    }
#endif

    info.title = fmt::format("{:016X}", titleId);
    info.state = AppState::Unknown;
    return info;
}

std::string titleForApplication(uint64_t titleId) {
    return queryApplicationControlInfo(titleId).title;
}

AppState queryApplicationState(uint64_t titleId) {
    return queryApplicationControlInfo(titleId).state;
}

std::string appStateLabel(const nxui::I18n& i18n, AppState state) {
    switch (state) {
        case AppState::Installed:
            return i18n.tr("settings.storage.state_installed", "Installed");
        case AppState::Corrupt:
            return i18n.tr("settings.storage.state_corrupt", "Corrupt");
        default:
            return i18n.tr("settings.storage.state_unknown", "Unknown");
    }
}

std::string storageLocationLabel(const nxui::I18n& i18n, u8 storageId) {
    switch (static_cast<NcmStorageId>(storageId)) {
        case NcmStorageId_BuiltInUser:
            return i18n.tr("settings.storage.location_internal", "Internal");
        case NcmStorageId_SdCard:
            return i18n.tr("settings.storage.location_sd", "microSD");
        case NcmStorageId_BuiltInSystem:
            return i18n.tr("settings.storage.location_system", "System");
        default:
            return i18n.tr("common.na", "N/A");
    }
}

}

SettingsScreen::Tab settings::tabs::StorageTab::build(SettingsScreen& screen) {
    using Tab = SettingsScreen::Tab;
    using SettingItem = SettingsScreen::SettingItem;
    using ItemType = SettingsScreen::ItemType;
    auto& i18n = nxui::I18n::instance();

#ifdef SWITCHU_HOMEBREW
    const bool nsReady = false;
#else
    const Result nsInitRc = switchu::menu::ensureNsService("settings-storage");
    const bool nsReady = R_SUCCEEDED(nsInitRc);
    if (!nsReady)
        DebugLog::log("[settings] StorageTab ns unavailable rc=0x%X", nsInitRc);
#endif

    Tab t;
    t.name = i18n.tr("settings.tabs.storage", "Storage");

    uint64_t internalTotal = 0;
    uint64_t internalFree  = 0;
    bool internalOk = nsReady && queryStorageSize(NcmStorageId_BuiltInUser, internalTotal, internalFree);
    uint64_t internalUsed = internalOk ? (internalTotal - internalFree) : 0;

    auto makeStorageSummary = [&](const std::string& totalText, const std::string& freeText, const std::string& usedText) {
        return fmt::format("{}: {} • {}: {} • {}: {}",
                           i18n.tr("settings.storage.capacity", "Capacity"), totalText,
                           i18n.tr("settings.storage.available", "Available"), freeText,
                           i18n.tr("settings.storage.used", "Used"), usedText);
    };

    SettingItem internalBar;
    internalBar.label = i18n.tr("settings.storage.internal", "System Memory");
    internalBar.type = ItemType::Progress;
    internalBar.description = internalOk
        ? i18n.tr("settings.storage.internal_desc", "Shows used system memory and available storage.")
        : i18n.tr("settings.storage.internal_unavailable", "Unable to query internal storage.");
    internalBar.floatVal = internalOk && internalTotal > 0 ? float((double)internalUsed / internalTotal) : 0.f;
    internalBar.anim01 = internalBar.floatVal;
    internalBar.infoText = internalOk
        ? fmt::format("{} / {}", formatBytes(internalUsed), formatBytes(internalTotal))
        : i18n.tr("common.na", "N/A");
    t.items.push_back(std::move(internalBar));

    SettingItem internalSummary;
    internalSummary.label = i18n.tr("settings.storage.summary", "Summary");
    internalSummary.type = ItemType::Info;
    internalSummary.infoText = internalOk
        ? makeStorageSummary(formatBytes(internalTotal), formatBytes(internalFree), formatBytes(internalUsed))
        : i18n.tr("common.na", "N/A");
    t.items.push_back(std::move(internalSummary));

    uint64_t sdTotal = 0;
    uint64_t sdFree  = 0;
    bool sdOk = nsReady && queryStorageSize(NcmStorageId_SdCard, sdTotal, sdFree);
    uint64_t sdUsed = sdOk ? (sdTotal - sdFree) : 0;

    SettingItem sdBar;
    sdBar.label = i18n.tr("settings.storage.sd", "microSD Card");
    sdBar.type  = ItemType::Progress;
    sdBar.description = sdOk
        ? i18n.tr("settings.storage.sd_desc", "Shows used microSD storage and available storage.")
        : i18n.tr("settings.storage.sd_unavailable", "No microSD card detected or access denied.");
    sdBar.floatVal = sdOk && sdTotal > 0 ? float((double)sdUsed / sdTotal) : 0.f;
    sdBar.anim01 = sdBar.floatVal;
    sdBar.infoText = sdOk
        ? fmt::format("{} / {}", formatBytes(sdUsed), formatBytes(sdTotal))
        : i18n.tr("common.na", "N/A");
    t.items.push_back(std::move(sdBar));

    SettingItem sdSummary;
    sdSummary.label = i18n.tr("settings.storage.summary", "Summary");
    sdSummary.type = ItemType::Info;
    sdSummary.infoText = sdOk
        ? makeStorageSummary(formatBytes(sdTotal), formatBytes(sdFree), formatBytes(sdUsed))
        : i18n.tr("common.na", "N/A");
    t.items.push_back(std::move(sdSummary));

    struct AppEntry {
        uint64_t titleId;
        std::string title;
        std::string location;
        std::string sizeText;
        AppState  state;
    };

    std::vector<AppEntry> apps;
#ifndef SWITCHU_HOMEBREW
    NsApplicationRecord records[1024] = {};
    s32 recordCount = 0;
    if (nsReady && R_SUCCEEDED(nsListApplicationRecord(records, 1024, 0, &recordCount)) && recordCount > 0) {
        const auto usbTitles = switchu::nexus_usb::loadUsbTitleIds();
        for (int i = 0; i < recordCount; ++i) {
            uint64_t titleId = records[i].application_id;
            if (titleId == 0)
                continue;

            AppEntry app;
            app.titleId = titleId;
            auto controlInfo = queryApplicationControlInfo(titleId);
            app.title = std::move(controlInfo.title);
            app.state = controlInfo.state;
            app.location = applicationStorageLocation(titleId, i18n, usbTitles);
            uint64_t sizeBytes = queryApplicationSize(titleId);
            if (sizeBytes > 0) {
                app.sizeText = formatBytes(sizeBytes);
            } else {
                app.sizeText = i18n.tr("settings.storage.size_unknown", "Unknown size");
            }
            apps.push_back(std::move(app));
        }
        // Persist whatever this pass had to compute so the next menu process
        // reads it back instead of walking every title again.
        saveApplicationSizeCache();
    }
#endif

    std::sort(apps.begin(), apps.end(), [](const AppEntry& a, const AppEntry& b) {
        return a.title < b.title;
    });

    if (apps.empty()) {
        SettingItem it;
        it.label = i18n.tr("settings.storage.empty_library", "No installed games found");
        it.type = ItemType::Info;
#ifdef SWITCHU_HOMEBREW
        it.infoText = i18n.tr("settings.storage.homebrew_library_unavailable",
                              "Installed software management is unavailable in homebrew mode.");
#else
        it.infoText = "";
#endif
        t.items.push_back(std::move(it));
        return t;
    }

    auto selectedIndex = std::make_shared<int>(0);
    auto appsPtr = std::make_shared<std::vector<AppEntry>>(std::move(apps));
    t.items.reserve(t.items.size() + 7);

    auto& chooserSection = t.items.emplace_back();
    chooserSection.label = i18n.tr("settings.storage.manage_title", "Manage Software");
    chooserSection.type = ItemType::Section;

    auto& selector = t.items.emplace_back();
    selector.label = i18n.tr("settings.storage.select_game", "Installed Game");
    selector.type = ItemType::Selector;
    selector.description = formatAppDetails((*appsPtr)[0].location,
                                           (*appsPtr)[0].sizeText,
                                           appStateLabel(i18n, (*appsPtr)[0].state));
    selector.intVal = 0;
    selector.options.reserve(appsPtr->size());
    for (auto& app : *appsPtr) {
        selector.options.push_back(app.title);
    }

    auto& selectedTitle = t.items.emplace_back();
    selectedTitle.label = i18n.tr("settings.storage.title_id", "Title ID");
    selectedTitle.type = ItemType::Info;
    selectedTitle.infoText = fmt::format("{:016X}", (*appsPtr)[0].titleId);

    auto& selectedDetails = t.items.emplace_back();
    selectedDetails.label = i18n.tr("settings.storage.details", "Details");
    selectedDetails.type = ItemType::Info;
    selectedDetails.infoText = formatAppDetails((*appsPtr)[0].location,
                                               (*appsPtr)[0].sizeText,
                                               appStateLabel(i18n, (*appsPtr)[0].state));

    selector.onChange = [selectedIndex, appsPtr, &i18n, &selector, &selectedTitle, &selectedDetails](SettingItem& self) {
        int newIndex = std::clamp(self.intVal, 0, (int)self.options.size() - 1);
        *selectedIndex = newIndex;
        const auto& app = (*appsPtr)[newIndex];
        std::string details = formatAppDetails(app.location,
                                               app.sizeText,
                                               appStateLabel(i18n, app.state));
        selector.description = details;
        selectedTitle.infoText = fmt::format("{:016X}", app.titleId);
        selectedDetails.infoText = formatAppDetails(app.location,
                                                   app.sizeText,
                                                   appStateLabel(i18n, app.state));
    };

    auto& uninstall = t.items.emplace_back();
    uninstall.label = i18n.tr("settings.storage.uninstall_game", "Uninstall Selected Game");
    uninstall.type = ItemType::Action;
    uninstall.description = i18n.tr("settings.storage.uninstall_game_desc", "Permanently delete the selected title from the system.");
    uninstall.onChange = [&screen, appsPtr, selectedIndex, &i18n](SettingItem& /* self */) {
        int index = std::clamp(*selectedIndex, 0, (int)appsPtr->size() - 1);
        const auto app = (*appsPtr)[index];
        auto message = formatMessageWithTitle(
            i18n.tr("settings.storage.uninstall_confirm_msg", "Delete %s from the system?"),
            app.title);

        screen.requestDialog(
            i18n.tr("settings.storage.uninstall_confirm_title", "Uninstall Game"),
            message,
            {
                { i18n.tr("button.delete", "Delete"), [app, &screen]() {
                    // The same path as deleting from a game's own panel. This
                    // tab had its own copy that ran on the UI thread: the menu
                    // froze with no progress for as long as ns and the card
                    // sweep took, and a title that only lived on the card was
                    // reported as a failure even when its files were gone.
                    // startSoftwareDeletion() runs on the pool, shows the
                    // progress dialog, drops the title from its folder, and
                    // rebuilds this tab when it finishes.
                    if (screen.m_softwareDeleteCb)
                        screen.m_softwareDeleteCb(app.titleId, app.title);
                } },
                { i18n.tr("button.cancel", "Cancel"), []() {} }
            });
    };

    {
        // Issue #3 item 4: folders in config/SwitchU/themes with no loadable
        // theme.json. Scanned when the button is pressed (never at tab build),
        // shown with their total size, and deleted only after the dialog.
        SettingItem it;
        it.label = i18n.tr("settings.storage.theme_cleanup", "Clean up theme files");
        it.description = i18n.tr("settings.storage.theme_cleanup_desc",
                                 "Remove theme folders that no longer hold a readable theme. Asks first.");
        it.type = ItemType::Action;
        it.buttonLabel = i18n.tr("settings.storage.theme_cleanup_button", "Scan");
        it.onChange = [&screen](SettingItem&) {
            auto& i18nInner = nxui::I18n::instance();
            auto orphans = std::make_shared<std::vector<ThemePreset::OrphanDir>>(
                ThemePreset::orphanThemeDirs());
            if (orphans->empty()) {
                screen.requestToast(i18nInner.tr("settings.storage.theme_cleanup_none",
                                                 "No leftover theme files found."));
                return;
            }
            std::uint64_t totalBytes = 0;
            std::string names;
            for (const auto& orphan : *orphans) {
                totalBytes += orphan.sizeBytes;
                if (!names.empty()) names += ", ";
                names += orphan.name;
            }
            char size[32];
            std::snprintf(size, sizeof(size), "%.1f MB", totalBytes / (1024.0 * 1024.0));
            screen.requestDialog(
                i18nInner.tr("settings.storage.theme_cleanup_confirm_title", "Clean up theme files?"),
                names + " (" + size + ") — " +
                    i18nInner.tr("settings.storage.theme_cleanup_confirm",
                                 "These folders hold no readable theme. Delete them?"),
                {
                    { i18nInner.tr("button.delete", "Delete"), [orphans, &screen]() {
                        int removed = 0;
                        for (const auto& orphan : *orphans) {
                            std::string failedPath;
                            if (switchu::removeRecursive(orphan.path, &failedPath)) {
                                ++removed;
                                DebugLog::log("[themes] cleanup removed %s", orphan.name.c_str());
                            } else {
                                DebugLog::log("[themes] cleanup FAILED at %s", failedPath.c_str());
                            }
                        }
                        switchu::commitSdCard("theme cleanup");
                        auto& i18nDone = nxui::I18n::instance();
                        screen.requestToast(removed == (int)orphans->size()
                            ? i18nDone.tr("settings.storage.theme_cleanup_done", "Leftover theme files removed.")
                            : i18nDone.tr("settings.storage.theme_cleanup_failed", "Some files could not be removed."));
                    } },
                    { i18nInner.tr("button.cancel", "Cancel"), []() {} }
                });
        };
        t.items.push_back(std::move(it));
    }

    return t;
}
