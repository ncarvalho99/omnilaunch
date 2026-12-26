#pragma once

#include "core/GridModel.hpp"
#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <future>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class SteamGridDbManager {
public:
    using ProgressCallback = std::function<void(const std::string&, float)>;
    enum class ArtworkKind { None, Hero, Logo, Icon, Cover };

    enum class ArtworkStatus {
        Missing,   // File is confirmed absent on disk (ENOENT)
        Valid,     // File has complete container structure, valid header, and permitted dimensions
        Invalid,   // Confirmed corrupt, truncated, malformed, 0-byte regular file, or oversized
        Deferred   // Transient I/O error, read failure, allocation refusal, or unknown format
    };

    struct Candidate {
        long long id = 0;
        std::string url;
        std::string thumbnailUrl;
        int width = 0;
        int height = 0;
        long long gameId = 0;
        std::string gameName;
        float matchScore = 0.f;
    };

    struct BrowseResult {
        bool success = false;
        std::uint64_t titleId = 0;
        std::string title;
        std::string query;
        ArtworkKind kind = ArtworkKind::None;
        long long gameId = 0;
        std::string gameName;
        float matchScore = 0.f;
        std::string error;
        std::vector<Candidate> candidates;
        std::uint64_t bindingGeneration = 0;
    };

    struct ApplyResult {
        bool success = false;
        std::uint64_t titleId = 0;
        ArtworkKind kind = ArtworkKind::None;
        std::string message;
    };

    struct Status {
        bool running = false;
        bool finished = false;
        int completed = 0;
        int total = 0;
        int matched = 0;
        int failed = 0;
        int deferred = 0;
        std::string currentTitle;
        std::string message;
        std::uint64_t lastCompletedTitleId = 0;
        ArtworkKind selectedKind = ArtworkKind::None;
        int selectedIndex = -1;
        int selectionCount = 0;
        float progress01 = 0.f;
        std::uint64_t revision = 0;
    };

    SteamGridDbManager() = default;
    ~SteamGridDbManager();

    enum class ScrapeScope {
        SingleTitle,
        NewTitlesBatch,
        GlobalIncremental,
        ManualCandidate
    };

    bool start(const std::string& apiKey, const std::vector<AppEntry>& apps,
               const std::string& language = "auto",
               ScrapeScope scope = ScrapeScope::GlobalIncremental,
               std::function<bool(std::uint64_t)> isPortPredicate = nullptr);

    // Single authoritative tri/four-state probe.
    static ArtworkStatus probeArtwork(const std::string& path, ArtworkKind kind);

    // Backward-compatible display helper: returns true only for confirmed Valid artwork.
    static bool isPhysicalImageValid(const std::string& path, ArtworkKind kind);

    // Pure metadata validation (split from physical check to prevent duplicate probes).
    static bool isLogoMetadataCompatible(std::uint64_t titleId, long long canonicalGameId,
                                         const nlohmann::json& meta);

    static bool isLogoValidForGame(std::uint64_t titleId, long long canonicalGameId = 0);
    static bool hasValidLogo(std::uint64_t titleId, long long canonicalGameId = 0);
    static bool isCategoryManual(std::uint64_t titleId, ArtworkKind kind);

    // Seam for decoder allocation refusal counter (e.g. &nxui::image::allocRefusals).
    using AllocRefusalCounterFn = unsigned (*)();
    static void setAllocRefusalCounterFn(AllocRefusalCounterFn fn);
    static unsigned sampleAllocRefusals();

    using MetadataRefusalHookFn = bool (*)(std::uint64_t titleId);
    static void setMetadataRefusalHookFn(MetadataRefusalHookFn fn);

    using PostMetadataRenameHookFn = void (*)();
    static void setPostMetadataRenameHookFn(PostMetadataRenameHookFn fn);

    // Coordinated transactional backup for atomic image + metadata publication.
    struct ArtworkPublicationBackup {
        std::string destination;
        std::string bak;
        bool backupActive = false;
        bool destinationPublished = false;

        ~ArtworkPublicationBackup() {
            rollback();
        }

        ArtworkPublicationBackup() = default;
        ArtworkPublicationBackup(const ArtworkPublicationBackup&) = delete;
        ArtworkPublicationBackup& operator=(const ArtworkPublicationBackup&) = delete;

        bool rollback(std::string* errorOut = nullptr) {
            if (!destinationPublished) return true;
            std::error_code ec;
            bool ok = true;
            if (backupActive) {
                std::filesystem::rename(bak, destination, ec);
                if (ec) {
                    if (errorOut) *errorOut = "Rollback restore failed: " + ec.message();
                    ok = false;
                }
            } else {
                std::filesystem::remove(destination, ec);
                if (ec) {
                    if (errorOut) *errorOut = "Rollback cleanup failed: " + ec.message();
                    ok = false;
                }
            }
            destinationPublished = false;
            backupActive = false;
            return ok;
        }

        void commit();
    };

    static bool stageWithBackup(const std::string& stagedPath, const std::string& destination, ArtworkPublicationBackup& pub);
    static bool stageAndRename(const std::string& stagedPath, const std::string& destination);

    // Shared per-title guard coordinating SteamGridDbManager and CardsArtSources.
    // Lock hierarchy: TitleGuard FIRST, metadata mutex SECOND.
    class TitleGuard {
    public:
        explicit TitleGuard(std::uint64_t titleId) : m_titleId(titleId) {
            if (m_titleId != 0) {
                m_mutex = titleMutex(m_titleId);
                m_lock = std::unique_lock<std::recursive_mutex>(*m_mutex);
            }
        }
        ~TitleGuard() = default;
        TitleGuard(const TitleGuard&) = delete;
        TitleGuard& operator=(const TitleGuard&) = delete;
        TitleGuard(TitleGuard&& other) noexcept
            : m_titleId(other.m_titleId), m_mutex(std::move(other.m_mutex)), m_lock(std::move(other.m_lock)) {
            other.m_titleId = 0;
        }
        TitleGuard& operator=(TitleGuard&& other) noexcept {
            if (this != &other) {
                m_titleId = other.m_titleId;
                m_mutex = std::move(other.m_mutex);
                m_lock = std::move(other.m_lock);
                other.m_titleId = 0;
            }
            return *this;
        }

        void unlock() {
            if (m_lock.owns_lock()) m_lock.unlock();
        }
    private:
        static std::shared_ptr<std::recursive_mutex> titleMutex(std::uint64_t titleId) {
            static std::mutex s_regMutex;
            static std::unordered_map<std::uint64_t, std::shared_ptr<std::recursive_mutex>> s_map;
            std::lock_guard<std::mutex> lk(s_regMutex);
            if (s_map.size() > 1024) {
                for (auto it = s_map.begin(); it != s_map.end(); ) {
                    if (it->second.use_count() == 1) it = s_map.erase(it);
                    else ++it;
                }
            }
            auto it = s_map.find(titleId);
            if (it != s_map.end()) return it->second;
            auto m = std::make_shared<std::recursive_mutex>();
            s_map[titleId] = m;
            return m;
        }

        std::uint64_t m_titleId = 0;
        std::shared_ptr<std::recursive_mutex> m_mutex;
        std::unique_lock<std::recursive_mutex> m_lock;
    };

    bool startSelectNext(const std::string& apiKey, std::uint64_t titleId,
                         const std::string& title, ArtworkKind kind, int direction);
    void wait();
    void cancelAndWait();
    Status status() const;
    bool running() const { return m_running.load(); }

    static BrowseResult browse(const std::string& apiKey, std::uint64_t titleId,
                               const std::string& title, const std::string& query,
                               ArtworkKind kind, const std::string& fallbackQuery = "");
    static ApplyResult applyCandidate(const BrowseResult& browse,
                                      const Candidate& candidate,
                                      const ProgressCallback& onProgress = {});

    static constexpr int kMatcherVersion = 4;
    static constexpr const char* kCacheRoot = "sdmc:/config/OmniLaunch/steamgriddb";
    static std::string heroPath(std::uint64_t titleId);
    static std::string logoPath(std::uint64_t titleId);
    static std::string validLogoPath(std::uint64_t titleId);
    static std::string iconPath(std::uint64_t titleId);
    static std::string coverPath(std::uint64_t titleId);
    static bool hasArtwork(std::uint64_t titleId);
    static std::string expandQueryAlias(const std::string& query);
    static std::string extractSequelToken(const std::string& text);
    static bool hasSequelMismatch(const std::string& requested, const std::string& candidate);
    static long long resolvedGameId(std::uint64_t titleId, const std::string& currentQuery = "");
    static void setResolvedGameId(std::uint64_t titleId, long long gameId, const std::string& gameName = "", const std::string& query = "");
    static void clearResolvedGameId(std::uint64_t titleId);
    static nlohmann::json readMetadata(std::uint64_t titleId);
    // Mutates metadata under s_metadataFileMutex.
    // NOTE: mutator callback is executed while holding s_metadataFileMutex (non-recursive).
    // Do NOT call readMetadata, mutateMetadata, or advanceBindingGeneration inside mutator.
    static bool mutateMetadata(std::uint64_t titleId, const std::function<bool(nlohmann::json&)>& mutator);
    static bool mutateMetadataIfGeneration(std::uint64_t titleId, std::uint64_t expectedGeneration,
                                          const std::function<bool(nlohmann::json&)>& mutator,
                                          bool advanceGeneration = false);
    static void clearMetadata(std::uint64_t titleId);
    static std::uint64_t currentBindingGeneration(std::uint64_t titleId);
    static std::uint64_t advanceBindingGeneration(std::uint64_t titleId);
    static bool setResolvedGameIdIfGeneration(std::uint64_t titleId, std::uint64_t expectedGeneration,
                                             long long gameId, const std::string& gameName = "",
                                             const std::string& query = "");

private:
    void scrape(std::string apiKey, std::vector<AppEntry> apps, std::string language = "auto",
                ScrapeScope scope = ScrapeScope::GlobalIncremental,
                std::function<bool(std::uint64_t)> isPortPredicate = nullptr,
                std::unordered_map<std::uint64_t, std::uint64_t> submittedGenerations = {});
    void selectNext(std::string apiKey, std::uint64_t titleId,
                    std::string title, ArtworkKind kind, int direction);
    void updateStatus(const std::function<void(Status&)>& change);

    mutable std::mutex m_mutex;
    Status m_status;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_cancelRequested{false};
    std::future<void> m_task;
    std::string m_language = "auto";
};
