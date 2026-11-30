#include "GameArtworkScreen.hpp"

#include "details/ChildPaint.hpp"
#include "gallery/GameArtworkStore.hpp"

#include <nxui/core/GpuDevice.hpp>
#include <nxui/core/I18n.hpp>
#include <nxui/core/Renderer.hpp>
#include <nxui/core/ThreadPool.hpp>

#include <algorithm>
#include <chrono>

GameArtworkScreen::GameArtworkScreen()
    : TabbedOverlayScreen(ScreenMode::GameOptions) {
}

void GameArtworkScreen::buildTabs() {
    m_tabs.clear();
    m_tabs.push_back({"", {}});
}

void GameArtworkScreen::openForGame(std::uint64_t titleId, std::string title) {
    m_titleId = titleId;
    m_title = std::move(title);
    m_focus = 0;
    m_gesture.cancel();
    m_backgroundTexture = {};
    m_decoded.reset();
    show();
    m_focusArea = FocusArea::Content;
    refresh();
}

void GameArtworkScreen::refresh() {
    ++m_revision;
    m_gesture.cancel();
    m_customCover = m_titleId != 0
        && !gallery::GameArtworkStore::pathFor(m_titleId, gallery::ArtworkKind::Cover).empty();
    const std::string background = m_titleId != 0
        ? gallery::GameArtworkStore::pathFor(m_titleId, gallery::ArtworkKind::Background) : std::string();
    m_customBackground = !background.empty();
    m_backgroundTexture = {};
    m_decoded.reset();
    if (m_customBackground && m_pool) {
        auto state = std::make_shared<Decoded>();
        m_decoded = state;
        state->future = m_pool->submit([state, background]() {
            state->image = nxui::Texture::decodeFile(background, 1280);
        });
    }
    clampFocus();
}

void GameArtworkScreen::clampFocus() {
    if ((m_focus == 1 && !m_customCover) || (m_focus == 3 && !m_customBackground))
        m_focus -= 1;
}

void GameArtworkScreen::updateCustomContent(float) {
    if (!m_showing) {
        m_gesture.cancel();
        // Release the one texture this screen owns as soon as it starts to close.
        if (m_backgroundTexture.valid()) m_backgroundTexture = {};
        m_decoded.reset();
        return;
    }
    if (m_decoded && m_decoded->future.valid()
        && m_decoded->future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try { m_decoded->future.get(); } catch (...) {}
        if (m_gpu && m_renderer && m_decoded->image.valid())
            m_backgroundTexture.loadFromDecoded(*m_gpu, *m_renderer, m_decoded->image);
        m_decoded.reset();
    }
}

void GameArtworkScreen::activate(int index) {
    if (index < 0 || index > 3) return;
    const int category = index / 2;
    const bool restore = index % 2 == 1;
    if (restore && !restoreAvailable(category)) return;
    if (m_activateSfxCb) m_activateSfxCb();
    if (restore) { if (m_restoreCb) m_restoreCb(category); }
    else if (m_changeCb) m_changeCb(category);
}

bool GameArtworkScreen::handleCustomPressA() {
    activate(m_focus);
    return true;
}

bool GameArtworkScreen::handleCustomPressB() {
    hide();
    return true;
}

bool GameArtworkScreen::handleCustomNavUp() {
    if (m_focus % 2 == 1) { --m_focus; if (m_navSfxCb) m_navSfxCb(); }
    return true;
}

bool GameArtworkScreen::handleCustomNavDown() {
    if (m_focus % 2 == 0 && restoreAvailable(m_focus / 2)) { ++m_focus; if (m_navSfxCb) m_navSfxCb(); }
    return true;
}

bool GameArtworkScreen::handleCustomNavLeft() {
    if (m_focus >= 2) {
        m_focus -= 2;
        clampFocus();
        if (m_navSfxCb) m_navSfxCb();
    }
    return true;
}

