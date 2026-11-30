#include "TabbedOverlayScreen.hpp"
#include "core/DebugLog.hpp"
#include <switch.h>

#include <algorithm>

namespace {

float easeOutCubic(float t) {
    float f = 1.f - t;
    return 1.f - f * f * f;
}

float easeInCubic(float t) {
    return t * t * t;
}

} // namespace

void TabbedOverlayScreen::refreshTranslations() {
    DebugLog::log("[settings] refreshTranslations()");
    int oldTab = m_tabIndex;
    int oldContent = m_contentIdx;

    buildTabs();

    if (!m_tabs.empty()) {
        m_tabIndex = std::clamp(oldTab, 0, (int)m_tabs.size() - 1);
    } else {
        m_tabIndex = 0;
    }

    clampContentIdx();
    if (focusableCount() > 0)
        m_contentIdx = std::clamp(oldContent, 0, focusableCount() - 1);
    else
        m_contentIdx = 0;

    rebuildTabBar();
    rebuildContentItems();
}

void TabbedOverlayScreen::rebuildCurrentTab() {
    int oldTab = m_tabIndex;
    int oldFocus = m_contentIdx;
    float oldScroll = m_scrollTarget;

    const bool needsStructuralRebuild = !usesCustomContentLayout() || m_tabs.empty();
    if (needsStructuralRebuild)
        buildTabs();

    if (!m_tabs.empty()) {
        m_tabIndex = std::clamp(oldTab, 0, (int)m_tabs.size() - 1);
    } else {
        m_tabIndex = 0;
    }

    clampContentIdx();
    if (focusableCount() > 0)
        m_contentIdx = std::clamp(oldFocus, 0, focusableCount() - 1);
    else
        m_contentIdx = 0;
    m_scrollTarget = oldScroll;
    m_scrollY = oldScroll;

    if (needsStructuralRebuild || !usesCustomContentLayout())
        rebuildTabBar();
    rebuildContentItems();
}

void TabbedOverlayScreen::refreshCurrentTabWidgets() {
    // A selector's onChange may call this while its dropdown is still open;
    // the dropdown indexes rows of the widgets about to be rebuilt.
    if (m_dropdownOpen || m_dropdownClosing)
        closeDropdown(false);
    if (usesCustomContentLayout()) {
        rebuildContentItems();
        return;
    }
    if (m_tabIndex >= 0 && m_tabIndex < (int)m_cachedTabContentWidgets.size())
        m_cachedTabContentWidgets[(size_t)m_tabIndex].clear();
    clampContentIdx();
    m_contentIdx = std::clamp(m_contentIdx, 0, std::max(0, focusableCount() - 1));
    rebuildContentItems();
}

void TabbedOverlayScreen::requestDialog(const std::string& title, const std::string& msg,
                                   std::vector<DialogButtonDef> buttons) {
    if (m_dialogRequestCb) m_dialogRequestCb(title, msg, std::move(buttons));
}

void TabbedOverlayScreen::requestDateTimeEditor(
    const DateTimeEditorValue& initial, DateTimeCommitCb onCommit) {
    if (m_dateTimeEditorRequestCb)
        m_dateTimeEditorRequestCb(initial, std::move(onCommit));
}

void TabbedOverlayScreen::requestTimezonePicker(
    const std::vector<std::string>& zones,
    int selectedIndex,
    TimezoneSelectCb onSelect,
    TimezoneSearchCb onSearch) {
    if (m_timezonePickerRequestCb)
        m_timezonePickerRequestCb(zones, selectedIndex, std::move(onSelect),
                                  std::move(onSearch));
}

void TabbedOverlayScreen::requestTextEntry(
    const std::string& title, const std::string& guide,
    const std::string& initial, int maxLength,
    TextEntryAcceptCb onAccept) {
    if (m_textEntryRequestCb)
        m_textEntryRequestCb(title, guide, initial, maxLength, std::move(onAccept));
}

void TabbedOverlayScreen::requestToast(const std::string& msg, float holdSeconds) {
    if (msg.empty()) return;
    std::lock_guard<std::mutex> lk(m_toastMutex);
    m_toastText = msg;
    m_trackToastHold = std::max(0.f, holdSeconds);
    m_trackToastFading = false;
    m_trackToastAnim.setImmediate(1.f);
}

