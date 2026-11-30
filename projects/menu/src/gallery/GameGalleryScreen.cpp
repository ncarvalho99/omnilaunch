#include "GameGalleryScreen.hpp"
#include "GameArtworkStore.hpp"
#include "GalleryPreviewRetention.hpp"
#include "details/ChildPaint.hpp"

#include "core/DebugLog.hpp"
#include "themeshop/ThemeHttp.hpp"

#include <nxui/core/GpuDevice.hpp>
#include <nxui/core/I18n.hpp>
#include <nxui/core/Renderer.hpp>
#include <nxui/core/ThreadPool.hpp>

#include <algorithm>
#include <chrono>

namespace {

constexpr const char* kGridDimensions[] = {
    "600x900", "342x482", "660x930", "512x512", "1024x1024", "460x215", "920x430",
};
constexpr int kGridDimensionCount = sizeof(kGridDimensions) / sizeof(kGridDimensions[0]);
constexpr const char* kHeroDimensions[] = {"1920x620", "3840x1240", "1600x650"};
constexpr int kHeroDimensionCount = sizeof(kHeroDimensions) / sizeof(kHeroDimensions[0]);

[[maybe_unused]] const char* phaseLabel(GameGalleryClient::Phase phase) {
    switch (phase) {
        case GameGalleryClient::Phase::Loading: return "dialog.gallery_loading";
        case GameGalleryClient::Phase::Failed: return "dialog.gallery_error";
        case GameGalleryClient::Phase::Ready: return "dialog.gallery_empty";
        case GameGalleryClient::Phase::Idle: return "dialog.gallery_loading";
    }
    return "dialog.gallery_loading";
}

} // namespace

GameGalleryScreen::GameGalleryScreen()
    : TabbedOverlayScreen(ScreenMode::GameOptions) {
    setPinBottomTabEnabled(false);
}

void GameGalleryScreen::openForGame(std::uint64_t titleId, std::string title, int category) {
    m_applyIntent.cancel();
    m_zone = Zone::Strip;
    m_panelFocus = 0;
    m_touchGesture.cancel();
    m_titleId = titleId;
    m_title = std::move(title);
    m_selected = 0;
    m_page = 0;
    m_fullscreen = false;
    m_seenRevision = 0;
    m_seenTab = -1;
    clearPreviews();
    m_snapshot = {};
    show();
    // show() resets the tab; apply the requested category afterwards.
    m_tabIndex = category == 1 ? 1 : 0;
    // show() rebuilds the base action map. Add Gallery's Plus action only
    // afterwards; registering it in the constructor made the visible hint a
    // promise with no live callback.
    addAction(static_cast<uint64_t>(nxui::Button::Plus), [this]() {
        requestApplySelected();
    });
    addAction(static_cast<uint64_t>(nxui::Button::Minus), [this]() {
        requestResetArtwork();
    });
    m_focusArea = FocusArea::Content;
    refreshArtworkState();
    refreshCategory();
}

void GameGalleryScreen::buildTabs() {
    auto& i18n = nxui::I18n::instance();
    m_tabs.clear();
    m_tabs.push_back({i18n.tr("dialog.gallery_grids", "Covers / Grids"), {}});
    m_tabs.push_back({i18n.tr("dialog.gallery_heroes", "Backgrounds / Heroes"), {}});
}

void GameGalleryScreen::refreshCategory() {
    m_applyIntent.cancel();
    m_touchGesture.cancel();
    m_seenTab = m_tabIndex;
    m_selected = 0;
    m_page = 0;
    m_fullscreen = false;
    m_zone = m_zone == Zone::Tabs ? Zone::Tabs : Zone::Strip;
    refreshArtworkState();
    clearPreviews();
    m_snapshot = {};
    if (!m_pool || m_title.empty()) return;
    m_snapshot.phase = GameGalleryClient::Phase::Loading;
    m_client.load(*m_pool, m_title, m_tabIndex == 0
        ? GameGalleryClient::Category::Grids : GameGalleryClient::Category::Heroes,
        currentDimensions(), m_titleId);
}

std::string GameGalleryScreen::currentDimensions() const {
    if (m_tabIndex == 0)
        return kGridDimensions[std::clamp(m_gridDimensionIndex, 0, kGridDimensionCount - 1)];
    return kHeroDimensions[std::clamp(m_heroDimensionIndex, 0, kHeroDimensionCount - 1)];
}

