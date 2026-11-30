#pragma once

#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <atomic>
#include <unordered_map>
#include <nxui/core/Texture.hpp>
#include <nxui/core/Types.hpp>
#include "themeshop/BannerCatalog.hpp"
#include "themeshop/BannerStore.hpp"

namespace nxui {
class ThreadPool;
class GpuDevice;
class Renderer;
}

// Offline-first dynamic banners. Load order: last validated catalog on the SD
// card, then bundled ROMFS defaults; a newer remote catalog replaces them only
// after it validated. Nothing here blocks the render thread.
class BannerClient {
public:
    using BannerItem = themeshop::banners::Item;

    enum class ImagePhase { Idle, Loading, Downloaded, Ready, Failed };

    struct ImageState {
        mutable std::mutex mutex;
        std::atomic<ImagePhase> phase{ImagePhase::Idle};
        nxui::DecodedImage decoded;   // worker output, uploaded on the render thread
        nxui::Texture texture;
        std::uint64_t lastAccessed = 0;
        std::atomic<int> retryCount{0};
        std::atomic<std::int64_t> lastAttempt{0};
    };

    static BannerClient& instance();

    void setThreadPool(nxui::ThreadPool* pool);
    void setRenderContext(nxui::GpuDevice* gpu, nxui::Renderer* renderer) {
        m_gpu = gpu;
        m_renderer = renderer;
    }

    // Loads the persisted catalog once (worker), then fetches if stale.
    // manual = the user pressed Refresh (allowed inside the TTL, rate limited).
    void refresh(bool manual = false);
    // Cheap per-frame hook: refreshes a stale catalog while a banner tab is shown.
    void tick(bool bannerTabVisible);

    // Value snapshots only: a concurrent refresh can never invalidate them.
    std::vector<BannerItem> getBanners(const std::string& tab) const;
    size_t bannerCount(const std::string& tab) const;

    // The image identity is the URL plus the artwork revision, so republished
    // art under the same URL is a different cache entry.
    static std::string imageKey(const BannerItem& item);
    const nxui::Texture* bannerTexture(const BannerItem& item) const;
    // True once the picture is on the GPU, or failed for good, or none exists.
    bool imageSettled(const BannerItem& item) const;
    void primeImage(const BannerItem& item);
    void updateTextures(); // render thread

private:
    BannerClient();
    ~BannerClient() = default;

    void loadPersisted();
    void fetchRemote();
    bool prepareArtwork(const themeshop::banners::Catalog& catalog);
    void protectVisibleArtwork();
    void install(themeshop::banners::Catalog&& catalog);
    void promoteReadyCatalog();
    std::string bundledPath(const BannerItem& item) const;

    nxui::ThreadPool* m_pool = nullptr;
    nxui::GpuDevice* m_gpu = nullptr;
    nxui::Renderer* m_renderer = nullptr;

    mutable std::mutex m_mutex;
    std::unordered_map<std::string, std::vector<BannerItem>> m_bannersByTab;
    // One validated pending snapshot per tab; current artwork stays visible
    // until the pending first picture has reached the GPU.
    std::unordered_map<std::string, std::vector<BannerItem>> m_pendingByTab;
    std::string m_revision;
    // Exact cache entries referenced by the last persisted catalog; these may
    // not yet be visible while a GPU upload is pending.
    std::vector<std::pair<std::string, std::string>> m_persistedArtwork;
    std::vector<std::pair<std::string, std::string>> m_previousArtwork;
    std::uint64_t m_generation = 0;
    bool m_persistedLoaded = false;
    std::atomic<bool> m_isFetching{false};
    themeshop::banners::RefreshPolicy m_policy;

    mutable std::mutex m_imageMutex;
    std::unordered_map<std::string, std::shared_ptr<ImageState>> m_imageCache;
    std::uint64_t m_accessCounter = 0;
};
