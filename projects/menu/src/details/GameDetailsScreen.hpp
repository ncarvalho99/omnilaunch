#pragma once

#include "GameMetadataClient.hpp"
#include "DossierLogic.hpp"
#include "DossierPaint.hpp"
#include "settings/TabbedOverlayScreen.hpp"

#include <nxui/core/Texture.hpp>

#include <atomic>
#include <future>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace nxui {
class GpuDevice;
class Renderer;
class ThreadPool;
}

// Full-screen dossier reached from + > Software information. It deliberately
// keeps the game art local and fetches only descriptive metadata from SwitchU's
// own API, so an offline console still has a useful details view.
class GameDetailsScreen final : public TabbedOverlayScreen {
public:
    GameDetailsScreen();

    void setThreadPool(nxui::ThreadPool* pool) { m_pool = pool; }
    void setRenderContext(nxui::GpuDevice* gpu, nxui::Renderer* renderer) {
        m_gpu = gpu;
        m_renderer = renderer;
    }
    void openForGame(std::uint64_t titleId, std::string title, std::string searchTitle,
                     std::vector<std::uint8_t> activeCover,
                      nxui::Texture* liveCover, std::string displayVersion,
                      std::string modSummary, std::string playTime,
                      std::string metadataPlatform, bool isGamePort,
                      bool isFavorite = false);
    // Resume the dossier after a child full-screen flow (Gallery) closes.
    // It preserves downloaded metadata and the selected artwork instead of
    // requesting the online dossier again.
    void resumeFromChild();
    void refreshArtwork(std::uint64_t titleId) { if (titleId == m_titleId && m_active) loadLocalArt(); }
    // A new or restored cover: drop the one handed over at open so the live
    // icon (reloaded by the caller) or a fresh read replaces it.
    // IconStreamer::forceReload frees the grid textures this screen borrows as its live cover.
    // Called before any such reload so the next frame cannot draw a freed texture. The cover then
    // falls back to the bytes read at open (m_coverTexture) until the caller supplies fresh ones.
    void detachLiveCover() { m_liveCover = nullptr; }
    void refreshCover(std::uint64_t titleId, std::vector<std::uint8_t> coverBytes) {
        if (titleId != m_titleId) return;
        m_coverTexture = {};
        m_coverBytes = std::move(coverBytes);
        m_coverUploadPending = !m_coverBytes.empty();
    }
    // Applies a corrected online-lookup string (from the "Edit search title"
    // action) and re-fetches metadata with it. Leaves the displayed title
    // and everything else untouched -- only the string sent to the catalogue
    // changes.
    void updateSearchTitle(std::string searchTitle);
    // What the controller hint capsule offers right now (A3).
    dossier::HintKind hintKind() const {
        return dossier::hintFor(m_focusZone, m_imageExpanded, m_summaryExpanded,
                                !m_localOnly && m_snapshot.phase == GameMetadataClient::Phase::Failed);
    }
    bool summaryCanExpand() const { return m_summaryMaxScrollLine > 0; }
    void cancelTouchGesture() { m_gesture.cancel(); }
    // Borrowed until the next dossier artwork update or close; consumers must
    // resolve it on each render rather than retain the returned pointer.
    const nxui::Texture* cinematicBackdrop() const;
    const nxui::Texture* currentCoverTexture() const;
    std::uint64_t titleId() const { return m_titleId; }
    const std::string& title() const { return m_title; }
    const std::string& searchTitle() const { return m_searchTitle; }
    bool isGamePort() const { return m_isGamePort; }
    bool isFavorite() const { return m_isFavorite; }
    void setFavorite(bool fav) { m_isFavorite = fav; rebuildCurrentTab(); }

