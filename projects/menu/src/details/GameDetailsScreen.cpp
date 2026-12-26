#include "GameDetailsScreen.hpp"
#include "DossierLogic.hpp"
#include "DossierPaint.hpp"

#include "themeshop/ThemeHttp.hpp"
#include "core/GridModel.hpp"
#include "core/PlatformCatalog.hpp"
#include "gallery/GameArtworkStore.hpp"
#include "steamgriddb/SteamGridDbManager.hpp"
#include "steamgriddb/ArtworkCache.hpp"

#include <nxui/core/GpuDevice.hpp>
#include <nxui/core/I18n.hpp>
#include <nxui/core/Renderer.hpp>
#include <nxui/core/ThreadPool.hpp>

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <utility>

namespace {

std::string join(const std::vector<std::string>& values, const char* separator = ", ") {
    std::string result;
    for (const auto& value : values) {
        if (value.empty()) continue;
        if (!result.empty()) result += separator;
        result += value;
    }
    return result;
}

std::string metadataPlatformLabel(const std::string& slug) {
    if (slug.empty()) return {};
    auto& i18n = nxui::I18n::instance();
    const auto* p = platform::findBySlug(slug);
    if (p) return i18n.tr(p->i18nKey, p->label);
    return platform::label(slug);
}

std::string hours(float value) {
    if (value <= 0.f) return "—";
    std::ostringstream stream;
    stream << std::fixed << std::setprecision(value < 10.f ? 1 : 0) << value << " h";
    return stream.str();
}

} // namespace

GameDetailsScreen::GameDetailsScreen()
    : TabbedOverlayScreen(ScreenMode::GameOptions) {
}

void GameDetailsScreen::openForGame(std::uint64_t titleId, std::string title,
                                    std::string searchTitle,
                                    std::vector<std::uint8_t> activeCover,
                                    nxui::Texture* liveCover,
                                    std::string displayVersion, std::string modSummary,
                                    std::string playTime, std::string metadataPlatform,
                                    bool isGamePort, bool isFavorite) {
    m_titleId = titleId;
    m_title = std::move(title);
    m_searchTitle = searchTitle.empty() ? m_title : std::move(searchTitle);
    m_metadataPlatform = std::move(metadataPlatform);
    m_isGamePort = isGamePort;
    m_isFavorite = isFavorite;
    m_displayVersion = std::move(displayVersion);
    m_modSummary = std::move(modSummary);
    m_playTime = std::move(playTime);
    m_coverBytes = std::move(activeCover);
    m_coverTexture = {};
    m_heroTexture = {};
    m_logoTexture = {};
    m_logoBounds = {};
    m_localArt.reset();
    m_liveCover = liveCover;
    m_coverUploadPending = !m_coverBytes.empty();
    m_snapshot = {};
    m_seenRevision = 0;
    m_selectedScreenshot = 0;
    m_selectedAction = 0;
    m_summaryScrollLine = 0;
    m_summaryExpanded = false;
    m_focusZone = FocusZone::Actions;
    m_imageExpanded = false;
    m_gesture.cancel();
    clearImages();
    loadLocalArt();
    show();
    // One empty tab reserves the existing left rail for the cover and local
    // facts, while the custom content owns every visible interaction.
    m_tabIndex = 0;
    m_focusArea = FocusArea::Content;
    m_localOnly = m_metadataPlatform.empty();
    if (m_pool && !m_localOnly)
        m_client.load(*m_pool, m_searchTitle, m_metadataPlatform);
    else
        m_client.clear();
}

void GameDetailsScreen::buildTabs() {
    m_tabs.clear();
    m_tabs.push_back({"", {}});
}