bool GameArtworkScreen::handleCustomNavRight() {
    if (m_focus < 2) {
        m_focus += 2;
        clampFocus();
        if (m_navSfxCb) m_navSfxCb();
    }
    return true;
}

bool GameArtworkScreen::handleCustomTouch(nxui::Input& input, const nxui::Rect&, const nxui::Rect&,
                                          const nxui::Rect&) {
    const float x = input.touchX(), y = input.touchY();
    auto targetAt = [&](float tx, float ty) -> dossier::Target {
        for (int i = 0; i < 4; ++i) {
            if (i % 2 == 1 && !restoreAvailable(i / 2)) continue;
            if (m_hit[i].width > 0.f && m_hit[i].contains(tx, ty)) return {1, i};
        }
        return {};
    };
    if (input.touchDown()) {
        m_ignoreInitialTouchRelease = false;
        m_gesture.down(targetAt(x, y), x, y, m_revision);
        return true;
    }
    if (input.isTouching() && m_gesture.armed()) { m_gesture.move(x, y); return true; }
    if (input.touchUp() && m_gesture.armed()) {
        const auto t = m_gesture.up(targetAt(x, y), x, y, m_revision, m_ignoreInitialTouchRelease);
        m_ignoreInitialTouchRelease = false;
        if (t.valid()) { m_focus = t.index; activate(t.index); }
        return true;
    }
    return false;
}

std::string GameArtworkScreen::currentAccessibilitySummary() const {
    auto& tr = nxui::I18n::instance();
    const int category = m_focus / 2;
    const bool restore = m_focus % 2 == 1;
    const std::string label = restore
        ? (category == Cover ? tr.tr("dialog.artwork_restore_cover", "Restore default cover")
                             : tr.tr("dialog.artwork_restore_background", "Restore default background"))
        : (category == Cover ? tr.tr("dialog.artwork_change_cover", "Change cover")
                             : tr.tr("dialog.artwork_change_background", "Change background"));
    const bool custom = restoreAvailable(category);
    return label + ". " + (custom ? tr.tr("dialog.gallery_state_custom", "Custom")
                                  : tr.tr("dialog.gallery_state_default", "Default"));
}

void GameArtworkScreen::drawCustomContent(nxui::Renderer& ren, const nxui::Rect& panel,
                                          const nxui::Rect&, float opacity) {
    if (!m_theme || !m_font || !m_smallFont) return;
    auto& tr = nxui::I18n::instance();
    childpaint::ArtworkInput<nxui::Texture> in;
    in.panel = panel;
    in.opacity = opacity;
    in.cursor = m_theme->cursorNormal;
    in.border = m_theme->panelBorder;
    in.hero = m_backdrop ? m_backdrop() : nullptr;
    in.heading = tr.tr("dialog.artwork_title", "Active artwork");
    in.gameTitle = m_title;
    in.coverTitle = tr.tr("dialog.artwork_cover", "Game cover");
    in.backgroundTitle = tr.tr("dialog.artwork_background", "Game background");
    in.defaultLabel = tr.tr("dialog.gallery_state_default", "Default");
    in.customLabel = tr.tr("dialog.gallery_state_custom", "Custom");
    in.noPreview = tr.tr("dialog.artwork_no_preview", "Using the system default");
    in.changeCover = tr.tr("dialog.artwork_change_cover", "Change cover");
    in.restoreCover = tr.tr("dialog.artwork_restore_cover", "Restore default cover");
    in.changeBackground = tr.tr("dialog.artwork_change_background", "Change background");
    in.restoreBackground = tr.tr("dialog.artwork_restore_background", "Restore default background");
    in.cover = m_cover ? m_cover() : nullptr;
    in.background = m_backgroundTexture.valid() ? &m_backgroundTexture : nullptr;
    in.coverCustom = m_customCover;
    in.backgroundCustom = m_customBackground;
    in.focus = m_focus;
    const auto out = childpaint::paintArtwork(ren, m_font, m_smallFont, in);
    for (int i = 0; i < 4; ++i) m_hit[i] = out.buttons[i];
}