void GameGalleryScreen::cycleDimensions() {
    if (m_tabIndex == 0)
        m_gridDimensionIndex = (m_gridDimensionIndex + 1) % kGridDimensionCount;
    else
        m_heroDimensionIndex = (m_heroDimensionIndex + 1) % kHeroDimensionCount;
    DebugLog::log("[gallery] dimensions changed category=%s dimensions=%s",
                  m_tabIndex == 0 ? "cover" : "background", currentDimensions().c_str());
    refreshCategory();
    if (m_navSfxCb) m_navSfxCb();
}

void GameGalleryScreen::clearPreviews() {
    if (m_gpu && !m_previews.empty())
        m_gpu->waitIdle();
    m_previews.clear();
}

gallery::ApplyKey GameGalleryScreen::selectedApplyKey() const {
    if (m_snapshot.phase != GameGalleryClient::Phase::Ready || m_selected < 0
        || m_selected >= static_cast<int>(m_snapshot.assets.size())) return {};
    const auto& asset = m_snapshot.assets[static_cast<size_t>(m_selected)];
    return {m_titleId, static_cast<int>(m_snapshot.category), asset.id, asset.url};
}

void GameGalleryScreen::requestApplySelected() {
    if (!m_active || m_animating || !m_applyArtworkCb || !m_pool || !m_pool->acceptingTasks()) return;
    const auto key = selectedApplyKey();
    if (m_seenTab != m_tabIndex || key.category != m_tabIndex) return;
    if (const auto stale = m_previews.find(key.url); stale != m_previews.end()) {
        // A failed original stays Failed forever inside queuePreview, so an explicit retry
        // drops the slot first. Loading/Downloaded/Ready slots are kept.
        bool failed;
        { std::lock_guard<std::mutex> lock(stale->second->mutex); failed = stale->second->phase == PreviewPhase::Failed; }
        if (failed) m_previews.erase(stale);
    }
    if (!m_applyIntent.request(key)) return;
    requestToast(nxui::I18n::instance().tr("dialog.gallery_wait_download",
                                          "Wait for the image to finish loading."));
    progressApply();
}

void GameGalleryScreen::progressApply() {
    if (!m_applyIntent.pending()) return;
    const auto key = selectedApplyKey();
    if (m_seenTab != m_tabIndex || key.category != m_tabIndex) { m_applyIntent.cancel(); return; }
    m_applyIntent.cancelUnless(key);
    if (!m_applyIntent.pending()) return;
    queuePreview(key.url, 1024);
    const auto it = m_previews.find(key.url);
    if (it == m_previews.end()) return;
    std::shared_ptr<const std::vector<std::uint8_t>> bytes;
    bool failed = false;
    {
        std::lock_guard<std::mutex> lock(it->second->mutex);
        failed = it->second->phase == PreviewPhase::Failed;
        if ((it->second->phase == PreviewPhase::Downloaded || it->second->phase == PreviewPhase::Ready)
            && !it->second->bytes.empty())
            bytes = std::make_shared<const std::vector<std::uint8_t>>(it->second->bytes);
    }
    if (failed) {
        m_applyIntent.cancel();
        requestToast(nxui::I18n::instance().tr("dialog.gallery_error", "Artwork could not be loaded."));
        return;
    }
    if (m_animating || !m_showing || !bytes || !m_applyIntent.take(key)) return;
    const auto asset = m_snapshot.assets[static_cast<size_t>(m_selected)];
    m_applyArtworkCb(m_titleId, m_title, m_snapshot.category, asset, std::move(bytes));
}

void GameGalleryScreen::requestResetArtwork() {
    m_applyIntent.cancel();
    if (!m_active || m_animating || !m_resetArtworkCb || m_titleId == 0)
        return;
    DebugLog::log("[gallery] restore requested category=%s",
                  m_tabIndex == 0 ? "cover" : "background");
    m_resetArtworkCb(m_titleId, m_title, m_tabIndex == 0
        ? GameGalleryClient::Category::Grids : GameGalleryClient::Category::Heroes);
}