void GameDetailsScreen::loadLocalArt() {
    if (!m_pool) return;
    {
        auto state = std::make_shared<LocalArt>();
        m_localArt = state;
        state->future = m_pool->submit([state, titleId = m_titleId]() {
            auto path = gallery::GameArtworkStore::pathFor(titleId, gallery::ArtworkKind::Background);
            if (!path.empty()) state->hero = nxui::Texture::decodeFile(path, 1920);
            if (!state->hero.valid() && SteamGridDbManager::hasArtwork(titleId))
                state->hero = nxui::Texture::decodeFile(SteamGridDbManager::heroPath(titleId), 1920);
            if (SteamGridDbManager::hasArtwork(titleId)) {
                const long long canonicalGameId = SteamGridDbManager::resolvedGameId(titleId);
                if (SteamGridDbManager::isLogoValidForGame(titleId, canonicalGameId)) {
                    const std::string lpath = SteamGridDbManager::logoPath(titleId);
                    auto cached = steamgriddb::artwork::decode(lpath, 640, 180, false);
                    if (!cached.rgba.empty() && cached.width > 0 && cached.height > 0) {
                        state->logo.rgba = std::move(cached.rgba);
                        state->logo.width = cached.width;
                        state->logo.height = cached.height;
                        state->logo.status = nxui::DecodeStatus::Ok;
                    } else {
                        state->logo = nxui::Texture::decodeFile(lpath, 640);
                    }
                    if (state->logo.valid()) {
                        const auto b = dossier::alphaBounds(state->logo.rgba.data(), state->logo.width, state->logo.height);
                        if (b.valid) state->logoBounds = {(float)b.x, (float)b.y, (float)b.w, (float)b.h};
                    }
                }
            }
        });
    }
}

void GameDetailsScreen::onHide() {
    clearImages();
    m_heroTexture = {};
    m_logoTexture = {};
    m_localArt.reset();
}

void GameDetailsScreen::resumeFromChild() {
    loadLocalArt();
    show();
    m_tabIndex = 0;
    m_focusArea = FocusArea::Content;
    m_focusZone = FocusZone::Actions;
    m_selectedAction = 0;
    m_gesture.cancel();
}

void GameDetailsScreen::updateSearchTitle(std::string searchTitle) {
    m_searchTitle = searchTitle.empty() ? m_title : std::move(searchTitle);
    m_snapshot = {};
    m_seenRevision = 0;
    m_localOnly = m_metadataPlatform.empty();
    if (m_pool && !m_localOnly)
        m_client.load(*m_pool, m_searchTitle, m_metadataPlatform);
    else
        m_client.clear();
}

void GameDetailsScreen::clearImages() {
    for (const auto& [_, state] : m_images)
        state->cancelled.store(true);
    if (m_gpu && !m_images.empty())
        m_gpu->waitIdle();
    m_images.clear();
}

void GameDetailsScreen::queueImage(const std::string& url, int maxSide) {
    if (!m_pool || url.empty()) return;
    const auto existing = m_images.find(url);
    if (existing == m_images.end()) {
        // Bound queued downloads plus decoded images waiting for upload. Ready
        // textures and failures do not consume a worker/decoded-image slot.
        constexpr std::size_t kMaxPendingImages = 4;
        std::size_t pending = 0;
        for (const auto& [_, state] : m_images) {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->phase == ImagePhase::Loading || state->phase == ImagePhase::Downloaded)
                ++pending;
        }
        if (pending >= kMaxPendingImages) return;
    }
    auto& slot = m_images[url];
    if (!slot) slot = std::make_shared<ImageState>();
    {
        std::lock_guard<std::mutex> lock(slot->mutex);
        if (slot->phase != ImagePhase::Idle) return;
        slot->phase = ImagePhase::Loading;
    }
    slot->future = m_pool->submit([slot, url, maxSide]() {
        try {
            if (slot->cancelled.load()) return;
            themeshop::http::ThreadCancelGuard cancelGuard(&slot->cancelled);
            const auto bytes = themeshop::http::getBytes(url);
            if (slot->cancelled.load()) return;
            auto decoded = bytes.empty() ? nxui::DecodedImage{}
                : nxui::Texture::decodeMemory(bytes.data(), bytes.size(), maxSide);
            if (slot->cancelled.load()) return;
            std::lock_guard<std::mutex> lock(slot->mutex);
            if (slot->cancelled.load()) return;
            slot->decoded = std::move(decoded);
            slot->phase = slot->decoded.valid() ? ImagePhase::Downloaded : ImagePhase::Failed;
        } catch (...) {
            std::lock_guard<std::mutex> lock(slot->mutex);
            slot->decoded = {};
            slot->phase = ImagePhase::Failed;
        }
    });
}

