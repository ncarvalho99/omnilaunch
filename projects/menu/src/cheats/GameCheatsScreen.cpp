#include "GameCheatsScreen.hpp"

#include "details/ChildPaint.hpp"
#include <fmt/format.h>
#include <nxui/core/I18n.hpp>
#include <nxui/core/Renderer.hpp>

#include <algorithm>

GameCheatsScreen::GameCheatsScreen()
    : TabbedOverlayScreen(ScreenMode::GameOptions) {
}

void GameCheatsScreen::openForGame(std::uint64_t titleId, std::string title) {
    m_titleId = titleId;
    m_title = std::move(title);
    m_currentBuild = 0;
    m_selected = 0;
    m_gesture.cancel();
    reload();
    show();
    m_focusArea = FocusArea::Content;
    addAction(static_cast<uint64_t>(nxui::Button::L),  [this]() { switchBuild(-1); });
    addAction(static_cast<uint64_t>(nxui::Button::R),  [this]() { switchBuild(1); });
    addAction(static_cast<uint64_t>(nxui::Button::ZL), [this]() { switchBuild(-1); });
    addAction(static_cast<uint64_t>(nxui::Button::ZR), [this]() { switchBuild(1); });
}

void GameCheatsScreen::buildTabs() {
    m_tabs.clear();
    m_tabs.push_back({"", {}});
}

void GameCheatsScreen::reload() {
    m_builds = cheats::GameCheatManager::load(m_titleId);
    if (m_currentBuild < 0 || m_currentBuild >= static_cast<int>(m_builds.size())) {
        m_currentBuild = 0;
    }
    const int count = currentCheatsCount();
    m_selected = std::clamp(m_selected, 0, std::max(0, count - 1));
}

const cheats::BuildCheats* GameCheatsScreen::currentBuildCheats() const {
    if (m_builds.empty() || m_currentBuild < 0 || m_currentBuild >= static_cast<int>(m_builds.size())) {
        return nullptr;
    }
    return &m_builds[static_cast<size_t>(m_currentBuild)];
}

cheats::BuildCheats* GameCheatsScreen::currentBuildCheats() {
    if (m_builds.empty() || m_currentBuild < 0 || m_currentBuild >= static_cast<int>(m_builds.size())) {
        return nullptr;
    }
    return &m_builds[static_cast<size_t>(m_currentBuild)];
}

int GameCheatsScreen::currentCheatsCount() const {
    const auto* build = currentBuildCheats();
    return build ? static_cast<int>(build->cheats.size()) : 0;
}

void GameCheatsScreen::switchBuild(int delta) {
    if (m_builds.size() <= 1) return;
    const int count = static_cast<int>(m_builds.size());
    m_currentBuild = (m_currentBuild + delta + count) % count;
    m_selected = 0;
    if (m_navSfxCb) m_navSfxCb();
}

void GameCheatsScreen::toggleCurrent() {
    auto* build = currentBuildCheats();
    if (!build || build->cheats.empty()) return;
    if (m_selected < 0 || m_selected >= static_cast<int>(build->cheats.size())) return;

    auto& cheat = build->cheats[static_cast<size_t>(m_selected)];
    cheat.enabled = !cheat.enabled;

    if (cheat.enabled) {
        if (m_activateSfxCb) m_activateSfxCb();
    } else {
        if (m_toggleOffSfxCb) m_toggleOffSfxCb();
        else if (m_activateSfxCb) m_activateSfxCb();
    }

    cheats::GameCheatManager::saveToggles(m_titleId, build->cheats);

    auto& i18n = nxui::I18n::instance();
    const std::string state = cheat.enabled
        ? i18n.tr("dialog.cheats_active", "Enabled")
        : i18n.tr("dialog.cheats_disabled", "Disabled");
    requestToast(cheat.name + ": " + state);
}

void GameCheatsScreen::toggleAll() {
    auto* build = currentBuildCheats();
    if (!build || build->cheats.empty()) return;

    bool anyEnabled = false;
    for (const auto& c : build->cheats) {
        if (!c.isMaster && c.enabled) {
            anyEnabled = true;
            break;
        }
    }

    const bool targetState = !anyEnabled;
    for (auto& c : build->cheats) {
        if (!c.isMaster) {
            c.enabled = targetState;
        }
    }

    if (targetState) {
        if (m_activateSfxCb) m_activateSfxCb();
    } else {
        if (m_toggleOffSfxCb) m_toggleOffSfxCb();
        else if (m_activateSfxCb) m_activateSfxCb();
    }

    cheats::GameCheatManager::saveToggles(m_titleId, build->cheats);

    auto& i18n = nxui::I18n::instance();
    requestToast(i18n.tr(targetState ? "dialog.cheats_enabled_all_toast" : "dialog.cheats_disabled_all_toast",
                          targetState ? "All cheats enabled." : "All cheats disabled."));
}

bool GameCheatsScreen::handleCustomPressA() {
    toggleCurrent();
    return true;
}

bool GameCheatsScreen::handleCustomPressB() {
    hide();
    return true;
}

bool GameCheatsScreen::handleCustomPressX() {
    toggleAll();
    return true;
}

bool GameCheatsScreen::handleCustomNavUp() {
    const int count = currentCheatsCount();
    if (count > 0) {
        m_selected = (m_selected - 1 + count) % count;
        if (m_navSfxCb) m_navSfxCb();
    }
    return true;
}

bool GameCheatsScreen::handleCustomNavDown() {
    const int count = currentCheatsCount();
    if (count > 0) {
        m_selected = (m_selected + 1) % count;
        if (m_navSfxCb) m_navSfxCb();
    }
    return true;
}

