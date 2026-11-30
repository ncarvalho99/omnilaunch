#pragma once

#include "GameGalleryClient.hpp"
#include "GalleryApplyIntent.hpp"
#include "details/DossierLogic.hpp"
#include "settings/TabbedOverlayScreen.hpp"

#include <nxui/core/Texture.hpp>

#include <future>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace nxui {
class GpuDevice;
class Renderer;
class ThreadPool;
}

class GameGalleryScreen final : public TabbedOverlayScreen {
public:
    GameGalleryScreen();

    void setThreadPool(nxui::ThreadPool* pool) { m_pool = pool; }
    void setRenderContext(nxui::GpuDevice* gpu, nxui::Renderer* renderer) {
        m_gpu = gpu;
        m_renderer = renderer;
    }
    // category: 0 covers, 1 backgrounds. Opening in a category lets Active artwork hand off directly.
    void openForGame(std::uint64_t titleId, std::string title, int category = 0);
    bool isFullscreen() const { return m_fullscreen; }
    // Backdrop lent by the dossier underneath; resolved per frame, never retained.
    using BackdropProvider = std::function<const nxui::Texture*()>;
    void setBackdropProvider(BackdropProvider cb) { m_backdrop = std::move(cb); }
    // Re-read which custom artwork exists, e.g. after a save or restore.
    void refreshArtworkState();

    using ApplyArtworkCb = std::function<void(std::uint64_t, const std::string&,
                                              GameGalleryClient::Category,
                                              GameGalleryClient::Asset,
                                              std::shared_ptr<const std::vector<std::uint8_t>>)>;
    void onApplyArtwork(ApplyArtworkCb cb) { m_applyArtworkCb = std::move(cb); }

    using ResetArtworkCb = std::function<void(std::uint64_t, const std::string&,
                                              GameGalleryClient::Category)>;
    void onResetArtwork(ResetArtworkCb cb) { m_resetArtworkCb = std::move(cb); }

protected:
    void buildTabs() override;
    bool usesCustomContentLayout() const override { return true; }
    bool customContentUsesPanel() const override { return true; }
    bool drawsCustomContentPanel() const override { return false; }
    bool hidesTabRail() const override { return true; }
    bool ownsFullScreen() const override { return true; }
    void drawCustomContent(nxui::Renderer& ren, const nxui::Rect& panel,
                           const nxui::Rect& content, float opacity) override;
    void updateCustomContent(float dt) override;
    bool handleCustomPressA() override;
    bool handleCustomPressB() override;
    bool handleCustomPressX() override;
    bool handleCustomNavUp() override;
    bool handleCustomNavDown() override;
    bool handleCustomNavLeft() override;
    bool handleCustomNavRight() override;
    bool handleCustomTouch(nxui::Input& input, const nxui::Rect& panel,
                           const nxui::Rect& tabs, const nxui::Rect& content) override;
    std::string currentAccessibilitySummary() const override;

private:
    enum class PreviewPhase { Idle, Loading, Downloaded, Ready, Failed };
    struct PreviewState {
        std::mutex mutex;
        PreviewPhase phase = PreviewPhase::Idle;
        std::vector<std::uint8_t> bytes;
        nxui::DecodedImage decoded;
        std::future<void> future;
        nxui::Texture texture;
    };

    static constexpr int kColumns = 3;
    static constexpr int kRows = 2;
    static constexpr int kPerPage = kColumns * kRows;

    void refreshCategory();
    void queuePreview(const std::string& url, int maxSide);
    void syncPreviewUploads();
    void clearPreviews();
    void requestApplySelected();
    void progressApply();
    gallery::ApplyKey selectedApplyKey() const;
    void requestResetArtwork();
    void cycleDimensions();
    std::string currentDimensions() const;
    const nxui::Texture* previewTexture(const std::string& url) const;
    PreviewPhase previewPhase(const std::string& url) const;
    int visibleStart() const;
    int visibleEnd() const;
    void clampSelection();
    enum class Zone { Tabs, Strip, Panel };
    void setZone(Zone zone);
    bool hasSelection() const;
    bool currentCategoryCustom() const;
    static nxui::Rect fitTexture(const nxui::Rect& rect, const nxui::Texture& texture);

    nxui::ThreadPool* m_pool = nullptr;
    nxui::GpuDevice* m_gpu = nullptr;
    nxui::Renderer* m_renderer = nullptr;
    GameGalleryClient m_client;
    GameGalleryClient::Snapshot m_snapshot;
    std::unordered_map<std::string, std::shared_ptr<PreviewState>> m_previews;
    std::string m_title;
    std::uint64_t m_titleId = 0;
    std::uint64_t m_seenRevision = 0;
    int m_seenTab = -1;
    int m_selected = 0;
    int m_page = 0;
    dossier::TouchGesture m_touchGesture;
    int m_gridDimensionIndex = 0;
    int m_heroDimensionIndex = 0;
    bool m_fullscreen = false;
    Zone m_zone = Zone::Strip;
    int m_panelFocus = 0; // 0 apply, 1 preview fullscreen, 2 restore default
    bool m_customCover = false;
    bool m_customBackground = false;
    BackdropProvider m_backdrop;
    nxui::Rect m_hitTabs[2]{};
    std::vector<nxui::Rect> m_hitThumbs;
    nxui::Rect m_hitApply{0.f, 0.f, 0.f, 0.f};
    nxui::Rect m_hitPreview{0.f, 0.f, 0.f, 0.f};
    nxui::Rect m_hitRestore{0.f, 0.f, 0.f, 0.f};
    gallery::ApplyIntent m_applyIntent;
    ApplyArtworkCb m_applyArtworkCb;
    ResetArtworkCb m_resetArtworkCb;
};