void GameDetailsScreen::syncImageUploads() {
    if (!m_gpu || !m_renderer) return;
    int uploads = 0;
    for (auto& [_, state] : m_images) {
        if (state->future.valid() && state->future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try { state->future.get(); }
            catch (...) {
                std::lock_guard<std::mutex> lock(state->mutex);
                if (state->phase == ImagePhase::Loading) state->phase = ImagePhase::Failed;
            }
        }
        nxui::DecodedImage decoded;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (uploads >= 1 || state->phase != ImagePhase::Downloaded) continue;
            decoded = std::move(state->decoded);
        }
        if (!decoded.valid()) continue;
        ++uploads;
        nxui::Texture texture;
        const bool ok = texture.loadFromDecoded(*m_gpu, *m_renderer, decoded);
        std::lock_guard<std::mutex> lock(state->mutex);
        if (ok) {
            state->texture = std::move(texture);
            state->phase = ImagePhase::Ready;
        } else {
            if (nxui::isResourcePressure(texture.lastLoadStatus())) {
                // Transient pressure: retain decoded image for bounded retry instead of permanently failing
                state->decoded = std::move(decoded);
                state->phase = ImagePhase::Downloaded;
            } else {
                state->phase = ImagePhase::Failed;
            }
        }
    }
}

const nxui::Texture* GameDetailsScreen::imageTexture(const std::string& url) const {
    const auto it = m_images.find(url);
    if (it == m_images.end()) return nullptr;
    std::lock_guard<std::mutex> lock(it->second->mutex);
    return it->second->phase == ImagePhase::Ready && it->second->texture.valid()
        ? &it->second->texture : nullptr;
}

GameDetailsScreen::ImagePhase GameDetailsScreen::imagePhase(const std::string& url) const {
    const auto it = m_images.find(url);
    if (it == m_images.end()) return ImagePhase::Idle;
    std::lock_guard<std::mutex> lock(it->second->mutex);
    return it->second->phase;
}

void GameDetailsScreen::syncLocalCover() {
    if (!m_coverUploadPending || !m_gpu || !m_renderer) return;
    m_coverUploadPending = false;
    if (!m_coverBytes.empty()
        && !m_coverTexture.loadFromMemory(*m_gpu, *m_renderer, m_coverBytes.data(), m_coverBytes.size(), 512)) {
        m_coverBytes.clear();
    }
    std::vector<std::uint8_t>().swap(m_coverBytes);
}

void GameDetailsScreen::clampScreenshotSelection() {
    if (m_snapshot.screenshots.empty()) {
        m_selectedScreenshot = 0;
        return;
    }
    m_selectedScreenshot = std::clamp(m_selectedScreenshot, 0, (int)m_snapshot.screenshots.size() - 1);
}

dossier::Availability GameDetailsScreen::focusAvailability() const {
    const bool failed = !m_localOnly && m_snapshot.phase == GameMetadataClient::Phase::Failed;
    return {!m_snapshot.summary.empty() || !m_snapshot.storyline.empty() ||
            !m_snapshot.gameModes.empty() || failed, !m_snapshot.screenshots.empty()};
}

