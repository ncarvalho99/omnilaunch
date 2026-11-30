#pragma once

#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <switchu/service_endpoints.hpp>
#include <unordered_map>
#include <atomic>
#include <condition_variable>

#include <nxui/core/Texture.hpp>

#include "MusicModel.hpp"

namespace nxui {
class ThreadPool;
class GpuDevice;
class Renderer;
}

// Music catalogue of the Theme Shop. Two independent lists live here: the songs
// on the SD card (Library, also viewed newest-first as Recent) and the latest
// online search (Results). A search never touches the Library, a download never
// replaces the Results, and every lookup is by track id, so a list replaced by
// a background search cannot move a selection or a download onto another song.
class YouTubeClient {
public:
    using TrackItem = music::TrackItem;
    using Collection = music::Collection;

    enum class PreviewPhase {
        Idle,
        Loading,
        Downloaded,
        Ready,
        Failed
    };

    struct PreviewState {
        mutable std::mutex mutex;
        PreviewPhase phase = PreviewPhase::Idle;
        std::vector<std::uint8_t> bytes;
        nxui::Texture texture;
        int width = 0;
        int height = 0;
        std::uint64_t lastAccessed = 0;
    };

    using SearchCallback = std::function<void(bool success, const std::string& error)>;
    using StatusProgressCallback = std::function<void(const std::string& statusMessage, float progress01)>;
    using CompleteCallback = std::function<void(bool success, const std::string& path, const std::string& error)>;

    YouTubeClient();
    ~YouTubeClient();

    void setThreadPool(nxui::ThreadPool* pool) { m_pool = pool; }
    void setRenderContext(nxui::GpuDevice* gpu, nxui::Renderer* renderer) {
        m_gpu = gpu;
        m_renderer = renderer;
    }
    static constexpr const char* kDefaultBackendUrl = switchu::endpoints::kYtdlBaseUrl;
    // An empty override (the config default) keeps the project backend.
    void setBackendUrl(const std::string& url) { m_backendUrl = url.empty() ? std::string(kDefaultBackendUrl) : url; }
    const std::string& backendUrl() const { return m_backendUrl; }

    bool isSearching() const { return m_isSearching.load(std::memory_order_relaxed); }
    // Why the latest search found nothing (empty when it succeeded).
    std::string lastSearchError() const;

    // The collection the index-based accessors below read.
    void setCollection(Collection c);
    Collection collection() const;
    // Songs in a collection regardless of which one is shown.
    size_t collectionCount(Collection c) const;
    // False when the SD card gave no usable download times: "Recent" would only
    // repeat the Library order, so the UI hides it instead of pretending.
    bool recentAvailable() const;
    std::uint64_t libraryBytes() const;

    size_t trackCount() const;
    bool getTrack(size_t index, TrackItem& outTrack) const;
    int indexOfId(const std::string& id) const;
    // Looks in the shown collection first, then the others.
    bool getTrackById(const std::string& id, TrackItem& outTrack) const;
    // Only the shown collection; one lock, so id and row cannot drift apart.
    bool getTrackInView(const std::string& id, TrackItem& outTrack) const;

    // Search YouTube. Replaces the Results only.
    void search(const std::string& query, SearchCallback cb = nullptr);
    void cancelSearch();
    void clearResults();

    // Thumbnail textures
    PreviewPhase thumbnailPhase(const std::string& videoId) const;
    const nxui::Texture* thumbnailTexture(const std::string& videoId) const;
    void primeThumbnail(const std::string& videoId, const std::string& thumbnailUrl);
    void updateThumbnailTextures(); // upload to GPU on render thread
    void trimThumbnailCache(size_t maxItems = 24);

    // Audio download of a search result, by id. One at a time; a track that is
    // already downloading or on the card is refused.
    bool downloadTrack(const std::string& trackId, StatusProgressCallback onProgress = nullptr, CompleteCallback onComplete = nullptr);
    bool isDownloadActive() const { return m_isDownloading.load(); }

    // Rescan the SD card. loadInstalledTracks() blocks (start-up, worker threads);
    // reloadLibraryAsync() is the one for the UI thread.
    void loadInstalledTracks();
    void reloadLibraryAsync();
    void refreshDownloadedStatus();
    // Removes the song, its cover and its metadata file. Only files directly
    // inside the music folder are ever removed.
    bool deleteTrack(const std::string& trackId);

    static std::string sanitizeFilename(const std::string& name);
    static std::string musicDirectory();

private:
    std::vector<TrackItem> searchBackend(const std::string& query);
    std::vector<TrackItem> searchInnerTube(const std::string& query);
    std::string resolveStreamUrl(const std::string& videoId, const std::string& title, StatusProgressCallback onProgress = nullptr);

    const std::vector<TrackItem>& viewLocked(Collection c) const; // m_tracksMutex held
    TrackItem* findResultLocked(const std::string& id);           // m_tracksMutex held
    // Marks which search results already have a file on the card and keeps the
    // running download's state on its row. m_tracksMutex held.
    void syncResultsLocked();

    nxui::ThreadPool* m_pool = nullptr;
    nxui::GpuDevice* m_gpu = nullptr;
    nxui::Renderer* m_renderer = nullptr;
    std::string m_backendUrl = kDefaultBackendUrl;
    std::atomic<bool> m_isSearching{false};
    std::atomic<bool> m_cancelRequested{false};

    mutable std::mutex m_tracksMutex;
    std::vector<TrackItem> m_library;  // title order
    std::vector<TrackItem> m_recent;   // the same songs, newest first
    std::vector<TrackItem> m_results;  // latest search
    Collection m_collection = Collection::Library;
    bool m_recentReliable = false;
    std::uint64_t m_libraryBytes = 0;
    std::uint64_t m_scanStarted = 0;     // under m_tracksMutex: last scan number handed out
    std::uint64_t m_scanCommitted = 0;   // under m_tracksMutex: newest scan whose result is shown
    std::string m_lastSearchError;       // under m_tracksMutex
    std::string m_pendingQuery;          // under m_tracksMutex: asked for while another search ran
    std::string m_activeDownloadId;      // under m_tracksMutex
    float m_activeDownloadProgress = 0.f; // under m_tracksMutex

    mutable std::mutex m_thumbMutex;
    std::unordered_map<std::string, std::shared_ptr<PreviewState>> m_thumbnailCache;
    std::uint64_t m_accessCounter = 0;

    std::atomic<bool> m_isDownloading{false};

    // Background work (search, scan, download, thumbnails) captures `this`.
    // The destructor waits for every task still in flight, so a client destroyed
    // while one runs (the Theme Shop is dropped on a language change) never
    // leaves it writing into freed members.
    void submit(std::function<void()> task);
    std::mutex m_tasksMutex;
    std::condition_variable m_tasksIdle;
    int m_tasksInFlight = 0;
};
