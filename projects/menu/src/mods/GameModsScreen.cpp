#include "GameModsScreen.hpp"

#include "details/ChildPaint.hpp"
#include "cheats/GameCheatManager.hpp"
#include <nxui/core/I18n.hpp>
#include <nxui/core/Renderer.hpp>

#include <algorithm>
#include <cctype>
#include <system_error>

GameModsScreen::GameModsScreen()
    : TabbedOverlayScreen(ScreenMode::GameOptions) {
}

void GameModsScreen::openForGame(std::uint64_t titleId, std::string title) {
    m_titleId = titleId;
    m_title = std::move(title);
    m_selected = 0;
    m_focus = 0;
    m_gesture.cancel();
    reload();
    show();
    m_focusArea = FocusArea::Content;
}

void GameModsScreen::buildTabs() {
    m_tabs.clear();
    m_tabs.push_back({"", {}});
}

void GameModsScreen::reload() {
    const auto keepName = selectedName();
    const auto keepKind = (m_selected >= 0 && m_selected < (int)m_entries.size())
        ? m_entries[(size_t)m_selected].kind : mods::Kind::Romfs;
    m_entries = mods::GameModManager::scan(m_titleId);
    m_cheatCounts.clear();
    for (const auto& build : cheats::GameCheatManager::load(m_titleId))
        m_cheatCounts.emplace_back(build.filePath.string(), build.cheats.size());
    if (!keepName.empty()) {
        for (int i = 0; i < (int)m_entries.size(); ++i) {
            if (m_entries[(size_t)i].name == keepName && m_entries[(size_t)i].kind == keepKind) {
                m_selected = i;
                return;
            }
        }
    }
    m_selected = std::clamp(m_selected, 0, std::max(0, (int)m_entries.size() - 1));
    if (m_entries.empty()) m_focus = 0;
}

std::string GameModsScreen::selectedName() const {
    return (m_selected >= 0 && m_selected < (int)m_entries.size())
        ? m_entries[(size_t)m_selected].name : std::string{};
}

std::string GameModsScreen::selectedDisplayName() const {
    return (m_selected >= 0 && m_selected < (int)m_entries.size())
        ? displayName(m_entries[(size_t)m_selected]) : std::string{};
}

std::string GameModsScreen::kindLabel(mods::Kind kind) const {
    auto& i18n = nxui::I18n::instance();
    switch (kind) {
        case mods::Kind::Romfs: return i18n.tr("dialog.mods_kind_romfs", "RomFS content");
        case mods::Kind::Exefs: return i18n.tr("dialog.mods_exefs_file", "ExeFS file");
        case mods::Kind::Cheats: return i18n.tr("dialog.mods_kind_cheat_file", "Cheat file");
    }
    return {};
}

bool GameModsScreen::isCheatBuildFile(const mods::Entry& entry) const {
    if (entry.kind != mods::Kind::Cheats) return false;
    if (!entry.regularFile) return false;
    const std::string stem = entry.path.stem().string();
    if (stem.size() != 16 || !std::all_of(stem.begin(), stem.end(),
        [](unsigned char c) { return std::isxdigit(c) != 0; })) return false;
    std::string ext = entry.path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".txt";
}

// Only a verified fact is shown as a name: Build-ID cheat files are labelled by
// their Build ID, ExeFS files by their exact filename, and nothing is guessed.
std::string GameModsScreen::displayName(const mods::Entry& entry) const {
    auto& tr = nxui::I18n::instance();
    if (isCheatBuildFile(entry))
        return tr.tr("dialog.mods_cheat_build", "Cheat file - build") + " " + entry.path.stem().string();
    if (entry.kind == mods::Kind::Exefs)
        return tr.tr("dialog.mods_exefs_file", "ExeFS file") + ": " + entry.name;
    return entry.name;
}