void GameDetailsScreen::updateCustomContent(float) {
    if (!m_showing) {
        m_imageExpanded = false;
        m_gesture.cancel();
        return;
    }
    const auto next = m_client.snapshot();
    if (next.revision != m_seenRevision) {
        m_gesture.cancel();
        m_seenRevision = next.revision;
        m_snapshot = next;
        m_selectedScreenshot = 0;
        m_imageExpanded = false;
        m_summaryExpanded = false;
        m_summaryScrollLine = 0;
        clearImages();
    } else {
        m_snapshot = next;
    }
    clampScreenshotSelection();
    m_focusZone = dossier::normalize(m_focusZone, focusAvailability());
    if (m_focusZone != FocusZone::Summary) m_summaryExpanded = false;
    if (m_localArt) {
        if (!m_localArt->decoded) {
            if (m_localArt->future.valid() &&
                m_localArt->future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                try { m_localArt->future.get(); } catch (...) {}
                m_localArt->decoded = true;
            }
        }
        if (m_localArt->decoded && m_gpu && m_renderer) {
            m_logoBounds = m_localArt->logoBounds;
            bool retryNeeded = false;
            if (!m_localArt->heroLoaded) {
                if (m_localArt->hero.valid()) {
                    nxui::Texture tex;
                    if (tex.loadFromDecoded(*m_gpu, *m_renderer, m_localArt->hero)) {
                        m_heroTexture = std::move(tex);
                        m_localArt->heroLoaded = true;
                    } else if (tex.lastLoadStatus() == nxui::LoadStatus::AllocUnavailable ||
                               tex.lastLoadStatus() == nxui::LoadStatus::BudgetRefused) {
                        retryNeeded = true;
                    } else {
                        m_localArt->heroLoaded = true;
                    }
                } else {
                    m_heroTexture = {};
                    m_localArt->heroLoaded = true;
                }
            }

            if (!m_localArt->logoLoaded) {
                if (m_localArt->logo.valid()) {
                    nxui::Texture tex;
                    if (tex.loadFromDecoded(*m_gpu, *m_renderer, m_localArt->logo)) {
                        m_logoTexture = std::move(tex);
                        m_localArt->logoLoaded = true;
                    } else if (tex.lastLoadStatus() == nxui::LoadStatus::AllocUnavailable ||
                               tex.lastLoadStatus() == nxui::LoadStatus::BudgetRefused) {
                        retryNeeded = true;
                    } else {
                        m_localArt->logoLoaded = true;
                    }
                } else {
                    m_logoTexture = {};
                    m_localArt->logoLoaded = true;
                }
            }

            if (retryNeeded) {
                if (++m_localArt->retryFrames > 60) {
                    m_localArt.reset();
                }
            } else {
                m_localArt.reset();
            }
        }
    }
    syncLocalCover();
    if (m_snapshot.phase == GameMetadataClient::Phase::Ready) {
        // The first screenshot is the stable fallback backdrop even when the
        // thumbnail selection moves beyond the visible prefetch window.
        if (!m_snapshot.screenshots.empty()) queueImage(m_snapshot.screenshots.front(), 1024);
        const int first = std::max(0, m_selectedScreenshot - 3);
        for (int i = first; i < (int)m_snapshot.screenshots.size() && i < first + 4; ++i)
            queueImage(m_snapshot.screenshots[(size_t)i], 1024);
        if (m_imageExpanded && !m_snapshot.screenshots.empty())
            queueImage(m_snapshot.screenshots[(size_t)m_selectedScreenshot], 1280);
    }
    syncImageUploads();
}

bool GameDetailsScreen::handleCustomPressA() {
    if (m_focusZone == FocusZone::Actions) {
        if (m_activateSfxCb) m_activateSfxCb();
        activateAction();
        return true;
    }
    if (m_focusZone == FocusZone::Summary) {
        if (!m_localOnly && m_snapshot.phase == GameMetadataClient::Phase::Failed && m_pool) {
            m_client.load(*m_pool, m_searchTitle, m_metadataPlatform);
            if (m_activateSfxCb) m_activateSfxCb();
        } else if (m_summaryMaxScrollLine > 0) {
            m_summaryExpanded = !m_summaryExpanded;
            if (!m_summaryExpanded) m_summaryScrollLine = 0;
        }
        return true;
    }
    // Only a network failure is worth asking about again. A title the catalogue
    // does not have stays absent, and the service remembers that answer for a
    // day, so retrying it would spend a request to be told the same thing.
    if (!m_localOnly && m_snapshot.phase == GameMetadataClient::Phase::Failed) {
        if (m_pool) m_client.load(*m_pool, m_searchTitle, m_metadataPlatform);
        if (m_activateSfxCb) m_activateSfxCb();
        return true;
    }
    if (m_snapshot.phase != GameMetadataClient::Phase::Ready || m_snapshot.screenshots.empty())
        return true;
    m_imageExpanded = !m_imageExpanded;
    queueImage(m_snapshot.screenshots[(size_t)m_selectedScreenshot], 1280);
    if (m_activateSfxCb) m_activateSfxCb();
    return true;
}