int GameGalleryScreen::visibleStart() const {
    return m_page * kPerPage;
}

int GameGalleryScreen::visibleEnd() const {
    return std::min((int)m_snapshot.assets.size(), visibleStart() + kPerPage);
}

void GameGalleryScreen::clampSelection() {
    if (m_snapshot.assets.empty()) {
        m_selected = 0;
        m_page = 0;
        return;
    }
    m_selected = std::clamp(m_selected, 0, (int)m_snapshot.assets.size() - 1);
    m_page = std::clamp(m_page, 0, ((int)m_snapshot.assets.size() - 1) / kPerPage);
    if (m_selected < visibleStart() || m_selected >= visibleEnd())
        m_page = m_selected / kPerPage;
}

void GameGalleryScreen::queuePreview(const std::string& url, int maxSide) {
    if (!m_pool || url.empty()) return;
    auto& slot = m_previews[url];
    if (!slot) slot = std::make_shared<PreviewState>();

    int active = 0;
    for (const auto& entry : m_previews) {
        std::lock_guard<std::mutex> lock(entry.second->mutex);
        if (entry.second->phase == PreviewPhase::Loading) ++active;
    }

    {
        std::lock_guard<std::mutex> lock(slot->mutex);
        if (slot->phase == PreviewPhase::Ready || slot->phase == PreviewPhase::Downloaded ||
            slot->phase == PreviewPhase::Loading || slot->phase == PreviewPhase::Failed)
            return;
        if (active >= 3) return;
        slot->phase = PreviewPhase::Loading;
    }

    std::weak_ptr<PreviewState> weakSlot = slot;
    slot->future = m_pool->submit([weakSlot, url, maxSide]() {
        try {
            if (weakSlot.expired()) return;
            auto bytes = themeshop::http::getBytes(url);
            if (weakSlot.expired()) return;
            auto decoded = nxui::Texture::decodeMemory(bytes.data(), bytes.size(), maxSide);
            auto state = weakSlot.lock();
            if (!state) return;
            std::lock_guard<std::mutex> lock(state->mutex);
            if (decoded.valid()) {
                state->bytes = std::move(bytes);
                state->decoded = std::move(decoded);
                state->phase = PreviewPhase::Downloaded;
            } else {
                state->bytes.clear();
                state->phase = PreviewPhase::Failed;
            }
        } catch (...) {
            if (auto state = weakSlot.lock()) {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->bytes.clear();
                state->phase = PreviewPhase::Failed;
            }
        }
    });
}

void GameGalleryScreen::syncPreviewUploads() {
    if (!m_gpu || !m_renderer) return;
    int uploads = 0;
    for (auto& entry : m_previews) {
        auto& state = entry.second;
        if (state->future.valid() && state->future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try { state->future.get(); }
            catch (...) {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->phase = PreviewPhase::Failed;
            }
        }
        nxui::DecodedImage decoded;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (uploads >= 1 || state->phase != PreviewPhase::Downloaded) continue;
            decoded = std::move(state->decoded);
        }
        if (!decoded.valid()) continue;
        ++uploads;
        nxui::Texture texture;
        const bool ok = texture.loadFromDecoded(*m_gpu, *m_renderer, decoded);
        std::lock_guard<std::mutex> lock(state->mutex);
        if (ok) {
            state->texture = std::move(texture);
            state->phase = PreviewPhase::Ready;
        } else {
            state->bytes.clear();
            state->phase = PreviewPhase::Failed;
        }
    }
}

const nxui::Texture* GameGalleryScreen::previewTexture(const std::string& url) const {
    auto it = m_previews.find(url);
    if (it == m_previews.end()) return nullptr;
    std::lock_guard<std::mutex> lock(it->second->mutex);
    return it->second->phase == PreviewPhase::Ready && it->second->texture.valid()
        ? &it->second->texture : nullptr;
}

GameGalleryScreen::PreviewPhase GameGalleryScreen::previewPhase(const std::string& url) const {
    auto it = m_previews.find(url);
    if (it == m_previews.end()) return PreviewPhase::Idle;
    std::lock_guard<std::mutex> lock(it->second->mutex);
    return it->second->phase;
}