void GameModsScreen::toggleSelected() {
    if (m_entries.empty()) return;
    const auto result = mods::GameModManager::toggle(m_entries[(size_t)m_selected]);
    auto& i18n = nxui::I18n::instance();
    if (result.ok) {
        const bool wasEnabled = m_entries[(size_t)m_selected].enabled;
        reload();
        requestToast(i18n.tr(wasEnabled ? "dialog.mods_disabled_toast" : "dialog.mods_enabled_toast",
                              wasEnabled ? "Mod disabled. Restart the game to apply it."
                                         : "Mod enabled. Restart the game to apply it."));
        if (m_activateSfxCb) m_activateSfxCb();
    } else {
        requestToast(i18n.tr("dialog.mods_operation_failed", "Could not change this mod.") + ": " + result.error);
    }
}

void GameModsScreen::removeSelected() {
    if (m_entries.empty()) return;
    const auto result = mods::GameModManager::remove(m_entries[(size_t)m_selected]);
    auto& i18n = nxui::I18n::instance();
    if (result.ok) {
        reload();
        requestToast(i18n.tr("dialog.mods_removed", "Mod removed."));
    } else {
        requestToast(i18n.tr("dialog.mods_operation_failed", "Could not change this mod.") + ": " + result.error);
    }
}

bool GameModsScreen::handleCustomPressA() {
    if (m_focus == 2) {
        if (!m_entries.empty() && m_removeRequestCb) m_removeRequestCb();
        return true;
    }
    toggleSelected();
    return true;
}

bool GameModsScreen::handleCustomPressB() {
    if (m_focus != 0) {
        m_focus = 0;
        if (m_navSfxCb) m_navSfxCb();
        return true;
    }
    hide();
    return true;
}

bool GameModsScreen::handleCustomPressX() {
    if (m_entries.empty()) return true;
    if (m_removeRequestCb) m_removeRequestCb();
    return true;
}

bool GameModsScreen::handleCustomNavUp() {
    if (m_focus == 2) { m_focus = 1; if (m_navSfxCb) m_navSfxCb(); return true; }
    if (m_focus == 1) return true;
    if (!m_entries.empty()) {
        m_selected = (m_selected - 1 + (int)m_entries.size()) % (int)m_entries.size();
        if (m_navSfxCb) m_navSfxCb();
    }
    return true;
}

bool GameModsScreen::handleCustomNavDown() {
    if (m_focus == 1) { m_focus = 2; if (m_navSfxCb) m_navSfxCb(); return true; }
    if (m_focus == 2) return true;
    if (!m_entries.empty()) {
        m_selected = (m_selected + 1) % (int)m_entries.size();
        if (m_navSfxCb) m_navSfxCb();
    }
    return true;
}

bool GameModsScreen::handleCustomNavRight() {
    if (m_focus == 0 && !m_entries.empty()) { m_focus = 1; if (m_navSfxCb) m_navSfxCb(); }
    return true;
}

bool GameModsScreen::handleCustomNavLeft() {
    if (m_focus != 0) { m_focus = 0; if (m_navSfxCb) m_navSfxCb(); }
    return true;
}

bool GameModsScreen::handleCustomTouch(nxui::Input& input, const nxui::Rect&, const nxui::Rect&,
                                       const nxui::Rect&) {
    const float x = input.touchX(), y = input.touchY();
    auto targetAt = [&](float tx, float ty) -> dossier::Target {
        if (m_hitToggle.width > 0.f && m_hitToggle.contains(tx, ty)) return {1, 0};
        if (m_hitRemove.width > 0.f && m_hitRemove.contains(tx, ty)) return {1, 1};
        for (const auto& [index, rect] : m_hitRows)
            if (rect.contains(tx, ty)) return {2, index};
        return {};
    };
    if (input.touchDown()) {
        m_ignoreInitialTouchRelease = false;
        m_gesture.down(targetAt(x, y), x, y, static_cast<std::uint64_t>(m_entries.size()));
        return true;
    }
    if (input.isTouching() && m_gesture.armed()) { m_gesture.move(x, y); return true; }
    if (input.touchUp() && m_gesture.armed()) {
        const auto t = m_gesture.up(targetAt(x, y), x, y, static_cast<std::uint64_t>(m_entries.size()),
                                    m_ignoreInitialTouchRelease);
        m_ignoreInitialTouchRelease = false;
        if (t.kind == 1 && t.index == 0) { m_focus = 1; toggleSelected(); }
        else if (t.kind == 1 && t.index == 1) { m_focus = 2; if (m_removeRequestCb) m_removeRequestCb(); }
        else if (t.kind == 2 && t.index >= 0 && t.index < (int)m_entries.size()) {
            const bool again = t.index == m_selected && m_focus == 0;
            m_selected = t.index;
            m_focus = 0;
            if (again) toggleSelected();
            else if (m_navSfxCb) m_navSfxCb();
        }
        return true;
    }
    return false;
}