bool GameDetailsScreen::handleCustomPressB() {
    if (m_imageExpanded) {
        m_imageExpanded = false;
        if (m_navSfxCb) m_navSfxCb();
    } else if (m_focusZone == FocusZone::Summary && m_summaryExpanded) {
        m_summaryExpanded = false;
        m_summaryScrollLine = 0;
    } else if (m_focusZone == FocusZone::Summary) {
        m_gesture.cancel();
        m_focusZone = FocusZone::Actions;
        m_summaryScrollLine = 0;
        if (m_navSfxCb) m_navSfxCb();
    } else {
        hide();
    }
    return true;
}

bool GameDetailsScreen::handleCustomNavUp() {
    if (m_imageExpanded) return true;
    if (m_focusZone == FocusZone::Summary && m_summaryExpanded) {
        if (m_summaryScrollLine > 0) --m_summaryScrollLine;
    } else {
        m_focusZone = dossier::step(m_focusZone, focusAvailability(), -1);
        if (m_focusZone != FocusZone::Summary) { m_summaryExpanded = false; m_summaryScrollLine = 0; }
    }
    if (m_navSfxCb) m_navSfxCb();
    return true;
}
bool GameDetailsScreen::handleCustomNavDown() {
    if (m_imageExpanded) return true;
    if (m_focusZone == FocusZone::Summary && m_summaryExpanded) {
        if (m_summaryScrollLine < m_summaryMaxScrollLine) ++m_summaryScrollLine;
    } else {
        m_focusZone = dossier::step(m_focusZone, focusAvailability(), 1);
        if (m_focusZone != FocusZone::Summary) { m_summaryExpanded = false; m_summaryScrollLine = 0; }
    }
    if (m_navSfxCb) m_navSfxCb();
    return true;
}
bool GameDetailsScreen::handleCustomNavLeft() {
    if (m_focusZone == FocusZone::Actions && !m_imageExpanded)
        m_selectedAction = std::max(0, m_selectedAction - 1);
    else if (!m_snapshot.screenshots.empty() && m_focusZone == FocusZone::Screenshots)
        m_selectedScreenshot = (m_selectedScreenshot + (int)m_snapshot.screenshots.size() - 1) % (int)m_snapshot.screenshots.size();
    if (m_navSfxCb) m_navSfxCb();
    return true;
}
bool GameDetailsScreen::handleCustomNavRight() {
    if (m_focusZone == FocusZone::Actions && !m_imageExpanded)
        m_selectedAction = std::min((int)railActions().size() - 1, m_selectedAction + 1);
    else if (!m_snapshot.screenshots.empty() && m_focusZone == FocusZone::Screenshots)
        m_selectedScreenshot = (m_selectedScreenshot + 1) % (int)m_snapshot.screenshots.size();
    if (m_navSfxCb) m_navSfxCb();
    return true;
}

// The labels and what they do, built together. They used to be two lists kept
// in step by hand -- a vector of strings and a switch on the index -- where the
// port branch already made the same index mean two different things, and any
// new action had to be inserted into both in the same place.
std::vector<GameDetailsScreen::RailAction> GameDetailsScreen::railActions() const {
    auto& i18n = nxui::I18n::instance();
    std::vector<RailAction> actions;
    actions.push_back({i18n.tr("dialog.icon_options_gallery", "Gallery"), m_openGalleryCb, dossier::Icon::Gallery});
    actions.push_back({i18n.tr("dialog.customize_active_art", "Active artwork"), m_showArtworkCb, dossier::Icon::Artwork});
    actions.push_back({i18n.tr("dialog.details_manage_mods", "Manage mods"), m_manageModsCb, dossier::Icon::Mods});
    actions.push_back({i18n.tr("dialog.details_cheats", "Cheats"), m_cheatsCb, dossier::Icon::Cheats});
    if (!m_isGamePort) {
        actions.push_back({i18n.tr("dialog.details_rename", "Rename"), m_renameCb, dossier::Icon::Rename});
    }
    if (m_isGamePort) {
        actions.push_back({i18n.tr("dialog.port_options", "Port options"), m_portOptionsCb, dossier::Icon::Port});
    }
    actions.push_back({i18n.tr("dialog.icon_options_delete", "Delete software"), m_deleteSoftwareCb, dossier::Icon::Delete});
    return actions;
}

void GameDetailsScreen::activateAction() {
    const auto actions = railActions();
    if (m_selectedAction < 0 || (std::size_t)m_selectedAction >= actions.size())
        return;
    if (actions[(std::size_t)m_selectedAction].callback)
        actions[(std::size_t)m_selectedAction].callback();
}