nxui::Rect GameGalleryScreen::fitTexture(const nxui::Rect& rect, const nxui::Texture& texture) {
    const float scale = std::min(rect.width / (float)texture.width(), rect.height / (float)texture.height());
    const float width = texture.width() * scale;
    const float height = texture.height() * scale;
    return {rect.x + (rect.width - width) * 0.5f, rect.y + (rect.height - height) * 0.5f, width, height};
}

void GameGalleryScreen::updateCustomContent(float) {
    if (!m_showing) {
        m_applyIntent.cancel();
        m_touchGesture.cancel();
        m_fullscreen = false;
        return;
    }
    if (m_seenTab != m_tabIndex)
        refreshCategory();

    const auto next = m_client.snapshot();
    if (next.revision != m_seenRevision) {
        m_seenRevision = next.revision;
        m_snapshot = next;
        m_selected = 0;
        m_page = 0;
        clearPreviews();
    } else {
        m_snapshot = next;
    }
    clampSelection();

    // Retire textures from pages no longer visible. Texture destruction defers GPU
    // resource release; workers hold weak slots and discard abandoned results.
    std::vector<std::string> visible;
    std::string selectedOriginal;
    if (m_snapshot.phase == GameGalleryClient::Phase::Ready && !m_snapshot.assets.empty()) {
        for (int i = visibleStart(); i < visibleEnd(); ++i)
            visible.push_back(m_snapshot.assets[static_cast<size_t>(i)].thumb);
        selectedOriginal = m_snapshot.assets[static_cast<size_t>(m_selected)].url;
    }
    for (auto it = m_previews.begin(); it != m_previews.end();) {
        bool loading;
        {
            std::lock_guard<std::mutex> lock(it->second->mutex);
            loading = it->second->phase == PreviewPhase::Loading;
        }
        if (!gallery::retainPreview(it->first, visible, selectedOriginal, loading))
            it = m_previews.erase(it);
        else
            ++it;
    }

    if (m_snapshot.phase == GameGalleryClient::Phase::Ready) {
        for (int i = visibleStart(); i < visibleEnd(); ++i)
            queuePreview(m_snapshot.assets[(size_t)i].thumb, 512);
        if (m_fullscreen && !m_snapshot.assets.empty())
            queuePreview(m_snapshot.assets[(size_t)m_selected].url, 1024);
    }
    progressApply();
    syncPreviewUploads();
}

void GameGalleryScreen::refreshArtworkState() {
    if (m_titleId == 0) { m_customCover = m_customBackground = false; return; }
    m_customCover = !gallery::GameArtworkStore::pathFor(m_titleId, gallery::ArtworkKind::Cover).empty();
    m_customBackground = !gallery::GameArtworkStore::pathFor(m_titleId, gallery::ArtworkKind::Background).empty();
    if (m_zone == Zone::Panel && m_panelFocus == 2 && !currentCategoryCustom()) m_panelFocus = 1;
}

bool GameGalleryScreen::currentCategoryCustom() const {
    return m_tabIndex == 0 ? m_customCover : m_customBackground;
}

bool GameGalleryScreen::hasSelection() const {
    return m_snapshot.phase == GameGalleryClient::Phase::Ready && m_selected >= 0
        && m_selected < static_cast<int>(m_snapshot.assets.size());
}

void GameGalleryScreen::setZone(Zone zone) {
    if (zone == m_zone) return;
    m_zone = zone;
    if (m_navSfxCb) m_navSfxCb();
}

// Interaction model: highlighting a thumbnail selects it (the large preview
// follows). A on a thumbnail moves focus to the visible apply button, so
// "A, A" applies; the shortcut + applies from anywhere, - restores.
bool GameGalleryScreen::handleCustomPressA() {
    if (m_fullscreen) { m_fullscreen = false; return true; }
    switch (m_zone) {
    case Zone::Tabs:
        setZone(Zone::Strip);
        return true;
    case Zone::Strip:
        if (hasSelection()) { m_panelFocus = 0; setZone(Zone::Panel); }
        return true;
    case Zone::Panel:
        if (m_panelFocus == 0) requestApplySelected();
        else if (m_panelFocus == 1 && hasSelection()) {
            m_fullscreen = true;
            queuePreview(m_snapshot.assets[static_cast<size_t>(m_selected)].url, 1024);
            if (m_activateSfxCb) m_activateSfxCb();
        } else if (m_panelFocus == 2 && currentCategoryCustom()) requestResetArtwork();
        return true;
    }
    return true;
}