void TabbedOverlayScreen::warmup() {
    int oldTab = m_tabIndex;
    int oldContent = m_contentIdx;
    float oldScrollTarget = m_scrollTarget;
    float oldScrollY = m_scrollY;

    // warmup() measured at 1615ms cold, but it does two very different things:
    // buildTabs() gathers the item data, which for Storage, System, Bluetooth
    // and Network means blocking service queries, and the loop below builds
    // widgets for every tab to warm the caches. Time them apart before
    // deciding which one to move.
    const uint64_t tickWarmupStart = armGetSystemTick();
    buildTabs();
    const uint64_t tickAfterBuildTabs = armGetSystemTick();

    if (m_tabs.empty()) {
        m_tabIndex = 0;
        m_contentIdx = 0;
        m_scrollTarget = 0.f;
        m_scrollY = 0.f;
        return;
    }

    m_tabIndex = std::clamp(oldTab, 0, (int)m_tabs.size() - 1);
    clampContentIdx();
    if (focusableCount() > 0)
        m_contentIdx = std::clamp(oldContent, 0, focusableCount() - 1);
    else
        m_contentIdx = 0;
    m_scrollTarget = oldScrollTarget;
    m_scrollY = oldScrollY;

    rebuildTabBar();

    if (!usesCustomContentLayout() && !lazyTabs()) {
        for (int tabIndex = 0; tabIndex < (int)m_tabs.size(); ++tabIndex) {
            const uint64_t tickTab = armGetSystemTick();
            m_tabIndex = tabIndex;
            m_contentIdx = 0;
            m_scrollTarget = 0.f;
            m_scrollY = 0.f;
            rebuildContentItems();
            DebugLog::log("[settings] warmup tab %d '%s' items=%d build=%ums",
                          tabIndex,
                          m_tabs[tabIndex].name.c_str(),
                          (int)m_tabs[tabIndex].items.size(),
                          (unsigned)(armTicksToNs(armGetSystemTick() - tickTab) / 1000000ULL));
        }

        m_tabIndex = std::clamp(oldTab, 0, (int)m_tabs.size() - 1);
        clampContentIdx();
        if (focusableCount() > 0)
            m_contentIdx = std::clamp(oldContent, 0, focusableCount() - 1);
        else
            m_contentIdx = 0;
        m_scrollTarget = oldScrollTarget;
        m_scrollY = oldScrollY;
    }

    rebuildContentItems();

    DebugLog::log("[settings] warmup buildTabs=%ums tabWidgets=%ums tabs=%d total=%ums",
                  (unsigned)(armTicksToNs(tickAfterBuildTabs - tickWarmupStart) / 1000000ULL),
                  (unsigned)(armTicksToNs(armGetSystemTick() - tickAfterBuildTabs) / 1000000ULL),
                  (int)m_tabs.size(),
                  (unsigned)(armTicksToNs(armGetSystemTick() - tickWarmupStart) / 1000000ULL));
}

// A tab whose items are all text has nothing to focus, and the view scrolls by
// following the focus — so on About the navigation never left the tab list, the
// content could not be scrolled by any means, and the last row was unreachable.
// Its rows become focusable in that case, which is what makes the existing
// scrollToFocused work there. Section headers are left out: they draw no
// selected state, so stopping on one looks like the focus vanished.
bool TabbedOverlayScreen::tabIsTextOnly() const {
    if (m_tabIndex < 0 || m_tabIndex >= (int)m_tabs.size()) return false;
    for (const auto& item : m_tabs[m_tabIndex].items)
        if (item.focusable())
            return false;
    return true;
}

bool TabbedOverlayScreen::itemFocusable(const SettingItem& item) const {
    if (item.focusable())
        return true;
    const bool isSection = (item.type == ItemType::Section);
    if (item.type != ItemType::Info && !isSection)
        return false;
    // Voice accessibility reads these aloud, so they have to be reachable.
    if (m_accessibilityVoiceEnabled)
        return true;
    return !isSection && tabIsTextOnly();
}