bool GameCheatsScreen::handleCustomNavLeft() {
    if (m_builds.size() > 1) {
        switchBuild(-1);
    }
    return true;
}

bool GameCheatsScreen::handleCustomNavRight() {
    if (m_builds.size() > 1) {
        switchBuild(1);
    }
    return true;
}

std::string GameCheatsScreen::currentAccessibilitySummary() const {
    auto& i18n = nxui::I18n::instance();
    if (m_builds.empty()) {
        return i18n.tr("dialog.cheats_empty", "No cheats found for this game.");
    }
    const auto* build = currentBuildCheats();
    if (!build || build->cheats.empty()) {
        return i18n.tr("dialog.cheats_empty", "No cheats found for this game.");
    }
    if (m_selected < 0 || m_selected >= static_cast<int>(build->cheats.size())) {
        return m_title;
    }
    const auto& cheat = build->cheats[static_cast<size_t>(m_selected)];
    const std::string state = cheat.enabled
        ? i18n.tr("dialog.cheats_active", "Enabled")
        : i18n.tr("dialog.cheats_disabled", "Disabled");
    return cheat.name + ". " + state + ". " + std::to_string(cheat.lines.size()) + " " +
           i18n.tr("dialog.cheats_opcodes", "lines");
}

bool GameCheatsScreen::handleCustomTouch(nxui::Input& input, const nxui::Rect&, const nxui::Rect&,
                                         const nxui::Rect&) {
    const float x = input.touchX(), y = input.touchY();
    auto targetAt = [&](float tx, float ty) -> dossier::Target {
        if (m_hitToggleAll.width > 0.f && m_hitToggleAll.contains(tx, ty)) return {1, 0};
        for (const auto& [index, rect] : m_hitRows)
            if (rect.contains(tx, ty)) return {2, index};
        return {};
    };
    const std::uint64_t revision = static_cast<std::uint64_t>(m_currentBuild) * 4096u
        + static_cast<std::uint64_t>(currentCheatsCount());
    if (input.touchDown()) {
        m_ignoreInitialTouchRelease = false;
        m_gesture.down(targetAt(x, y), x, y, revision);
        return true;
    }
    if (input.isTouching() && m_gesture.armed()) { m_gesture.move(x, y); return true; }
    if (input.touchUp() && m_gesture.armed()) {
        const auto t = m_gesture.up(targetAt(x, y), x, y, revision, m_ignoreInitialTouchRelease);
        m_ignoreInitialTouchRelease = false;
        if (t.kind == 1) toggleAll();
        else if (t.kind == 2 && t.index >= 0 && t.index < currentCheatsCount()) {
            const bool again = t.index == m_selected;
            m_selected = t.index;
            if (again) toggleCurrent();
            else if (m_navSfxCb) m_navSfxCb();
        }
        return true;
    }
    return false;
}

void GameCheatsScreen::drawCustomContent(nxui::Renderer& ren, const nxui::Rect& panel,
                                         const nxui::Rect&, float opacity) {
    if (!m_theme || !m_font || !m_smallFont) return;
    auto& tr = nxui::I18n::instance();
    childpaint::CheatsInput<nxui::Texture> in;
    in.panel = panel;
    in.opacity = opacity;
    in.cursor = m_theme->cursorNormal;
    in.border = m_theme->panelBorder;
    in.hero = m_backdrop ? m_backdrop() : nullptr;
    in.heading = tr.tr("dialog.cheats_title", "Cheats");
    in.gameTitle = m_title;
    in.buildLabel = tr.tr("dialog.cheats_build_id", "Build");
    in.activeLabel = tr.tr("dialog.cheats_active_summary", "active");
    in.onText = tr.tr("dialog.cheats_on", "ON");
    in.offText = tr.tr("dialog.cheats_off", "OFF");
    in.masterLabel = tr.tr("dialog.cheats_master", "Master Code");
    in.detailsTitle = tr.tr("dialog.cheats_selected", "Selected cheat");
    in.previewTitle = tr.tr("dialog.cheats_preview", "Opcode Preview");
    in.emptyText = tr.tr("dialog.cheats_empty", "No cheats found for this game.");
    in.emptyPath = fmt::format("{} sdmc:/atmosphere/contents/{:016X}/cheats/<buildId>.txt",
                               tr.tr("dialog.cheats_empty_path", "Place Atmosphere cheat files in:"), m_titleId);
    in.toggleAllLabel = tr.tr("dialog.cheats_toggle_all", "Toggle all");
    in.buildHint = "L / R  " + tr.tr("dialog.cheats_build_switch", "Build");
    in.previewMore = "...";
    in.buildIndex = m_currentBuild;
    in.buildCount = static_cast<int>(m_builds.size());
    if (const auto* build = currentBuildCheats()) {
        in.buildId = build->buildId;
        const std::string lines = tr.tr("dialog.cheats_opcodes", "lines");
        for (const auto& c : build->cheats)
            in.rows.push_back({c.name, std::to_string(c.lines.size()) + " " + lines, c.enabled, c.isMaster});
        in.selected = std::clamp(m_selected, 0, std::max(0, static_cast<int>(build->cheats.size()) - 1));
        if (!build->cheats.empty()) {
            const auto& cur = build->cheats[static_cast<size_t>(in.selected)];
            in.previewTotal = static_cast<int>(cur.lines.size());
            in.previewLines = cur.lines;
        }
    }
    const auto out = childpaint::paintCheats(ren, m_font, m_smallFont, in);
    m_hitRows = out.rows;
    m_hitToggleAll = in.rows.empty() ? nxui::Rect{0.f, 0.f, 0.f, 0.f} : out.primary;
}