bool GameGalleryScreen::handleCustomPressB() {
    if (m_applyIntent.pending()) {
        m_applyIntent.cancel();
        return true;
    }
    if (m_fullscreen) {
        m_fullscreen = false;
        return true;
    }
    hide();
    return true;
}

bool GameGalleryScreen::handleCustomPressX() {
    if (m_fullscreen)
        return false;
    cycleDimensions();
    return true;
}

bool GameGalleryScreen::handleCustomNavUp() {
    if (m_fullscreen) return true;
    switch (m_zone) {
    case Zone::Strip: setZone(Zone::Tabs); break;
    case Zone::Panel:
        if (m_panelFocus > 0) { --m_panelFocus; if (m_navSfxCb) m_navSfxCb(); }
        else setZone(Zone::Tabs);
        break;
    case Zone::Tabs: break;
    }
    return true;
}

bool GameGalleryScreen::handleCustomNavDown() {
    if (m_fullscreen) return true;
    switch (m_zone) {
    case Zone::Tabs: setZone(Zone::Strip); break;
    case Zone::Strip: if (hasSelection()) { m_panelFocus = 0; setZone(Zone::Panel); } break;
    case Zone::Panel: {
        const int last = currentCategoryCustom() ? 2 : 1;
        if (m_panelFocus < last) { ++m_panelFocus; if (m_navSfxCb) m_navSfxCb(); }
        break;
    }
    }
    return true;
}

bool GameGalleryScreen::handleCustomNavLeft() {
    if (m_fullscreen) return true;
    switch (m_zone) {
    case Zone::Tabs:
        if (m_tabIndex > 0) { m_tabIndex = 0; if (m_navSfxCb) m_navSfxCb(); }
        break;
    case Zone::Strip:
        if (m_selected > 0) { --m_selected; clampSelection(); m_applyIntent.cancel(); }
        break;
    case Zone::Panel: setZone(Zone::Strip); break;
    }
    return true;
}

bool GameGalleryScreen::handleCustomNavRight() {
    if (m_fullscreen) return true;
    switch (m_zone) {
    case Zone::Tabs:
        if (m_tabIndex < 1) { m_tabIndex = 1; if (m_navSfxCb) m_navSfxCb(); }
        break;
    case Zone::Strip:
        if (m_selected + 1 < static_cast<int>(m_snapshot.assets.size())) {
            ++m_selected; clampSelection(); m_applyIntent.cancel();
        } else if (hasSelection()) { m_panelFocus = 0; setZone(Zone::Panel); }
        break;
    case Zone::Panel: break;
    }
    return true;
}

bool GameGalleryScreen::handleCustomTouch(nxui::Input& input, const nxui::Rect&,
                                          const nxui::Rect&, const nxui::Rect&) {
    if (m_fullscreen) {
        // A simple tap is the touch equivalent of B from full-screen preview.
        if (input.touchUp()) m_fullscreen = false;
        return input.isTouching() || input.touchDown() || input.touchUp();
    }
    const float x = input.touchX(), y = input.touchY();
    auto targetAt = [&](float tx, float ty) -> dossier::Target {
        for (int i = 0; i < 2; ++i)
            if (m_hitTabs[i].contains(tx, ty)) return {1, i};
        if (m_hitApply.width > 0.f && m_hitApply.contains(tx, ty)) return {3, 0};
        if (m_hitPreview.width > 0.f && m_hitPreview.contains(tx, ty)) return {3, 1};
        if (m_hitRestore.width > 0.f && currentCategoryCustom() && m_hitRestore.contains(tx, ty)) return {3, 2};
        for (int i = 0; i < static_cast<int>(m_hitThumbs.size()); ++i)
            if (m_hitThumbs[static_cast<size_t>(i)].contains(tx, ty)) return {2, visibleStart() + i};
        return {};
    };
    if (input.touchDown()) {
        m_ignoreInitialTouchRelease = false;
        m_touchGesture.down(targetAt(x, y), x, y, m_seenRevision);
        return true;
    }
    if (input.isTouching() && m_touchGesture.armed()) { m_touchGesture.move(x, y); return true; }
    if (input.touchUp() && m_touchGesture.armed()) {
        const auto t = m_touchGesture.up(targetAt(x, y), x, y, m_seenRevision, m_ignoreInitialTouchRelease);
        m_ignoreInitialTouchRelease = false;
        if (t.kind == 1) {
            m_tabIndex = t.index;
            m_zone = Zone::Tabs;
            if (m_navSfxCb) m_navSfxCb();
        } else if (t.kind == 2 && t.index >= 0 && t.index < static_cast<int>(m_snapshot.assets.size())) {
            m_selected = t.index;
            m_zone = Zone::Strip;
            m_applyIntent.cancel();
            if (m_navSfxCb) m_navSfxCb();
        } else if (t.kind == 3) {
            m_zone = Zone::Panel;
            m_panelFocus = t.index;
            handleCustomPressA();
        }
        return true;
    }
    return false;
}