int TabbedOverlayScreen::focusableCount() const {
    if (m_tabIndex < 0 || m_tabIndex >= (int)m_tabs.size()) return 0;
    int count = 0;
    for (auto& item : m_tabs[m_tabIndex].items)
        if (itemFocusable(item)) ++count;
    return count;
}

int TabbedOverlayScreen::rawIndexFromFocusable(int focIdx) const {
    if (m_tabIndex < 0 || m_tabIndex >= (int)m_tabs.size()) return 0;
    auto& items = m_tabs[m_tabIndex].items;
    int count = 0;
    for (int i = 0; i < (int)items.size(); ++i) {
        if (itemFocusable(items[i])) {
            if (count == focIdx) return i;
            ++count;
        }
    }
    return 0;
}

void TabbedOverlayScreen::clampContentIdx() {
    int count = focusableCount();
    if (count <= 0) m_contentIdx = 0;
    else m_contentIdx = std::clamp(m_contentIdx, 0, count - 1);
}

float TabbedOverlayScreen::visibilityProgress() const {
    float t = std::clamp(m_animT, 0.f, 1.f);
    return m_showing ? easeOutCubic(t) : 1.f - easeInCubic(t);
}

void TabbedOverlayScreen::syncPanelState(float eased) {
    setOpacity(std::max(eased, 0.001f));
    setScale(0.92f + 0.08f * eased);
}

void TabbedOverlayScreen::invalidateBackdropCache() {
    m_backdropCacheValid = false;
    m_cachedPreBlurRadius = -1.f;
    m_cachedBlurIterations = -1;
}

nxui::Rect TabbedOverlayScreen::panelRect() const {
    if (m_mode == ScreenMode::ThemeShop) {
        return {42.f, 36.f, 1196.f, 630.f};
    }
    if (ownsFullScreen())
        return {0.f, 0.f, 1280.f, 720.f};
    return rect();
}

nxui::Rect TabbedOverlayScreen::panelRect(float scale) const {
    nxui::Rect panel = panelRect();
    // The open/close fade of a full-screen view is opacity only: shrinking the
    // rect would clip the artwork to a floating window while it animates.
    if (ownsFullScreen())
        return panel;
    if (scale < 1.f) {
        float width = panel.width * scale;
        float height = panel.height * scale;
        panel.x += (panel.width - width) * 0.5f;
        panel.y += (panel.height - height) * 0.5f;
        panel.width = width;
        panel.height = height;
    }
    return panel;
}

nxui::Rect TabbedOverlayScreen::tabsRect() const {
    nxui::Rect panel = panelRect();
    return tabsRect(panel);
}

nxui::Rect TabbedOverlayScreen::tabsRect(const nxui::Rect& panel) const {
    if (m_mode == ScreenMode::ThemeShop) {
        return { panel.x, panel.y, 266.f, panel.height };
    }
    const float headerH = overlayHeaderHeight();
    return { panel.x + kInnerPad, panel.y + kInnerPad + headerH,
             overlayTabWidth(), panel.height - 2 * kInnerPad - headerH };
}

nxui::Rect TabbedOverlayScreen::contentRect() const {
    nxui::Rect panel = panelRect();
    return contentRect(panel);
}

nxui::Rect TabbedOverlayScreen::contentRect(const nxui::Rect& panel) const {
    if (m_mode == ScreenMode::ThemeShop) {
        return { panel.x + 293.f, panel.y + 18.f, 882.f, panel.height - 24.f };
    }
    const float headerH = overlayHeaderHeight();
    float left = panel.x + kInnerPad + overlayTabWidth() + kInnerPad;
    return { left, panel.y + kInnerPad + headerH,
             panel.right() - kInnerPad - left,
             panel.height - 2 * kInnerPad - headerH };
}

float TabbedOverlayScreen::contentTotalHeight() const {
    if (m_tabIndex < 0 || m_tabIndex >= (int)m_tabs.size()) return 0;
    // Must agree with what rebuildContent lays out, or the scroll stops short
    // of the bottom: a wrapped row is taller than kRowHeight, and counting it as
    // kRowHeight left the last line of About half below the panel edge.
    const float width = contentRect().width;
    float height = 0;
    for (auto& item : m_tabs[m_tabIndex].items)
        height += itemHeight(item, width);
    return height;
}