std::string GameDetailsScreen::onlineStatusMessage() const {
    auto& i18n = nxui::I18n::instance();
    // A finished search that found nothing used to fall through to the loading
    // text, so a port or homebrew appeared to load for ever. Each outcome now
    // says what actually happened.
    if (m_localOnly || (m_snapshot.phase == GameMetadataClient::Phase::Ready && !m_snapshot.found))
        return i18n.tr("dialog.details_no_online", "This title has no entry in the online catalogue.");
    if (m_snapshot.phase == GameMetadataClient::Phase::Failed) {
        // Distinct causes, distinct messages: an authentication rejection and a rate
        // limit are not "offline", and neither is "this game has no metadata".
        switch (m_snapshot.failure) {
            case metadata::Failure::AuthRejected:
                return i18n.tr("dialog.details_auth_rejected",
                               "This console was not authorised by the online service. Press A to try again later.");
            case metadata::Failure::RateLimited:
                return i18n.tr("dialog.details_rate_limited",
                               "The online service is limiting requests. Please wait a moment, then press A.");
            case metadata::Failure::ServerError:
            case metadata::Failure::Timeout:
                return i18n.tr("dialog.details_service_temporary",
                               "The online service is temporarily unavailable. Press A to try again.");
            default:
                return i18n.tr("dialog.details_offline", "Online details are unavailable.");
        }
    }
    return i18n.tr("dialog.details_loading", "Loading game details...");
}

void GameDetailsScreen::currentAccessibilityParts(std::string& context, std::string& position,
                                                   std::string& summary, bool& forceRepeat) const {
    context.clear();
    position.clear();
    summary = currentAccessibilitySummary();
    forceRepeat = false;
}

std::string GameDetailsScreen::synopsisText() const {
    auto& tr = nxui::I18n::instance();
    const auto parts = dossier::composeSynopsis(m_snapshot.summary, m_snapshot.storyline);
    std::string text = parts.lead;
    if (!parts.story.empty()) {
        if (!text.empty()) text += "  ";
        text += parts.story;
    }
    if (!m_snapshot.gameModes.empty()) {
        if (!text.empty()) text += "  ";
        text += tr.tr("dialog.details_game_modes", "Game modes") + ": " + join(m_snapshot.gameModes);
    }
    if (text.empty()) text = onlineStatusMessage();
    return text;
}

std::string GameDetailsScreen::headingText() const {
    return dossier::displayTitle(m_title, m_snapshot.title);
}

std::string GameDetailsScreen::currentAccessibilitySummary() const {
    auto& i18n = nxui::I18n::instance();
    if (m_imageExpanded)
        return i18n.tr("dialog.details_image_expanded", "Expanded gameplay image. Press B to return.");
    if (m_focusZone == FocusZone::Actions) {
        const auto actions = railActions();
        const std::string title = headingText();
        if (m_selectedAction >= 0 && static_cast<std::size_t>(m_selectedAction) < actions.size())
            return title + ". " + actions[static_cast<std::size_t>(m_selectedAction)].label;
        return title;
    }
    if (m_focusZone == FocusZone::Summary) {
        if (!m_localOnly && m_snapshot.phase == GameMetadataClient::Phase::Failed)
            return onlineStatusMessage();
        return i18n.tr("dialog.details_description", "About this game") + ". " + synopsisText();
    }
    if (m_snapshot.screenshots.empty()) return headingText() + ". " + onlineStatusMessage();
    return headingText() + ". " + std::to_string(m_selectedScreenshot + 1) + " "
        + i18n.tr("accessibility.context.of", "of") + " "
        + std::to_string(m_snapshot.screenshots.size()) + ". "
        + i18n.tr("dialog.details_image_hint", "Press A to expand gameplay image.");
}

const nxui::Texture* GameDetailsScreen::cinematicBackdrop() const {
    if (m_heroTexture.valid()) return &m_heroTexture;
    if (!m_snapshot.screenshots.empty()) {
        const auto* first = imageTexture(m_snapshot.screenshots.front());
        if (first && dossier::isBackdropAspect(first->width(), first->height())) return first;
    }
    return nullptr;
}