std::string GameGalleryScreen::currentAccessibilitySummary() const {
    auto& i18n = nxui::I18n::instance();
    if (m_fullscreen) return i18n.tr("dialog.gallery_fullscreen", "Fullscreen preview. Press B to return.");
    if (m_zone == Zone::Tabs)
        return m_tabIndex == 0 ? i18n.tr("dialog.gallery_covers_label", "Game covers")
                               : i18n.tr("dialog.gallery_backgrounds_label", "Game backgrounds");
    if (m_zone == Zone::Panel) {
        if (m_panelFocus == 0)
            return m_tabIndex == 0 ? i18n.tr("dialog.gallery_apply_cover_button", "Use as game cover")
                                   : i18n.tr("dialog.gallery_apply_background_button", "Use as game background");
        return m_panelFocus == 1 ? i18n.tr("dialog.gallery_preview_fullscreen", "Preview fullscreen")
                                 : i18n.tr("dialog.gallery_restore", "Restore default");
    }
    if (m_snapshot.phase == GameGalleryClient::Phase::Loading)
        return i18n.tr("dialog.gallery_loading", "Loading artwork...");
    if (m_snapshot.phase == GameGalleryClient::Phase::Failed)
        return i18n.tr("dialog.gallery_error", "Artwork could not be loaded.");
    if (m_snapshot.assets.empty())
        return i18n.tr("dialog.gallery_empty", "No compatible artwork was found.");
    return m_snapshot.matchedName + ". " + std::to_string(m_selected + 1) + " "
        + i18n.tr("accessibility.context.of", "of") + " " + std::to_string(m_snapshot.assets.size());
}