std::string GameModsScreen::currentAccessibilitySummary() const {
    auto& i18n = nxui::I18n::instance();
    if (m_entries.empty()) return i18n.tr("dialog.mods_empty", "No mods were found for this game.");
    const auto& entry = m_entries[(size_t)m_selected];
    const auto label = entry.kind == mods::Kind::Cheats && !isCheatBuildFile(entry)
        ? i18n.tr("dialog.mods_cheats_item", "Item in cheats folder") : kindLabel(entry.kind);
    return displayName(entry) + ". " + label + ". " +
        i18n.tr(entry.enabled ? "dialog.mods_active" : "dialog.mods_disabled",
                entry.enabled ? "Enabled" : "Disabled");
}

void GameModsScreen::drawCustomContent(nxui::Renderer& ren, const nxui::Rect& panel,
                                       const nxui::Rect&, float opacity) {
    if (!m_theme || !m_font || !m_smallFont) return;
    auto& tr = nxui::I18n::instance();
    childpaint::ModsInput<nxui::Texture> in;
    in.panel = panel;
    in.opacity = opacity;
    in.cursor = m_theme->cursorNormal;
    in.border = m_theme->panelBorder;
    in.hero = m_backdrop ? m_backdrop() : nullptr;
    in.heading = tr.tr("dialog.mods_title", "Mods");
    in.gameTitle = m_title;
    in.totalLabel = tr.tr("dialog.mods_items", "Items");
    in.enabledLabel = tr.tr("dialog.mods_active", "Enabled");
    in.disabledLabel = tr.tr("dialog.mods_disabled", "Disabled");
    in.restartNotice = tr.tr("dialog.mods_restart_notice", "Restart the game to apply changes.");
    in.detailsTitle = tr.tr("dialog.mods_selected_item", "Selected item");
    in.emptyText = tr.tr("dialog.mods_empty", "No mods were found for this game.");
    for (const auto& e : m_entries) {
        const std::string display = displayName(e);
        std::string technical = e.path.string();
        if (isCheatBuildFile(e)) {
            const auto found = std::find_if(m_cheatCounts.begin(), m_cheatCounts.end(),
                [&](const auto& count) { return count.first == e.path.string(); });
            if (found != m_cheatCounts.end())
                technical += "  |  " + tr.tr("dialog.mods_definitions", "definitions") + ": " +
                    std::to_string(found->second);
        }
        const auto label = e.kind == mods::Kind::Cheats && !isCheatBuildFile(e)
            ? tr.tr("dialog.mods_cheats_item", "Item in cheats folder") : kindLabel(e.kind);
        in.rows.push_back({display, label, e.enabled, technical});
    }
    in.selected = m_selected;
    in.listFocused = m_focus == 0;
    const auto out = childpaint::paintMods(ren, m_font, m_smallFont, in);
    m_hitRows = out.rows;
    m_hitToggle = {0.f, 0.f, 0.f, 0.f};
    m_hitRemove = {0.f, 0.f, 0.f, 0.f};
    if (m_entries.empty()) return;
    const bool on = m_entries[(size_t)m_selected].enabled;
    const auto pal = childpaint::palette(opacity, in.cursor, in.border);
    childpaint::paintModsButtons(ren, m_font, pal, out, true,
        on ? tr.tr("dialog.mods_action_disable", "Disable") : tr.tr("dialog.mods_action_enable", "Enable"),
        tr.tr("dialog.mods_remove", "Remove"), m_focus);
    m_hitToggle = out.primary;
    m_hitRemove = out.secondary;
}