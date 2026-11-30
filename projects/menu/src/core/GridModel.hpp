#pragma once
#include <nxui/core/Types.hpp>
#include <switchu/ns_ext.hpp>
#include <string>
#include <vector>
#include <utility>
#include "WidgetStore.hpp"
#include <switchu/control_cache.hpp>

inline bool isNativeApplicationId(uint64_t titleId) {
    constexpr uint64_t kFirstApplication = 0x0100000000010000ULL;
    return (titleId >> 56) == 0x01ULL && titleId >= kFirstApplication;
}


enum class GridEntryKind : std::uint8_t {
    Empty,
    Application,
    Folder,
    Widget,
    WidgetContinuation,
};

inline constexpr std::uint64_t kFolderTitleIdPrefix = 0xF100000000000000ULL;
inline constexpr std::uint64_t folderTitleId(std::uint32_t folderId) {
    return kFolderTitleIdPrefix | static_cast<std::uint64_t>(folderId);
}

struct AppEntry {
    std::string id;
    std::string title;
    std::string englishTitle;
    std::string customSearchTitle;
    uint64_t    titleId = 0;
    int         iconTexIndex = -1;
    nxui::Color       tint = nxui::Color::white();
    uint32_t    viewFlags = 0;
    bool        userRequired = true;
    bool        startupUserKnown = true;
    uint8_t     startupUserAccount = 1;
    uint8_t     startupUserAccountOption = 0;
    GridEntryKind kind = GridEntryKind::Empty;
    std::uint32_t folderId = 0;
    int folderPreviewCount = 0;
    int folderColorIndex = 0;
    std::uint64_t folderCoverTitleId = 0;
    std::uint32_t widgetId = 0;
    switchu::widgets::WidgetType widgetType = switchu::widgets::WidgetType::Clock;
    int widgetColumns = 1;
    int widgetRows = 1;
    std::string widgetAssetRef;
    bool isFavorite = false;
    bool isUsb = false;

    bool isApplication() const { return kind == GridEntryKind::Application; }
    bool isFolder() const { return kind == GridEntryKind::Folder; }
    bool isWidget() const { return kind == GridEntryKind::Widget; }
    bool isUsbGame() const { return isUsb; }
    std::pair<std::string, std::string> steamGridDbQueries(const std::string& prefLang = "auto") const {
        if (!customSearchTitle.empty()) {
            return {customSearchTitle, ""};
        }
        if (prefLang == "en") {
            const std::string primary = !englishTitle.empty() ? englishTitle : title;
            const std::string fallback = (!title.empty() && title != primary) ? title : "";
            return {primary, fallback};
        }
        if (prefLang == "auto" || prefLang.empty() || titleId == 0) {
            const std::string primary = !title.empty() ? title : englishTitle;
            const std::string fallback = (!englishTitle.empty() && englishTitle != primary) ? englishTitle : "";
            return {primary, fallback};
        }
        const std::string localized = switchu::control_cache::readNacpLocalizedTitle(titleId, prefLang);
        std::string primary;
        std::string fallback;
        if (!localized.empty()) {
            primary = localized;
            fallback = !englishTitle.empty() ? englishTitle : title;
        } else {
            primary = !englishTitle.empty() ? englishTitle : title;
            fallback = (!title.empty() && title != primary) ? title : "";
        }
        if (fallback == primary)
            fallback = "";
        return {primary, fallback};
    }

    std::string steamGridDbTitle(const std::string& prefLang = "auto") const {
        return steamGridDbQueries(prefLang).first;
    }

    std::string steamGridDbFallbackTitle(const std::string& prefLang = "auto") const {
        return steamGridDbQueries(prefLang).second;
    }

    bool isGameCard() const {
        return switchu::ns::viewHasFlag(viewFlags, switchu::ns::AppViewFlag_IsGameCard);
    }
    bool isGameCardInserted() const {
        return isGameCard() && switchu::ns::viewHasFlag(viewFlags, switchu::ns::AppViewFlag_IsGameCardInserted);
    }
    bool isGameCardNotInserted() const {
        return isGameCard() && !switchu::ns::viewHasFlag(viewFlags, switchu::ns::AppViewFlag_IsGameCardInserted);
    }
    bool needsVerify() const {
        return switchu::ns::viewHasFlag(viewFlags, switchu::ns::AppViewFlag_NeedsVerify);
    }
    bool canLaunch() const {
        if (isUsb) return true;
        return switchu::ns::viewHasFlag(viewFlags, switchu::ns::AppViewFlag_CanLaunch);
    }
    bool hasContents() const {
        if (isUsb) return true;
        return switchu::ns::viewHasFlag(viewFlags, switchu::ns::AppViewFlag_HasMainContents);
    }
    // Asks ns (one IPC): the NeedsUpdate view bit is set on every installed
    // game, so it cannot tell a required update apart. Only used to word the
    // dialog shown when a launch is refused.
    bool needsUpdate() const {
#ifdef __SWITCH__
        return switchu::ns::applicationNeedsUpdate(titleId);
#else
        return false;
#endif
    }
    bool isLaunchable() const {
        if (viewFlags == 0 || isUsb) return true;
        return canLaunch();
    }

    bool isNotLaunchableGameCard() const {
        return isGameCardNotInserted();
    }
};

class GridModel {
public:
    void clear() { m_entries.clear(); }
    void addEntry(AppEntry e) { m_entries.push_back(std::move(e)); }
    int  count() const { return (int)m_entries.size(); }
    const AppEntry& at(int i) const { return m_entries[i]; }
    AppEntry& at(int i) { return m_entries[i]; }
    const std::vector<AppEntry>& entries() const { return m_entries; }

    bool swapEntries(int a, int b) {
        if (a < 0 || b < 0 || a >= (int)m_entries.size() || b >= (int)m_entries.size())
            return false;
        if (a == b)
            return true;
        std::swap(m_entries[a], m_entries[b]);
        return true;
    }

    const AppEntry* findByTitleId(uint64_t titleId) const {
        for (const auto& e : m_entries)
            if (e.titleId == titleId) return &e;
        return nullptr;
    }

    bool updateViewFlags(uint64_t titleId, uint32_t newFlags) {
        for (auto& e : m_entries) {
            if (e.titleId == titleId) {
                e.viewFlags = newFlags;
                return true;
            }
        }
        return false;
    }

private:
    std::vector<AppEntry> m_entries;
};