void GameGalleryScreen::drawCustomContent(nxui::Renderer& ren, const nxui::Rect& panel,
                                          const nxui::Rect&, float opacity) {
    if (!m_theme || !m_font || !m_smallFont) return;
    m_focusCursor.setOpacity(0.f);
    auto& tr = nxui::I18n::instance();
    const nxui::Texture* hero = m_backdrop ? m_backdrop() : nullptr;

    if (m_fullscreen && hasSelection()) {
        childpaint::backdrop(ren, panel, hero, opacity);
        const auto& asset = m_snapshot.assets[static_cast<size_t>(m_selected)];
        const nxui::Rect box = panel.shrunk(34.f);
        if (const auto* texture = previewTexture(asset.url)) {
            ren.drawTextureRounded(texture, fitTexture(box, *texture), 18.f, nxui::Color::white().withAlpha(opacity));
        } else if (const auto* thumb = previewTexture(asset.thumb)) {
            ren.drawTextureRounded(thumb, fitTexture(box, *thumb), 18.f, nxui::Color::white().withAlpha(opacity));
        }
        if (previewTexture(asset.url) == nullptr)
            ren.drawText(tr.tr("dialog.gallery_loading", "Loading artwork..."), {box.x + 20.f, box.bottom() - 40.f},
                         m_font, m_theme->textPrimary.withAlpha(opacity), 0.8f);
        return;
    }

    childpaint::GalleryInput<nxui::Texture> in;
    in.panel = panel;
    in.opacity = opacity;
    in.cursor = m_theme->cursorNormal;
    in.border = m_theme->panelBorder;
    in.hero = hero;
    in.heading = tr.tr("dialog.gallery_title", "Gallery");
    in.gameTitle = m_title;
    in.coversLabel = tr.tr("dialog.gallery_covers_label", "Game covers");
    in.backgroundsLabel = tr.tr("dialog.gallery_backgrounds_label", "Game backgrounds");
    in.explanation = tr.tr("dialog.gallery_explain", "Covers change the game's tile. Backgrounds change the wide artwork behind it.");
    in.category = m_tabIndex;
    in.tabFocus = m_zone == Zone::Tabs ? m_tabIndex : -1;
    in.stripFocused = m_zone == Zone::Strip;
    in.panelFocus = m_zone == Zone::Panel ? m_panelFocus : -1;
    in.panelTitle = tr.tr("dialog.gallery_customize", "Customize this game");
    in.appliesTo = m_tabIndex == 0 ? tr.tr("dialog.gallery_applies_cover", "Changes the game's cover")
                                   : tr.tr("dialog.gallery_applies_background", "Changes the wide artwork behind the game");
    in.currentLabel = m_tabIndex == 0 ? tr.tr("dialog.gallery_current_cover", "Current cover")
                                      : tr.tr("dialog.gallery_current_background", "Current background");
    in.custom = currentCategoryCustom();
    in.currentValue = in.custom ? tr.tr("dialog.gallery_state_custom", "Custom") : tr.tr("dialog.gallery_state_default", "Default");
    in.dimensionLabel = tr.tr("dialog.gallery_dimension", "Dimensions");
    in.dimensions = currentDimensions() + "   X";
    in.attribution = tr.tr("dialog.gallery_attribution", "Artwork: SteamGridDB");
    in.applyLabel = m_tabIndex == 0 ? tr.tr("dialog.gallery_apply_cover_button", "Use as game cover")
                                    : tr.tr("dialog.gallery_apply_background_button", "Use as game background");
    in.pendingLabel = tr.tr("dialog.gallery_downloading", "Downloading original...");
    in.previewLabel = tr.tr("dialog.gallery_preview_fullscreen", "Preview fullscreen");
    in.restoreLabel = tr.tr("dialog.gallery_restore", "Restore default");
    in.applyEnabled = hasSelection();
    in.applyPending = m_applyIntent.pending();
    in.restoreEnabled = in.custom;

    if (m_snapshot.phase != GameGalleryClient::Phase::Ready || m_snapshot.assets.empty()) {
        in.phaseText = m_snapshot.phase == GameGalleryClient::Phase::Failed ? tr.tr("dialog.gallery_error", "Artwork could not be loaded.")
                     : m_snapshot.phase == GameGalleryClient::Phase::Ready ? tr.tr("dialog.gallery_empty", "No compatible artwork was found.")
                                                                           : tr.tr("dialog.gallery_loading", "Loading artwork...");
    } else {
        for (int i = visibleStart(); i < visibleEnd(); ++i) {
            const auto& asset = m_snapshot.assets[static_cast<size_t>(i)];
            in.thumbs.push_back(previewTexture(asset.thumb));
            in.thumbLoading.push_back(previewPhase(asset.thumb) == PreviewPhase::Loading);
        }
        in.selectedThumb = m_selected - visibleStart();
        const auto& sel = m_snapshot.assets[static_cast<size_t>(m_selected)];
        in.preview = previewTexture(sel.thumb);
        if (!in.preview) in.phaseText = tr.tr("dialog.gallery_loading", "Loading artwork...");
        const std::string by = sel.author.empty() ? sel.style : sel.author;
        if (!by.empty()) in.author = tr.tr("dialog.gallery_by", "by") + " " + by;
        in.positionText = std::to_string(m_selected + 1) + " / " + std::to_string(m_snapshot.assets.size());
        if (sel.width > 0 && sel.height > 0)
            in.dimensions = std::to_string(sel.width) + "x" + std::to_string(sel.height) + "   X";
    }

    const auto out = childpaint::paintGallery(ren, m_font, m_smallFont, in);
    m_hitTabs[0] = out.tabs[0];
    m_hitTabs[1] = out.tabs[1];
    m_hitThumbs = out.thumbs;
    m_hitApply = out.apply;
    m_hitPreview = out.previewBtn;
    m_hitRestore = out.restore;
}