    using ActionCb = std::function<void()>;
    void onToggleFavorite(ActionCb cb) { m_toggleFavoriteCb = std::move(cb); }
    void onOpenGallery(ActionCb cb) { m_openGalleryCb = std::move(cb); }
    void onShowArtwork(ActionCb cb) { m_showArtworkCb = std::move(cb); }
    void onRestoreArtwork(ActionCb cb) { m_restoreArtworkCb = std::move(cb); }
    void onManageMods(ActionCb cb) { m_manageModsCb = std::move(cb); }
    void onCheats(ActionCb cb) { m_cheatsCb = std::move(cb); }
    void onDeleteSoftware(ActionCb cb) { m_deleteSoftwareCb = std::move(cb); }
    void onFolderAction(ActionCb cb) { m_folderActionCb = std::move(cb); }
    void onRemoveGamePort(ActionCb cb) { m_removeGamePortCb = std::move(cb); }
    // Offered for every title, native-id-range or not: a community port
    // packaged with a real-looking title id would otherwise never be
    // reachable through "Mark as game port" and would stay stuck querying
    // the catalogue as "nintendo-switch".
    void onMarkAsGamePort(ActionCb cb) { m_markAsGamePortCb = std::move(cb); }
    // Offered only once a title is already marked as a port: lets the player
    // correct the string sent to the online catalogue without re-picking a
    // platform.
    void onEditSearchTitle(ActionCb cb) { m_editSearchTitleCb = std::move(cb); }
    void onRename(ActionCb cb) { m_renameCb = std::move(cb); }
    void onPortOptions(ActionCb cb) { m_portOptionsCb = std::move(cb); }
    // The name shown in the header, after the owner renames the game.
    void updateTitle(std::string title) { m_title = std::move(title); }
    // Reads "Add to folder" or "Remove from folder" depending on where the
    // title currently lives; the owner sets it before opening.
    void setFolderActionLabel(std::string label) { m_folderActionLabel = std::move(label); }

protected:
    void onHide() override;
    void buildTabs() override;
    bool usesCustomContentLayout() const override { return true; }
    bool customContentUsesPanel() const override { return true; }
    bool drawsCustomContentPanel() const override { return false; }
    bool hidesTabRail() const override { return true; }
    bool ownsFullScreen() const override { return true; }
    void drawCustomContent(nxui::Renderer& ren, const nxui::Rect& panel,
                           const nxui::Rect& content, float opacity) override;
    void updateCustomContent(float dt) override;
    bool handleCustomTouch(nxui::Input& input, const nxui::Rect& panel, const nxui::Rect& tabs,
                           const nxui::Rect& content) override;
    bool handleCustomPressA() override;
    bool handleCustomPressB() override;
    bool handleCustomNavUp() override;
    bool handleCustomNavDown() override;
    bool handleCustomNavLeft() override;
    bool handleCustomNavRight() override;
    std::string currentAccessibilitySummary() const override;
    void currentAccessibilityParts(std::string& context, std::string& position,
                                   std::string& summary, bool& forceRepeat) const override;
    std::string onlineStatusMessage() const;
    std::string synopsisText() const;
    std::string headingText() const;

private:
    enum class ImagePhase { Idle, Loading, Downloaded, Ready, Failed };
    using FocusZone = dossier::Zone;
    dossier::Availability focusAvailability() const;
    // Gallery/Active artwork/Restore default/Manage mods stay fixed at 0-3.
    // What follows depends on port state, so draw, activate and nav-clamp all
    // read the same list instead of three separately hand-kept index maps.
    struct RailAction {
        std::string label;
        ActionCb callback;
        dossier::Icon icon = dossier::Icon::Gallery;
    };
    std::vector<RailAction> railActions() const;
    struct ImageState {
        std::mutex mutex;
        std::atomic<bool> cancelled{false};
        ImagePhase phase = ImagePhase::Idle;
        nxui::DecodedImage decoded;
        std::future<void> future;
        nxui::Texture texture;
    };

    void clearImages();
    void queueImage(const std::string& url, int maxSide);
    void syncImageUploads();
    const nxui::Texture* imageTexture(const std::string& url) const;
    ImagePhase imagePhase(const std::string& url) const;
    void syncLocalCover();
    void loadLocalArt();
    void clampScreenshotSelection();
    void activateAction();

    nxui::ThreadPool* m_pool = nullptr;
    nxui::GpuDevice* m_gpu = nullptr;
    nxui::Renderer* m_renderer = nullptr;
    GameMetadataClient m_client;
    GameMetadataClient::Snapshot m_snapshot;
    std::uint64_t m_seenRevision = 0;
    std::uint64_t m_titleId = 0;
    std::string m_title;
    std::string m_searchTitle;
    std::string m_metadataPlatform;
    std::string m_displayVersion;
    std::string m_modSummary;
    std::string m_playTime;
    std::vector<std::uint8_t> m_coverBytes;
    struct LocalArt {
        nxui::DecodedImage hero;
        nxui::DecodedImage logo;
        nxui::Rect logoBounds;
        std::future<void> future;
        bool decoded = false;
        bool heroLoaded = false;
        bool logoLoaded = false;
        int retryFrames = 0;
    };
    std::shared_ptr<LocalArt> m_localArt;
    std::vector<nxui::Rect> m_hitActions;
    std::vector<std::pair<int, nxui::Rect>> m_hitThumbs;
    nxui::Rect m_hitSummary;
    enum class TouchKind { Action = 1, Screenshot, Expanded, Summary };
    dossier::TouchGesture m_gesture;
    nxui::Texture m_heroTexture;
    nxui::Texture m_logoTexture;
    nxui::Rect m_logoBounds;
    nxui::Texture m_coverTexture;
    nxui::Texture* m_liveCover = nullptr;
    bool m_coverUploadPending = false;
    std::unordered_map<std::string, std::shared_ptr<ImageState>> m_images;
    int m_selectedScreenshot = 0;
    int m_selectedAction = 0;
    int m_summaryScrollLine = 0;
    int m_summaryMaxScrollLine = 0;
    bool m_summaryExpanded = false;
    FocusZone m_focusZone = FocusZone::Screenshots;
    bool m_imageExpanded = false;
    bool m_localOnly = false;
    bool m_isGamePort = false;
    bool m_isFavorite = false;
    ActionCb m_toggleFavoriteCb;
    ActionCb m_folderActionCb;
    ActionCb m_removeGamePortCb;
    ActionCb m_markAsGamePortCb;
    ActionCb m_editSearchTitleCb;
    ActionCb m_renameCb;
    ActionCb m_portOptionsCb;
    std::string m_folderActionLabel;
    ActionCb m_openGalleryCb;
    ActionCb m_showArtworkCb;
    ActionCb m_restoreArtworkCb;
    ActionCb m_manageModsCb;
    ActionCb m_cheatsCb;
    ActionCb m_deleteSoftwareCb;
};
