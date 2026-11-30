#pragma once

#include "details/DossierLogic.hpp"
#include "settings/TabbedOverlayScreen.hpp"

#include <nxui/core/Texture.hpp>

#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace nxui {
class GpuDevice;
class Renderer;
class ThreadPool;
}

// Current-versus-default management of one title's cover and background.
// The cover preview is borrowed from the dossier underneath (it is the image the
// card really shows). The custom background is decoded here, off the render
// thread, only when a custom file exists, and released when the screen closes.
class GameArtworkScreen final : public TabbedOverlayScreen {
public:
    enum Category { Cover = 0, Background = 1 };

    GameArtworkScreen();

    void setThreadPool(nxui::ThreadPool* pool) { m_pool = pool; }
    void setRenderContext(nxui::GpuDevice* gpu, nxui::Renderer* renderer) { m_gpu = gpu; m_renderer = renderer; }
    void openForGame(std::uint64_t titleId, std::string title);
    // Re-read which custom files exist and reload the background preview.
    void refresh();
    std::uint64_t titleId() const { return m_titleId; }

    using CategoryCb = std::function<void(int category)>;
    void onChange(CategoryCb cb) { m_changeCb = std::move(cb); }
    void onRestore(CategoryCb cb) { m_restoreCb = std::move(cb); }
    using TextureProvider = std::function<const nxui::Texture*()>;
    void setBackdropProvider(TextureProvider cb) { m_backdrop = std::move(cb); }
    void setCoverProvider(TextureProvider cb) { m_cover = std::move(cb); }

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
    bool handleCustomNavUp() override;
    bool handleCustomNavDown() override;
    bool handleCustomNavLeft() override;
    bool handleCustomNavRight() override;
    bool handleCustomTouch(nxui::Input& input, const nxui::Rect& panel, const nxui::Rect& tabs,
                           const nxui::Rect& content) override;
    std::string currentAccessibilitySummary() const override;

private:
    struct Decoded {
        nxui::DecodedImage image;
        std::future<void> future;
    };
    bool restoreAvailable(int category) const { return category == Cover ? m_customCover : m_customBackground; }
    void activate(int index);
    void clampFocus();

    nxui::ThreadPool* m_pool = nullptr;
    nxui::GpuDevice* m_gpu = nullptr;
    nxui::Renderer* m_renderer = nullptr;
    std::uint64_t m_titleId = 0;
    std::string m_title;
    bool m_customCover = false;
    bool m_customBackground = false;
    int m_focus = 0; // 0 change cover, 1 restore cover, 2 change background, 3 restore background
    std::uint64_t m_revision = 0;
    std::shared_ptr<Decoded> m_decoded;
    nxui::Texture m_backgroundTexture;
    CategoryCb m_changeCb, m_restoreCb;
    TextureProvider m_backdrop, m_cover;
    dossier::TouchGesture m_gesture;
    nxui::Rect m_hit[4]{};
};