const nxui::Texture* GameDetailsScreen::currentCoverTexture() const {
    if (m_coverTexture.valid()) return &m_coverTexture;
    return m_liveCover && m_liveCover->valid() ? m_liveCover : nullptr;
}

void GameDetailsScreen::drawCustomContent(nxui::Renderer& ren, const nxui::Rect& panel,
                                          const nxui::Rect&, float opacity) {
    if (!m_theme || !m_font || !m_smallFont) return;
    auto& tr = nxui::I18n::instance();
    dossier::PaintInput<nxui::Texture> in;
    in.panel = panel;
    in.opacity = opacity;
    in.cursor = m_theme->cursorNormal;
    in.border = m_theme->panelBorder;

    // Backdrop: hero, else a wide first screenshot. Portrait art is contained.
    in.hero = m_heroTexture.valid() ? &m_heroTexture : nullptr;
    if (!in.hero && !m_snapshot.screenshots.empty()) {
        const auto* first = imageTexture(m_snapshot.screenshots.front());
        if (first && dossier::isBackdropAspect(first->width(), first->height())) in.hero = first;
    }
    in.cover = m_coverTexture.valid() ? &m_coverTexture
        : (m_liveCover && m_liveCover->valid() ? m_liveCover : nullptr);
    in.logo = m_logoTexture.valid() ? &m_logoTexture : nullptr;
    in.logoBounds = m_logoBounds;
    in.title = headingText();
    in.favorite = m_isFavorite;

    std::string meta = join(m_snapshot.publishers);
    if (!m_snapshot.releaseDate.empty()) { if (!meta.empty()) meta += "  ·  "; meta += m_snapshot.releaseDate.substr(0, 4); }
    if (!m_metadataPlatform.empty()) { if (!meta.empty()) meta += "  ·  "; meta += metadataPlatformLabel(m_metadataPlatform); }
    in.meta = meta;
    in.metascore = m_snapshot.metascore;
    in.metascoreLabel = "Metascore";
    if (m_snapshot.userscore >= 0.f) {
        std::ostringstream userScore;
        userScore << std::fixed << std::setprecision(1) << m_snapshot.userscore;
        in.userScore = tr.tr("dialog.details_user_score", "User") + " " + userScore.str();
    }
    const auto tags = dossier::curatedTags(m_snapshot.genres, m_snapshot.themes);
    for (std::size_t i = 0; i < std::min<std::size_t>(3, tags.size()); ++i) in.chips.push_back(tags[i]);

    for (const auto& action : railActions()) {
        in.actionLabels.push_back(action.label);
        in.actionIcons.push_back(action.icon);
    }
    in.selectedAction = m_selectedAction;
    in.focus = m_focusZone;

    in.descriptionTitle = tr.tr("dialog.details_description", "About this game");
    in.description = synopsisText();
    in.readMore = tr.tr("dialog.details_read_more", "Read more");
    in.descriptionExpanded = m_summaryExpanded;
    in.scrollLine = m_summaryScrollLine;

    in.selectedShot = m_selectedScreenshot;
    for (const auto& url : m_snapshot.screenshots) in.shots.push_back(imageTexture(url));

    in.timeTitle = tr.tr("dialog.details_time_to_beat", "Time to beat");
    if (m_snapshot.hoursHastily > 0.f) in.timeFacts.emplace_back(tr.tr("dialog.details_hastily", "Hastily"), hours(m_snapshot.hoursHastily));
    if (m_snapshot.hoursMain > 0.f) in.timeFacts.emplace_back(tr.tr("dialog.details_time_main", "Main"), hours(m_snapshot.hoursMain));
    if (m_snapshot.hoursCompletionist > 0.f) in.timeFacts.emplace_back(tr.tr("dialog.details_completely", "Complete"), hours(m_snapshot.hoursCompletionist));
    if (!m_displayVersion.empty()) in.localFacts.emplace_back(tr.tr("dialog.details_version", "Version"), m_displayVersion);
    if (!m_playTime.empty()) in.localFacts.emplace_back(tr.tr("dialog.details_playtime", "Play time"), m_playTime);
    if (!m_modSummary.empty()) in.localFacts.emplace_back(tr.tr("dialog.details_mods", "Mods"), m_modSummary);

    in.imageExpanded = m_imageExpanded && !m_snapshot.screenshots.empty();
    if (in.imageExpanded)
        in.expanded = imageTexture(m_snapshot.screenshots[static_cast<std::size_t>(m_selectedScreenshot)]);
    in.loadingText = tr.tr("dialog.details_loading", "Loading game details...");

    const auto out = dossier::paint(ren, m_font, m_smallFont, in);
    m_hitActions = out.actions;
    m_hitThumbs = out.thumbs;
    m_hitSummary = out.summary;
    m_summaryMaxScrollLine = out.summaryMaxScroll;
    m_summaryScrollLine = out.scrollLine;
}
bool GameDetailsScreen::handleCustomTouch(nxui::Input& input, const nxui::Rect&, const nxui::Rect&,
                                          const nxui::Rect&) {
    const float tx = input.touchX(), ty = input.touchY();
    auto targetAt = [&](float x, float y) -> dossier::Target {
        if (m_imageExpanded) return {static_cast<int>(TouchKind::Expanded), -1};
        for (int i = 0; i < static_cast<int>(m_hitActions.size()); ++i)
            if (m_hitActions[static_cast<std::size_t>(i)].contains(x, y))
                return {static_cast<int>(TouchKind::Action), i};
        for (const auto& [index, rect] : m_hitThumbs)
            if (rect.contains(x, y)) return {static_cast<int>(TouchKind::Screenshot), index};
        if (m_hitSummary.contains(x, y) && (!m_snapshot.summary.empty() || !m_snapshot.storyline.empty() ||
            !m_snapshot.gameModes.empty() || (!m_localOnly && m_snapshot.phase == GameMetadataClient::Phase::Failed)))
            return {static_cast<int>(TouchKind::Summary), -1};
        return {};
    };
    if (input.touchDown()) {
        m_ignoreInitialTouchRelease = false;
        m_gesture.down(targetAt(tx, ty), tx, ty, m_snapshot.revision);
        return true;
    }
    if (input.isTouching()) {
        m_gesture.move(tx, ty);
        return true;
    }
    if (!input.touchUp()) return false;
    const bool ignore = m_ignoreInitialTouchRelease;
    m_ignoreInitialTouchRelease = false;
    const auto target = m_gesture.up(targetAt(tx, ty), tx, ty, m_snapshot.revision, ignore);
    if (!target.valid()) return true;
    const TouchKind pressed = static_cast<TouchKind>(target.kind);
    const int pressedIndex = target.index;
    if (pressed == TouchKind::Expanded) {
        m_imageExpanded = false;
        if (m_navSfxCb) m_navSfxCb();
        announceCurrentFocus();
        return true;
    }
    if (pressed == TouchKind::Summary) {
        m_focusZone = FocusZone::Summary;
        if (!m_localOnly && m_snapshot.phase == GameMetadataClient::Phase::Failed) handleCustomPressA();
        else if (m_summaryMaxScrollLine > 0) {
            m_summaryExpanded = true;
            m_summaryScrollLine = (m_summaryScrollLine + 3) % (m_summaryMaxScrollLine + 1);
        }
        announceCurrentFocus();
        return true;
    }
    if (pressed == TouchKind::Action) {
        if (pressedIndex < 0 || static_cast<std::size_t>(pressedIndex) >= railActions().size()) return true;
        m_focusZone = FocusZone::Actions;
        m_summaryExpanded = false;
        m_summaryScrollLine = 0;
        m_selectedAction = pressedIndex;
        if (m_activateSfxCb) m_activateSfxCb();
        activateAction();
        return true;
    }
    if (pressedIndex < 0 || static_cast<std::size_t>(pressedIndex) >= m_snapshot.screenshots.size()) return true;
    m_focusZone = FocusZone::Screenshots;
    m_summaryExpanded = false;
    m_summaryScrollLine = 0;
    m_selectedScreenshot = pressedIndex;
    m_imageExpanded = true;
    queueImage(m_snapshot.screenshots[static_cast<std::size_t>(pressedIndex)], 1280);
    if (m_activateSfxCb) m_activateSfxCb();
    announceCurrentFocus();
    return true;
}
